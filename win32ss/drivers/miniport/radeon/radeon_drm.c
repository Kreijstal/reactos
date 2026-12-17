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
#endif
#include "aruba_cp.h"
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

/* A buffer is mapped write-combined into the calling process, which owns
 * it; GEM_CLOSE, GEM_MUNMAP and process exit unmap it in that process. */
static int
DrmMap(void *Context, RDRM_BO *Bo, u64 *Address)
{
    RADEON_DRM *Drm = Context;
    PHYSICAL_ADDRESS Physical = Drm->Setup.FbPhysical;
    ULONG Length = (ULONG)Bo->Size;
    ULONG Space = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_USER_MODE |
                  VIDEO_MEMORY_SPACE_P6CACHE;
    PVOID Mapped = NtCurrentProcess();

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

static const RDRM_OPS RadeonDrmOps = {
    DrmMap, DrmUnmap, DrmFence, DrmSubmit, DrmHalt, DrmFlush, DrmNow, DrmPause, DrmAlloc, DrmFree,
    DrmPresent
};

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

    if (RadeonDrmInstance || !Cp->Running || Cp->Slots)
        return NULL;
    if (!RadeonArubaCpLayout(Setup->Window, Setup->FbBarLength, Setup->Usable, RADEON_DRM_IB_BYTES,
                             RADEON_DRM_MIN_HEAP, &IbOffset, &HeapStart, &HeapEnd))
    {
        DbgPrint("radeonfb: KMS subset off, no VRAM past the window (BAR %lu, usable %llu)\n",
                 Setup->FbBarLength, Setup->Usable);
        return NULL;
    }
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
    RdrmInit(&Drm->Device, &RadeonDrmOps, Drm, &Config, Setup->VramBase, HeapStart, HeapEnd, 1);

    /* Process exit is the only place a dead client's buffers are freed;
     * without the callback there is no KMS subset. */
    RadeonDrmInstance = Drm;
    if (!NT_SUCCESS(PsSetCreateProcessNotifyRoutine(RadeonDrmProcessNotify, FALSE)))
    {
        DbgPrint("radeonfb: KMS subset off, process notify unavailable\n");
        RadeonDrmInstance = NULL;
        VideoPortFreeDeviceBase(Setup->HwDeviceExtension, (PVOID)Drm->Ib);
        ExFreePoolWithTag(Drm, RADEON_DRM_TAG);
        return NULL;
    }
    Cp->Ib = Drm->Ib;
    Cp->IbVa = Setup->VramBase + IbOffset;
    Cp->SlotDwords = RDRM_MAX_IB_DWORDS;
    Cp->Slots = RDRM_IB_SLOTS;
    DbgPrint("radeonfb: KMS subset ready, IB pool at VRAM +0x%llx, heap 0x%llx-0x%llx, "
             "GB_ADDR_CONFIG %08lx backend map %lx\n", IbOffset, HeapStart, HeapEnd,
             Config.GbAddrConfig, Config.BackendMap);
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
