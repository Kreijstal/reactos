/*
 * PROJECT:     ReactOS AMD Radeon ATOM-BIOS Framebuffer Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The radeon KMS subset for Mesa r600 on ARUBA (drm/rdrm.c),
 *              served through IOCTL_RADEON_DRM on the CP0 ring the probe
 *              left running.
 * COPYRIGHT:   Copyright 2026 Kreijstal <elektrischrainbow@gmail.com>
 */

#ifndef RADEON_HOST_TEST
#include <ntddk.h>
#include <dderror.h>
#define __BROKEN__
#include <miniport.h>
#undef __BROKEN__
#include <video.h>
#include <pseh/pseh2.h>
#endif
#include "aruba_cp.h"
#include "gart.h"
#include "radeon_drm.h"
#include "drm/rdrm.h"

#define RADEON_DRM_TAG 'MrdR'
/* Less than this and Mesa would not get far; the ASUS has 224 MiB. */
#define RADEON_DRM_MIN_HEAP (16ull << 20)
#define RADEON_DRM_IB_BYTES (RDRM_IB_SLOTS * RDRM_MAX_IB_DWORDS * 4)

/* One device at a time, as Linux's DRM file: requests from any process and
 * the exit of a buffer owner are serialized by Lock. Waits inside a request
 * are short (RDRM_WAIT_US), because GDI holds the device lock around the
 * escape. All entry points run at PASSIVE_LEVEL in the caller's process. */
struct _RADEON_DRM
{
    RDRM_DEVICE Device;
    KMUTEX Lock;
    RADEON_DRM_SETUP Setup;
    volatile ULONG *Ib;
    RADEON_GART Gart;            /* Enabled: GTT buffers are system pages */
    PMDL Dummy;                  /* the page unbound GTT entries name */
};

/* For the process notify routine, which gets no context. One adapter. */
static RADEON_DRM *RadeonDrmInstance;

#ifndef RADEON_HOST_TEST
void
RcsLog(const char *Format, ...)
{
    va_list Args;
    va_start(Args, Format);
    vDbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_ERROR_LEVEL, Format, Args);
    va_end(Args);
}

void *
RcsZalloc(u64 Size)
{
    return Size <= MAXULONG ? ExAllocatePoolZero(PagedPool, (SIZE_T)Size, RADEON_DRM_TAG) : NULL;
}

void
RcsFree(void *Pointer)
{
    if (Pointer)
        ExFreePoolWithTag(Pointer, RADEON_DRM_TAG);
}
#endif

/* Zeroed, cached system pages the GPU reaches in 40 bits. */
static PMDL
DrmPages(SIZE_T Bytes)
{
    PHYSICAL_ADDRESS Low, High, Skip;
    PMDL Mdl;
    Low.QuadPart = 0;
    High.QuadPart = 0xffffffffffll;
    Skip.QuadPart = 0;
    Mdl = MmAllocatePagesForMdlEx(Low, High, Skip, Bytes, MmCached, 0);
    if (Mdl && MmGetMdlByteCount(Mdl) != Bytes)
    {
        /* fewer pages than asked for */
        MmFreePagesFromMdl(Mdl);
        ExFreePool(Mdl);
        Mdl = NULL;
    }
    return Mdl;
}

static void
DrmFreePages(PMDL Mdl)
{
    MmFreePagesFromMdl(Mdl);
    ExFreePool(Mdl);
}

/* A buffer is mapped into the calling process, which owns it; GEM_CLOSE,
 * GEM_MUNMAP and process exit unmap it in that process. VRAM buffers are
 * write-combined, GTT buffers cached: the GPU snoops them. */
static int
DrmMap(void *Context, RDRM_BO *Bo, u64 *Address)
{
    RADEON_DRM *Drm = Context;
    PHYSICAL_ADDRESS Physical = Drm->Setup.FbPhysical;
    ULONG Length = (ULONG)Bo->Size;
    ULONG Space = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_USER_MODE |
                  VIDEO_MEMORY_SPACE_P6CACHE;
    PVOID Mapped = NtCurrentProcess();

    if (Bo->Gtt)
    {
        PVOID User = NULL;
        _SEH2_TRY
        {
            User = MmMapLockedPagesSpecifyCache(Bo->Backing, UserMode, MmCached, NULL, FALSE,
                                                NormalPagePriority);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            User = NULL;
        }
        _SEH2_END;
        if (!User)
            return 0;
        *Address = (ULONG_PTR)User;
        return 1;
    }

    /* The heap ends inside BAR0 (RadeonArubaCpLayout). */
    Physical.QuadPart += Bo->Offset;
    if (VideoPortMapMemory(Drm->Setup.HwDeviceExtension, Physical, &Length, &Space, &Mapped) != NO_ERROR || !Mapped)
        return 0;
    *Address = (ULONG_PTR)Mapped;
    return 1;
}

static void
DrmUnmap(void *Context, RDRM_BO *Bo)
{
    if (Bo->Gtt)
    {
        MmUnmapLockedPages((PVOID)(ULONG_PTR)Bo->Address, Bo->Backing);
        return;
    }
    VideoPortUnmapMemory(((RADEON_DRM *)Context)->Setup.HwDeviceExtension,
                         (PVOID)(ULONG_PTR)Bo->Address, NtCurrentProcess());
}

static u32
DrmFence(void *Context)
{
    return RadeonArubaCpFence(((RADEON_DRM *)Context)->Setup.Cp);
}

static int
DrmSubmit(void *Context, u32 Slot, const u32 *Ib, u32 Dwords, u32 Sequence)
{
    return RadeonArubaCpSubmit(((RADEON_DRM *)Context)->Setup.Cp,
                               Slot, (const ULONG *)Ib, Dwords, Sequence);
}

static int
DrmHalt(void *Context)
{
    return RadeonArubaCpHalt(((RADEON_DRM *)Context)->Setup.Cp);
}

static void
DrmFlush(void *Context)
{
    RadeonArubaCpFlush(((RADEON_DRM *)Context)->Setup.Cp);
}

static u64
DrmNow(void *Context)
{
    UNREFERENCED_PARAMETER(Context);
    return KeQueryInterruptTime() / 10;
}

static void
DrmPause(void *Context, u32 Microseconds)
{
    UNREFERENCED_PARAMETER(Context);
    VideoPortStallExecution(Microseconds);
}

static void *
DrmAlloc(void *Context, u64 Bytes)
{
    UNREFERENCED_PARAMETER(Context);
    return Bytes && Bytes <= MAXULONG ?
           ExAllocatePoolWithTag(PagedPool, (SIZE_T)Bytes, RADEON_DRM_TAG) : NULL;
}

static void
DrmFree(void *Context, void *Pointer)
{
    UNREFERENCED_PARAMETER(Context);
    if (Pointer)
        ExFreePoolWithTag(Pointer, RADEON_DRM_TAG);
}

static int
DrmPresent(void *Context, u64 Source, const RDRM_PRESENT *P, const RDRM_RECT *Rects)
{
    RADEON_DRM *Drm = Context;
    if (!Drm->Setup.Present)
        return -RDRM_ENODEV;
    return Drm->Setup.Present(Drm->Setup.HwDeviceExtension, Source, P->Pitch, P->X, P->Y,
                              Rects, P->Count);
}

static int
DrmGttBind(void *Context, RDRM_BO *Bo, u64 Address)
{
    RADEON_GART *G = &((RADEON_DRM *)Context)->Gart;
    PPFN_NUMBER Pfn;
    ULONG i, First, Pages;
    PMDL Mdl;

    if (!G->Enabled || Address < G->Base || Bo->Size > RADEON_GART_BYTES ||
        Address - G->Base > RADEON_GART_BYTES - Bo->Size)
        return 0;
    Mdl = DrmPages((SIZE_T)Bo->Size);
    if (!Mdl)
        return 0;
    First = (ULONG)((Address - G->Base) >> 12);
    Pages = (ULONG)(Bo->Size >> 12);
    Pfn = MmGetMdlPfnArray(Mdl);
    for (i = 0; i < Pages; ++i)
        RadeonGartSet(G, First + i, (ULONGLONG)Pfn[i] << 12);
    RadeonGartFlush(G);
    Bo->Backing = Mdl;
    return 1;
}

static void
DrmGttUnbind(void *Context, RDRM_BO *Bo)
{
    RADEON_GART *G = &((RADEON_DRM *)Context)->Gart;
    ULONG i, First = (ULONG)((Bo->Offset - RDRM_GTT_OFFSET) >> 12);
    for (i = 0; i < (ULONG)(Bo->Size >> 12); ++i)
        RadeonGartClear(G, First + i);
    RadeonGartFlush(G);
    DrmFreePages(Bo->Backing);
    Bo->Backing = NULL;
}

static const RDRM_OPS RadeonDrmOps = {
    DrmMap, DrmUnmap, DrmFence, DrmSubmit, DrmHalt, DrmFlush, DrmNow, DrmPause, DrmAlloc, DrmFree,
    DrmPresent, DrmGttBind, DrmGttUnbind
};

#define DRM_PM4(Op, Count) (0xc0000000u | (((Count) - 1u) << 16) | ((Op) << 8))
#define DRM_GART_READ 0x6a27c0deu
#define DRM_GART_WRITE_LO 0x5eed1e55u
#define DRM_GART_WRITE_HI 0x0ddba110u

/* Before any client: one system page at GTT page 0, a CP0 COPY_DW from it
 * into the VRAM scratch page and a MEM_WRITE back into it. 1 if both
 * arrived, 0 if not, -1 if the fence never came. */
static int
RadeonDrmGartTest(RADEON_DRM *Drm, ULONGLONG ScratchVa, volatile ULONG *Scratch)
{
    RADEON_GART *G = &Drm->Gart;
    ARUBA_CP *Cp = Drm->Setup.Cp;
    ULONG Ib[12], Sequence, i;
    volatile ULONG *Page;
    int Result = 0;
    PMDL Mdl = DrmPages(4096);

    if (!Mdl)
        return 0;
    Page = MmMapLockedPagesSpecifyCache(Mdl, KernelMode, MmCached, NULL, FALSE, NormalPagePriority);
    if (!Page)
    {
        DrmFreePages(Mdl);
        return 0;
    }
    Page[0] = DRM_GART_READ;
    Scratch[0] = 0;
    RadeonGartSet(G, 0, (ULONGLONG)MmGetMdlPfnArray(Mdl)[0] << 12);
    RadeonGartFlush(G);

    Ib[0] = DRM_PM4(0x3b, 5); /* COPY_DW memory to memory */
    Ib[1] = 3;
    Ib[2] = (ULONG)G->Base;
    Ib[3] = (ULONG)(G->Base >> 32);
    Ib[4] = (ULONG)ScratchVa;
    Ib[5] = (ULONG)(ScratchVa >> 32);
    Ib[6] = DRM_PM4(0x3d, 4); /* MEM_WRITE, 64 bits */
    Ib[7] = (ULONG)(G->Base + 8);
    Ib[8] = (ULONG)((G->Base + 8) >> 32);
    Ib[9] = DRM_GART_WRITE_LO;
    Ib[10] = DRM_GART_WRITE_HI;
    Ib[11] = 0x80000000u; /* PACKET2 */
    Sequence = RadeonArubaCpFence(Cp) + 1;
    if (RadeonArubaCpSubmit(Cp, 0, Ib, 12, Sequence))
    {
        for (i = 0; i < 100000 && RadeonArubaCpFence(Cp) != Sequence; i += 10)
            VideoPortStallExecution(10);
        if (RadeonArubaCpFence(Cp) != Sequence)
            Result = -1;
        else
            Result = Scratch[0] == DRM_GART_READ && Page[2] == DRM_GART_WRITE_LO &&
                     Page[3] == DRM_GART_WRITE_HI;
        DbgPrint("radeonfb: GART self-test: fence %lu of %lu, read %08lx, write %08lx%08lx\n",
                 RadeonArubaCpFence(Cp), Sequence, Scratch[0], Page[3], Page[2]);
    }
    RadeonGartClear(G, 0);
    RadeonGartFlush(G);
    MmUnmapLockedPages((PVOID)Page, Mdl);
    DrmFreePages(Mdl);
    return Result;
}

/* Context 0 off, the registers as they were and the table unmapped. */
static void
RadeonDrmGartStop(RADEON_DRM *Drm)
{
    RADEON_GART *G = &Drm->Gart;
    RadeonGartDisable(G);
    if (G->Table)
        VideoPortFreeDeviceBase(Drm->Setup.HwDeviceExtension, (PVOID)G->Table);
    G->Table = NULL;
    if (Drm->Dummy)
        DrmFreePages(Drm->Dummy);
    Drm->Dummy = NULL;
}

/* The GART in the VRAM at TableOffset: the table, then the scratch page.
 * 1 on, 0 off (the registers as they were), -1 if the CP hung. */
static int
RadeonDrmGartStart(RADEON_DRM *Drm, ULONGLONG TableOffset)
{
    const RADEON_DRM_SETUP *Setup = &Drm->Setup;
    RADEON_GART *G = &Drm->Gart;
    PHYSICAL_ADDRESS Address;
    ULONGLONG Base;
    int Result;

    Base = RadeonGartPlace(Setup->Cp->Regs[0x2024 / 4], &G->VramStart, &G->VramEnd);
    if (!Base || G->VramStart != Setup->VramBase)
    {
        DbgPrint("radeonfb: GART off, no room for it next to VRAM\n");
        return 0;
    }
    Drm->Dummy = DrmPages(4096);
    if (!Drm->Dummy)
        return 0;
    Address.QuadPart = Setup->FbPhysical.QuadPart + TableOffset;
    G->Table = VideoPortGetDeviceBase(Setup->HwDeviceExtension, Address, RADEON_GART_VRAM_BYTES,
                                      VIDEO_MEMORY_SPACE_MEMORY);
    if (!G->Table)
    {
        DrmFreePages(Drm->Dummy);
        Drm->Dummy = NULL;
        return 0;
    }
    G->Regs = Setup->Cp->Regs;
    G->TableVa = Setup->VramBase + TableOffset;
    G->Base = Base;
    G->Dummy = (ULONGLONG)MmGetMdlPfnArray(Drm->Dummy)[0] << 12;
    RadeonGartEnable(G);
    Result = RadeonDrmGartTest(Drm, G->TableVa + RADEON_GART_TABLE_BYTES,
                               (volatile ULONG *)(G->Table + RADEON_GART_PAGES));
    if (Result == 1)
    {
        DbgPrint("radeonfb: GART of %luM at 0x%llx, table at VRAM +0x%llx\n",
                 RADEON_GART_BYTES >> 20, Base, TableOffset);
        return 1;
    }
    RadeonDrmGartStop(Drm);
    DbgPrint("radeonfb: GART off, the self-test %s\n", Result ? "hung the CP" : "failed");
    return Result;
}

int
RadeonDrmGart(const RADEON_DRM *Drm)
{
    return Drm && Drm->Gart.Enabled;
}

/* Linux unmaps and frees a dead process's buffers when its DRM file
 * closes. This runs in the exiting process, before its address space goes,
 * so the unmaps hit the right views. */
static VOID NTAPI
RadeonDrmProcessNotify(HANDLE Parent, HANDLE Process, BOOLEAN Create)
{
    RADEON_DRM *Drm = RadeonDrmInstance;
    UNREFERENCED_PARAMETER(Parent);
    if (Create || !Drm)
        return;
    KeWaitForSingleObject(&Drm->Lock, Executive, KernelMode, FALSE, NULL);
    RdrmRelease(&Drm->Device, (ULONG_PTR)Process);
    KeReleaseMutex(&Drm->Lock, FALSE);
}

RADEON_DRM *
RadeonDrmCreate(const RADEON_DRM_SETUP *Setup)
{
    ARUBA_CP *Cp = Setup->Cp;
    RDRM_CONFIG Config;
    PHYSICAL_ADDRESS Address;
    ULONGLONG IbOffset, HeapStart, HeapEnd;
    RADEON_DRM *Drm;
    int Gart;

    if (RadeonDrmInstance || !Cp->Running || Cp->Slots)
        return NULL;
    if (!RadeonArubaCpLayout(Setup->Window, Setup->FbBarLength, Setup->Usable, RADEON_DRM_IB_BYTES,
                             RADEON_DRM_MIN_HEAP, &IbOffset, &HeapStart, &HeapEnd))
    {
        DbgPrint("radeonfb: KMS subset off, no VRAM past the window (BAR %lu, usable %llu)\n",
                 Setup->FbBarLength, Setup->Usable);
        return NULL;
    }
    /* The GART takes its table from the heap, if the heap can spare it. */
    Gart = Setup->Gart && HeapEnd - HeapStart >= RADEON_DRM_MIN_HEAP + RADEON_GART_VRAM_BYTES;
    Drm = ExAllocatePoolZero(NonPagedPool, sizeof(*Drm), RADEON_DRM_TAG);
    if (!Drm)
        return NULL;
    Drm->Setup = *Setup;
    KeInitializeMutex(&Drm->Lock, 0);
    Address.QuadPart = Setup->FbPhysical.QuadPart + IbOffset;
    Drm->Ib = VideoPortGetDeviceBase(Setup->HwDeviceExtension, Address, RADEON_DRM_IB_BYTES,
                                     VIDEO_MEMORY_SPACE_MEMORY);
    if (!Drm->Ib)
    {
        DbgPrint("radeonfb: KMS subset off, IB pool mapping failed\n");
        ExFreePoolWithTag(Drm, RADEON_DRM_TAG);
        return NULL;
    }

    /* What Linux cayman_gpu_init reports for ARUBA, with the address and
     * backend configuration the probe programmed read back. */
    RtlZeroMemory(&Config, sizeof(Config));
    Config.DeviceId = Setup->DeviceId;
    Config.Family = Setup->Family;
    Config.GbAddrConfig = Setup->GbAddrConfig;
    Config.BackendMap = Setup->BackendMap;
    Config.Backends = 2;
    Config.TilePipes = 2;
    Config.Simds = 4;
    Config.PipesPerSimd = 4;
    Config.ShaderEngines = 1;
    Config.CrystalKHz = 100000;
    Config.MaxSclkKHz = 497000;
    Config.Igp = 1;

    /* The IB slots, then the GART, which needs slot 0 for its test. */
    Cp->Ib = Drm->Ib;
    Cp->IbVa = Setup->VramBase + IbOffset;
    Cp->SlotDwords = RDRM_MAX_IB_DWORDS;
    Cp->Slots = RDRM_IB_SLOTS;
    if (Gart)
        Gart = RadeonDrmGartStart(Drm, HeapStart);
    if (Gart > 0)
        HeapStart += RADEON_GART_VRAM_BYTES;
    if (Gart < 0)
        RadeonArubaCpHalt(Cp); /* stuck on the self-test; nothing more for it */
    RdrmInit(&Drm->Device, &RadeonDrmOps, Drm, &Config, Setup->VramBase, HeapStart, HeapEnd, 1);
    if (Gart > 0)
        RdrmEnableGtt(&Drm->Device, Drm->Gart.Base, RADEON_GART_BYTES);

    /* Process exit is the only place a dead client's buffers are freed;
     * without the callback there is no KMS subset. */
    RadeonDrmInstance = Drm;
    if (Gart < 0 || !NT_SUCCESS(PsSetCreateProcessNotifyRoutine(RadeonDrmProcessNotify, FALSE)))
    {
        if (Gart >= 0)
            DbgPrint("radeonfb: KMS subset off, process notify unavailable\n");
        RadeonDrmInstance = NULL;
        RadeonDrmGartStop(Drm);
        Cp->Ib = NULL;
        Cp->IbVa = 0;
        Cp->Slots = Cp->SlotDwords = 0;
        VideoPortFreeDeviceBase(Setup->HwDeviceExtension, (PVOID)Drm->Ib);
        ExFreePoolWithTag(Drm, RADEON_DRM_TAG);
        return NULL;
    }
    DbgPrint("radeonfb: KMS subset ready, IB pool at VRAM +0x%llx, heap 0x%llx-0x%llx, "
             "GTT %lluM, GB_ADDR_CONFIG %08lx backend map %lx\n", IbOffset, HeapStart, HeapEnd,
             Drm->Device.GttSize >> 20, Config.GbAddrConfig, Config.BackendMap);
    return Drm;
}

/* One RDRM request from the display driver's escape, in the caller's
 * process; METHOD_BUFFERED, so the reply overwrites the request. */
VP_STATUS
RadeonDrmIoctl(RADEON_DRM *Drm, PVIDEO_REQUEST_PACKET Request)
{
    u32 Reply;

    Request->StatusBlock->Information = 0;
    if (!Drm)
        return ERROR_DEV_NOT_EXIST;
    if (!Request->InputBuffer || Request->InputBufferLength < sizeof(RDRM_HEADER))
        return ERROR_INVALID_PARAMETER;
    KeWaitForSingleObject(&Drm->Lock, Executive, KernelMode, FALSE, NULL);
    Reply = RdrmRequest(&Drm->Device, (ULONG_PTR)PsGetCurrentProcessId(), Request->InputBuffer,
                        Request->InputBufferLength, Request->OutputBufferLength);
    KeReleaseMutex(&Drm->Lock, FALSE);
    if (!Reply)
        return ERROR_INVALID_PARAMETER;
    Request->StatusBlock->Information = Reply;
    return NO_ERROR;
}
