/*
 * PROJECT:     ReactOS WDDM Null/Software GPU Miniport
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     DriverEntry and core DDI callbacks for softgpu.sys.
 *              Implements a WDDM 1.0 software display miniport that renders
 *              to a 16 MB write-combined system-RAM framebuffer.
 * COPYRIGHT:   Copyright 2024 ReactOS WDDM Team
 *
 * Target device: QEMU STD VGA (PCI VEN_1234&DEV_1111) or root-enumerated
 * virtual display adapter.
 *
 * Architecture notes (amd64/x86)
 * ================================
 * - No real hardware; all DDI entry points are stubs or trivial.
 * - Framebuffer: 16 MB MmAllocateContiguousMemorySpecifyCache(MmWriteCombined)
 *   slab.  Write-combining is optimal for framebuffer writes on x86 as it
 *   coalesces stores into PCIe bursts.
 * - Pool allocations use tag SOFTGPU_POOL_TAG ('SfGu') for pool filter tools.
 * - All DPRINT calls use the "SOFTGPU: " prefix for easy log filtering.
 */

/* INCLUDES ******************************************************************/

#include "softgpu.h"
#include "softgpu_escape.h"

/* CONSTANTS *****************************************************************/

/*
 * WDDM 2.0 (Windows 10) interface version.
 * dispmprt.h / d3dukmdt.h define DXGKDDI_INTERFACE_VERSION_WDDM2_0 = 0x5023.
 * softgpu builds against this version (see CMakeLists.txt) so its DDI table is
 * byte-identical to the one dxgkrnl consumes.  The Version field in
 * DRIVER_INITIALIZATION_DATA is set to the same value below.  Define the macro
 * defensively in case a future SDK trim removes it.
 */
#ifndef DXGKDDI_INTERFACE_VERSION_WDDM2_0
#define DXGKDDI_INTERFACE_VERSION_WDDM2_0 0x5023
#endif

/* Default display geometry */
#define SOFTGPU_DEFAULT_WIDTH   1024
#define SOFTGPU_DEFAULT_HEIGHT  768
#define SOFTGPU_DEFAULT_FORMAT  D3DDDIFMT_A8R8G8B8  /* 32-bpp ARGB */

/* SOFTGPU_FB_SIZE and SOFTGPU_SEGMENT_ID are defined in softgpu.h */

/* =========================================================================
 * SOFTGPU_DRIVERCAPS
 *
 * Inline capability record returned by
 * DxgkDdiQueryAdapterInfo(DXGKQAITYPE_DRIVERCAPS).
 * ========================================================================= */

/*
 * SOFTGPU_DRIVER_CAPS_FILLED
 *
 * Statically-initialised DXGK_DRIVERCAPS advertised to dxgkrnl.
 * All capability fields left at zero except what softgpu actually supports:
 *   - MaxPointerWidth/Height: 64x64 hardware-cursor placeholder (unused)
 *   - MaxAllocationListSlotId: 255 (max for WDDM 1.0)
 *   - GpuEngineTopology: 1 (one 3D engine node)
 */
static const DXGK_DRIVERCAPS SOFTGPU_DRIVER_CAPS =
{
    /* HighestAcceptableAddress: accept any physical address (64-bit clean) */
    .HighestAcceptableAddress.QuadPart   = (LONGLONG)(-1),
    .MaxPointerWidth            = 64,
    .MaxPointerHeight           = 64,
    /* PointerCaps.Value = 0: no hardware cursor */
    .MaxAllocationListSlotId    = 255,
    .ApertureSegmentCommitLimit = SOFTGPU_FB_SIZE,
    /* PresentationCaps.Value = 0 */
    .MaxOverlays                = 0,
    .GammaRampCaps.Value        = 0,
    .SchedulingCaps.Value       = 0,
    .MemoryManagementCaps.Value = 0,
    .GpuEngineTopology.NbAsymetricProcessingNodes = 1,
};


/* =========================================================================
 * DriverEntry
 * =========================================================================
 */

static VOID
SoftGpuReadParameters(
    _In_ PUNICODE_STRING RegistryPath);

/*
 * DriverEntry
 *
 * Standard WDM DriverEntry.  Fills in the DRIVER_INITIALIZATION_DATA table
 * and calls DxgkInitialize which hooks the driver into the WDDM framework.
 *
 * All callbacks that softgpu does not implement are left NULL; dxgkrnl will
 * either default them or return STATUS_NOT_SUPPORTED to the caller.
 */
NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    SoftGpuReadParameters(RegistryPath);

    DRIVER_INITIALIZATION_DATA InitData;
    NTSTATUS                   Status;

    DPRINT("SOFTGPU: DriverEntry DriverObject=%p RegistryPath=%wZ\n",
           DriverObject, RegistryPath);

    RtlZeroMemory(&InitData, sizeof(InitData));

    /*
     * Version field is set to DXGKDDI_INTERFACE_VERSION_WDDM2_0 (0x5023) so
     * dxgkrnl treats softgpu as a full WDDM 2.0 miniport and enables the GPU
     * virtual-addressing / per-process page-table DDIs wired below.
     */
    InitData.Version = DXGKDDI_INTERFACE_VERSION_WDDM2_0;

    /* --- Adapter lifecycle ----------------------------------------------- */
    InitData.DxgkDdiAddDevice                       = SoftGpuDdiAddDevice;
    InitData.DxgkDdiStartDevice                     = SoftGpuDdiStartDevice;
    InitData.DxgkDdiStopDevice                      = SoftGpuDdiStopDevice;
    InitData.DxgkDdiRemoveDevice                    = SoftGpuDdiRemoveDevice;
    InitData.DxgkDdiResetDevice                     = SoftGpuDdiResetDevice;
    InitData.DxgkDdiSetPowerState                   = SoftGpuDdiSetPowerState;
    InitData.DxgkDdiNotifyAcpiEvent                 = SoftGpuDdiNotifyAcpiEvent;

    /* --- Adapter information --------------------------------------------- */
    InitData.DxgkDdiQueryAdapterInfo                = SoftGpuDdiQueryAdapterInfo;
    InitData.DxgkDdiQueryChildRelations             = SoftGpuDdiQueryChildRelations;
    InitData.DxgkDdiQueryChildStatus                = SoftGpuDdiQueryChildStatus;
    InitData.DxgkDdiQueryDeviceDescriptor           = SoftGpuDdiQueryDeviceDescriptor;

    /* --- Interrupt / DPC ------------------------------------------------- */
    InitData.DxgkDdiInterruptRoutine                = SoftGpuDdiInterruptRoutine;
    InitData.DxgkDdiDpcRoutine                      = SoftGpuDdiDpcRoutine;

    /* --- Memory management ----------------------------------------------- */
    InitData.DxgkDdiCreateAllocation                = SoftGpuDdiCreateAllocation;
    InitData.DxgkDdiDestroyAllocation               = SoftGpuDdiDestroyAllocation;
    InitData.DxgkDdiBuildPagingBuffer               = SoftGpuDdiBuildPagingBuffer;
    InitData.DxgkDdiPatch                           = SoftGpuDdiPatch;

    /* --- Command scheduling --------------------------------------------- */
    InitData.DxgkDdiSubmitCommand                   = SoftGpuDdiSubmitCommand;
    InitData.DxgkDdiPreemptCommand                  = SoftGpuDdiPreemptCommand;
    InitData.DxgkDdiQueryCurrentFence               = SoftGpuDdiQueryCurrentFence;
    InitData.DxgkDdiResetFromTimeout                = SoftGpuDdiResetFromTimeout;
    InitData.DxgkDdiRestartFromTimeout              = SoftGpuDdiRestartFromTimeout;

    /* --- VidPN management ----------------------------------------------- */
    InitData.DxgkDdiIsSupportedVidPn                = SoftGpuDdiIsSupportedVidPn;
    InitData.DxgkDdiRecommendFunctionalVidPn        = SoftGpuDdiRecommendFunctionalVidPn;
    InitData.DxgkDdiEnumVidPnCofuncModality         = SoftGpuDdiEnumVidPnCofuncModality;
    InitData.DxgkDdiSetVidPnSourceAddress           = SoftGpuDdiSetVidPnSourceAddress;
    InitData.DxgkDdiSetVidPnSourceVisibility        = SoftGpuDdiSetVidPnSourceVisibility;
    InitData.DxgkDdiCommitVidPn                     = SoftGpuDdiCommitVidPn;
    InitData.DxgkDdiUpdateActiveVidPnPresentPath    = SoftGpuDdiUpdateActiveVidPnPresentPath;
    InitData.DxgkDdiRecommendMonitorModes           = SoftGpuDdiRecommendMonitorModes;
    InitData.DxgkDdiRecommendVidPnTopology          = SoftGpuDdiRecommendVidPnTopology;

    /* --- Cursor / scanline ----------------------------------------------- */
    InitData.DxgkDdiSetPointerPosition              = SoftGpuDdiSetPointerPosition;
    InitData.DxgkDdiSetPointerShape                 = SoftGpuDdiSetPointerShape;
    InitData.DxgkDdiSetPalette                      = SoftGpuDdiSetPalette;
    InitData.DxgkDdiGetScanLine                     = SoftGpuDdiGetScanLine;

    /* --- Per-device / context -------------------------------------------- */
    InitData.DxgkDdiCreateDevice                    = SoftGpuDdiCreateDevice;
    InitData.DxgkDdiDestroyDevice                   = SoftGpuDdiDestroyDevice;
    InitData.DxgkDdiCreateContext                   = SoftGpuDdiCreateContext;

    /* --- Present / standard allocations (render.c) ----------------------- */
    InitData.DxgkDdiGetStandardAllocationDriverData = SoftGpuDdiGetStandardAllocationDriverData;
    InitData.DxgkDdiOpenAllocation                  = SoftGpuDdiOpenAllocation;
    InitData.DxgkDdiCloseAllocation                 = SoftGpuDdiCloseAllocation;
    InitData.DxgkDdiPresent                         = SoftGpuDdiPresent;
    InitData.DxgkDdiRender                          = SoftGpuDdiRender;
    InitData.DxgkDdiEscape                          = SoftGpuDdiEscape;
    InitData.DxgkDdiDestroyContext                  = SoftGpuDdiDestroyContext;

    /* --- Interrupt control ----------------------------------------------- */
    InitData.DxgkDdiControlInterrupt                = SoftGpuDdiControlInterrupt;

    /* --- WDDM 2.0 additions ---------------------------------------------- *
     * Only the fields that actually exist in DRIVER_INITIALIZATION_DATA at
     * DXGKDDI_INTERFACE_VERSION_WDDM2_0 (0x5023) are wired (see dispmprt.h
     * lines 1564-1580).  The GPU virtual-addressing DDIs (CreateProcess,
     * DestroyProcess, GetRootPageTableSize, SetRootPageTable, Map/Unmap CPU
     * host aperture) are the ones dxgkrnl's gpuva.c invokes; SubmitCommand-
     * Virtual and RenderGdi are wired for Win11 DDI completeness.  The MPO,
     * power-runtime and protected-region DDIs are left NULL (not needed by a
     * software/null GPU and not called by dxgkrnl).  Hardware-queue /
     * MapGpuVirtualAddresses / monitored-fence DDIs do NOT exist at 0x5023 in
     * this SDK, so they are intentionally not referenced. */
    InitData.DxgkDdiCreateProcess                   = SoftGpuDdiCreateProcess;
    InitData.DxgkDdiDestroyProcess                  = SoftGpuDdiDestroyProcess;
    InitData.DxgkDdiGetRootPageTableSize            = SoftGpuDdiGetRootPageTableSize;
    InitData.DxgkDdiSetRootPageTable                = SoftGpuDdiSetRootPageTable;
    InitData.DxgkDdiMapCpuHostAperture             = SoftGpuDdiMapCpuHostAperture;
    InitData.DxgkDdiUnmapCpuHostAperture           = SoftGpuDdiUnmapCpuHostAperture;
    InitData.DxgkDdiSubmitCommandVirtual           = SoftGpuDdiSubmitCommandVirtual;
    InitData.DxgkDdiRenderGdi                      = SoftGpuDdiRenderGdi;

    Status = DxgkInitialize(DriverObject, RegistryPath, &InitData);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("SOFTGPU: DxgkInitialize failed 0x%08lx\n", Status);
        return Status;
    }

    DPRINT("SOFTGPU: DriverEntry success\n");
    return STATUS_SUCCESS;
}


/*
 * SoftGpuRegisterHardwareInformation
 *
 * Record the adapter's hardware information in its software (driver) key,
 * as every display miniport must ("Registering Hardware Information").
 */
static VOID
SoftGpuRegisterHardwareInformation(
    _In_ PDEVICE_OBJECT PhysicalDeviceObject,
    _In_ ULONG MemorySizeMb)
{
    static const struct
    {
        PCWSTR Name;
        PCWSTR Value;
    } Strings[] =
    {
        { L"HardwareInformation.ChipType",      L"ReactOS Software GPU" },
        { L"HardwareInformation.DacType",       L"Integrated RAMDAC" },
        { L"HardwareInformation.AdapterString", L"ReactOS WDDM Software GPU" },
        { L"HardwareInformation.BiosString",    L"Firmware framebuffer" },
    };
    UNICODE_STRING Name;
    HANDLE Key;
    ULONG i;

    if (!NT_SUCCESS(IoOpenDeviceRegistryKey(PhysicalDeviceObject,
                                            PLUGPLAY_REGKEY_DRIVER,
                                            KEY_SET_VALUE,
                                            &Key)))
    {
        DPRINT1("SOFTGPU: no software key for the hardware information\n");
        return;
    }

    for (i = 0; i < RTL_NUMBER_OF(Strings); i++)
    {
        RtlInitUnicodeString(&Name, Strings[i].Name);
        ZwSetValueKey(Key, &Name, 0, REG_SZ, (PVOID)Strings[i].Value,
                      (ULONG)((wcslen(Strings[i].Value) + 1) * sizeof(WCHAR)));
    }
    RtlInitUnicodeString(&Name, L"HardwareInformation.MemorySize");
    ZwSetValueKey(Key, &Name, 0, REG_DWORD, &MemorySizeMb, sizeof(MemorySizeMb));

    ZwClose(Key);
}


/* =========================================================================
 * DxgkDdiAddDevice
 * =========================================================================
 */

/*
 * SoftGpuDdiAddDevice
 *
 * Called by dxgkrnl when a matching PCI device is found.  Allocates the
 * per-adapter SOFTGPU_DEVICE context and the 16 MB framebuffer slab.
 *
 * IRQL: PASSIVE_LEVEL
 */
/* =========================================================================
 * Late monitor test mode
 * =========================================================================
 */

ULONG SoftGpuLateConnectMs = 0;
ULONG SoftGpuLidTest = 0;

static VOID
SoftGpuReadParameters(
    _In_ PUNICODE_STRING RegistryPath)
{
    RTL_QUERY_REGISTRY_TABLE Table[3];
    ULONG LateConnectMs = 0, LidTest = 0, Default = 0;
    PWSTR Path;

    Path = ExAllocatePoolWithTag(PagedPool, RegistryPath->Length + sizeof(WCHAR),
                                 SOFTGPU_POOL_TAG);
    if (Path == NULL)
        return;
    RtlCopyMemory(Path, RegistryPath->Buffer, RegistryPath->Length);
    Path[RegistryPath->Length / sizeof(WCHAR)] = UNICODE_NULL;

    RtlZeroMemory(Table, sizeof(Table));
    Table[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Table[0].Name = L"LateConnectMs";
    Table[0].EntryContext = &LateConnectMs;
    Table[0].DefaultType = REG_DWORD;
    Table[0].DefaultData = &Default;
    Table[0].DefaultLength = sizeof(Default);
    Table[1].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Table[1].Name = L"LidTest";
    Table[1].EntryContext = &LidTest;
    Table[1].DefaultType = REG_DWORD;
    Table[1].DefaultData = &Default;
    Table[1].DefaultLength = sizeof(Default);

    if (NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, Path, Table, NULL, NULL)))
    {
        SoftGpuLateConnectMs = LateConnectMs;
        SoftGpuLidTest = LidTest;
    }
    ExFreePoolWithTag(Path, SOFTGPU_POOL_TAG);

    if (SoftGpuLidTest != 0)
        DPRINT1("SOFTGPU: lid test mode: the output is an internal panel\n");

    if (SoftGpuLateConnectMs != 0)
        DPRINT1("SOFTGPU: late monitor test mode: connects %lu ms after start\n",
                SoftGpuLateConnectMs);
}

/* The DPC for ISR of a hot-plug interrupt: the monitor got connected. */
static VOID
NTAPI
SoftGpuLateConnectDpcRoutine(
    _In_     PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PSOFTGPU_DEVICE Device = (PSOFTGPU_DEVICE)DeferredContext;
    DXGK_CHILD_STATUS ChildStatus;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    InterlockedExchange(&Device->MonitorConnected, TRUE);

    RtlZeroMemory(&ChildStatus, sizeof(ChildStatus));
    ChildStatus.Type = StatusConnection;
    ChildStatus.ChildUid = 1;
    ChildStatus.HotPlug.Connected = TRUE;
    InterlockedExchange(&Device->IndicateStatus,
                        Device->DxgkInterface.DxgkCbIndicateChildStatus(
                            Device->DxgkInterface.DeviceHandle, &ChildStatus));
    InterlockedIncrement(&Device->IndicateCount);
}

NTSTATUS
APIENTRY
SoftGpuDdiAddDevice(
    _In_  PDEVICE_OBJECT  PhysicalDeviceObject,
    _Out_ PVOID          *MiniportDeviceContext)
{
    PSOFTGPU_DEVICE        Device;
    PHYSICAL_ADDRESS       LowAddress;
    PHYSICAL_ADDRESS       HighAddress;
    PHYSICAL_ADDRESS       SkipBytes;

    DPRINT("SOFTGPU: AddDevice PDO=%p\n", PhysicalDeviceObject);

    if (MiniportDeviceContext == NULL)
        return STATUS_INVALID_PARAMETER;

    *MiniportDeviceContext = NULL;

    if (PhysicalDeviceObject == NULL)
        return STATUS_INVALID_PARAMETER;

    /* Allocate the per-adapter device context. */
    Device = (PSOFTGPU_DEVICE)ExAllocatePoolWithTag(NonPagedPool,
                                                     sizeof(SOFTGPU_DEVICE),
                                                     SOFTGPU_POOL_TAG);
    if (Device == NULL)
    {
        DPRINT1("SOFTGPU: AddDevice: failed to allocate SOFTGPU_DEVICE\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Device, sizeof(SOFTGPU_DEVICE));
    Device->Magic           = SOFTGPU_DEVICE_MAGIC;
    Device->FrameBufferSize = SOFTGPU_FB_SIZE;
    Device->Width           = SOFTGPU_DEFAULT_WIDTH;
    Device->Height          = SOFTGPU_DEFAULT_HEIGHT;
    Device->Format          = SOFTGPU_DEFAULT_FORMAT;
    Device->LateConnectMs   = SoftGpuLateConnectMs;
    Device->MonitorConnected = (Device->LateConnectMs == 0);
    Device->LidTest         = (SoftGpuLidTest != 0);
    Device->PanelPowerState = PowerDeviceD0;

    KeInitializeSpinLock(&Device->FenceLock);
    KeInitializeTimer(&Device->LateConnectTimer);
    KeInitializeDpc(&Device->LateConnectDpc, SoftGpuLateConnectDpcRoutine, Device);

    /*
     * Allocate the 16 MB write-combined contiguous framebuffer.
     *
     * We allow any physical address (LowAddress = 0, HighAddress = max).
     * MmWriteCombined caching is correct for framebuffer usage: writes are
     * coalesced before being flushed to memory, matching GPU framebuffer
     * access semantics.  On AMD64 this maps via PAT entries with WC type.
     *
     * SkipBytes = 0: no alignment beyond what the allocator provides.
     */
    LowAddress.QuadPart  = 0;
    HighAddress.QuadPart = (LONGLONG)-1;
    SkipBytes.QuadPart   = 0;

    Device->FrameBuffer = MmAllocateContiguousMemorySpecifyCache(
                              Device->FrameBufferSize,
                              LowAddress,
                              HighAddress,
                              SkipBytes,
                              MmWriteCombined);

    if (Device->FrameBuffer == NULL)
    {
        DPRINT1("SOFTGPU: AddDevice: failed to allocate %Iu-byte framebuffer\n",
                Device->FrameBufferSize);
        ExFreePoolWithTag(Device, SOFTGPU_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Record the physical address for segment reporting. */
    Device->FrameBufferPhys = MmGetPhysicalAddress(Device->FrameBuffer);

    DPRINT("SOFTGPU: AddDevice: framebuffer virt=%p phys=0x%I64x size=%Iu\n",
           Device->FrameBuffer,
           Device->FrameBufferPhys.QuadPart,
           Device->FrameBufferSize);

    /* Clear the framebuffer to black. */
    RtlZeroMemory(Device->FrameBuffer, Device->FrameBufferSize);

    SoftGpuRegisterHardwareInformation(PhysicalDeviceObject,
                                       (ULONG)(Device->FrameBufferSize >> 20));

    *MiniportDeviceContext = Device;
    DPRINT("SOFTGPU: AddDevice success Device=%p\n", Device);
    return STATUS_SUCCESS;
}


/* =========================================================================
 * DxgkDdiStartDevice
 * =========================================================================
 */

/*
 * SoftGpuDdiStartDevice
 *
 * Called after AddDevice once PnP resources have been assigned.  Saves the
 * dxgkrnl callback vtable (DXGK_INTERFACE) and reports topology.
 *
 * IRQL: PASSIVE_LEVEL
 */
NTSTATUS
APIENTRY
SoftGpuDdiStartDevice(
    _In_  PVOID             MiniportDeviceContext,
    _In_  PDXGK_START_INFO  DxgkStartInfo,
    _In_  PDXGK_INTERFACE   DxgkInterface,
    _Out_ PULONG            NumberOfVideoPresentSources,
    _Out_ PULONG            NumberOfChildren)
{
    PSOFTGPU_DEVICE Device = (PSOFTGPU_DEVICE)MiniportDeviceContext;

    DPRINT("SOFTGPU: StartDevice Device=%p\n", Device);

    if (Device == NULL || Device->Magic != SOFTGPU_DEVICE_MAGIC ||
        DxgkInterface == NULL ||
        NumberOfVideoPresentSources == NULL ||
        NumberOfChildren == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (DxgkInterface->DeviceHandle == NULL ||
        DxgkInterface->DxgkCbNotifyInterrupt == NULL ||
        DxgkInterface->DxgkCbNotifyDpc == NULL)
    {
        DPRINT1("SOFTGPU: StartDevice: incomplete DxgkInterface\n");
        return STATUS_INVALID_PARAMETER;
    }

    /*
     * Basic-Display fallback gate.  softgpu presents to the firmware boot
     * framebuffer, so it only starts when it can acquire POST display
     * ownership through the documented WDDM 1.2+ callback.  dxgkrnl returns
     * an empty descriptor when there is no usable boot framebuffer OR when a
     * real GPU miniport (viogpudo, rpi5vc4) already owns the boot display —
     * in both cases decline so softgpu never becomes a competing second
     * display adapter.  Conversely, when softgpu started first, a real
     * miniport's later acquire makes dxgkrnl stop this adapter (the MSBDD
     * handover), so the fallback also yields after the fact.
     */
    {
        DXGK_DISPLAY_INFORMATION PostDisplayInfo;

        RtlZeroMemory(&PostDisplayInfo, sizeof(PostDisplayInfo));
        if (DxgkInterface->DxgkCbAcquirePostDisplayOwnership == NULL ||
            !NT_SUCCESS(DxgkInterface->DxgkCbAcquirePostDisplayOwnership(
                            DxgkInterface->DeviceHandle, &PostDisplayInfo)) ||
            PostDisplayInfo.Width == 0 ||
            PostDisplayInfo.Height == 0 ||
            PostDisplayInfo.PhysicAddress.QuadPart == 0)
        {
            DPRINT1("SOFTGPU: no acquirable boot framebuffer -- declining "
                    "(none exists, or a real GPU miniport owns the display)\n");
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }

        Device->PostWidth = PostDisplayInfo.Width;
        Device->PostHeight = PostDisplayInfo.Height;
        Device->Width = Device->PostWidth;
        Device->Height = Device->PostHeight;

        /* With display memory (Bochs VGA BAR0) softgpu is a real GPU. */
        if (!NT_SUCCESS(SoftGpuVramInitialize(Device, DxgkInterface,
                                              PostDisplayInfo.Width,
                                              PostDisplayInfo.Height,
                                              PostDisplayInfo.Pitch)))
        {
            DPRINT1("SOFTGPU: no Bochs VRAM; null GPU over the system slab\n");
        }
    }

    /* Save the dxgkrnl callback vtable for later use by the DPC. */
    RtlCopyMemory(&Device->DxgkInterface, DxgkInterface, sizeof(DXGK_INTERFACE));

    /* One display output source, one child device (the monitor). */
    Device->NumSources   = 1;
    Device->NumChildren  = 1;

    *NumberOfVideoPresentSources = Device->NumSources;
    *NumberOfChildren            = Device->NumChildren;

    /*
     * Initialise the DPC object used to simulate asynchronous GPU completion.
     * The DPC is queued from SoftGpuDdiSubmitCommand at DISPATCH_LEVEL and
     * fires SoftGpuDpcRoutine which notifies dxgkrnl of fence completion.
     */
    KeInitializeDpc(&Device->DpcObject,
                    SoftGpuDpcRoutine,
                    Device);

    if (Device->LateConnectMs != 0 && !Device->MonitorConnected &&
        Device->DxgkInterface.DxgkCbIndicateChildStatus != NULL)
    {
        LARGE_INTEGER DueTime;

        DueTime.QuadPart = -(LONGLONG)Device->LateConnectMs * 10000;
        KeSetTimer(&Device->LateConnectTimer, DueTime, &Device->LateConnectDpc);
    }

    DPRINT("SOFTGPU: StartDevice success: %lu source(s), %lu child(ren)\n",
           Device->NumSources, Device->NumChildren);
    return STATUS_SUCCESS;
}


/* =========================================================================
 * DxgkDdiStopDevice
 * =========================================================================
 */

NTSTATUS
APIENTRY
SoftGpuDdiStopDevice(
    _In_ PVOID MiniportDeviceContext)
{
    PSOFTGPU_DEVICE Device = (PSOFTGPU_DEVICE)MiniportDeviceContext;

    DPRINT("SOFTGPU: StopDevice Device=%p\n", Device);

    if (Device == NULL || Device->Magic != SOFTGPU_DEVICE_MAGIC)
        return STATUS_INVALID_PARAMETER;

    /*
     * Cancel any pending DPC before dxgkrnl tears down the interface.
     * KeRemoveQueueDpc returns FALSE if the DPC was not in the queue.
     */
    KeRemoveQueueDpc(&Device->DpcObject);
    KeCancelTimer(&Device->LateConnectTimer);
    KeRemoveQueueDpc(&Device->LateConnectDpc);
    SoftGpuVramTeardown(Device);

    return STATUS_SUCCESS;
}


/* =========================================================================
 * DxgkDdiRemoveDevice
 * =========================================================================
 */

/*
 * SoftGpuDdiRemoveDevice
 *
 * Free the framebuffer and the SOFTGPU_DEVICE context.
 *
 * IRQL: PASSIVE_LEVEL
 */
NTSTATUS
APIENTRY
SoftGpuDdiRemoveDevice(
    _In_ PVOID MiniportDeviceContext)
{
    PSOFTGPU_DEVICE Device = (PSOFTGPU_DEVICE)MiniportDeviceContext;

    DPRINT("SOFTGPU: RemoveDevice Device=%p\n", Device);

    if (Device == NULL || Device->Magic != SOFTGPU_DEVICE_MAGIC)
        return STATUS_INVALID_PARAMETER;

    if (Device->FrameBuffer != NULL)
    {
        MmFreeContiguousMemorySpecifyCache(Device->FrameBuffer,
                                           Device->FrameBufferSize,
                                           MmWriteCombined);
        Device->FrameBuffer = NULL;
    }

    /* Poison the magic field so dangling-pointer dereferences are detectable. */
    Device->Magic = 0xDEADDEADUL;
    ExFreePoolWithTag(Device, SOFTGPU_POOL_TAG);

    DPRINT("SOFTGPU: RemoveDevice done\n");
    return STATUS_SUCCESS;
}


/* =========================================================================
 * DxgkDdiQueryAdapterInfo
 * =========================================================================
 */

/*
 * SoftGpuDdiQueryAdapterInfo
 *
 * Handles the three query types that dxgkrnl issues during adapter
 * initialisation:
 *
 *   DXGKQAITYPE_UMDRIVERPRIVATE  — zero-fill the output buffer.
 *   DXGKQAITYPE_DRIVERCAPS       — fill DXGK_DRIVERCAPS.
 *   DXGKQAITYPE_QUERYSEGMENT     — two-phase protocol:
 *       Phase 1: pSegmentDescriptor == NULL → set NbSegment = 1.
 *       Phase 2: pSegmentDescriptor != NULL → fill one descriptor.
 *
 * IRQL: PASSIVE_LEVEL
 */
/*
 * The one segment softgpu reports.  With VRAM: display memory above the
 * boot framebuffer, a CPU-visible memory segment whose GPU addresses are
 * VRAM offsets.  The null GPU reports its system-memory slab as an aperture.
 */
VOID
SoftGpuDescribeSegment(
    _In_  PSOFTGPU_DEVICE          Device,
    _Out_ PDXGK_SEGMENTDESCRIPTOR3 Desc)
{
    RtlZeroMemory(Desc, sizeof(*Desc));
    if (Device->HasVram)
    {
        Desc->BaseAddress.QuadPart = (LONGLONG)Device->SegmentBase;
        Desc->CpuTranslatedAddress.QuadPart =
            Device->VramPhys.QuadPart + (LONGLONG)Device->SegmentBase;
        Desc->Size = Device->VramSize - Device->SegmentBase;
        Desc->Flags.CpuVisible = 1;
    }
    else
    {
        Desc->BaseAddress = Device->FrameBufferPhys;
        Desc->CpuTranslatedAddress = Device->FrameBufferPhys;
        Desc->Size = Device->FrameBufferSize;
        Desc->Flags.Aperture = 1;
        Desc->Flags.CpuVisible = 1;
        /* VidMm maps cached system pages into this aperture. The null
         * adapter has no independent GPU cache or GART, so the CPU sees
         * those writes directly. This does not apply to the VRAM segment. */
        Desc->Flags.CacheCoherent = 1;
        Desc->Flags.PopulatedFromSystemMemory = 1;
    }
    Desc->CommitLimit = Desc->Size;
}

NTSTATUS
APIENTRY
SoftGpuDdiQueryAdapterInfo(
    _In_ PVOID                             MiniportDeviceContext,
    _In_ CONST DXGKARG_QUERYADAPTERINFO   *pQueryAdapterInfo)
{
    PSOFTGPU_DEVICE     Device = (PSOFTGPU_DEVICE)MiniportDeviceContext;
    PDXGK_QUERYSEGMENTOUT pSegOut;
    PDXGK_SEGMENTDESCRIPTOR pDesc;

    if (Device == NULL || Device->Magic != SOFTGPU_DEVICE_MAGIC ||
        pQueryAdapterInfo == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    DPRINT("SOFTGPU: QueryAdapterInfo Type=%d\n",
           (int)pQueryAdapterInfo->Type);

    switch (pQueryAdapterInfo->Type)
    {
    case DXGKQAITYPE_UMDRIVERPRIVATE:
    {
        /*
         * User-mode driver private data.  softgpu has no UMD: it zeroes the
         * output, except that a query in the test protocol of
         * softgpu_escape.h gets back what softgpu got.
         */
        const SOFTGPU_UMDPRIVATE_DATA *In = pQueryAdapterInfo->pInputData;
        SOFTGPU_UMDPRIVATE_DATA *Out = pQueryAdapterInfo->pOutputData;
        ULONG Cookie;

        if (Out == NULL || pQueryAdapterInfo->OutputDataSize == 0)
            return STATUS_INVALID_PARAMETER;

        if (In != NULL &&
            pQueryAdapterInfo->InputDataSize >= sizeof(*In) &&
            pQueryAdapterInfo->OutputDataSize >= sizeof(*Out) &&
            In->Magic == SOFTGPU_UMDPRIVATE_MAGIC)
        {
            Cookie = In->Cookie;
            RtlZeroMemory(Out, pQueryAdapterInfo->OutputDataSize);
            Out->Magic = SOFTGPU_UMDPRIVATE_MAGIC;
            Out->Cookie = Cookie + 1;
            Out->InputDataSize = pQueryAdapterInfo->InputDataSize;
            Out->OutputDataSize = pQueryAdapterInfo->OutputDataSize;
            return STATUS_SUCCESS;
        }

        RtlZeroMemory(Out, pQueryAdapterInfo->OutputDataSize);
        return STATUS_SUCCESS;
    }

    case DXGKQAITYPE_DRIVERCAPS:
        /*
         * Copy the statically-initialised capability record.
         * dxgkrnl will have allocated a buffer of sizeof(DXGK_DRIVERCAPS).
         */
        if (pQueryAdapterInfo->pOutputData == NULL)
            return STATUS_INVALID_PARAMETER;

        if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_DRIVERCAPS))
        {
            DPRINT1("SOFTGPU: QueryAdapterInfo DRIVERCAPS: buffer too small "
                    "(%u < %Iu)\n",
                    pQueryAdapterInfo->OutputDataSize,
                    sizeof(DXGK_DRIVERCAPS));
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlCopyMemory(pQueryAdapterInfo->pOutputData,
                      &SOFTGPU_DRIVER_CAPS,
                      sizeof(DXGK_DRIVERCAPS));
        return STATUS_SUCCESS;

    case DXGKQAITYPE_QUERYSEGMENT:
    case DXGKQAITYPE_QUERYSEGMENT3:
    {
        /*
         * Two-phase protocol: with pSegmentDescriptor == NULL report the
         * count, then fill the descriptors.  QUERYSEGMENT3 (Windows 8+)
         * uses DXGK_SEGMENTDESCRIPTOR3, which puts Flags first.
         *
         * With VRAM the one segment is display memory above the boot
         * framebuffer: a CPU-visible memory segment whose GPU addresses
         * are VRAM offsets.  The null GPU reports its system-memory slab
         * as an aperture segment.
         */
        DXGK_SEGMENTDESCRIPTOR3 Seg;

        C_ASSERT(FIELD_OFFSET(DXGK_QUERYSEGMENTOUT, PagingBufferPrivateDataSize) ==
                 FIELD_OFFSET(DXGK_QUERYSEGMENTOUT3, PagingBufferPrivateDataSize));

        if (pQueryAdapterInfo->pOutputData == NULL ||
            pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT))
        {
            return STATUS_BUFFER_TOO_SMALL;
        }

        pSegOut = (PDXGK_QUERYSEGMENTOUT)pQueryAdapterInfo->pOutputData;

        SoftGpuDescribeSegment(Device, &Seg);

        if (pSegOut->pSegmentDescriptor == NULL)
        {
            pSegOut->NbSegment             = 1;
            pSegOut->PagingBufferSegmentId = SOFTGPU_SEGMENT_ID;
            pSegOut->PagingBufferSize      = 64 * 1024;
            pSegOut->PagingBufferPrivateDataSize = 0;
            return STATUS_SUCCESS;
        }

        if (pSegOut->NbSegment < 1)
            return STATUS_INVALID_PARAMETER;

        if (pQueryAdapterInfo->Type == DXGKQAITYPE_QUERYSEGMENT3)
        {
            PDXGK_SEGMENTDESCRIPTOR3 pDesc3 =
                ((PDXGK_QUERYSEGMENTOUT3)pSegOut)->pSegmentDescriptor;

            *pDesc3 = Seg;
        }
        else
        {
            pDesc = &pSegOut->pSegmentDescriptor[0];
            RtlZeroMemory(pDesc, sizeof(*pDesc));
            pDesc->Flags                = Seg.Flags;
            pDesc->BaseAddress          = Seg.BaseAddress;
            pDesc->CpuTranslatedAddress = Seg.CpuTranslatedAddress;
            pDesc->Size                 = Seg.Size;
            pDesc->CommitLimit          = Seg.CommitLimit;
        }
        return STATUS_SUCCESS;
    }

    default:
        DPRINT("SOFTGPU: QueryAdapterInfo: unhandled type %d\n",
               (int)pQueryAdapterInfo->Type);
        return STATUS_NOT_SUPPORTED;
    }
}


/* =========================================================================
 * DxgkDdiCreateDevice / DxgkDdiDestroyDevice
 * =========================================================================
 */

NTSTATUS
APIENTRY
SoftGpuDdiCreateDevice(
    _In_    PVOID                 MiniportDeviceContext,
    _Inout_ PDXGKARG_CREATEDEVICE CreateDevice)
{
    PSOFTGPU_DEVICE Device = (PSOFTGPU_DEVICE)MiniportDeviceContext;

    if (Device == NULL || Device->Magic != SOFTGPU_DEVICE_MAGIC ||
        CreateDevice == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    {
        PSOFTGPU_MDEVICE MDevice;

        DPRINT("SOFTGPU: CreateDevice hDevice=%p\n", CreateDevice->hDevice);

        /* hDevice comes in as dxgkrnl's handle and goes out as ours. */
        MDevice = ExAllocatePoolWithTag(NonPagedPool, sizeof(*MDevice), SOFTGPU_POOL_TAG);
        if (MDevice == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        MDevice->Magic = SOFTGPU_MDEVICE_MAGIC;
        MDevice->Adapter = Device;
        CreateDevice->hDevice = (HANDLE)MDevice;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
APIENTRY
SoftGpuDdiDestroyDevice(
    _In_ PVOID MiniportDeviceContext)
{
    PSOFTGPU_MDEVICE MDevice = (PSOFTGPU_MDEVICE)MiniportDeviceContext;

    DPRINT("SOFTGPU: DestroyDevice hDevice=%p\n", MiniportDeviceContext);
    if (MDevice == NULL || MDevice->Magic != SOFTGPU_MDEVICE_MAGIC)
        return STATUS_INVALID_PARAMETER;
    MDevice->Magic = 0;
    ExFreePoolWithTag(MDevice, SOFTGPU_POOL_TAG);
    return STATUS_SUCCESS;
}


/* =========================================================================
 * DxgkDdiCreateAllocation / DxgkDdiDestroyAllocation
 * =========================================================================
 */

/*
 * SoftGpuDdiCreateAllocation
 *
 * Allocates a per-allocation SOFTGPU_ALLOC context and fills in the
 * DXGK_ALLOCATIONINFO fields that dxgkrnl needs for placement decisions.
 *
 * IRQL: PASSIVE_LEVEL
 */
NTSTATUS
APIENTRY
SoftGpuDdiCreateAllocation(
    _In_    PVOID                      MiniportDeviceContext,
    _Inout_ PDXGKARG_CREATEALLOCATION  CreateAllocation)
{
    ULONG               i;
    PSOFTGPU_ALLOC      Alloc;
    DXGK_ALLOCATIONINFO *pInfo;

    if (MiniportDeviceContext == NULL ||
        ((PSOFTGPU_DEVICE)MiniportDeviceContext)->Magic != SOFTGPU_DEVICE_MAGIC ||
        CreateAllocation == NULL ||
        (CreateAllocation->NumAllocations != 0 &&
         CreateAllocation->pAllocationInfo == NULL))
    {
        return STATUS_INVALID_PARAMETER;
    }

    DPRINT("SOFTGPU: CreateAllocation NumAllocations=%u\n",
           CreateAllocation->NumAllocations);

    for (i = 0; i < CreateAllocation->NumAllocations; i++)
    {
        pInfo = &CreateAllocation->pAllocationInfo[i];

        if (pInfo->Size > SOFTGPU_FB_SIZE)
        {
            while (i > 0)
            {
                --i;
                ExFreePoolWithTag(
                    (PVOID)CreateAllocation->pAllocationInfo[i].hAllocation,
                    SOFTGPU_POOL_TAG);
                CreateAllocation->pAllocationInfo[i].hAllocation = NULL;
            }
            return STATUS_GRAPHICS_NO_VIDEO_MEMORY;
        }

        Alloc = (PSOFTGPU_ALLOC)ExAllocatePoolWithTag(NonPagedPool,
                                                        sizeof(SOFTGPU_ALLOC),
                                                        SOFTGPU_POOL_TAG);
        if (Alloc == NULL)
        {
            DPRINT1("SOFTGPU: CreateAllocation: alloc[%lu] pool alloc failed\n",
                    i);
            /* Free allocations created so far. */
            while (i > 0)
            {
                --i;
                ExFreePoolWithTag(
                    (PVOID)CreateAllocation->pAllocationInfo[i].hAllocation,
                    SOFTGPU_POOL_TAG);
                CreateAllocation->pAllocationInfo[i].hAllocation = NULL;
            }
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        RtlZeroMemory(Alloc, sizeof(SOFTGPU_ALLOC));
        Alloc->Magic = SOFTGPU_ALLOC_MAGIC;

        /* The size of the private data tells what is in it, see softgpu.h */
        Alloc->Size   = (pInfo->Size != 0) ? pInfo->Size : PAGE_SIZE;
        if (pInfo->pPrivateDriverData != NULL && pInfo->PrivateDriverDataSize == sizeof(ULONG))
        {
            Alloc->Size = *(const ULONG *)pInfo->pPrivateDriverData;
        }
        else if (pInfo->pPrivateDriverData != NULL &&
                 (pInfo->PrivateDriverDataSize == 3 * sizeof(ULONG) ||
                  pInfo->PrivateDriverDataSize == 4 * sizeof(ULONG)))
        {
            const ULONG *Surface = pInfo->pPrivateDriverData;

            if (Surface[0] > SOFTGPU_FB_SIZE || Surface[1] > SOFTGPU_FB_SIZE || Surface[2] > 128 ||
                (ULONGLONG)Surface[0] * Surface[1] * ((Surface[2] + 7) / 8) > SOFTGPU_FB_SIZE)
            {
                ExFreePoolWithTag(Alloc, SOFTGPU_POOL_TAG);
                return STATUS_GRAPHICS_NO_VIDEO_MEMORY;
            }
            Alloc->Size = (SIZE_T)Surface[0] * Surface[1] * ((Surface[2] + 7) / 8);
        }
        if (Alloc->Size == 0)
        {
            ExFreePoolWithTag(Alloc, SOFTGPU_POOL_TAG);
            return STATUS_INVALID_PARAMETER;
        }
        if (Alloc->Size > SOFTGPU_FB_SIZE)
        {
            ExFreePoolWithTag(Alloc, SOFTGPU_POOL_TAG);
            return STATUS_GRAPHICS_NO_VIDEO_MEMORY;
        }

        Alloc->Format = D3DDDIFMT_A8R8G8B8;    /* default */
        pInfo->Alignment = PAGE_SIZE;

        /* Standard allocations carry their geometry (GetStandardAllocationDriverData). */
        if (pInfo->pPrivateDriverData != NULL &&
            pInfo->PrivateDriverDataSize >= sizeof(SOFTGPU_ALLOC_PRIVATE) &&
            ((PSOFTGPU_ALLOC_PRIVATE)pInfo->pPrivateDriverData)->Magic ==
                SOFTGPU_ALLOC_PRIVATE_MAGIC)
        {
            const SOFTGPU_ALLOC_PRIVATE *Private = pInfo->pPrivateDriverData;

            Alloc->StandardType = Private->StandardType;
            Alloc->Width = Private->Width;
            Alloc->Height = Private->Height;
            Alloc->Pitch = Private->Pitch;
            Alloc->Format = Private->Format;
            Alloc->Size = (SIZE_T)Private->Pitch * Private->Height;
            /* A primary's address must sit on a scanline (DISPI Y_OFFSET);
             * its pitch is a power of two. */
            if (Private->StandardType == DXGK_STDALLOCATION_SHAREDPRIMARYSURFACE)
                pInfo->Alignment = max(Private->Pitch, PAGE_SIZE);
        }

        Alloc->Size   = (Alloc->Size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        if (Alloc->Size > SOFTGPU_FB_SIZE)
        {
            ExFreePoolWithTag(Alloc, SOFTGPU_POOL_TAG);
            return STATUS_GRAPHICS_NO_VIDEO_MEMORY;
        }

        /* Fill in DXGK_ALLOCATIONINFO fields for dxgkrnl placement. */
        pInfo->Size                    = Alloc->Size;
        pInfo->SupportedReadSegmentSet = (1 << (SOFTGPU_SEGMENT_ID - 1));
        pInfo->SupportedWriteSegmentSet= (1 << (SOFTGPU_SEGMENT_ID - 1));
        pInfo->EvictionSegmentSet      = 0;     /* never evicted */
        pInfo->Flags.CpuVisible        = 1;
        /* The null GPU's slab is system memory; VRAM is not. */
        pInfo->Flags.PermanentSysMem   =
            ((PSOFTGPU_DEVICE)MiniportDeviceContext)->HasVram ? 0 : 1;
        pInfo->hAllocation             = (HANDLE)Alloc;

        DPRINT("SOFTGPU: CreateAllocation alloc[%lu]: size=%Iu handle=%p\n",
               i, Alloc->Size, Alloc);
    }

    return STATUS_SUCCESS;
}

/*
 * SoftGpuDdiDestroyAllocation
 *
 * Frees each SOFTGPU_ALLOC context, verifying the magic number first.
 *
 * IRQL: PASSIVE_LEVEL
 */
NTSTATUS
APIENTRY
SoftGpuDdiDestroyAllocation(
    _In_ PVOID                             MiniportDeviceContext,
    _In_ CONST DXGKARG_DESTROYALLOCATION  *DestroyAllocation)
{
    ULONG          i;
    PSOFTGPU_ALLOC Alloc;

    if (MiniportDeviceContext == NULL ||
        ((PSOFTGPU_DEVICE)MiniportDeviceContext)->Magic != SOFTGPU_DEVICE_MAGIC ||
        DestroyAllocation == NULL ||
        (DestroyAllocation->NumAllocations != 0 &&
         DestroyAllocation->phAllocation == NULL))
    {
        return STATUS_INVALID_PARAMETER;
    }

    DPRINT("SOFTGPU: DestroyAllocation NumAllocations=%u\n",
           DestroyAllocation->NumAllocations);

    for (i = 0; i < DestroyAllocation->NumAllocations; i++)
    {
        Alloc = (PSOFTGPU_ALLOC)DestroyAllocation->phAllocation[i];
        if (Alloc == NULL)
            continue;

        if (Alloc->Magic != SOFTGPU_ALLOC_MAGIC)
        {
            DPRINT1("SOFTGPU: DestroyAllocation alloc[%lu]=%p: bad magic "
                    "0x%08lx\n", i, Alloc, Alloc->Magic);
            return STATUS_INVALID_PARAMETER;
        }
    }

    for (i = 0; i < DestroyAllocation->NumAllocations; i++)
    {
        Alloc = (PSOFTGPU_ALLOC)DestroyAllocation->phAllocation[i];
        if (Alloc == NULL)
            continue;

        Alloc->Magic = 0xDEADA110UL;   /* poison */
        ExFreePoolWithTag(Alloc, SOFTGPU_POOL_TAG);
    }

    return STATUS_SUCCESS;
}


/* =========================================================================
 * Child device queries
 * =========================================================================
 */

NTSTATUS
APIENTRY
SoftGpuDdiQueryChildRelations(
    _In_  PVOID                  MiniportDeviceContext,
    _Out_ PDXGK_CHILD_DESCRIPTOR ChildRelations,
    _In_  ULONG                  ChildRelationsSize)
{
    PSOFTGPU_DEVICE Device = (PSOFTGPU_DEVICE)MiniportDeviceContext;

    DPRINT("SOFTGPU: QueryChildRelations size=%lu\n", ChildRelationsSize);

    InterlockedIncrement(&Device->ChildRelationsCount);

    if (ChildRelations == NULL)
        return STATUS_INVALID_PARAMETER;

    if (ChildRelationsSize < sizeof(DXGK_CHILD_DESCRIPTOR))
    {
        return STATUS_BUFFER_TOO_SMALL;
    }

    /*
     * Report one child device: a video output (monitor connector).
     * ChildUid = 1 is an arbitrary stable identifier.
     * HpdAwareness = HpdAwarenessAlwaysConnected: the virtual monitor is
     * permanently attached and never raises hot-plug interrupts.  In the WDDM2
     * dispmprt.h layout HpdAwareness is a top-level DXGK_CHILD_CAPABILITIES
     * field (the .Type union now holds the video-output capabilities).
     */
    RtlZeroMemory(ChildRelations, sizeof(DXGK_CHILD_DESCRIPTOR));
    ChildRelations[0].ChildDeviceType                = TypeVideoOutput;
    ChildRelations[0].ChildCapabilities.HpdAwareness = HpdAwarenessAlwaysConnected;
    ChildRelations[0].ChildUid                       = 1;

    /* Late monitor test mode: a connector that reports hot plug. */
    if (SoftGpuLateConnectMs != 0)
        ChildRelations[0].ChildCapabilities.HpdAwareness = HpdAwarenessInterruptible;

    /* Lid test mode: the panel of a laptop. */
    if (SoftGpuLidTest != 0)
        ChildRelations[0].ChildCapabilities.Type.VideoOutput.InterfaceTechnology =
            D3DKMDT_VOT_INTERNAL;

    return STATUS_SUCCESS;
}

NTSTATUS
APIENTRY
SoftGpuDdiQueryChildStatus(
    _In_    PVOID              MiniportDeviceContext,
    _Inout_ PDXGK_CHILD_STATUS ChildStatus,
    _In_    BOOLEAN            NonDestructiveOnly)
{
    if (ChildStatus == NULL)
        return STATUS_INVALID_PARAMETER;

    DPRINT("SOFTGPU: QueryChildStatus ChildUid=%lu Type=%d\n",
           ChildStatus->ChildUid, (int)ChildStatus->Type);

    if (ChildStatus->ChildUid != 1)
        return STATUS_INVALID_PARAMETER;

    if (ChildStatus->Type == StatusConnection)
    {
        PSOFTGPU_DEVICE Device = (PSOFTGPU_DEVICE)MiniportDeviceContext;

        /* The virtual monitor is always connected, except in the late
         * monitor test mode until its connection was reported. */
        ChildStatus->HotPlug.Connected = (Device->MonitorConnected != 0);

        /* In that mode, detecting the connected monitor takes a while, as
         * reading a panel over its connector does, so dxgkrnl's topology
         * update after the report overlaps its re-enumeration of the
         * children. */
        if (Device->LateConnectMs != 0 && ChildStatus->HotPlug.Connected)
        {
            LARGE_INTEGER Interval;

            ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
            Interval.QuadPart = -(LONGLONG)SOFTGPU_DETECT_DELAY_MS * 10000;
            KeDelayExecutionThread(KernelMode, FALSE, &Interval);
        }
    }

    return STATUS_SUCCESS;
}


/* =========================================================================
 * Timeout recovery stubs
 * =========================================================================
 */

NTSTATUS
APIENTRY
SoftGpuDdiResetFromTimeout(
    _In_ PVOID MiniportDeviceContext)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    return STATUS_SUCCESS;
}

NTSTATUS
APIENTRY
SoftGpuDdiRestartFromTimeout(
    _In_ PVOID MiniportDeviceContext)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    return STATUS_SUCCESS;
}

VOID
APIENTRY
SoftGpuDdiResetDevice(
    _In_ PVOID MiniportDeviceContext)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
}


/* =========================================================================
 * Power management stub
 * =========================================================================
 */

NTSTATUS
APIENTRY
SoftGpuDdiSetPowerState(
    _In_ PVOID              MiniportDeviceContext,
    _In_ ULONG              DeviceUid,
    _In_ DEVICE_POWER_STATE DevicePowerState,
    _In_ POWER_ACTION       ActionType)
{
    PSOFTGPU_DEVICE Device = (PSOFTGPU_DEVICE)MiniportDeviceContext;

    UNREFERENCED_PARAMETER(ActionType);

    if (DeviceUid != 0 && DeviceUid != 1)
        return STATUS_INVALID_PARAMETER;

    if (DevicePowerState > PowerDeviceD3)
        return STATUS_INVALID_PARAMETER;

    /* The monitor (child 1): its panel goes off and on */
    if (DeviceUid == 1 && Device != NULL && Device->Magic == SOFTGPU_DEVICE_MAGIC &&
        Device->LidTest)
    {
        Device->PanelPowerState = DevicePowerState;
        if (DevicePowerState == PowerDeviceD0)
            Device->PanelD0Seq = InterlockedIncrement(&Device->LidSeq);
        else if (DevicePowerState == PowerDeviceD3)
            Device->PanelD3Seq = InterlockedIncrement(&Device->LidSeq);
    }

    return STATUS_SUCCESS;
}


/* =========================================================================
 * Lid test mode
 * =========================================================================
 */

/* Runs synchronized with the ISR: the panel stops scanning out */
static BOOLEAN
NTAPI
SoftGpuBlankPanel(
    _In_opt_ PVOID Context)
{
    PSOFTGPU_DEVICE Device = (PSOFTGPU_DEVICE)Context;

    InterlockedExchange(&Device->PanelBlanked, TRUE);
    return TRUE;
}

/*
 * The lid opened or closed (DxgkPowerStateEvent, PO_CB_LID_SWITCH_STATE,
 * Argument 0 closed / 1 open).  On close the panel is blanked, as AMD's
 * atikmdag does, from DISPATCH_LEVEL (the WDK allows DxgkCbSynchronizeExecution
 * there).  Nothing is asked of dxgkrnl (AcpiFlags 0).
 *
 * IRQL: PASSIVE_LEVEL
 */
NTSTATUS
APIENTRY
SoftGpuDdiNotifyAcpiEvent(
    _In_      PVOID             MiniportDeviceContext,
    _In_      DXGK_EVENT_TYPE   EventType,
    _In_      ULONG             Event,
    _In_      PVOID             Argument,
    _Out_opt_ PULONG            AcpiFlags)
{
    PSOFTGPU_DEVICE Device = (PSOFTGPU_DEVICE)MiniportDeviceContext;
    BOOLEAN Result;
    KIRQL OldIrql;

    PAGED_CODE();

    if (AcpiFlags != NULL)
        *AcpiFlags = 0;
    if (Device == NULL || Device->Magic != SOFTGPU_DEVICE_MAGIC)
        return STATUS_INVALID_PARAMETER;
    if (!Device->LidTest)
        return STATUS_SUCCESS;

    Device->LidEventCount++;
    Device->LidEventType = (ULONG)EventType;
    Device->LidEvent = Event;
    Device->LidArgument = (ULONG)(ULONG_PTR)Argument;
    if (EventType != DxgkPowerStateEvent || Event != PO_CB_LID_SWITCH_STATE)
        return STATUS_SUCCESS;

    if (Argument == NULL)
    {
        Device->LidCloseSeq = InterlockedIncrement(&Device->LidSeq);
        KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
        Device->LidSyncStatus = Device->DxgkInterface.DxgkCbSynchronizeExecution(
                                    Device->DxgkInterface.DeviceHandle,
                                    SoftGpuBlankPanel, Device, 0, &Result);
        KeLowerIrql(OldIrql);
    }
    else
    {
        Device->LidOpenSeq = InterlockedIncrement(&Device->LidSeq);
    }
    return STATUS_SUCCESS;
}

/*
 * Notifies \Callback\PowerState as the power manager does when the lid
 * switches.
 *
 * IRQL: PASSIVE_LEVEL
 */
NTSTATUS
SoftGpuNotifyLidSwitch(
    _In_ BOOLEAN Open)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Callback\\PowerState");
    OBJECT_ATTRIBUTES ObjectAttributes;
    PCALLBACK_OBJECT Callback;
    NTSTATUS Status;

    PAGED_CODE();

    InitializeObjectAttributes(&ObjectAttributes, &Name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ExCreateCallback(&Callback, &ObjectAttributes, FALSE, TRUE);
    if (!NT_SUCCESS(Status))
        return Status;

    ExNotifyCallback(Callback, (PVOID)(ULONG_PTR)PO_CB_LID_SWITCH_STATE,
                     (PVOID)(ULONG_PTR)(Open ? 1 : 0));
    ObDereferenceObject(Callback);
    return STATUS_SUCCESS;
}


/* =========================================================================
 * Interrupt control
 * =========================================================================
 */

NTSTATUS
APIENTRY
SoftGpuDdiControlInterrupt(
    _In_ PVOID                     MiniportDeviceContext,
    _In_ CONST DXGK_INTERRUPT_TYPE InterruptType,
    _In_ BOOLEAN                   EnableInterrupt)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(EnableInterrupt);

    if (InterruptType != DXGK_INTERRUPT_TYPE_DMA_COMPLETED &&
        InterruptType != DXGK_INTERRUPT_TYPE_DMA_PREEMPTED)
    {
        return STATUS_NOT_SUPPORTED;
    }

    /* Completion is synthesized by the submit/preempt paths. */
    return STATUS_SUCCESS;
}

/* EOF */
