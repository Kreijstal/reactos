/* SPDX-License-Identifier: GPL-2.0-or-later
 * The nouveau kernel ABI subset for Mesa nvc0 on GF114 (drm/ndrm.c),
 * served through IOCTL_NOUVEAU_DRM on the engines the self-test left up.
 *
 * BAR1 above the surfaces and USERD: a 1 MiB kernel window for zeroing
 * buffers, then the user window. A CPU mapping of a buffer takes BAR1
 * pages from the user window, points them at the buffer's VRAM and maps
 * them write-combined into the calling process; GEM_CLOSE, munmap and
 * process exit give them back.
 */
#include "../uefifb/uefifb.h"
#include "nouveau_drm.h"
#include "drm/ndrm.h"

#define NV_DRM_TAG 'mrDN'
#define NV_DRM_ZERO_BYTES 0x00100000u
#define NV_DRM_MIN_HEAP (64ull << 20)
#define NV_DRM_VRAM_TAIL (1ull << 20) /* VBIOS images at the top (ramgf100.c) */
#define NV_DRM_MAX_PAGES 0x8000u      /* BAR1 the GPU VM can map (128 MiB) */

typedef struct _NV_DRM_MAP
{
    struct _NV_DRM_MAP *Next;
    ULONGLONG Address;
    ULONG Offset, Size;
} NV_DRM_MAP;

/* One GPU: requests from any process and process exits are serialized by
 * Lock. Waits inside a request are short (NDRM_WAIT_US): GDI holds the
 * device lock around the escape. Every entry point runs at PASSIVE_LEVEL
 * in the caller's process. */
struct _NV_DRM
{
    NDRM_DEVICE Device;
    KMUTEX Lock;
    NV_DRM_SETUP Setup;
    PVOID Zero;               /* kernel view of the zeroing window */
    ULONG ZeroBar1;
    ULONG UserBar1, UserPages;
    ULONG *Used;              /* bitmap of user window pages */
    NV_DRM_MAP *Maps;
};

/* For the process notify routine, which gets no context. One GPU. */
static NV_DRM *NvDrmInstance;

static BOOLEAN
NvDrmPagesFree(NV_DRM *Drm, ULONG First, ULONG Count)
{
    ULONG i;
    for (i = First; i < First + Count; ++i)
        if (Drm->Used[i / 32] & (1u << (i % 32)))
            return FALSE;
    return TRUE;
}

static VOID
NvDrmPagesMark(NV_DRM *Drm, ULONG First, ULONG Count, BOOLEAN Used)
{
    ULONG i;
    for (i = First; i < First + Count; ++i)
    {
        if (Used)
            Drm->Used[i / 32] |= 1u << (i % 32);
        else
            Drm->Used[i / 32] &= ~(1u << (i % 32));
    }
}

static int
NvDrmMap(void *Context, u64 Vram, u64 Size, u64 *Address)
{
    NV_DRM *Drm = Context;
    ULONG Pages = (ULONG)(Size >> 12), First, Length, Space;
    PHYSICAL_ADDRESS Physical;
    NV_DRM_MAP *Map;
    PVOID Mapped = NtCurrentProcess();

    if (!Size || Size > (ULONGLONG)Drm->UserPages << 12)
        return -NDRM_ENOMEM;
    for (First = 0; First + Pages <= Drm->UserPages; ++First)
        if (NvDrmPagesFree(Drm, First, Pages))
            break;
    if (First + Pages > Drm->UserPages)
        return -NDRM_ENOMEM;
    Map = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Map), NV_DRM_TAG);
    if (!Map)
        return -NDRM_ENOMEM;
    Map->Offset = Drm->UserBar1 + (First << 12);
    Map->Size = Pages << 12;
    if (nv_bar1_map(Drm->Setup.Gpu->disp, Map->Offset, Vram, Map->Size))
    {
        ExFreePoolWithTag(Map, NV_DRM_TAG);
        return -NDRM_EINVAL;
    }
    Physical.QuadPart = Drm->Setup.Bar1.QuadPart + Map->Offset;
    Length = Map->Size;
    Space = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_USER_MODE | VIDEO_MEMORY_SPACE_P6CACHE;
    if (VideoPortMapMemory(Drm->Setup.HwDeviceExtension, Physical, &Length, &Space, &Mapped) !=
            NO_ERROR || !Mapped)
    {
        nv_bar1_unmap(Drm->Setup.Gpu->disp, Map->Offset, Map->Size);
        ExFreePoolWithTag(Map, NV_DRM_TAG);
        return -NDRM_ENOMEM;
    }
    NvDrmPagesMark(Drm, First, Pages, TRUE);
    Map->Address = (ULONG_PTR)Mapped;
    Map->Next = Drm->Maps;
    Drm->Maps = Map;
    *Address = Map->Address;
    return 0;
}

static void
NvDrmUnmap(void *Context, u64 Address, u64 Vram, u64 Size)
{
    NV_DRM *Drm = Context;
    NV_DRM_MAP **P, *Map;

    UNREFERENCED_PARAMETER(Vram);
    for (P = &Drm->Maps; *P && (*P)->Address != Address; P = &(*P)->Next)
        ;
    Map = *P;
    ASSERT(Map && Map->Size == Size);
    if (!Map)
        return;
    *P = Map->Next;
    VideoPortUnmapMemory(Drm->Setup.HwDeviceExtension, (PVOID)(ULONG_PTR)Address,
                         NtCurrentProcess());
    nv_bar1_unmap(Drm->Setup.Gpu->disp, Map->Offset, Map->Size);
    NvDrmPagesMark(Drm, (Map->Offset - Drm->UserBar1) >> 12, Map->Size >> 12, FALSE);
    ExFreePoolWithTag(Map, NV_DRM_TAG);
}

/* Through the kernel BAR1 window, 1 MiB at a time; far faster than
 * PRAMIN, and the window never shows anything to user mode. */
static void
NvDrmZero(void *Context, u64 Vram, u64 Size)
{
    NV_DRM *Drm = Context;
    struct nv_disp *Disp = Drm->Setup.Gpu->disp;

    while (Size)
    {
        ULONG Chunk = Size > NV_DRM_ZERO_BYTES ? NV_DRM_ZERO_BYTES : (ULONG)Size;
        if (nv_bar1_map(Disp, Drm->ZeroBar1, Vram, Chunk))
        {
            nv_vram_zero(Drm->Setup.Gpu, Vram, Chunk);
        }
        else
        {
            VideoPortZeroDeviceMemory(Drm->Zero, Chunk);
            nv_flush(Disp);
        }
        Vram += Chunk;
        Size -= Chunk;
    }
}

static void *
NvDrmAlloc(void *Context, u32 Bytes)
{
    void *P;
    UNREFERENCED_PARAMETER(Context);
    P = Bytes ? ExAllocatePoolWithTag(NonPagedPool, Bytes, NV_DRM_TAG) : NULL;
    if (P)
        RtlZeroMemory(P, Bytes);
    return P;
}

static void
NvDrmFree(void *Context, void *Pointer)
{
    UNREFERENCED_PARAMETER(Context);
    if (Pointer)
        ExFreePoolWithTag(Pointer, NV_DRM_TAG);
}

static const NDRM_OPS NvDrmOps = { NvDrmMap, NvDrmUnmap, NvDrmZero, NvDrmAlloc, NvDrmFree };

/* Linux unmaps and frees a dead process's buffers when its DRM file
 * closes. This runs in the exiting process, before its address space
 * goes, so the unmaps hit the right views. */
static VOID NTAPI
NvDrmProcessNotify(HANDLE Parent, HANDLE Process, BOOLEAN Create)
{
    NV_DRM *Drm = NvDrmInstance;

    UNREFERENCED_PARAMETER(Parent);
    if (Create || !Drm)
        return;
    KeWaitForSingleObject(&Drm->Lock, Executive, KernelMode, FALSE, NULL);
    NdrmRelease(&Drm->Device, (ULONG_PTR)Process);
    KeReleaseMutex(&Drm->Lock, FALSE);
}

NV_DRM *
NvDrmCreate(const NV_DRM_SETUP *Setup)
{
    struct nv_gpu *Gpu = Setup->Gpu;
    PHYSICAL_ADDRESS Physical;
    ULONGLONG HeapEnd;
    ULONG End;
    NV_DRM *Drm;

    if (NvDrmInstance || !Gpu)
        return NULL;
    End = Setup->Bar1Length < (NV_DRM_MAX_PAGES << 12) ? Setup->Bar1Length : NV_DRM_MAX_PAGES << 12;
    HeapEnd = Gpu->disp->vram_size - NV_DRM_VRAM_TAIL;
    if (Setup->Bar1Start + NV_DRM_ZERO_BYTES + (16u << 20) > End ||
        HeapEnd < Setup->HeapStart + NV_DRM_MIN_HEAP)
    {
        DbgPrint("nouveau: drm: off, BAR1 %lu MiB from %08lx, VRAM %lu MiB\n", End >> 20,
                 Setup->Bar1Start, (ULONG)(Gpu->disp->vram_size >> 20));
        return NULL;
    }
    Drm = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Drm), NV_DRM_TAG);
    if (!Drm)
        return NULL;
    RtlZeroMemory(Drm, sizeof(*Drm));
    Drm->Setup = *Setup;
    KeInitializeMutex(&Drm->Lock, 0);
    Drm->ZeroBar1 = Setup->Bar1Start;
    Drm->UserBar1 = Setup->Bar1Start + NV_DRM_ZERO_BYTES;
    Drm->UserPages = (End - Drm->UserBar1) >> 12;
    Drm->Used = ExAllocatePoolWithTag(NonPagedPool, (Drm->UserPages + 31) / 32 * 4, NV_DRM_TAG);
    Physical.QuadPart = Setup->Bar1.QuadPart + Drm->ZeroBar1;
    Drm->Zero = VideoPortGetDeviceBase(Setup->HwDeviceExtension, Physical, NV_DRM_ZERO_BYTES,
                                       VIDEO_MEMORY_SPACE_MEMORY);
    if (!Drm->Used || !Drm->Zero)
    {
        DbgPrint("nouveau: drm: off, no memory for the BAR1 windows\n");
        goto Fail;
    }
    RtlZeroMemory(Drm->Used, (Drm->UserPages + 31) / 32 * 4);
    NdrmInit(&Drm->Device, &NvDrmOps, Drm, Gpu, Setup->DeviceId, Setup->HeapStart, HeapEnd);
    if (!Drm->Device.Ready)
    {
        DbgPrint("nouveau: drm: off, heap %llx-%llx unusable\n", Setup->HeapStart, HeapEnd);
        goto Fail;
    }
    /* Process exit is the only place a dead client's buffers go; without
     * the callback there is no subset. */
    NvDrmInstance = Drm;
    if (!NT_SUCCESS(PsSetCreateProcessNotifyRoutine(NvDrmProcessNotify, FALSE)))
    {
        DbgPrint("nouveau: drm: off, process notify unavailable\n");
        NvDrmInstance = NULL;
        goto Fail;
    }
    DbgPrint("nouveau: drm: ready, heap %llx-%llx (%lu MiB), BAR1 user window %08lx-%08lx\n",
             Drm->Device.HeapStart, Drm->Device.HeapEnd,
             (ULONG)((Drm->Device.HeapEnd - Drm->Device.HeapStart) >> 20), Drm->UserBar1, End);
    return Drm;

Fail:
    if (Drm->Zero)
        VideoPortFreeDeviceBase(Setup->HwDeviceExtension, Drm->Zero);
    if (Drm->Used)
        ExFreePoolWithTag(Drm->Used, NV_DRM_TAG);
    ExFreePoolWithTag(Drm, NV_DRM_TAG);
    return NULL;
}

/* One request from the display driver's escape, in the caller's process;
 * METHOD_BUFFERED, so the reply overwrites the request. */
VP_STATUS
NvDrmIoctl(NV_DRM *Drm, PVIDEO_REQUEST_PACKET Request)
{
    u32 Reply;
    NDRM_STATS St;

    Request->StatusBlock->Information = 0;
    if (!Drm)
        return ERROR_DEV_NOT_EXIST;
    if (!Request->InputBuffer || Request->InputBufferLength < sizeof(NDRM_HEADER) ||
        Request->InputBufferLength > NDRM_MAX_REQUEST + 0x1000)
        return ERROR_INVALID_PARAMETER;
    KeWaitForSingleObject(&Drm->Lock, Executive, KernelMode, FALSE, NULL);
    St = Drm->Device.Stats;
    Reply = NdrmRequest(&Drm->Device, (ULONG_PTR)PsGetCurrentProcessId(), Request->InputBuffer,
                        Request->InputBufferLength, Request->OutputBufferLength);
    /* The first client, the first submission and the loss are worth a line
     * in the boot log; nothing per request. */
    if (Drm->Device.Stats.Clients && !St.Clients)
        DbgPrint("nouveau: drm: process %lu opened the device\n",
                 (ULONG)(ULONG_PTR)PsGetCurrentProcessId());
    if (Drm->Device.Stats.Submitted == 1 && St.Submitted == 0)
        DbgPrint("nouveau: drm: first submission\n");
    if (Drm->Device.Lost && !St.Lost)
        DbgPrint("nouveau: drm: device lost after %u submissions, %u software methods\n",
                 Drm->Device.Stats.Submitted, Drm->Device.Stats.SwMethods);
    KeReleaseMutex(&Drm->Lock, FALSE);
    if (!Reply)
        return ERROR_INVALID_PARAMETER;
    Request->StatusBlock->Information = Reply;
    return NO_ERROR;
}
