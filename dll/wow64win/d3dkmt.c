/*
 * PROJECT:     ReactOS WoW64 win32k layer
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     D3DKMT (NtGdiDdDDI*) system calls of 32-bit programs
 * COPYRIGHT:   Copyright 2026 The ReactOS Project
 *
 * A D3DKMT call takes its arguments in one structure in the caller's memory.
 * The structures that have the same layout in 32-bit and 64-bit programs go
 * to win32k as they are. The others have pointers or handles; for them a
 * layout string lists the members in order:
 *
 *   d  4 bytes: integers, flags, D3DKMT_HANDLE
 *   q  8 bytes, aligned to 8
 *   p  a pointer or SIZE_T, zero extended
 *   h  a handle, sign extended
 *   u  an 8-byte union whose first half is a handle
 *   .  align the 64-bit structure to 8
 *   !  align both structures to 8
 *
 * A number in front of a member repeats it. The strings follow the structures
 * that win32k is built with; newer interface versions only add members at the
 * end, which win32k does not read either.
 */

#include "wow64win_private.h"
#include <d3dkmthk.h>

/* Only pointers to it are used in the interface header */
typedef struct _MDL MDL, *PMDL;
#include <reactos/rddm/rxgkinterface.h>
#include <pseh/pseh2.h>

#define NDEBUG
#include <debug.h>

/* The largest structure is D3DKMT_QUERYSTATISTICS */
#define MAX_NATIVE_SIZE 1024

typedef NTSTATUS (APIENTRY *PD3DKMT_SERVICE)(PVOID Data);

typedef enum _COPY_DIRECTION
{
    CopyNone,       /* only determine the sizes */
    CopyToNative,
    CopyToWow       /* only the members that differ from the original */
} COPY_DIRECTION;

/* An array that the structure points to */
typedef struct _D3DKMT_ARRAY
{
    PCSTR Layout;
    ULONG PointerOffset;    /* in the 64-bit structure */
    ULONG CountOffset;
    BOOLEAN Single;         /* one structure, and the count is its size */
} D3DKMT_ARRAY, *PD3DKMT_ARRAY;

static
VOID
CopyStructure(
    _In_ PCSTR Layout,
    _In_ COPY_DIRECTION Direction,
    _Inout_opt_ PUCHAR Native,
    _In_opt_ const UCHAR *Original,
    _Inout_opt_ PUCHAR Wow,
    _Out_opt_ PULONG NativeSize,
    _Out_opt_ PULONG WowSize)
{
    ULONG NativeOffset = 0, WowOffset = 0, WowAlignment = 4;
    ULONG Count, NativeLength, WowLength;
    CHAR Type;

    while (*Layout)
    {
        Count = 0;
        while (*Layout >= '0' && *Layout <= '9')
            Count = Count * 10 + *Layout++ - '0';
        if (Count == 0)
            Count = 1;

        Type = *Layout++;
        if (Type == '.' || Type == '!')
        {
            NativeOffset = ALIGN_UP_BY(NativeOffset, 8);
            if (Type == '!')
            {
                WowOffset = ALIGN_UP_BY(WowOffset, 8);
                WowAlignment = 8;
            }
            continue;
        }

        NativeLength = (Type == 'd') ? 4 : 8;
        WowLength = (Type == 'q' || Type == 'u') ? 8 : 4;
        if (WowLength == 8)
            WowAlignment = 8;

        NativeOffset = ALIGN_UP_BY(NativeOffset, NativeLength);
        WowOffset = ALIGN_UP_BY(WowOffset, WowLength);

        for (; Count != 0; Count--)
        {
            if (Direction == CopyToNative)
            {
                switch (Type)
                {
                    case 'h':
                    case 'u':
                        *(PLONGLONG)(Native + NativeOffset) = *(PLONG)(Wow + WowOffset);
                        break;
                    case 'p':
                        *(PULONGLONG)(Native + NativeOffset) = *(PULONG)(Wow + WowOffset);
                        break;
                    default:
                        RtlCopyMemory(Native + NativeOffset, Wow + WowOffset, NativeLength);
                        break;
                }
            }
            else if (Direction == CopyToWow &&
                     RtlCompareMemory(Native + NativeOffset, Original + NativeOffset, NativeLength) != NativeLength)
            {
                RtlCopyMemory(Wow + WowOffset, Native + NativeOffset, min(NativeLength, WowLength));
            }

            NativeOffset += NativeLength;
            WowOffset += WowLength;
        }
    }

    if (NativeSize)
        *NativeSize = ALIGN_UP_BY(NativeOffset, 8);
    if (WowSize)
        *WowSize = ALIGN_UP_BY(WowOffset, WowAlignment);
}

/* Replaces the pointer to a 32-bit array with one to a 64-bit copy */
static
NTSTATUS
CaptureArray(
    _In_ const D3DKMT_ARRAY *Array,
    _Inout_ PUCHAR Native,
    _Out_ PUCHAR *Copy,
    _Out_ PULONG_PTR WowArray)
{
    PVOID *Pointer = (PVOID *)(Native + Array->PointerOffset);
    PULONG CountPointer = (PULONG)(Native + Array->CountOffset);
    ULONG Count = Array->Single ? 1 : *CountPointer;
    ULONG NativeSize, WowSize, i;
    NTSTATUS Status = STATUS_SUCCESS;

    *Copy = NULL;
    *WowArray = (ULONG_PTR)*Pointer;
    if (*Pointer == NULL || Count == 0)
        return STATUS_SUCCESS;

    CopyStructure(Array->Layout, CopyNone, NULL, NULL, NULL, &NativeSize, &WowSize);

    /* No array of a 32-bit program is larger than its address space */
    if (Count > MAXULONG / WowSize)
        return STATUS_INVALID_PARAMETER;

    /* The second half tells which members the call has changed */
    *Copy = Wow64AllocateTemp(2 * (SIZE_T)Count * NativeSize);
    if (*Copy == NULL)
        return STATUS_NO_MEMORY;
    RtlZeroMemory(*Copy, (SIZE_T)Count * NativeSize);

    _SEH2_TRY
    {
        for (i = 0; i < Count; i++)
        {
            CopyStructure(Array->Layout, CopyToNative, *Copy + (SIZE_T)i * NativeSize, NULL,
                          (PUCHAR)*WowArray + (SIZE_T)i * WowSize, NULL, NULL);
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    RtlCopyMemory(*Copy + (SIZE_T)Count * NativeSize, *Copy, (SIZE_T)Count * NativeSize);
    *Pointer = *Copy;
    if (Array->Single)
        *CountPointer = NativeSize;
    return Status;
}

static
VOID
ReturnArray(
    _In_ const D3DKMT_ARRAY *Array,
    _In_ ULONG Count,
    _In_ PUCHAR Copy,
    _In_ ULONG_PTR WowArray)
{
    ULONG NativeSize, WowSize, i;

    CopyStructure(Array->Layout, CopyNone, NULL, NULL, NULL, &NativeSize, &WowSize);

    for (i = 0; i < Count; i++)
    {
        CopyStructure(Array->Layout, CopyToWow, Copy + (SIZE_T)i * NativeSize,
                      Copy + ((SIZE_T)Count + i) * NativeSize,
                      (PUCHAR)WowArray + (SIZE_T)i * WowSize, NULL, NULL);
    }
}

/* Calls a service with a 64-bit copy of the structure. As in win32k, a
 * structure that cannot be read is an invalid parameter, and only what the
 * call has changed is written back. */
static
NTSTATUS
CallConverted(
    _In_ PUCHAR Wow,
    _In_ PVOID Service,
    _In_ ULONG ExpectedSize,
    _In_ PCSTR Layout,
    _In_reads_opt_(ArrayCount) const D3DKMT_ARRAY *Arrays,
    _In_ ULONG ArrayCount)
{
    ULONGLONG NativeBuffer[MAX_NATIVE_SIZE / sizeof(ULONGLONG)];
    ULONGLONG OriginalBuffer[MAX_NATIVE_SIZE / sizeof(ULONGLONG)];
    PUCHAR Native = (PUCHAR)NativeBuffer, Original = (PUCHAR)OriginalBuffer;
    PUCHAR Copies[2];
    ULONG_PTR WowArrays[2];
    ULONG Counts[2];
    ULONG NativeSize, i;
    NTSTATUS Status = STATUS_SUCCESS;

    if (Wow == NULL)
        return STATUS_INVALID_PARAMETER;

    CopyStructure(Layout, CopyNone, NULL, NULL, NULL, &NativeSize, NULL);
    ASSERT(NativeSize == ExpectedSize);
    ASSERT(NativeSize <= MAX_NATIVE_SIZE && ArrayCount <= RTL_NUMBER_OF(Copies));

    RtlZeroMemory(Native, NativeSize);
    _SEH2_TRY
    {
        CopyStructure(Layout, CopyToNative, Native, NULL, Wow, NULL, NULL);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status))
        return Status;

    for (i = 0; i < ArrayCount; i++)
    {
        Counts[i] = Arrays[i].Single ? 1 : *(PULONG)(Native + Arrays[i].CountOffset);
        Status = CaptureArray(&Arrays[i], Native, &Copies[i], &WowArrays[i]);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    RtlCopyMemory(Original, Native, NativeSize);

    Status = ((PD3DKMT_SERVICE)Service)(Native);

    _SEH2_TRY
    {
        for (i = 0; i < ArrayCount; i++)
        {
            if (Copies[i] != NULL)
                ReturnArray(&Arrays[i], Counts[i], Copies[i], WowArrays[i]);
        }
        CopyStructure(Layout, CopyToWow, Native, Original, Wow, NULL, NULL);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}

/* The structure has the same layout in 32-bit programs */
#define SAME_LAYOUT(Name)                                                      \
    NTSTATUS WINAPI wow64_NtGdiDdDDI##Name(UINT *args)                         \
    {                                                                          \
        return NtGdiDdDDI##Name(get_ptr(&args));                               \
    }

#define CONVERTED(Name, Type, Layout)                                          \
    NTSTATUS WINAPI wow64_NtGdiDdDDI##Name(UINT *args)                         \
    {                                                                          \
        return CallConverted(get_ptr(&args), NtGdiDdDDI##Name, sizeof(Type),   \
                             Layout, NULL, 0);                                 \
    }

/* win32k does not implement the call and never reads the structure, which
 * has another layout in 32-bit programs: it needs a CONVERTED line then */
#define NOT_IMPLEMENTED(Name)                                                  \
    NTSTATUS WINAPI wow64_NtGdiDdDDI##Name(UINT *args)                         \
    {                                                                          \
        return (get_ptr(&args) != NULL) ? STATUS_NOT_IMPLEMENTED               \
                                       : STATUS_INVALID_PARAMETER;             \
    }

SAME_LAYOUT(CheckMonitorPowerState)
SAME_LAYOUT(CloseAdapter)
SAME_LAYOUT(CreateSynchronizationObject)
SAME_LAYOUT(WaitForVerticalBlankEvent)
SAME_LAYOUT(WaitForIdle)
SAME_LAYOUT(DestroyContext)
SAME_LAYOUT(DestroyDevice)
SAME_LAYOUT(DestroyOverlay)
SAME_LAYOUT(DestroySynchronizationObject)
SAME_LAYOUT(GetContextSchedulingPriority)
SAME_LAYOUT(GetDeviceState)
SAME_LAYOUT(GetScanLine)
SAME_LAYOUT(GetSharedPrimaryHandle)
SAME_LAYOUT(OpenAdapterFromGdiDisplayName)
SAME_LAYOUT(PollDisplayChildren)
SAME_LAYOUT(SetContextSchedulingPriority)
SAME_LAYOUT(SetDisplayMode)
SAME_LAYOUT(SetDisplayPrivateDriverFormat)
SAME_LAYOUT(SetQueuedLimit)
SAME_LAYOUT(SharedPrimaryLockNotification)
SAME_LAYOUT(SharedPrimaryUnLockNotification)
SAME_LAYOUT(SignalSynchronizationObject)
SAME_LAYOUT(WaitForSynchronizationObject)
SAME_LAYOUT(WaitForSynchronizationObject2)
SAME_LAYOUT(SignalSynchronizationObject2)
SAME_LAYOUT(DestroyPagingQueue)
SAME_LAYOUT(ReserveGpuVirtualAddress)
SAME_LAYOUT(MapGpuVirtualAddress)
SAME_LAYOUT(FreeGpuVirtualAddress)
SAME_LAYOUT(CheckVidPnExclusiveOwnership)
SAME_LAYOUT(EnumAdapters)
SAME_LAYOUT(OpenAdapterFromLuid)
SAME_LAYOUT(OpenSynchronizationObject)
SAME_LAYOUT(CreateKeyedMutex)
SAME_LAYOUT(OpenKeyedMutex)
SAME_LAYOUT(DestroyKeyedMutex)
SAME_LAYOUT(ReleaseKeyedMutex)
SAME_LAYOUT(GetOverlayState)
SAME_LAYOUT(CheckSharedResourceAccess)
SAME_LAYOUT(Unlock2)
SAME_LAYOUT(DestroyHwQueue)
SAME_LAYOUT(UpdateAllocationProperty)
SAME_LAYOUT(SetStablePowerState)
SAME_LAYOUT(QueryClockCalibration)
SAME_LAYOUT(SetContextInProcessSchedulingPriority)
SAME_LAYOUT(GetContextInProcessSchedulingPriority)
SAME_LAYOUT(DestroyOutputDupl)
SAME_LAYOUT(OutputDuplGetFrameInfo)
SAME_LAYOUT(OutputDuplReleaseFrame)
SAME_LAYOUT(CancelPresents)
SAME_LAYOUT(GetMultiPlaneOverlayCaps)
SAME_LAYOUT(SetSyncRefreshCountWaitTarget)

CONVERTED(CreateDCFromMemory, D3DKMT_CREATEDCFROMMEMORY, "p4dhphh")
CONVERTED(DestroyDCFromMemory, D3DKMT_DESTROYDCFROMMEMORY, "hh")
CONVERTED(CheckOcclusion, D3DKMT_CHECKOCCLUSION, "h")
CONVERTED(CreateContext, D3DKMT_CREATECONTEXT, "4dpdddpdpdpdq")
CONVERTED(CreateDevice, D3DKMT_CREATEDEVICE, "d.ddpdpdpd")
CONVERTED(CreateOverlay, D3DKMT_CREATEOVERLAY, "11dpd.d")
CONVERTED(UpdateOverlay, D3DKMT_UPDATEOVERLAY, "11dpd")
CONVERTED(Unlock, D3DKMT_UNLOCK, "ddp")
CONVERTED(DestroyAllocation, D3DKMT_DESTROYALLOCATION, "ddpd")
CONVERTED(Escape, D3DKMT_ESCAPE, "4dpdd")
CONVERTED(FlipOverlay, D3DKMT_FLIPOVERLAY, "dddpd")
CONVERTED(GetDisplayModeList, D3DKMT_GETDISPLAYMODELIST, "ddpd")
CONVERTED(GetMultisampleMethodList, D3DKMT_GETMULTISAMPLEMETHODLIST, "5dpd")
CONVERTED(GetPresentHistory, D3DKMT_GETPRESENTHISTORY, "dddpd")
CONVERTED(GetRuntimeData, D3DKMT_GETRUNTIMEDATA, "ddpd")
CONVERTED(InvalidateActiveVidPn, D3DKMT_INVALIDATEACTIVEVIDPN, "dpd")
CONVERTED(Lock, D3DKMT_LOCK, "4dppdq")
CONVERTED(OpenAdapterFromDeviceName, D3DKMT_OPENADAPTERFROMDEVICENAME, "pddd")
CONVERTED(OpenAdapterFromHdc, D3DKMT_OPENADAPTERFROMHDC, "h4d")
CONVERTED(Present, D3DKMT_PRESENT, "dh13dp68dp!dd39q")
CONVERTED(QueryAdapterInfo, D3DKMT_QUERYADAPTERINFO, "ddpd")
CONVERTED(QueryAllocationResidency, D3DKMT_QUERYALLOCATIONRESIDENCY, "ddpdp")
CONVERTED(QueryResourceInfo, D3DKMT_QUERYRESOURCEINFO, "ddp4d")
CONVERTED(QueryStatistics, D3DKMT_QUERYSTATISTICS, "dddh97qd")
CONVERTED(Render, D3DKMT_RENDER, "5dpdpdpddq66dqpd")
CONVERTED(SetAllocationPriority, D3DKMT_SETALLOCATIONPRIORITY, "ddpdp")
CONVERTED(SetGammaRamp, D3DKMT_SETGAMMARAMP, "dddpd")
CONVERTED(SetVidPnSourceOwner, D3DKMT_SETVIDPNSOURCEOWNER, "dppd")
CONVERTED(MakeResident, D3DDDI_MAKERESIDENT, "ddppdqq")
CONVERTED(Evict, D3DKMT_EVICT, "ddpdq")
CONVERTED(QueryVideoMemoryInfo, D3DKMT_QUERYVIDEOMEMORYINFO, "hdd4qd")
CONVERTED(CreatePagingQueue, D3DKMT_CREATEPAGINGQUEUE, "4dpd")
CONVERTED(OfferAllocations, D3DKMT_OFFERALLOCATIONS, "dppdd")
CONVERTED(ReclaimAllocations, D3DKMT_RECLAIMALLOCATIONS, "dpppd")
CONVERTED(UpdateGpuVirtualAddress, D3DKMT_UPDATEGPUVIRTUALADDRESS, "4dppqqd")
CONVERTED(WaitForSynchronizationObjectFromCpu, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU, "ddpphd")
CONVERTED(SignalSynchronizationObjectFromCpu, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU, "ddppd")
CONVERTED(SetVidPnSourceOwner1, D3DKMT_SETVIDPNSOURCEOWNER1, "dppd.d")
CONVERTED(WaitForVerticalBlankEvent2, D3DKMT_WAITFORVERTICALBLANKEVENT2, "4d8h")
CONVERTED(AcquireKeyedMutex, D3DKMT_ACQUIREKEYEDMUTEX, "dqpq")
CONVERTED(EnumAdapters2, D3DKMT_ENUMADAPTERS2, "dp")
CONVERTED(CheckMultiPlaneOverlaySupport, D3DKMT_CHECKMULTIPLANEOVERLAYSUPPORT, "ddpdd")
CONVERTED(GetDWMVerticalBlankEvent, D3DKMT_GETVERTICALBLANKEVENT, "dddp")
CONVERTED(CheckMultiPlaneOverlaySupport2, D3DKMT_CHECKMULTIPLANEOVERLAYSUPPORT2, "dddpdd")
CONVERTED(PresentMultiPlaneOverlay2, D3DKMT_PRESENT_MULTIPLANE_OVERLAY2, "72dpd")
CONVERTED(WaitForSynchronizationObjectFromGpu, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU, "ddp8q")

NOT_IMPLEMENTED(DestroyAllocation2)
NOT_IMPLEMENTED(Lock2)
NOT_IMPLEMENTED(CreateHwQueue)
NOT_IMPLEMENTED(SubmitCommandToHwQueue)
NOT_IMPLEMENTED(SubmitCommand)
NOT_IMPLEMENTED(GetAllocationPriority)
NOT_IMPLEMENTED(ChangeVideoMemoryReservation)
NOT_IMPLEMENTED(RegisterTrimNotification)
NOT_IMPLEMENTED(UnregisterTrimNotification)
NOT_IMPLEMENTED(RegisterBudgetChangeNotification)
NOT_IMPLEMENTED(UnregisterBudgetChangeNotification)
NOT_IMPLEMENTED(InvalidateCache)
NOT_IMPLEMENTED(GetSharedResourceAdapterLuid)
NOT_IMPLEMENTED(OpenResourceFromNtHandle)
NOT_IMPLEMENTED(QueryResourceInfoFromNtHandle)
NOT_IMPLEMENTED(OpenSyncObjectFromNtHandle)
NOT_IMPLEMENTED(OpenSyncObjectFromNtHandle2)
NOT_IMPLEMENTED(OpenSyncObjectNtHandleFromName)
NOT_IMPLEMENTED(OpenNtHandleFromName)
NOT_IMPLEMENTED(CreateOutputDupl)
NOT_IMPLEMENTED(OutputDuplGetMetaData)
NOT_IMPLEMENTED(OutputDuplGetPointerShapeData)
NOT_IMPLEMENTED(OutputDuplPresent)
NOT_IMPLEMENTED(PresentMultiPlaneOverlay)
NOT_IMPLEMENTED(EnumAdapters3)
NOT_IMPLEMENTED(AcquireKeyedMutex2)
NOT_IMPLEMENTED(CreateKeyedMutex2)
NOT_IMPLEMENTED(OpenKeyedMutex2)
NOT_IMPLEMENTED(ReleaseKeyedMutex2)
NOT_IMPLEMENTED(CreateContextVirtual)
NOT_IMPLEMENTED(QueryVidPnExclusiveOwnership)
NOT_IMPLEMENTED(SetVidPnSourceOwner2)
NOT_IMPLEMENTED(SignalSynchronizationObjectFromGpu)
NOT_IMPLEMENTED(CheckMultiPlaneOverlaySupport3)
NOT_IMPLEMENTED(PresentMultiPlaneOverlay3)

/* The flag has a name only in newer interface versions */
#define STANDARD_ALLOCATION 0x00010000

static
NTSTATUS
CreateAllocation(
    _In_ PUCHAR Wow,
    _In_ PVOID Service,
    _In_ PCSTR InfoLayout)
{
    D3DKMT_ARRAY Arrays[2] =
    {
        {
            InfoLayout,
            FIELD_OFFSET(D3DKMT_CREATEALLOCATION, pAllocationInfo),
            FIELD_OFFSET(D3DKMT_CREATEALLOCATION, NumAllocations),
            FALSE
        },
        {
            "dpd", /* D3DKMT_CREATESTANDARDALLOCATION */
            FIELD_OFFSET(D3DKMT_CREATEALLOCATION, pPrivateDriverData),
            FIELD_OFFSET(D3DKMT_CREATEALLOCATION, PrivateDriverDataSize),
            TRUE
        }
    };
    ULONG Flags = 0;

    if (Wow != NULL)
    {
        _SEH2_TRY
        {
            /* D3DKMT_CREATEALLOCATION::Flags of a 32-bit program */
            Flags = *(PULONG)(Wow + 36);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            /* The conversion fails as well */
            Flags = 0;
        }
        _SEH2_END;
    }

    return CallConverted(Wow, Service, sizeof(D3DKMT_CREATEALLOCATION), "dddpdpddpdh",
                         Arrays, (Flags & STANDARD_ALLOCATION) ? 2 : 1);
}

NTSTATUS WINAPI
wow64_NtGdiDdDDICreateAllocation(UINT *args)
{
    /* D3DDDI_ALLOCATIONINFO */
    return CreateAllocation(get_ptr(&args), NtGdiDdDDICreateAllocation, "dppddd");
}

NTSTATUS WINAPI
wow64_NtGdiDdDDICreateAllocation2(UINT *args)
{
    /* D3DDDI_ALLOCATIONINFO2 */
    return CreateAllocation(get_ptr(&args), NtGdiDdDDICreateAllocation2, "dppdddq6p");
}

static
NTSTATUS
OpenResource(
    _In_ PUCHAR Wow,
    _In_ PVOID Service,
    _In_ PCSTR InfoLayout)
{
    D3DKMT_ARRAY Array =
    {
        InfoLayout,
        FIELD_OFFSET(D3DKMT_OPENRESOURCE, pOpenAllocationInfo),
        FIELD_OFFSET(D3DKMT_OPENRESOURCE, NumAllocations),
        FALSE
    };

    return CallConverted(Wow, Service, sizeof(D3DKMT_OPENRESOURCE), "dddppdpdpdd", &Array, 1);
}

NTSTATUS WINAPI
wow64_NtGdiDdDDIOpenResource(UINT *args)
{
    /* D3DDDI_OPENALLOCATIONINFO */
    return OpenResource(get_ptr(&args), NtGdiDdDDIOpenResource, "dpd");
}

NTSTATUS WINAPI
wow64_NtGdiDdDDIOpenResource2(UINT *args)
{
    /* D3DDDI_OPENALLOCATIONINFO2 */
    return OpenResource(get_ptr(&args), NtGdiDdDDIOpenResource2, "dpdq6p");
}

/* The structure has the same layout, but an event in its union is a 32-bit
 * handle that a 64-bit one has to be made of */
NTSTATUS WINAPI
wow64_NtGdiDdDDICreateSynchronizationObject2(UINT *args)
{
    PUCHAR Wow = get_ptr(&args);
    ULONG Type = 0;

    if (Wow != NULL)
    {
        _SEH2_TRY
        {
            Type = ((D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *)Wow)->Info.Type;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Type = 0;
        }
        _SEH2_END;
    }

    return CallConverted(Wow, NtGdiDdDDICreateSynchronizationObject2,
                         sizeof(D3DKMT_CREATESYNCHRONIZATIONOBJECT2),
                         (Type == D3DDDI_CPU_NOTIFICATION) ? "d!ddu7qd!d" : "d!dd8qd!d",
                         NULL, 0);
}

NTSTATUS WINAPI
wow64_NtGdiDdDDICheckExclusiveOwnership(UINT *args)
{
    return NtGdiDdDDICheckExclusiveOwnership();
}

NTSTATUS WINAPI
wow64_NtGdiDdDDIGetProcessSchedulingPriorityClass(UINT *args)
{
    HANDLE Process = get_handle(&args);
    D3DKMT_SCHEDULINGPRIORITYCLASS *PriorityClass = get_ptr(&args);

    return NtGdiDdDDIGetProcessSchedulingPriorityClass(Process, PriorityClass);
}

NTSTATUS WINAPI
wow64_NtGdiDdDDISetProcessSchedulingPriorityClass(UINT *args)
{
    HANDLE Process = get_handle(&args);
    D3DKMT_SCHEDULINGPRIORITYCLASS PriorityClass = get_ulong(&args);

    return NtGdiDdDDISetProcessSchedulingPriorityClass(Process, PriorityClass);
}

NTSTATUS WINAPI
wow64_NtGdiDdDDIReleaseProcessVidPnSourceOwners(UINT *args)
{
    HANDLE Process = get_handle(&args);

    return NtGdiDdDDIReleaseProcessVidPnSourceOwners(Process);
}

/* Returns a handle that a service has stored to a 32-bit program */
static
NTSTATUS
ReturnHandle(
    _Out_ PULONG Wow,
    _In_ HANDLE Handle,
    _In_ NTSTATUS Status)
{
    _SEH2_TRY
    {
        *Wow = HandleToUlong(Handle);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}

NTSTATUS WINAPI
wow64_NtGdiDdDDIGetPresentQueueEvent(UINT *args)
{
    D3DKMT_HANDLE Adapter = get_ulong(&args);
    PULONG Event32 = get_ptr(&args);
    HANDLE Event = ULongToHandle(MAXULONG);
    NTSTATUS Status;

    Status = NtGdiDdDDIGetPresentQueueEvent(Adapter, Event32 ? &Event : NULL);
    if (Event32 == NULL || Event == ULongToHandle(MAXULONG))
        return Status;

    return ReturnHandle(Event32, Event, Status);
}

NTSTATUS WINAPI
wow64_NtGdiDdDDIShareObjects(UINT *args)
{
    UINT Count = get_ulong(&args);
    const D3DKMT_HANDLE *Objects = get_ptr(&args);
    PVOID ObjectAttributes = get_ptr(&args);
    DWORD DesiredAccess = get_ulong(&args);
    PULONG SharedHandle32 = get_ptr(&args);
    HANDLE SharedHandle = NULL;
    NTSTATUS Status;

    /* win32k does not use the object attributes, which are not converted */
    UNREFERENCED_PARAMETER(ObjectAttributes);

    Status = NtGdiDdDDIShareObjects(Count, Objects, NULL, DesiredAccess, SharedHandle32 ? &SharedHandle : NULL);
    if (SharedHandle == NULL)
        return Status;

    return ReturnHandle(SharedHandle32, SharedHandle, Status);
}
