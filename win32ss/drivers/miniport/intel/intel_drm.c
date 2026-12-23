/*
 * PROJECT:     ReactOS Intel HD Graphics miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The kernel half of Mesa's iris driver: memory, processes, requests
 * COPYRIGHT:   Copyright 2026 Kreijstal
 *
 * Buffers are cached system memory, which the engines snoop. Requests and the
 * exit of processes are serialized by Lock; they run at PASSIVE_LEVEL in the
 * process that owns the buffers.
 */

#include "intel_exec.h"
#include "intel_drm.h"
#include <pseh/pseh2.h>

#define DRM_TAG             'dIfI'

struct _INTEL_DRM
{
    IDRM_DEVICE Device;
    INTEL_EXEC Exec;
    KMUTEX Lock;
};

/* For the process notify routine, which gets no context */
static INTEL_DRM *IntelDrmInstance;

/* MEMORY ********************************************************************/

static void *
DrmAllocPages(void *Context, IDRM_U64 Bytes)
{
    PHYSICAL_ADDRESS Low, High, Skip;
    PMDL Mdl;

    if (!Bytes || Bytes > 0xfffff000u)
        return NULL;                    /* what an MDL describes */
    Low.QuadPart = Skip.QuadPart = 0;
    High.QuadPart = 0x7fffffffffLL;
    Mdl = MmAllocatePagesForMdlEx(Low, High, Skip, (SIZE_T)Bytes, MmCached, 0);
    if (Mdl && MmGetMdlByteCount(Mdl) != Bytes)
    {
        MmFreePagesFromMdl(Mdl);
        ExFreePool(Mdl);
        Mdl = NULL;
    }
    return Mdl;
}

static void *
DrmLockUser(void *Context, IDRM_U64 Address, IDRM_U64 Bytes, int ReadOnly)
{
    PMDL Mdl;
    BOOLEAN Locked = FALSE;
    ULONG i;

    if (!Bytes || Bytes > 0xfffff000u || Address > (ULONG_PTR)MmHighestUserAddress ||
        Bytes > (ULONG_PTR)MmHighestUserAddress - Address)
        return NULL;
    Mdl = IoAllocateMdl((PVOID)(ULONG_PTR)Address, (ULONG)Bytes, FALSE, FALSE, NULL);
    if (!Mdl)
        return NULL;
    _SEH2_TRY
    {
        MmProbeAndLockPages(Mdl, UserMode, ReadOnly ? IoReadAccess : IoModifyAccess);
        Locked = TRUE;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Locked = FALSE;
    }
    _SEH2_END;
    for (i = 0; Locked && i < Bytes >> PAGE_SHIFT; ++i)
    {
        /* Out of the engines' reach */
        if (MmGetMdlPfnArray(Mdl)[i] >> (39 - PAGE_SHIFT))
        {
            MmUnlockPages(Mdl);
            Locked = FALSE;
        }
    }
    if (!Locked)
    {
        IoFreeMdl(Mdl);
        return NULL;
    }
    return Mdl;
}

static void
DrmFreePages(void *Context, void *Pages, int IsUser)
{
    if (IsUser)
    {
        MmUnlockPages(Pages);
        IoFreeMdl(Pages);
        return;
    }
    MmFreePagesFromMdl(Pages);
    ExFreePool(Pages);
}

static IDRM_U64
DrmPagePhysical(void *Context, void *Pages, IDRM_U64 Index)
{
    return (IDRM_U64)MmGetMdlPfnArray((PMDL)Pages)[Index] << PAGE_SHIFT;
}

/* Always cached: the pages are, and one page must not have two cache types */
static IDRM_U64
DrmMap(void *Context, void *Pages, IDRM_U64 Bytes, int WriteCombined)
{
    PVOID Address = NULL;

    _SEH2_TRY
    {
        Address = MmMapLockedPagesSpecifyCache(Pages, UserMode, MmCached, NULL, FALSE, NormalPagePriority);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Address = NULL;
    }
    _SEH2_END;
    return (ULONG_PTR)Address;
}

static void
DrmUnmap(void *Context, void *Pages, IDRM_U64 Address)
{
    MmUnmapLockedPages((PVOID)(ULONG_PTR)Address, Pages);
}

static IDRM_U64 *
DrmAllocTable(void *Context, IDRM_U64 *Physical)
{
    PVOID Table = ExAllocatePoolWithTag(NonPagedPool, PAGE_SIZE, DRM_TAG);

    if (!Table)
        return NULL;
    *Physical = MmGetPhysicalAddress(Table).QuadPart;
    if (*Physical >> 39)
    {
        ExFreePoolWithTag(Table, DRM_TAG);
        return NULL;
    }
    RtlZeroMemory(Table, PAGE_SIZE);
    return Table;
}

static void
DrmFreeTable(void *Context, IDRM_U64 *Table, IDRM_U64 Physical)
{
    ExFreePoolWithTag(Table, DRM_TAG);
}

static void *
DrmAlloc(void *Context, IDRM_U64 Bytes)
{
    PVOID Memory;

    if (!Bytes || Bytes > MAXLONG)
        return NULL;
    Memory = ExAllocatePoolWithTag(PagedPool, (SIZE_T)Bytes, DRM_TAG);
    if (Memory)
        RtlZeroMemory(Memory, (SIZE_T)Bytes);
    return Memory;
}

static void
DrmFree(void *Context, void *Pointer)
{
    ExFreePoolWithTag(Pointer, DRM_TAG);
}

/* ENGINES *******************************************************************/

static void *
DrmCreateState(void *Context, IDRM_U32 Engine, IDRM_U64 Root)
{
    return IntelExecCreate(&((INTEL_DRM *)Context)->Exec, Engine, Root);
}

static void
DrmDestroyState(void *Context, void *State)
{
    IntelExecDestroy(&((INTEL_DRM *)Context)->Exec, State);
}

static int
DrmSubmit(void *Context, IDRM_U32 Engine, void *State, IDRM_U64 Batch, IDRM_U32 Sequence)
{
    return IntelExecSubmit(&((INTEL_DRM *)Context)->Exec, State, Batch, Sequence) ? 0 : -IDRM_EBUSY;
}

static IDRM_U32
DrmSignaled(void *Context, IDRM_U32 Engine)
{
    return IntelExecSignaled(&((INTEL_DRM *)Context)->Exec, Engine);
}

static int
DrmReset(void *Context, IDRM_U32 Engine)
{
    return IntelExecReset(&((INTEL_DRM *)Context)->Exec, Engine);
}

static void
DrmFlushTlb(void *Context)
{
    IntelExecFlushTlb(&((INTEL_DRM *)Context)->Exec);
}

static IDRM_U64
DrmTimestamp(void *Context)
{
    return IntelExecTimestamp(&((INTEL_DRM *)Context)->Exec);
}

static IDRM_U64
DrmNow(void *Context)
{
    return KeQueryInterruptTime() / 10;
}

static void
DrmPause(void *Context)
{
    IntelSleepMs(1);
}

static const IDRM_OPS IntelDrmOps =
{
    DrmAllocPages, DrmLockUser, DrmFreePages, DrmPagePhysical, DrmMap, DrmUnmap, DrmAllocTable, DrmFreeTable,
    DrmCreateState, DrmDestroyState, DrmSubmit, DrmSignaled, DrmReset, DrmFlushTlb, DrmTimestamp, DrmNow,
    DrmPause, DrmAlloc, DrmFree
};

/* REQUESTS ******************************************************************/

/* Runs in the process that ends, while its address space still exists */
static VOID
NTAPI
IntelDrmProcessNotify(HANDLE Parent, HANDLE Process, BOOLEAN Create)
{
    INTEL_DRM *Drm = IntelDrmInstance;

    if (Create || !Drm)
        return;
    KeWaitForSingleObject(&Drm->Lock, Executive, KernelMode, FALSE, NULL);
    IdrmRelease(&Drm->Device, (ULONG_PTR)Process);
    KeReleaseMutex(&Drm->Lock, FALSE);
}

static VOID
FillConfig(const INTEL_DRM_SETUP *Setup, const INTEL_EXEC *Exec, IDRM_CONFIG *Config)
{
    ULONG i;

    RtlZeroMemory(Config, sizeof(*Config));
    Config->DeviceId = Setup->DeviceId;
    Config->Revision = Setup->Revision;
    Config->EngineCount = Exec->EngineCount;
    Config->EngineClass[0] = 0;         /* I915_ENGINE_CLASS_RENDER */
    Config->EngineClass[1] = 1;         /* I915_ENGINE_CLASS_COPY */
    Config->MaxSubslices = Setup->Generation == 8 ? 3 : 6;
    Config->MaxEus = Setup->Generation == 8 ? 8 : 16;
    Config->SubsliceMask = Exec->SubsliceMask;
    for (i = 0; i < Config->MaxSubslices; ++i)
        if (Exec->SubsliceMask & (1 << i))
            Config->EuMask[i] = Setup->Generation == 8 ? ~(Exec->EuDisable8 >> (8 * i)) & 0xff : Exec->EuMask;
    Config->TimestampHz = Exec->TimestampHz;
    Config->MemoryBytes = (ULONGLONG)SharedUserData->NumberOfPhysicalPages << PAGE_SHIFT;
    Config->ApertureBytes = Setup->ApertureBytes;
    /* No buffer goes to the display engine, so all are coherent */
    Config->PteCached = Config->PteUncached = Config->PdeFlags = PTE_PRESENT | PTE_WRITE;
}

INTEL_DRM *
IntelDrmCreate(const INTEL_DRM_SETUP *Setup)
{
    IDRM_CONFIG Config;
    INTEL_DRM *Drm;

    /* The second slice of a GT3 is not reported to iris yet */
    if (IntelDrmInstance || Setup->Gt3)
        return NULL;
    Drm = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Drm), DRM_TAG);
    if (!Drm)
        return NULL;
    RtlZeroMemory(Drm, sizeof(*Drm));
    KeInitializeMutex(&Drm->Lock, 0);
    if (!IntelExecInit(&Drm->Exec, Setup->Gpu, Setup->Generation, Setup->Gt3))
    {
        ExFreePoolWithTag(Drm, DRM_TAG);
        return NULL;
    }
    FillConfig(Setup, &Drm->Exec, &Config);
    if (!IdrmInit(&Drm->Device, &IntelDrmOps, Drm, &Config))
    {
        IntelExecStop(&Drm->Exec);
        ExFreePoolWithTag(Drm, DRM_TAG);
        return NULL;
    }
    /* Without it the buffers of a process would stay after it */
    IntelDrmInstance = Drm;
    if (!NT_SUCCESS(PsSetCreateProcessNotifyRoutine(IntelDrmProcessNotify, FALSE)))
    {
        IntelDrmInstance = NULL;
        IdrmFini(&Drm->Device);
        IntelExecStop(&Drm->Exec);
        ExFreePoolWithTag(Drm, DRM_TAG);
        return NULL;
    }
    VP_PRINT("3D ready: %lu engines, subslices 0x%lx, units 0x%lx, timestamp %lu Hz\n", Config.EngineCount,
             Config.SubsliceMask, Config.EuMask[0], Config.TimestampHz);
    return Drm;
}

VP_STATUS
IntelDrmRequest(INTEL_DRM *Drm, PVIDEO_REQUEST_PACKET Packet)
{
    ULONG Reply;

    if (!Drm)
        return ERROR_DEV_NOT_EXIST;
    if (!Packet->InputBuffer || Packet->InputBufferLength < sizeof(IDRM_HEADER) ||
        Packet->OutputBuffer != Packet->InputBuffer)
        return ERROR_INVALID_PARAMETER;
    KeWaitForSingleObject(&Drm->Lock, Executive, KernelMode, FALSE, NULL);
    Reply = IdrmDeviceRequest(&Drm->Device, (ULONG_PTR)PsGetCurrentProcessId(), Packet->InputBuffer,
                              Packet->InputBufferLength, Packet->OutputBufferLength);
    KeReleaseMutex(&Drm->Lock, FALSE);
    if (!Reply)
        return ERROR_INVALID_PARAMETER;
    Packet->StatusBlock->Information = Reply;
    return NO_ERROR;
}
