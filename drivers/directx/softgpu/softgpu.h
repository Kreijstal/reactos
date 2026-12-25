/*
 * PROJECT:     ReactOS WDDM Null/Software GPU Miniport
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     Private header for softgpu.sys — WDDM 2.0 software display
 *              miniport targeting QEMU STD VGA (PCI VEN_1234&DEV_1111) or the
 *              firmware framebuffer.
 * COPYRIGHT:   Copyright 2024 ReactOS WDDM Team
 *
 * Architecture notes
 * ==================
 * softgpu is a pure software device with no real GPU hardware.  It allocates
 * a 16 MB write-combined contiguous buffer from system RAM and presents it to
 * dxgkrnl as a single CPU-visible aperture segment.
 *
 * ABI contract (CRITICAL)
 * =======================
 * softgpu speaks the *same* WDDM DDI contract as dxgkrnl: both compile against
 * the SDK <dispmprt.h> at DXGKDDI_INTERFACE_VERSION_WDDM2_0 (0x5023).  This is
 * mandatory, not cosmetic:
 *
 *   - dxgkrnl's DxgkInitialize() forwards sizeof(DRIVER_INITIALIZATION_DATA)
 *     (its own, WDDM2-sized ~ 840 bytes on a 64-bit build) to DxgkInitializeEx,
 *     which RtlCopyMemory's that many bytes out of the table softgpu hands it.
 *     If softgpu's table is only WDDM 1.0 sized, the WDDM2 DDI slots are filled
 *     with stack garbage and dxgkrnl calls bogus function pointers the moment a
 *     WDDM2 path (gpuva.c CreateProcess/GetRootPageTableSize/...) runs.
 *
 *   - dxgkrnl fills the DXGK_INTERFACE it passes to DxgkDdiStartDevice using the
 *     dispmprt.h layout (DxgkCbNotifyInterrupt at offset 0x80, NotifyDpc 0x88).
 *     softgpu's DPC calls those callbacks, so the layouts must match exactly.
 *
 * Earlier revisions hand-rolled a WDDM 1.0 subset of these structures.  That
 * only survived because the verified display path uses SetVidPnSourceAddress
 * flips, not the DMA-submit / interrupt-notify path.  The WDDM2 apitests DO
 * drive submission, so the hand-rolled layouts are removed in favour of the SDK
 * header that dxgkrnl itself uses.
 *
 * Fence tracking uses a KSPIN_LOCK (FenceLock) to guard CurrentFence and
 * CompletedFence across the DPC (DISPATCH_LEVEL) vs. PASSIVE_LEVEL boundary.
 */

#pragma once

/* ---- Minimum OS version (must precede the kernel headers) --------------- *
 * Mirror dxgkrnl_private.h.  The ReactOS build targets XP (0x502) globally;
 * the WDDM2 structures in dispmprt.h are gated on NTDDI_WIN7, so raise the
 * version both here and on the command line (see CMakeLists.txt). */
#undef  _WIN32_WINNT
#define _WIN32_WINNT  0x0601    /* Windows 7 */
#undef  WINVER
#define WINVER        0x0601
#undef  NTDDI_VERSION
#define NTDDI_VERSION 0x06010000 /* NTDDI_WIN7 */

/* ---- WDDM DDI interface version: WDDM 2.0 (Win10) ----------------------- *
 * CMakeLists.txt passes -DDXGKDDI_INTERFACE_VERSION=0x5023; default it here
 * defensively so the WDDM2 DRIVER_INITIALIZATION_DATA / DXGKARG_* fields are
 * visible even if the command-line define is ever dropped. */
#ifndef DXGKDDI_INTERFACE_VERSION
#define DXGKDDI_INTERFACE_VERSION 0x5023 /* DXGKDDI_INTERFACE_VERSION_WDDM2_0 */
#endif

/* ---- Kernel / WDM headers ---------------------------------------------- */
#include <ntddk.h>
#include <wdm.h>

/* ---- Windows base types (UINT/BYTE/DWORD/BOOL/POINT/RECT) needed by
 *      d3dukmdt.h.  Supplied by windef.h exactly as dxgkrnl_private.h does. */
#include <windef.h>

/* ---- WDDM public miniport interface ------------------------------------ *
 * dispmprt.h transitively includes d3dkmddi.h -> d3dkmdt.h -> d3dukmdt.h and
 * provides DRIVER_INITIALIZATION_DATA, DXGK_INTERFACE, DXGK_START_INFO, the
 * DXGK_CHILD_* / DXGK_DEVICE_* descriptors, DXGK_DRIVERCAPS, every DXGKARG_*
 * argument struct, the WDDM2 DDI typedefs and the DxgkInitialize prototype.
 * It is the same header dxgkrnl is built against, guaranteeing matching ABI. */
#include <dispmprt.h>

/* ---- Debug helpers ------------------------------------------------------- */
#define NDEBUG
#include <debug.h>

/* =========================================================================
 * VidPN types
 *
 * D3DKMDT_HVIDPN is an opaque handle that dxgkrnl resolves internally.
 * softgpu does not manipulate VidPN objects directly — it only sets fields on
 * pinned mode structures returned by dxgkrnl.
 * ========================================================================= */

/*
 * Maximum modes per VidPN source supported by this miniport.
 * dxgkrnl may cap this further in its own DXGKRNL_VIDPN structure.
 */
#define SOFTGPU_MAX_MODES   6

/* =========================================================================
 * SOFTGPU_DEVICE — per-adapter miniport context
 * ========================================================================= */

#define SOFTGPU_DEVICE_MAGIC    0x53474455UL    /* 'UDGS' — SoftGpU Device  */
#define SOFTGPU_POOL_TAG        'uGfS'          /* 'SfGu' reversed          */

/* Segment 1 is the only segment softgpu exposes (segment IDs are 1-based). */
#define SOFTGPU_SEGMENT_ID      1

/* Framebuffer size: 16 MB (sufficient for 1920x1080x32bpp = ~8 MB) */
#define SOFTGPU_FB_SIZE         (16 * 1024 * 1024)

typedef struct _SOFTGPU_DEVICE
{
    /* Sanity / validation marker */
    ULONG               Magic;

    /* Number of VidPN sources / child devices (both 1 for softgpu) */
    ULONG               NumSources;
    ULONG               NumChildren;

    /*
     * 16 MB write-combined contiguous framebuffer slab.
     * MmAllocateContiguousMemorySpecifyCache with MmWriteCombined.
     * FrameBufferPhys is the physical address for segment reporting.
     * FrameBuffer     is the kernel-virtual mapping (always valid).
     */
    PVOID               FrameBuffer;
    PHYSICAL_ADDRESS    FrameBufferPhys;
    SIZE_T              FrameBufferSize;

    /*
     * Display memory of the QEMU/Bochs standard VGA (PCI 1234:1111 BAR0),
     * when the adapter has one.  softgpu is then a real (CPU-executed) GPU:
     * its memory segment is VRAM above the boot framebuffer, DMA buffers
     * are executed by SubmitCommand and SetVidPnSourceAddress moves the
     * Bochs DISPI scanout.  Without VRAM it stays a null GPU over the
     * system-memory slab above.
     *
     * GPU addresses are byte offsets into VRAM; the segment starts at
     * SegmentBase (past the boot framebuffer the firmware path still uses).
     */
    BOOLEAN             HasVram;
    PHYSICAL_ADDRESS    VramPhys;
    SIZE_T              VramSize;
    PUCHAR              VramVa;
    SIZE_T              SegmentBase;

    /* DxgkDdiPresent(Blt) statistics (SOFTGPU_ESCAPE_PRESENT_STATS) */
    volatile LONG       BltCount;
    volatile LONG       FullBltCount;
    RECT                LastBltBounds;
    ULONG               LastBltDstWidth;
    ULONG               LastBltDstHeight;

    /* Boot scanout geometry, independent of the subsequently pinned mode. */
    ULONG               PostWidth;
    ULONG               PostHeight;

    /* Currently committed display mode */
    ULONG               Width;
    ULONG               Height;
    D3DDDIFORMAT        Format;

    /*
     * Late monitor test mode (service value LateConnectMs != 0): the output
     * is an HpdAwarenessInterruptible child that reports disconnected until
     * LateConnectMs after DxgkDdiStartDevice, when a DPC marks it connected
     * and reports it through DxgkCbIndicateChildStatus, as a miniport that
     * finishes detecting its panel late does.
     */
    ULONG               LateConnectMs;
    volatile LONG       MonitorConnected;
    KTIMER              LateConnectTimer;
    KDPC                LateConnectDpc;
    volatile LONG       IndicateCount;
    volatile LONG       IndicateStatus;

    /* DxgkDdiQueryChildRelations calls (SOFTGPU_ESCAPE_DISPLAY_STATE) */
    volatile LONG       ChildRelationsCount;

    /*
     * Lid test mode (service value LidTest != 0): the output is a panel
     * built into the computer (D3DKMDT_VOT_INTERNAL).  When told that the lid
     * closed, softgpu blanks it from DISPATCH_LEVEL through
     * DxgkCbSynchronizeExecution, as AMD's atikmdag does.  It records the
     * order of the lid notifications and the calls that power the panel and
     * show its source (SOFTGPU_ESCAPE_LID_STATE).
     */
    BOOLEAN             LidTest;
    volatile LONG       LidSeq;
    LONG                LidCloseSeq;
    LONG                LidOpenSeq;
    LONG                HideSeq;
    LONG                ShowSeq;
    LONG                PanelD3Seq;
    LONG                PanelD0Seq;
    ULONG               LidEventCount;
    ULONG               LidEventType;
    ULONG               LidEvent;
    ULONG               LidArgument;
    LONG                LidSyncStatus;
    volatile LONG       PanelBlanked;
    DEVICE_POWER_STATE  PanelPowerState;

    /* What the last DxgkDdiCommitVidPn got (SOFTGPU_ESCAPE_DISPLAY_STATE) */
    ULONG               CommitCount;
    ULONG               CommitPathCount;
    ULONG               CommitSourceWidth;
    ULONG               CommitSourceHeight;

    /*
     * Fence tracking.
     *
     * CurrentFence  — fence ID of the last SubmitCommand call.
     * CompletedFence— fence ID of the last DPC completion.
     *
     * Both are protected by FenceLock (KSPIN_LOCK).
     * The DPC sets CompletedFence = CurrentFence inside the lock,
     * then calls DxgkCbNotifyInterrupt / DxgkCbNotifyDpc.
     */
    ULONG               CurrentFence;
    ULONG               CompletedFence;
    KSPIN_LOCK          FenceLock;

    /*
     * DPC object queued by SubmitCommand at DISPATCH_LEVEL.
     * The DPC fires SoftGpuDpcRoutine which notifies dxgkrnl of
     * fence completion.
     */
    KDPC                DpcObject;

    /*
     * dxgkrnl callback vtable.  Copied from the PDXGK_INTERFACE argument
     * to DxgkDdiStartDevice (full WDDM2 dispmprt.h layout).
     */
    DXGK_INTERFACE      DxgkInterface;

} SOFTGPU_DEVICE, *PSOFTGPU_DEVICE;

/* How long detecting the connected monitor takes in the late monitor test mode */
#define SOFTGPU_DETECT_DELAY_MS     200

/* Service value LateConnectMs, read in DriverEntry (0 = test mode off) */
extern ULONG SoftGpuLateConnectMs;

/* Service value LidTest, read in DriverEntry (0 = test mode off) */
extern ULONG SoftGpuLidTest;

NTSTATUS
APIENTRY
SoftGpuDdiNotifyAcpiEvent(
    _In_      PVOID             MiniportDeviceContext,
    _In_      DXGK_EVENT_TYPE   EventType,
    _In_      ULONG             Event,
    _In_      PVOID             Argument,
    _Out_opt_ PULONG            AcpiFlags);

/* SOFTGPU_ESCAPE_LID: what the power manager does on a lid switch */
NTSTATUS
SoftGpuNotifyLidSwitch(
    _In_ BOOLEAN Open);


/* =========================================================================
 * SOFTGPU_ALLOC — per-allocation miniport context
 *
 * Stored in DXGK_ALLOCATIONINFO.hAllocation for each allocation created
 * by DxgkDdiCreateAllocation.
 * ========================================================================= */

#define SOFTGPU_ALLOC_MAGIC     0x50554753UL    /* 'SGUP' */

typedef struct _SOFTGPU_ALLOC
{
    ULONG           Magic;          /* must equal SOFTGPU_ALLOC_MAGIC       */
    SIZE_T          Size;           /* allocation size in bytes             */
    ULONG           Width;          /* surface width in pixels (if 2D)      */
    ULONG           Height;         /* surface height in pixels (if 2D)     */
    ULONG           Pitch;          /* stride in bytes                      */
    D3DDDIFORMAT    Format;         /* surface pixel format                 */
    ULONG           StandardType;   /* DXGK_STANDARDALLOCATIONTYPE or 0     */
} SOFTGPU_ALLOC, *PSOFTGPU_ALLOC;

/*
 * Allocation private driver data: what GetStandardAllocationDriverData
 * hands dxgkrnl and CreateAllocation reads back.
 *
 * The tests use two shorter forms: one ULONG is the size in bytes, and three or
 * four are width, height and bits per pixel. Anything else gets one page.
 */
#define SOFTGPU_ALLOC_PRIVATE_MAGIC 0x56504753UL    /* 'SGPV' */

typedef struct _SOFTGPU_ALLOC_PRIVATE
{
    ULONG           Magic;
    ULONG           StandardType;
    ULONG           Width;
    ULONG           Height;
    ULONG           Pitch;
    D3DDDIFORMAT    Format;
} SOFTGPU_ALLOC_PRIVATE, *PSOFTGPU_ALLOC_PRIVATE;

/*
 * DMA buffer command stream executed by SubmitCommand.  Addresses are GPU
 * (VRAM offset) addresses written by DxgkDdiPatch.
 */
#define SOFTGPU_CMD_BLT         0x544C4253UL    /* 'SBLT' */

typedef struct _SOFTGPU_CMD_BLT_PACKET
{
    ULONG       Opcode;
    ULONG       Size;           /* whole packet, rects included */
    ULONGLONG   SrcAddress;     /* patched: source allocation   */
    ULONGLONG   DstAddress;     /* patched: destination         */
    ULONG       SrcPitch;
    ULONG       DstPitch;
    ULONG       SrcSize;
    ULONG       DstSize;
    LONG        SrcDx;          /* SrcRect.left - DstRect.left  */
    LONG        SrcDy;          /* SrcRect.top  - DstRect.top   */
    ULONG       NumRects;
    ULONG       Reserved;
    RECT        Rects[ANYSIZE_ARRAY];   /* destination coordinates */
} SOFTGPU_CMD_BLT_PACKET, *PSOFTGPU_CMD_BLT_PACKET;

/* What DxgkDdiRender makes of SOFTGPU_UCMD_FILL (softgpu_escape.h). */
#define SOFTGPU_CMD_FILL        0x4C494653UL    /* 'SFIL' */

typedef struct _SOFTGPU_CMD_FILL_PACKET
{
    ULONG       Opcode;
    ULONG       Size;           /* sizeof(SOFTGPU_CMD_FILL_PACKET) */
    ULONGLONG   DstAddress;     /* patched: allocation + offset */
    ULONG       Length;         /* bytes, a multiple of 4       */
    ULONG       Value;
} SOFTGPU_CMD_FILL_PACKET, *PSOFTGPU_CMD_FILL_PACKET;


/* =========================================================================
 * SOFTGPU_CONTEXT — per-context miniport context
 *
 * Stored in DXGKARG_CREATECONTEXT.hContext (out) for each context created
 * by DxgkDdiCreateContext.
 * ========================================================================= */

typedef struct _SOFTGPU_CONTEXT
{
    ULONG           Magic;
    ULONG           NodeOrdinal;
    ULONG           EngineAffinity;
    PSOFTGPU_DEVICE Adapter;
} SOFTGPU_CONTEXT, *PSOFTGPU_CONTEXT;

/*
 * SOFTGPU_MDEVICE — the miniport device handle DxgkDdiCreateDevice returns
 * (DXGKARG_CREATEDEVICE.hDevice out); CreateContext/OpenAllocation get it.
 */
#define SOFTGPU_MDEVICE_MAGIC   0x56444753UL    /* 'SGDV' */

typedef struct _SOFTGPU_MDEVICE
{
    ULONG           Magic;
    PSOFTGPU_DEVICE Adapter;
} SOFTGPU_MDEVICE, *PSOFTGPU_MDEVICE;

FORCEINLINE
PSOFTGPU_DEVICE
SoftGpuDeviceFromHandle(
    _In_opt_ HANDLE hDevice)
{
    PSOFTGPU_MDEVICE MDevice = (PSOFTGPU_MDEVICE)hDevice;

    if (MDevice == NULL || MDevice->Magic != SOFTGPU_MDEVICE_MAGIC)
        return NULL;
    return MDevice->Adapter;
}

#define SOFTGPU_CONTEXT_MAGIC   0x43504753UL    /* 'SGPC' */


/* =========================================================================
 * SOFTGPU_PROCESS — per-process miniport context (WDDM 2.0 GPU VA model)
 *
 * Returned as DXGKARG_CREATEPROCESS.hKmdProcess from DxgkDdiCreateProcess and
 * handed back verbatim to DxgkDdiDestroyProcess.  softgpu has no real GPU MMU,
 * so this is just a tracked cookie to give dxgkrnl a non-NULL miniport handle.
 * ========================================================================= */

#define SOFTGPU_PROCESS_MAGIC   0x32475053UL    /* 'SPG2' */
#define SOFTGPU_WDDM2_POOL_TAG  '2GfS'          /* 'SfG2' reversed          */

typedef struct _SOFTGPU_PROCESS
{
    ULONG   Magic;                  /* must equal SOFTGPU_PROCESS_MAGIC     */
    HANDLE  hDxgkProcess;           /* opaque dxgkrnl process handle (in)   */
} SOFTGPU_PROCESS, *PSOFTGPU_PROCESS;


/* =========================================================================
 * Function prototypes — softgpu.c (DriverEntry + core DDIs)
 * ========================================================================= */

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath);

NTSTATUS
APIENTRY
SoftGpuDdiAddDevice(
    _In_  PDEVICE_OBJECT  PhysicalDeviceObject,
    _Out_ PVOID          *MiniportDeviceContext);

NTSTATUS
APIENTRY
SoftGpuDdiStartDevice(
    _In_  PVOID             MiniportDeviceContext,
    _In_  PDXGK_START_INFO  DxgkStartInfo,
    _In_  PDXGK_INTERFACE   DxgkInterface,
    _Out_ PULONG            NumberOfVideoPresentSources,
    _Out_ PULONG            NumberOfChildren);

NTSTATUS
APIENTRY
SoftGpuDdiStopDevice(
    _In_ PVOID MiniportDeviceContext);

NTSTATUS
APIENTRY
SoftGpuDdiRemoveDevice(
    _In_ PVOID MiniportDeviceContext);

NTSTATUS
APIENTRY
SoftGpuDdiQueryAdapterInfo(
    _In_ PVOID                            MiniportDeviceContext,
    _In_ CONST DXGKARG_QUERYADAPTERINFO  *pQueryAdapterInfo);

NTSTATUS
APIENTRY
SoftGpuDdiCreateDevice(
    _In_    PVOID                 MiniportDeviceContext,
    _Inout_ PDXGKARG_CREATEDEVICE CreateDevice);

NTSTATUS
APIENTRY
SoftGpuDdiDestroyDevice(
    _In_ PVOID MiniportDeviceContext);

NTSTATUS
APIENTRY
SoftGpuDdiCreateAllocation(
    _In_    PVOID                      MiniportDeviceContext,
    _Inout_ PDXGKARG_CREATEALLOCATION  CreateAllocation);

NTSTATUS
APIENTRY
SoftGpuDdiDestroyAllocation(
    _In_ PVOID                             MiniportDeviceContext,
    _In_ CONST DXGKARG_DESTROYALLOCATION  *DestroyAllocation);

NTSTATUS
APIENTRY
SoftGpuDdiQueryChildRelations(
    _In_  PVOID                  MiniportDeviceContext,
    _Out_ PDXGK_CHILD_DESCRIPTOR ChildRelations,
    _In_  ULONG                  ChildRelationsSize);

NTSTATUS
APIENTRY
SoftGpuDdiQueryChildStatus(
    _In_    PVOID              MiniportDeviceContext,
    _Inout_ PDXGK_CHILD_STATUS ChildStatus,
    _In_    BOOLEAN            NonDestructiveOnly);

NTSTATUS
APIENTRY
SoftGpuDdiResetFromTimeout(
    _In_ PVOID MiniportDeviceContext);

NTSTATUS
APIENTRY
SoftGpuDdiRestartFromTimeout(
    _In_ PVOID MiniportDeviceContext);

VOID
APIENTRY
SoftGpuDdiResetDevice(
    _In_ PVOID MiniportDeviceContext);

NTSTATUS
APIENTRY
SoftGpuDdiSetPowerState(
    _In_ PVOID              MiniportDeviceContext,
    _In_ ULONG              DeviceUid,
    _In_ DEVICE_POWER_STATE DevicePowerState,
    _In_ POWER_ACTION       ActionType);

NTSTATUS
APIENTRY
SoftGpuDdiControlInterrupt(
    _In_ PVOID                     MiniportDeviceContext,
    _In_ CONST DXGK_INTERRUPT_TYPE InterruptType,
    _In_ BOOLEAN                   EnableInterrupt);


/* =========================================================================
 * Function prototypes — dma.c
 * ========================================================================= */

VOID
NTAPI
SoftGpuDpcRoutine(
    _In_     PKDPC   Dpc,
    _In_opt_ PVOID   DeferredContext,
    _In_opt_ PVOID   SystemArgument1,
    _In_opt_ PVOID   SystemArgument2);

NTSTATUS
APIENTRY
SoftGpuDdiSubmitCommand(
    _In_ PVOID                        MiniportDeviceContext,
    _In_ CONST DXGKARG_SUBMITCOMMAND *SubmitCommand);

NTSTATUS
APIENTRY
SoftGpuDdiPreemptCommand(
    _In_ PVOID                         MiniportDeviceContext,
    _In_ CONST DXGKARG_PREEMPTCOMMAND *PreemptCommand);

NTSTATUS
APIENTRY
SoftGpuDdiBuildPagingBuffer(
    _In_    PVOID                      MiniportDeviceContext,
    _Inout_ PDXGKARG_BUILDPAGINGBUFFER BuildPagingBuffer);

NTSTATUS
APIENTRY
SoftGpuDdiQueryCurrentFence(
    _In_    PVOID                      MiniportDeviceContext,
    _Inout_ PDXGKARG_QUERYCURRENTFENCE CurrentFence);

NTSTATUS
APIENTRY
SoftGpuDdiPatch(
    _In_ PVOID                    MiniportDeviceContext,
    _In_ CONST DXGKARG_PATCH     *Patch);

BOOLEAN
APIENTRY
SoftGpuDdiInterruptRoutine(
    _In_ PVOID MiniportDeviceContext,
    _In_ ULONG MessageNumber);

VOID
APIENTRY
SoftGpuDdiDpcRoutine(
    _In_ PVOID MiniportDeviceContext);

NTSTATUS
APIENTRY
SoftGpuDdiSetPointerPosition(
    _In_ PVOID                            MiniportDeviceContext,
    _In_ CONST DXGKARG_SETPOINTERPOSITION *SetPointerPosition);

NTSTATUS
APIENTRY
SoftGpuDdiSetPointerShape(
    _In_ PVOID                         MiniportDeviceContext,
    _In_ CONST DXGKARG_SETPOINTERSHAPE *SetPointerShape);

NTSTATUS
APIENTRY
SoftGpuDdiSetPalette(
    _In_ PVOID                   MiniportDeviceContext,
    _In_ CONST DXGKARG_SETPALETTE *SetPalette);

NTSTATUS
APIENTRY
SoftGpuDdiGetScanLine(
    _In_    PVOID                 MiniportDeviceContext,
    _Inout_ PDXGKARG_GETSCANLINE  GetScanLine);

VOID
SoftGpuDescribeSegment(
    _In_  PSOFTGPU_DEVICE          Device,
    _Out_ PDXGK_SEGMENTDESCRIPTOR3 Desc);

/* render.c */
NTSTATUS
SoftGpuVramInitialize(
    _Inout_ PSOFTGPU_DEVICE Device,
    _In_    PDXGK_INTERFACE DxgkInterface,
    _In_    ULONG           PostWidth,
    _In_    ULONG           PostHeight,
    _In_    ULONG           PostPitch);

VOID
SoftGpuVramTeardown(
    _Inout_ PSOFTGPU_DEVICE Device);

NTSTATUS
SoftGpuExecuteDmaBuffer(
    _In_ PSOFTGPU_DEVICE              Device,
    _In_ CONST DXGKARG_SUBMITCOMMAND *SubmitCommand);

NTSTATUS
APIENTRY
SoftGpuDdiRender(
    _In_    PVOID           hContext,
    _Inout_ PDXGKARG_RENDER Render);

NTSTATUS
SoftGpuDisplayScanout(
    _In_ PSOFTGPU_DEVICE Device,
    _In_ ULONGLONG       GpuAddress,
    _In_ ULONG           Pitch);

NTSTATUS
APIENTRY
SoftGpuDdiEscape(
    _In_ CONST HANDLE           hAdapter,
    _In_ CONST DXGKARG_ESCAPE  *Escape);

NTSTATUS
APIENTRY
SoftGpuDdiPresent(
    _In_    CONST HANDLE      hContext,
    _Inout_ PDXGKARG_PRESENT  pPresent);

NTSTATUS
APIENTRY
SoftGpuDdiGetStandardAllocationDriverData(
    _In_    CONST HANDLE                             hAdapter,
    _Inout_ PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA pStandardAllocationDriverData);

NTSTATUS
APIENTRY
SoftGpuDdiOpenAllocation(
    _In_ CONST HANDLE                   hDevice,
    _In_ CONST DXGKARG_OPENALLOCATION  *pOpenAllocation);

NTSTATUS
APIENTRY
SoftGpuDdiCloseAllocation(
    _In_ CONST HANDLE                    hDevice,
    _In_ CONST DXGKARG_CLOSEALLOCATION  *pCloseAllocation);

NTSTATUS
APIENTRY
SoftGpuDdiCreateContext(
    _In_    PVOID                   MiniportDeviceContext,
    _Inout_ PDXGKARG_CREATECONTEXT  CreateContext);

NTSTATUS
APIENTRY
SoftGpuDdiDestroyContext(
    _In_ PVOID MiniportDeviceContext);


/* =========================================================================
 * Function prototypes — vidpn.c
 * ========================================================================= */

NTSTATUS
APIENTRY
SoftGpuDdiIsSupportedVidPn(
    _In_    PVOID                     MiniportDeviceContext,
    _Inout_ PDXGKARG_ISSUPPORTEDVIDPN IsSupportedVidPn);

NTSTATUS
APIENTRY
SoftGpuDdiRecommendFunctionalVidPn(
    _In_ PVOID                                  MiniportDeviceContext,
    _In_ CONST DXGKARG_RECOMMENDFUNCTIONALVIDPN *RecommendFunctionalVidPn);

NTSTATUS
APIENTRY
SoftGpuDdiEnumVidPnCofuncModality(
    _In_ PVOID                                 MiniportDeviceContext,
    _In_ CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *EnumCofuncModality);

NTSTATUS
APIENTRY
SoftGpuDdiSetVidPnSourceAddress(
    _In_ PVOID                              MiniportDeviceContext,
    _In_ CONST DXGKARG_SETVIDPNSOURCEADDRESS *SetVidPnSourceAddress);

NTSTATUS
APIENTRY
SoftGpuDdiSetVidPnSourceVisibility(
    _In_ PVOID                                 MiniportDeviceContext,
    _In_ CONST DXGKARG_SETVIDPNSOURCEVISIBILITY *SetVidPnSourceVisibility);

NTSTATUS
APIENTRY
SoftGpuDdiCommitVidPn(
    _In_ PVOID                      MiniportDeviceContext,
    _In_ CONST DXGKARG_COMMITVIDPN *CommitVidPn);

NTSTATUS
APIENTRY
SoftGpuDdiUpdateActiveVidPnPresentPath(
    _In_ PVOID                                      MiniportDeviceContext,
    _In_ CONST DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *UpdateActiveVidPnPresentPath);

NTSTATUS
APIENTRY
SoftGpuDdiRecommendMonitorModes(
    _In_ PVOID                              MiniportDeviceContext,
    _In_ CONST DXGKARG_RECOMMENDMONITORMODES *RecommendMonitorModes);

NTSTATUS
APIENTRY
SoftGpuDdiRecommendVidPnTopology(
    _In_ PVOID                                  MiniportDeviceContext,
    _In_ CONST DXGKARG_RECOMMENDVIDPNTOPOLOGY *RecommendVidPnTopology);

NTSTATUS
APIENTRY
SoftGpuDdiQueryDeviceDescriptor(
    _In_    PVOID                   MiniportDeviceContext,
    _In_    ULONG                   ChildUid,
    _Inout_ PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor);


/* =========================================================================
 * Function prototypes — wddm2.c (WDDM 2.0 DDIs)
 *
 * These are the WDDM 2.0 additions to DRIVER_INITIALIZATION_DATA that exist at
 * DXGKDDI_INTERFACE_VERSION_WDDM2_0 (0x5023).  They use the exact PFN typedefs
 * from d3dkmddi.h (via dispmprt.h); the IN_CONST_* / INOUT_* SAL aliases are
 * expanded inline so the signatures bind cleanly to the table fields.
 * ========================================================================= */

NTSTATUS
APIENTRY
SoftGpuDdiCreateProcess(
    _In_    CONST HANDLE          hAdapter,
    _Inout_ DXGKARG_CREATEPROCESS *pCreateProcess);

NTSTATUS
APIENTRY
SoftGpuDdiDestroyProcess(
    _In_ CONST HANDLE hAdapter,
    _In_ CONST HANDLE hKmdProcess);

SIZE_T
APIENTRY
SoftGpuDdiGetRootPageTableSize(
    _In_    CONST HANDLE                  hAdapter,
    _Inout_ DXGKARG_GETROOTPAGETABLESIZE *pArgs);

VOID
APIENTRY
SoftGpuDdiSetRootPageTable(
    _In_ CONST HANDLE                      hAdapter,
    _In_ CONST DXGKARG_SETROOTPAGETABLE   *pSetPageTable);

NTSTATUS
APIENTRY
SoftGpuDdiMapCpuHostAperture(
    _In_ CONST HANDLE                       hAdapter,
    _In_ CONST DXGKARG_MAPCPUHOSTAPERTURE  *pArgs);

NTSTATUS
APIENTRY
SoftGpuDdiUnmapCpuHostAperture(
    _In_ CONST HANDLE                         hAdapter,
    _In_ CONST DXGKARG_UNMAPCPUHOSTAPERTURE  *pArgs);

NTSTATUS
APIENTRY
SoftGpuDdiSubmitCommandVirtual(
    _In_ CONST HANDLE                         hAdapter,
    _In_ CONST DXGKARG_SUBMITCOMMANDVIRTUAL  *pSubmitCommand);

NTSTATUS
APIENTRY
SoftGpuDdiRenderGdi(
    _In_    CONST HANDLE       hContext,
    _Inout_ DXGKARG_RENDERGDI *pRenderGdi);

/* EOF */
