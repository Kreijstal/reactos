/*
 * PROJECT:     ReactOS Display Driver Model
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     D3DKMT dxgkrnl callbacks
 * COPYRIGHT:   Copyright 2023 Justin Miller <justin.miller@reactos.org>
 */

#include <win32k.h>
#include "drivers/wddm/wddm_bridge.h"
#include <reactos/rddm/rxgkinterface.h>
#include <debug.h>

#define RETURN_STATUS_IF_NULL(Argument)            \
    do                                             \
    {                                              \
        if ((Argument) == NULL)                    \
            return STATUS_INVALID_PARAMETER;       \
    } while (0)

#define D3DKMT_CALL_CALLBACK(CallbackField, Argument)                    \
    do                                                                   \
    {                                                                    \
        NTSTATUS Status = D3dkmtValidateWddmThunk(Argument);             \
        if (!NT_SUCCESS(Status))                                         \
            return Status;                                               \
        if (DxgAdapterCallbacks.CallbackField == NULL)                   \
            return STATUS_PROCEDURE_NOT_FOUND;                           \
        return DxgAdapterCallbacks.CallbackField(Argument);              \
    } while (0)

#define D3DKMT_CALL_HANDLE_CALLBACK(CallbackField, HandleArgument)        \
    do                                                                   \
    {                                                                    \
        NTSTATUS Status = D3dkmtValidateWddmHandleThunk(HandleArgument);  \
        if (!NT_SUCCESS(Status))                                         \
            return Status;                                               \
        if (DxgAdapterCallbacks.CallbackField == NULL)                   \
            return STATUS_PROCEDURE_NOT_FOUND;                           \
        return DxgAdapterCallbacks.CallbackField(HandleArgument);         \
    } while (0)

#define D3DKMT_REQUIRE_HANDLE(Handle)                                    \
    do                                                                   \
    {                                                                    \
        NTSTATUS Status = D3dkmtValidateHandle(Handle);                  \
        if (!NT_SUCCESS(Status))                                         \
            return Status;                                               \
    } while (0)

#define D3DKMT_REQUIRE_POINTER_OR_EMPTY(Pointer, Count)                   \
    do                                                                   \
    {                                                                    \
        if ((Count) != 0 && (Pointer) == NULL)                           \
            return STATUS_INVALID_PARAMETER;                             \
    } while (0)

#define D3DKMT_REQUIRE_SYNC_COUNT(Count, Limit)                           \
    do                                                                   \
    {                                                                    \
        if ((Count) == 0 || (Count) > (Limit))                           \
            return STATUS_INVALID_PARAMETER;                             \
    } while (0)

NTSTATUS
APIENTRY
D3DKMTOpenAdapterFromDeviceName(
    _Inout_ D3DKMT_OPENADAPTERFROMDEVICENAME *pData);

NTSTATUS
APIENTRY
D3DKMTOpenAdapterFromGdiDisplayName(
    _Inout_ D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME *pData);

NTSTATUS
APIENTRY
D3DKMTOpenAdapterFromHdc(
    _Inout_ D3DKMT_OPENADAPTERFROMHDC *pData);

/* WDDM 1.2 direct stubs (bypass callback table, like OpenAdapterFrom*) */
NTSTATUS
APIENTRY
D3DKMTEnumAdapters(
    _Inout_ D3DKMT_ENUMADAPTERS *pData);

NTSTATUS
APIENTRY
D3DKMTEnumAdapters2(
    _Inout_ D3DKMT_ENUMADAPTERS2 *pData);

NTSTATUS
APIENTRY
D3DKMTOpenAdapterFromLuid(
    _Inout_ D3DKMT_OPENADAPTERFROMLUID *pData);

NTSTATUS
APIENTRY
D3DKMTCheckVidPnExclusiveOwnership(
    _In_ CONST D3DKMT_CHECKVIDPNEXCLUSIVEOWNERSHIP *pData);

VOID
WddmBridgeInitCallbacks(
    _Out_ PREACTOS_WIN32K_DXGKRNL_INTERFACE Interface);

/*
 * It looks like Windows saves all the function pointers globally inside win32k.
 * Instead, we're going to keep it static to this file and keep it organized in struct
 * we obtained with the IOCTL.
 */
static REACTOS_WIN32K_DXGKRNL_INTERFACE DxgAdapterCallbacks = {0};

static NTSTATUS
D3dkmtValidateWddmThunk(
    _In_opt_ const VOID *Argument)
{
    if (Argument == NULL)
        return STATUS_INVALID_PARAMETER;

    return WddmBridgeRequireReady();
}

static NTSTATUS
D3dkmtValidateWddmHandleThunk(
    _In_opt_ HANDLE Handle)
{
    if (Handle == NULL)
        return STATUS_INVALID_HANDLE;

    return WddmBridgeRequireReady();
}

static NTSTATUS
D3dkmtValidateHandle(
    _In_ D3DKMT_HANDLE Handle)
{
    return (Handle != 0) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

static NTSTATUS
D3dkmtValidateHandleList(
    _In_reads_(Count) const D3DKMT_HANDLE *Handles,
    _In_ UINT Count,
    _In_ UINT Limit)
{
    UINT Index;

    if (Count == 0 || Count > Limit || Handles == NULL)
        return STATUS_INVALID_PARAMETER;

    for (Index = 0; Index < Count; ++Index)
    {
        if (Handles[Index] == 0)
            return STATUS_INVALID_HANDLE;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS
D3dkmtValidateAllocationListChoice(
    _In_opt_ const VOID *Resources,
    _In_opt_ const VOID *Allocations,
    _In_ UINT Count)
{
    if (Count == 0)
        return STATUS_INVALID_PARAMETER;

    if ((Resources == NULL) == (Allocations == NULL))
        return STATUS_INVALID_PARAMETER;

    return STATUS_SUCCESS;
}

/*
 * Every D3DKMT system call takes its arguments in one structure in the
 * caller's memory.  Probe and capture it before anything reads it, run the
 * call on the captured copy, and write the copy back when the call changed
 * it (its out fields).  A structure user mode cannot read fails the call
 * with STATUS_INVALID_PARAMETER, as on Windows (8.1 answers so for a kernel
 * and for an unmapped pointer alike), instead of faulting in the kernel.  Pointers
 * nested in the structure stay user pointers; the code that reads them
 * probes them.
 */
typedef NTSTATUS (*PD3DKMT_WORKER)(PVOID Data);

#define D3DKMT_CAPTURE_STACK_SIZE 512

static NTSTATUS
D3dkmtCallCaptured(
    _In_opt_ PVOID UserData,
    _In_ SIZE_T Size,
    _In_ PD3DKMT_WORKER Worker)
{
    union
    {
        ULONGLONG Align;
        UCHAR Bytes[2 * D3DKMT_CAPTURE_STACK_SIZE];
    } StackBuffer;
    PUCHAR Capture, Original;
    NTSTATUS Status;

    if (UserData == NULL)
        return STATUS_INVALID_PARAMETER;

    if (ExGetPreviousMode() == KernelMode)
        return Worker(UserData);

    if (Size <= D3DKMT_CAPTURE_STACK_SIZE)
    {
        Capture = StackBuffer.Bytes;
    }
    else
    {
        Capture = ExAllocatePoolWithTag(PagedPool, 2 * Size, TAG_DDRAW);
        if (Capture == NULL)
            return STATUS_NO_MEMORY;
    }
    Original = Capture + Size;

    _SEH2_TRY
    {
        ProbeForRead(UserData, Size, 1);
        RtlCopyMemory(Capture, UserData, Size);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = STATUS_INVALID_PARAMETER;
        _SEH2_YIELD(goto Cleanup);
    }
    _SEH2_END;

    RtlCopyMemory(Original, Capture, Size);

    Status = Worker(Capture);

    if (RtlCompareMemory(Original, Capture, Size) != Size)
    {
        _SEH2_TRY
        {
            ProbeForWrite(UserData, Size, 1);
            RtlCopyMemory(UserData, Capture, Size);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }

Cleanup:
    if (Capture != StackBuffer.Bytes)
        ExFreePoolWithTag(Capture, TAG_DDRAW);
    return Status;
}

/* NtGdiDdDDI<Name>(Type *): the system call that runs D3dkmtDdi<Name> captured */
#define D3DKMT_CAPTURED_ENTRY(Name, Type)                                 \
    NTSTATUS                                                             \
    APIENTRY                                                             \
    NtGdiDdDDI##Name(Type *pData)                                        \
    {                                                                    \
        return D3dkmtCallCaptured((PVOID)pData, sizeof(*pData),          \
                                  (PD3DKMT_WORKER)D3dkmtDdi##Name);      \
    }

/*
 * NtGdiDdDDI<Name>(Type *) for a call not implemented yet, which never
 * reads the structure (its type is not even complete here).
 */
#define D3DKMT_UNIMPLEMENTED_ENTRY(Name, Type)                            \
    NTSTATUS                                                             \
    APIENTRY                                                             \
    NtGdiDdDDI##Name(Type *pData)                                        \
    {                                                                    \
        return D3dkmtDdi##Name(pData);                                   \
    }

/*
 * This looks like it's done inside DxDdStartupDxGraphics, but I'd rather keep this organized.
 * Dxg gets start inevitably anyway it seems at least on vista.
 */
VOID
APIENTRY
DxStartupDxgkInt(VOID)
{
    NTSTATUS Status;

    DPRINT("DxStartupDxgkInt: Entry\n");

    Status = WddmBridgeInit();
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("DxStartupDxgkInt: WddmBridgeInit failed with 0x%08lx\n",
                Status);
        RtlZeroMemory(&DxgAdapterCallbacks, sizeof(DxgAdapterCallbacks));
        return;
    }

    WddmBridgeInitCallbacks(&DxgAdapterCallbacks);
}

BOOLEAN
APIENTRY
NtGdiDdDDICheckExclusiveOwnership(VOID)
{
    // We don't support DWM at this time, excusive ownership is always false.
    return FALSE;
}

NTSTATUS
APIENTRY
NtGdiDdDDIGetProcessSchedulingPriorityClass(_In_  HANDLE unnamedParam1,
                                            _Out_ D3DKMT_SCHEDULINGPRIORITYCLASS *unnamedParam2)
{
    UNREFERENCED_PARAMETER(unnamedParam1);
    RETURN_STATUS_IF_NULL(unnamedParam2);
    _SEH2_TRY
    {
        ProbeForWrite(unnamedParam2, sizeof(*unnamedParam2), 1);
        RtlZeroMemory(unnamedParam2, sizeof(*unnamedParam2));
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
APIENTRY
NtGdiDdDDISetProcessSchedulingPriorityClass(_In_ HANDLE unnamedParam1,
                                            _In_ D3DKMT_SCHEDULINGPRIORITYCLASS unnamedParam2)
{
    UNREFERENCED_PARAMETER(unnamedParam1);
    UNREFERENCED_PARAMETER(unnamedParam2);
    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS
D3dkmtDdiSharedPrimaryLockNotification(_In_ const D3DKMT_SHAREDPRIMARYLOCKNOTIFICATION* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(SharedPrimaryLockNotification, const D3DKMT_SHAREDPRIMARYLOCKNOTIFICATION)

static NTSTATUS
D3dkmtDdiSharedPrimaryUnLockNotification(_In_ const D3DKMT_SHAREDPRIMARYUNLOCKNOTIFICATION* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(SharedPrimaryUnLockNotification, const D3DKMT_SHAREDPRIMARYUNLOCKNOTIFICATION)

static NTSTATUS
D3dkmtDdiOpenAdapterFromGdiDisplayName(_Inout_ D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME* unnamedParam1)
{
    NTSTATUS Status = D3dkmtValidateWddmThunk(unnamedParam1);
    if (!NT_SUCCESS(Status))
        return Status;

    return D3DKMTOpenAdapterFromGdiDisplayName(unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(OpenAdapterFromGdiDisplayName, D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME)

static NTSTATUS
D3dkmtDdiOpenAdapterFromHdc(_Inout_ D3DKMT_OPENADAPTERFROMHDC* unnamedParam1)
{
    NTSTATUS Status = D3dkmtValidateWddmThunk(unnamedParam1);
    if (!NT_SUCCESS(Status))
        return Status;
    if (unnamedParam1->hDc == NULL)
        return STATUS_INVALID_HANDLE;

    return D3DKMTOpenAdapterFromHdc(unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(OpenAdapterFromHdc, D3DKMT_OPENADAPTERFROMHDC)


static NTSTATUS
D3dkmtDdiOpenAdapterFromDeviceName(_Inout_ D3DKMT_OPENADAPTERFROMDEVICENAME* unnamedParam1)
{
    NTSTATUS Status = D3dkmtValidateWddmThunk(unnamedParam1);
    if (!NT_SUCCESS(Status))
        return Status;
    if (unnamedParam1->pDeviceName == NULL)
        return STATUS_INVALID_PARAMETER;

    return D3DKMTOpenAdapterFromDeviceName(unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(OpenAdapterFromDeviceName, D3DKMT_OPENADAPTERFROMDEVICENAME)


/*
 * The following APIs all have the same idea.
 * Most of the parameters are stuffed in custom typedefs with a bunch of types inside them.
 * The idea here is this:
 * D3DKMT calls are routed only after the win32k<->dxgkrnl bridge is ready.
 * Missing dxgkrnl returns the bridge status; a missing callback returns
 * STATUS_PROCEDURE_NOT_FOUND.
 *
 * This essentially means the Dxgkrnl interface was never made as Win32k doesn't do any handling for these routines.
 */

static NTSTATUS
D3dkmtDdiCreateAllocation(_Inout_ D3DKMT_CREATEALLOCATION* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pAllocationInfo,
                                    unnamedParam1->NumAllocations);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pPrivateDriverData,
                                    unnamedParam1->PrivateDriverDataSize);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnCreateAllocation, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CreateAllocation, D3DKMT_CREATEALLOCATION)

static NTSTATUS
D3dkmtDdiCheckMonitorPowerState(_In_ const D3DKMT_CHECKMONITORPOWERSTATE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnCheckMonitorPowerState, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CheckMonitorPowerState, const D3DKMT_CHECKMONITORPOWERSTATE)

static NTSTATUS
D3dkmtDdiCheckOcclusion(_In_ const D3DKMT_CHECKOCCLUSION* unnamedParam1)
{
    BOOL bEntered;
    PWND pWnd;

    RETURN_STATUS_IF_NULL(unnamedParam1);
    if (unnamedParam1->hWindow == NULL)
        return STATUS_INVALID_HANDLE;

    /*
     * Validate the window handle before forwarding: a bogus HWND must be
     * refused (the miniport cannot validate a user handle). Take the shared
     * USER lock around the lookup, then release it before the bridge call.
     */
    bEntered = UserIsEntered();
    if (!bEntered)
        UserEnterShared();
    pWnd = ValidateHwndNoErr(unnamedParam1->hWindow);
    if (!bEntered)
        UserLeave();
    if (pWnd == NULL)
        return STATUS_INVALID_HANDLE;

    D3DKMT_CALL_CALLBACK(RxgkIntPfnCheckOcclusion, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CheckOcclusion, const D3DKMT_CHECKOCCLUSION)


static NTSTATUS
D3dkmtDdiCloseAdapter(_In_ const D3DKMT_CLOSEADAPTER* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnCloseAdapter, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CloseAdapter, const D3DKMT_CLOSEADAPTER)

static NTSTATUS
D3dkmtDdiCreateContext(_Inout_ D3DKMT_CREATECONTEXT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pPrivateDriverData,
                                    unnamedParam1->PrivateDriverDataSize);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnCreateContext, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CreateContext, D3DKMT_CREATECONTEXT)

static NTSTATUS
D3dkmtDdiCreateDevice(_Inout_ D3DKMT_CREATEDEVICE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnCreateDevice, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CreateDevice, D3DKMT_CREATEDEVICE)

static NTSTATUS
D3dkmtDdiCreateOverlay(_Inout_ D3DKMT_CREATEOVERLAY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnCreateOverlay, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CreateOverlay, D3DKMT_CREATEOVERLAY)

static NTSTATUS
D3dkmtDdiCreateSynchronizationObject(_Inout_ D3DKMT_CREATESYNCHRONIZATIONOBJECT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    if (unnamedParam1->Info.Type <= 0 ||
        unnamedParam1->Info.Type >= D3DDDI_SYNCHRONIZATION_TYPE_LIMIT)
    {
        return STATUS_INVALID_PARAMETER;
    }

    D3DKMT_CALL_CALLBACK(RxgkIntPfnCreateSynchronizationObject, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CreateSynchronizationObject, D3DKMT_CREATESYNCHRONIZATIONOBJECT)

static NTSTATUS
D3dkmtDdiDestroyAllocation(_In_ const D3DKMT_DESTROYALLOCATION* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->phAllocationList,
                                    unnamedParam1->AllocationCount);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnDestroyAllocation, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(DestroyAllocation, const D3DKMT_DESTROYALLOCATION)

static NTSTATUS
D3dkmtDdiDestroyContext(_In_ const D3DKMT_DESTROYCONTEXT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hContext);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnDestroyContext, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(DestroyContext, const D3DKMT_DESTROYCONTEXT)

static NTSTATUS
D3dkmtDdiDestroyDevice(_In_ const D3DKMT_DESTROYDEVICE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnDestroyDevice, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(DestroyDevice, const D3DKMT_DESTROYDEVICE)

static NTSTATUS
D3dkmtDdiDestroyOverlay(_In_ const D3DKMT_DESTROYOVERLAY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hOverlay);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnDestroyOverlay, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(DestroyOverlay, const D3DKMT_DESTROYOVERLAY)

static NTSTATUS
D3dkmtDdiDestroySynchronizationObject(_In_ const D3DKMT_DESTROYSYNCHRONIZATIONOBJECT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hSyncObject);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnDestroySynchronizationObject, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(DestroySynchronizationObject, const D3DKMT_DESTROYSYNCHRONIZATIONOBJECT)

static NTSTATUS
D3dkmtDdiEscape(_In_ const D3DKMT_ESCAPE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    if (unnamedParam1->hDevice != 0)
        D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    if (unnamedParam1->hContext != 0)
        D3DKMT_REQUIRE_HANDLE(unnamedParam1->hContext);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pPrivateDriverData,
                                    unnamedParam1->PrivateDriverDataSize);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnEscape, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(Escape, const D3DKMT_ESCAPE)

static NTSTATUS
D3dkmtDdiFlipOverlay(_In_ const D3DKMT_FLIPOVERLAY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hOverlay);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnFlipOverlay, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(FlipOverlay, const D3DKMT_FLIPOVERLAY)

static NTSTATUS
D3dkmtDdiGetContextSchedulingPriority(_Inout_ D3DKMT_GETCONTEXTSCHEDULINGPRIORITY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hContext);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnGetContextSchedulingPriority, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(GetContextSchedulingPriority, D3DKMT_GETCONTEXTSCHEDULINGPRIORITY)

static NTSTATUS
D3dkmtDdiGetDeviceState(_Inout_ D3DKMT_GETDEVICESTATE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnGetDeviceState, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(GetDeviceState, D3DKMT_GETDEVICESTATE)

static NTSTATUS
D3dkmtDdiGetDisplayModeList(_Inout_ D3DKMT_GETDISPLAYMODELIST* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pModeList,
                                    unnamedParam1->ModeCount);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnGetDisplayModeList, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(GetDisplayModeList, D3DKMT_GETDISPLAYMODELIST)

static NTSTATUS
D3dkmtDdiGetMultisampleMethodList(_Inout_ D3DKMT_GETMULTISAMPLEMETHODLIST* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pMethodList,
                                    unnamedParam1->MethodCount);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnGetMultisampleMethodList, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(GetMultisampleMethodList, D3DKMT_GETMULTISAMPLEMETHODLIST)

static NTSTATUS
D3dkmtDdiGetPresentHistory(_Inout_ D3DKMT_GETPRESENTHISTORY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pTokens,
                                    unnamedParam1->ProvidedSize);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnGetPresentHistory, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(GetPresentHistory, D3DKMT_GETPRESENTHISTORY)

static NTSTATUS
D3dkmtDdiGetRuntimeData(_In_ const D3DKMT_GETRUNTIMEDATA* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hGlobalShare);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pRuntimeData,
                                    unnamedParam1->RuntimeDataSize);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnGetRuntimeData, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(GetRuntimeData, const D3DKMT_GETRUNTIMEDATA)

static NTSTATUS
D3dkmtDdiGetScanLine(_In_ D3DKMT_GETSCANLINE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnGetScanLine, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(GetScanLine, D3DKMT_GETSCANLINE)

static NTSTATUS
D3dkmtDdiGetSharedPrimaryHandle(_Inout_ D3DKMT_GETSHAREDPRIMARYHANDLE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnGetSharedPrimaryHandle, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(GetSharedPrimaryHandle, D3DKMT_GETSHAREDPRIMARYHANDLE)

static NTSTATUS
D3dkmtDdiInvalidateActiveVidPn(_In_ const D3DKMT_INVALIDATEACTIVEVIDPN* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pPrivateDriverData,
                                    unnamedParam1->PrivateDriverDataSize);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnInvalidateActiveVidPn, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(InvalidateActiveVidPn, const D3DKMT_INVALIDATEACTIVEVIDPN)

static NTSTATUS
D3dkmtDdiLock(_Inout_ D3DKMT_LOCK* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAllocation);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pPages,
                                    unnamedParam1->NumPages);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnLock, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(Lock, D3DKMT_LOCK)

static NTSTATUS
D3dkmtDdiOpenResource(_Inout_ D3DKMT_OPENRESOURCE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hGlobalShare);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pOpenAllocationInfo,
                                    unnamedParam1->NumAllocations);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pPrivateRuntimeData,
                                    unnamedParam1->PrivateRuntimeDataSize);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pResourcePrivateDriverData,
                                    unnamedParam1->ResourcePrivateDriverDataSize);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pTotalPrivateDriverDataBuffer,
                                    unnamedParam1->TotalPrivateDriverDataBufferSize);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnOpenResource, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(OpenResource, D3DKMT_OPENRESOURCE)

static NTSTATUS
D3dkmtDdiPollDisplayChildren(_In_ const D3DKMT_POLLDISPLAYCHILDREN* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    if (!unnamedParam1->PollAllAdapters)
        D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnPollDisplayChildren, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(PollDisplayChildren, const D3DKMT_POLLDISPLAYCHILDREN)

static NTSTATUS
D3dkmtDdiPresent(_In_ D3DKMT_PRESENT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    if (unnamedParam1->BroadcastContextCount > D3DDDI_MAX_BROADCAST_CONTEXT)
        return STATUS_INVALID_PARAMETER;
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pSrcSubRects,
                                    unnamedParam1->SubRectCnt);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnPresent, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(Present, D3DKMT_PRESENT)

static NTSTATUS
D3dkmtDdiQueryAdapterInfo(_Inout_ const D3DKMT_QUERYADAPTERINFO* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pPrivateDriverData,
                                    unnamedParam1->PrivateDriverDataSize);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnQueryAdapterInfo, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(QueryAdapterInfo, const D3DKMT_QUERYADAPTERINFO)

static NTSTATUS
D3dkmtDdiQueryAllocationResidency(_In_ const D3DKMT_QUERYALLOCATIONRESIDENCY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->phAllocationList,
                                    unnamedParam1->AllocationCount);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pResidencyStatus,
                                    unnamedParam1->AllocationCount);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnQueryAllocationResidency, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(QueryAllocationResidency, const D3DKMT_QUERYALLOCATIONRESIDENCY)

static NTSTATUS
D3dkmtDdiQueryResourceInfo(_Inout_ D3DKMT_QUERYRESOURCEINFO* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hGlobalShare);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pPrivateRuntimeData,
                                    unnamedParam1->PrivateRuntimeDataSize);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnQueryResourceInfo, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(QueryResourceInfo, D3DKMT_QUERYRESOURCEINFO)

static NTSTATUS
D3dkmtDdiQueryStatistics(_Inout_ const D3DKMT_QUERYSTATISTICS* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnQueryStatistics, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(QueryStatistics, const D3DKMT_QUERYSTATISTICS)

NTSTATUS
APIENTRY
NtGdiDdDDIReleaseProcessVidPnSourceOwners(_In_ HANDLE unnamedParam1)
{
    D3DKMT_CALL_HANDLE_CALLBACK(RxgkIntPfnReleaseProcessVidPnSourceOwners, unnamedParam1);
}

static NTSTATUS
D3dkmtDdiRender(_In_ D3DKMT_RENDER* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    if (unnamedParam1->BroadcastContextCount > D3DDDI_MAX_BROADCAST_CONTEXT)
        return STATUS_INVALID_PARAMETER;
    D3DKMT_CALL_CALLBACK(RxgkIntPfnRender, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(Render, D3DKMT_RENDER)

static NTSTATUS
D3dkmtDdiSetAllocationPriority(_In_ const D3DKMT_SETALLOCATIONPRIORITY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->phAllocationList,
                                    unnamedParam1->AllocationCount);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pPriorities,
                                    unnamedParam1->AllocationCount);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnSetAllocationPriority, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(SetAllocationPriority, const D3DKMT_SETALLOCATIONPRIORITY)

static NTSTATUS
D3dkmtDdiSetContextSchedulingPriority(_In_ const D3DKMT_SETCONTEXTSCHEDULINGPRIORITY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hContext);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnSetContextSchedulingPriority, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(SetContextSchedulingPriority, const D3DKMT_SETCONTEXTSCHEDULINGPRIORITY)

static NTSTATUS
D3dkmtDdiSetDisplayMode(_In_ const D3DKMT_SETDISPLAYMODE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnSetDisplayMode, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(SetDisplayMode, const D3DKMT_SETDISPLAYMODE)

static NTSTATUS
D3dkmtDdiSetDisplayPrivateDriverFormat(_In_ const D3DKMT_SETDISPLAYPRIVATEDRIVERFORMAT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnSetDisplayPrivateDriverFormat, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(SetDisplayPrivateDriverFormat, const D3DKMT_SETDISPLAYPRIVATEDRIVERFORMAT)

static NTSTATUS
D3dkmtDdiSetGammaRamp(_In_ const D3DKMT_SETGAMMARAMP* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnSetGammaRamp, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(SetGammaRamp, const D3DKMT_SETGAMMARAMP)


static NTSTATUS
D3dkmtDdiSetQueuedLimit(_Inout_ const D3DKMT_SETQUEUEDLIMIT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnSetQueuedLimit, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(SetQueuedLimit, const D3DKMT_SETQUEUEDLIMIT)

static NTSTATUS
D3dkmtDdiSetVidPnSourceOwner(_In_ const D3DKMT_SETVIDPNSOURCEOWNER* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pType,
                                    unnamedParam1->VidPnSourceCount);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pVidPnSourceId,
                                    unnamedParam1->VidPnSourceCount);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnSetVidPnSourceOwner, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(SetVidPnSourceOwner, const D3DKMT_SETVIDPNSOURCEOWNER)

static NTSTATUS
D3dkmtDdiUnlock(_In_ const D3DKMT_UNLOCK* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->phAllocations,
                                    unnamedParam1->NumAllocations);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnUnlock, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(Unlock, const D3DKMT_UNLOCK)

/* Win7 WDDM 1.1 additions */

static NTSTATUS
D3dkmtDdiCheckVidPnExclusiveOwnership(_In_ const D3DKMT_CHECKVIDPNEXCLUSIVEOWNERSHIP* unnamedParam1)
{
    NTSTATUS Status;

    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);

    Status = WddmBridgeRequireReady();
    if (!NT_SUCCESS(Status))
        return Status;

    return D3DKMTCheckVidPnExclusiveOwnership(unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CheckVidPnExclusiveOwnership, const D3DKMT_CHECKVIDPNEXCLUSIVEOWNERSHIP)

static NTSTATUS
D3dkmtDdiCreateAllocation2(_Inout_ D3DKMT_CREATEALLOCATION* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pAllocationInfo,
                                    unnamedParam1->NumAllocations);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pPrivateDriverData,
                                    unnamedParam1->PrivateDriverDataSize);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnCreateAllocation2, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CreateAllocation2, D3DKMT_CREATEALLOCATION)

static NTSTATUS
D3dkmtDdiOpenResource2(_Inout_ D3DKMT_OPENRESOURCE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hGlobalShare);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->pOpenAllocationInfo,
                                    unnamedParam1->NumAllocations);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnOpenResource2, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(OpenResource2, D3DKMT_OPENRESOURCE)

static NTSTATUS
D3dkmtDdiCreateSynchronizationObject2(_Inout_ D3DKMT_CREATESYNCHRONIZATIONOBJECT2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    if (unnamedParam1->Info.Type <= 0 ||
        unnamedParam1->Info.Type >= D3DDDI_SYNCHRONIZATION_TYPE_LIMIT)
    {
        return STATUS_INVALID_PARAMETER;
    }

    D3DKMT_CALL_CALLBACK(RxgkIntPfnCreateSynchronizationObject2, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CreateSynchronizationObject2, D3DKMT_CREATESYNCHRONIZATIONOBJECT2)

static NTSTATUS
D3dkmtDdiOpenSynchronizationObject(_Inout_ D3DKMT_OPENSYNCHRONIZATIONOBJECT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    unnamedParam1->hSyncObject = 0;
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(OpenSynchronizationObject, D3DKMT_OPENSYNCHRONIZATIONOBJECT)

static NTSTATUS
D3dkmtDdiWaitForSynchronizationObject2(_In_ const D3DKMT_WAITFORSYNCHRONIZATIONOBJECT2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hContext);
    D3DKMT_REQUIRE_SYNC_COUNT(unnamedParam1->ObjectCount,
                              D3DDDI_MAX_OBJECT_WAITED_ON);
    {
        NTSTATUS Status = D3dkmtValidateHandleList(unnamedParam1->ObjectHandleArray,
                                                   unnamedParam1->ObjectCount,
                                                   D3DDDI_MAX_OBJECT_WAITED_ON);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    D3DKMT_CALL_CALLBACK(RxgkIntPfnWaitForSynchronizationObject2, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(WaitForSynchronizationObject2, const D3DKMT_WAITFORSYNCHRONIZATIONOBJECT2)

static NTSTATUS
D3dkmtDdiSignalSynchronizationObject2(_In_ const D3DKMT_SIGNALSYNCHRONIZATIONOBJECT2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hContext);
    D3DKMT_REQUIRE_SYNC_COUNT(unnamedParam1->ObjectCount,
                              D3DDDI_MAX_OBJECT_SIGNALED);
    if (unnamedParam1->BroadcastContextCount > D3DDDI_MAX_BROADCAST_CONTEXT)
        return STATUS_INVALID_PARAMETER;
    {
        NTSTATUS Status = D3dkmtValidateHandleList(unnamedParam1->ObjectHandleArray,
                                                   unnamedParam1->ObjectCount,
                                                   D3DDDI_MAX_OBJECT_SIGNALED);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    D3DKMT_CALL_CALLBACK(RxgkIntPfnSignalSynchronizationObject2, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(SignalSynchronizationObject2, const D3DKMT_SIGNALSYNCHRONIZATIONOBJECT2)

static NTSTATUS
D3dkmtDdiCreateKeyedMutex(_Inout_ D3DKMT_CREATEKEYEDMUTEX* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(CreateKeyedMutex, D3DKMT_CREATEKEYEDMUTEX)

static NTSTATUS
D3dkmtDdiOpenKeyedMutex(_Inout_ D3DKMT_OPENKEYEDMUTEX* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(OpenKeyedMutex, D3DKMT_OPENKEYEDMUTEX)

static NTSTATUS
D3dkmtDdiDestroyKeyedMutex(_In_ const D3DKMT_DESTROYKEYEDMUTEX* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(DestroyKeyedMutex, const D3DKMT_DESTROYKEYEDMUTEX)

static NTSTATUS
D3dkmtDdiAcquireKeyedMutex(_Inout_ D3DKMT_ACQUIREKEYEDMUTEX* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(AcquireKeyedMutex, D3DKMT_ACQUIREKEYEDMUTEX)

static NTSTATUS
D3dkmtDdiReleaseKeyedMutex(_Inout_ D3DKMT_RELEASEKEYEDMUTEX* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(ReleaseKeyedMutex, D3DKMT_RELEASEKEYEDMUTEX)

static NTSTATUS
D3dkmtDdiGetOverlayState(_Inout_ D3DKMT_GETOVERLAYSTATE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    unnamedParam1->OverlayEnabled = FALSE;
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(GetOverlayState, D3DKMT_GETOVERLAYSTATE)

static NTSTATUS
D3dkmtDdiCheckSharedResourceAccess(_In_ const D3DKMT_CHECKSHAREDRESOURCEACCESS* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(CheckSharedResourceAccess, const D3DKMT_CHECKSHAREDRESOURCEACCESS)

static NTSTATUS
D3dkmtDdiConfigureSharedResource(_In_ const D3DKMT_CONFIGURESHAREDRESOURCE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(ConfigureSharedResource, const D3DKMT_CONFIGURESHAREDRESOURCE)

NTSTATUS
APIENTRY
NtGdiDdDDIGetPresentQueueEvent(_In_ D3DKMT_HANDLE hAdapter,
                               _Inout_ HANDLE* unnamedParam2)
{
    if (!unnamedParam2)
        return STATUS_INVALID_PARAMETER;
    D3DKMT_REQUIRE_HANDLE(hAdapter);
    _SEH2_TRY
    {
        ProbeForWrite(unnamedParam2, sizeof(*unnamedParam2), 1);
        *unnamedParam2 = NULL;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;
    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS
D3dkmtDdiUpdateOverlay(_In_ const D3DKMT_UPDATEOVERLAY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hOverlay);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnUpdateOverlay, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(UpdateOverlay, const D3DKMT_UPDATEOVERLAY)

static NTSTATUS
D3dkmtDdiWaitForIdle(_In_ const D3DKMT_WAITFORIDLE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnWaitForIdle, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(WaitForIdle, const D3DKMT_WAITFORIDLE)

static NTSTATUS
D3dkmtDdiWaitForSynchronizationObject(_In_ const D3DKMT_WAITFORSYNCHRONIZATIONOBJECT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hContext);
    D3DKMT_REQUIRE_SYNC_COUNT(unnamedParam1->ObjectCount,
                              D3DDDI_MAX_OBJECT_WAITED_ON);
    {
        NTSTATUS Status = D3dkmtValidateHandleList(unnamedParam1->ObjectHandleArray,
                                                   unnamedParam1->ObjectCount,
                                                   D3DDDI_MAX_OBJECT_WAITED_ON);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    D3DKMT_CALL_CALLBACK(RxgkIntPfnWaitForSynchronizationObject, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(WaitForSynchronizationObject, const D3DKMT_WAITFORSYNCHRONIZATIONOBJECT)

static NTSTATUS
D3dkmtDdiWaitForVerticalBlankEvent(_In_ const D3DKMT_WAITFORVERTICALBLANKEVENT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnWaitForVerticalBlankEvent, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(WaitForVerticalBlankEvent, const D3DKMT_WAITFORVERTICALBLANKEVENT)

static NTSTATUS
D3dkmtDdiSignalSynchronizationObject(_In_ const D3DKMT_SIGNALSYNCHRONIZATIONOBJECT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hContext);
    D3DKMT_REQUIRE_SYNC_COUNT(unnamedParam1->ObjectCount,
                              D3DDDI_MAX_OBJECT_SIGNALED);
    {
        NTSTATUS Status = D3dkmtValidateHandleList(unnamedParam1->ObjectHandleArray,
                                                   unnamedParam1->ObjectCount,
                                                   D3DDDI_MAX_OBJECT_SIGNALED);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    D3DKMT_CALL_CALLBACK(RxgkIntPfnSignalSynchronizationObject, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(SignalSynchronizationObject, const D3DKMT_SIGNALSYNCHRONIZATIONOBJECT)

/* ---- WDDM 1.2 additions ------------------------------------------------ */

static NTSTATUS
D3dkmtDdiEnumAdapters(_Inout_ D3DKMT_ENUMADAPTERS* unnamedParam1)
{
    NTSTATUS Status = D3dkmtValidateWddmThunk(unnamedParam1);
    if (!NT_SUCCESS(Status))
        return Status;

    return D3DKMTEnumAdapters(unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(EnumAdapters, D3DKMT_ENUMADAPTERS)

static NTSTATUS
D3dkmtDdiEnumAdapters2(_Inout_ D3DKMT_ENUMADAPTERS2* unnamedParam1)
{
    NTSTATUS Status = D3dkmtValidateWddmThunk(unnamedParam1);
    if (!NT_SUCCESS(Status))
        return Status;

    return D3DKMTEnumAdapters2(unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(EnumAdapters2, D3DKMT_ENUMADAPTERS2)

static NTSTATUS
D3dkmtDdiOpenAdapterFromLuid(_Inout_ D3DKMT_OPENADAPTERFROMLUID* unnamedParam1)
{
    NTSTATUS Status = D3dkmtValidateWddmThunk(unnamedParam1);
    if (!NT_SUCCESS(Status))
        return Status;

    return D3DKMTOpenAdapterFromLuid(unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(OpenAdapterFromLuid, D3DKMT_OPENADAPTERFROMLUID)

static NTSTATUS
D3dkmtDdiOfferAllocations(_In_ const D3DKMT_OFFERALLOCATIONS* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    {
        NTSTATUS Status = D3dkmtValidateAllocationListChoice(unnamedParam1->pResources,
                                                             unnamedParam1->HandleList,
                                                             unnamedParam1->NumAllocations);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    D3DKMT_CALL_CALLBACK(RxgkIntPfnOfferAllocations, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(OfferAllocations, const D3DKMT_OFFERALLOCATIONS)

static NTSTATUS
D3dkmtDdiReclaimAllocations(_Inout_ D3DKMT_RECLAIMALLOCATIONS* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    {
        NTSTATUS Status = D3dkmtValidateAllocationListChoice(unnamedParam1->pResources,
                                                             unnamedParam1->HandleList,
                                                             unnamedParam1->NumAllocations);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    D3DKMT_CALL_CALLBACK(RxgkIntPfnReclaimAllocations, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(ReclaimAllocations, D3DKMT_RECLAIMALLOCATIONS)

static NTSTATUS
D3dkmtDdiSetVidPnSourceOwner1(_In_ const D3DKMT_SETVIDPNSOURCEOWNER1* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->Version0.hDevice);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->Version0.pType,
                                    unnamedParam1->Version0.VidPnSourceCount);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->Version0.pVidPnSourceId,
                                    unnamedParam1->Version0.VidPnSourceCount);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnSetVidPnSourceOwner1, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(SetVidPnSourceOwner1, const D3DKMT_SETVIDPNSOURCEOWNER1)

static NTSTATUS
D3dkmtDdiWaitForVerticalBlankEvent2(_In_ const D3DKMT_WAITFORVERTICALBLANKEVENT2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    if (unnamedParam1->NumObjects > D3DKMT_MAX_WAITFORVERTICALBLANK_OBJECTS)
        return STATUS_INVALID_PARAMETER;
    D3DKMT_CALL_CALLBACK(RxgkIntPfnWaitForVerticalBlankEvent2, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(WaitForVerticalBlankEvent2, const D3DKMT_WAITFORVERTICALBLANKEVENT2)

/* ---- WDDM 2.0 additions ------------------------------------------------ */

static NTSTATUS
D3dkmtDdiMakeResident(_Inout_ D3DDDI_MAKERESIDENT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hPagingQueue);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->AllocationList,
                                    unnamedParam1->NumAllocations);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnMakeResident, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(MakeResident, D3DDDI_MAKERESIDENT)

static NTSTATUS
D3dkmtDdiEvict(_Inout_ D3DKMT_EVICT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->AllocationList,
                                    unnamedParam1->NumAllocations);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnEvict, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(Evict, D3DKMT_EVICT)

static NTSTATUS
D3dkmtDdiQueryVideoMemoryInfo(_Inout_ D3DKMT_QUERYVIDEOMEMORYINFO* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnQueryVideoMemoryInfo, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(QueryVideoMemoryInfo, D3DKMT_QUERYVIDEOMEMORYINFO)

static NTSTATUS
D3dkmtDdiCreatePagingQueue(_Inout_ D3DKMT_CREATEPAGINGQUEUE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnCreatePagingQueue, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(CreatePagingQueue, D3DKMT_CREATEPAGINGQUEUE)

static NTSTATUS
D3dkmtDdiDestroyPagingQueue(_Inout_ D3DDDI_DESTROYPAGINGQUEUE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hPagingQueue);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnDestroyPagingQueue, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(DestroyPagingQueue, D3DDDI_DESTROYPAGINGQUEUE)

static NTSTATUS
D3dkmtDdiReserveGpuVirtualAddress(_Inout_ D3DDDI_RESERVEGPUVIRTUALADDRESS* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    /* hAdapter / hPagingQueue alias the same union; both forms require it set. */
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnReserveGpuVirtualAddress, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(ReserveGpuVirtualAddress, D3DDDI_RESERVEGPUVIRTUALADDRESS)

static NTSTATUS
D3dkmtDdiMapGpuVirtualAddress(_Inout_ D3DDDI_MAPGPUVIRTUALADDRESS* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hPagingQueue);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnMapGpuVirtualAddress, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(MapGpuVirtualAddress, D3DDDI_MAPGPUVIRTUALADDRESS)

static NTSTATUS
D3dkmtDdiFreeGpuVirtualAddress(_In_ const D3DKMT_FREEGPUVIRTUALADDRESS* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hAdapter);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnFreeGpuVirtualAddress, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(FreeGpuVirtualAddress, const D3DKMT_FREEGPUVIRTUALADDRESS)

static NTSTATUS
D3dkmtDdiUpdateGpuVirtualAddress(_In_ const D3DKMT_UPDATEGPUVIRTUALADDRESS* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnUpdateGpuVirtualAddress, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(UpdateGpuVirtualAddress, const D3DKMT_UPDATEGPUVIRTUALADDRESS)

static NTSTATUS
D3dkmtDdiWaitForSynchronizationObjectFromCpu(_In_ const D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_SYNC_COUNT(unnamedParam1->ObjectCount, D3DDDI_MAX_OBJECT_WAITED_ON);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->ObjectHandleArray,
                                    unnamedParam1->ObjectCount);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->FenceValueArray,
                                    unnamedParam1->ObjectCount);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnWaitForSynchronizationObjectFromCpu, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(WaitForSynchronizationObjectFromCpu, const D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU)

static NTSTATUS
D3dkmtDdiSignalSynchronizationObjectFromCpu(_In_ const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hDevice);
    D3DKMT_REQUIRE_SYNC_COUNT(unnamedParam1->ObjectCount, D3DDDI_MAX_OBJECT_SIGNALED);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->ObjectHandleArray,
                                    unnamedParam1->ObjectCount);
    D3DKMT_REQUIRE_POINTER_OR_EMPTY(unnamedParam1->FenceValueArray,
                                    unnamedParam1->ObjectCount);
    D3DKMT_CALL_CALLBACK(RxgkIntPfnSignalSynchronizationObjectFromCpu, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(SignalSynchronizationObjectFromCpu, const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU)

/* ---- WDDM 2.x contract stubs (validate NULL; full impl pending dxgkrnl) ---- */

static NTSTATUS
D3dkmtDdiDestroyAllocation2(_In_ const struct _D3DKMT_DESTROYALLOCATION2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(DestroyAllocation2, const struct _D3DKMT_DESTROYALLOCATION2)

static NTSTATUS
D3dkmtDdiLock2(_Inout_ struct _D3DKMT_LOCK2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(Lock2, struct _D3DKMT_LOCK2)

static NTSTATUS
D3dkmtDdiUnlock2(_In_ const struct _D3DKMT_UNLOCK2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(Unlock2, const struct _D3DKMT_UNLOCK2)

static NTSTATUS
D3dkmtDdiCreateHwQueue(_Inout_ struct _D3DKMT_CREATEHWQUEUE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(CreateHwQueue, struct _D3DKMT_CREATEHWQUEUE)

static NTSTATUS
D3dkmtDdiDestroyHwQueue(_In_ const struct _D3DKMT_DESTROYHWQUEUE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(DestroyHwQueue, const struct _D3DKMT_DESTROYHWQUEUE)

static NTSTATUS
D3dkmtDdiSubmitCommandToHwQueue(_In_ const struct _D3DKMT_SUBMITCOMMANDTOHWQUEUE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(SubmitCommandToHwQueue, const struct _D3DKMT_SUBMITCOMMANDTOHWQUEUE)

static NTSTATUS
D3dkmtDdiSubmitCommand(_In_ const struct _D3DKMT_SUBMITCOMMAND* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(SubmitCommand, const struct _D3DKMT_SUBMITCOMMAND)

static NTSTATUS
D3dkmtDdiGetAllocationPriority(_In_ const struct _D3DKMT_GETALLOCATIONPRIORITY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(GetAllocationPriority, const struct _D3DKMT_GETALLOCATIONPRIORITY)

static NTSTATUS
D3dkmtDdiUpdateAllocationProperty(_Inout_ struct D3DDDI_UPDATEALLOCPROPERTY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(UpdateAllocationProperty, struct D3DDDI_UPDATEALLOCPROPERTY)

static NTSTATUS
D3dkmtDdiChangeVideoMemoryReservation(_In_ const struct _D3DKMT_CHANGEVIDEOMMEMORYRESERVATION* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(ChangeVideoMemoryReservation, const struct _D3DKMT_CHANGEVIDEOMMEMORYRESERVATION)

static NTSTATUS
D3dkmtDdiSetStablePowerState(_In_ const struct _D3DKMT_SETSTABLEPOWERSTATE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(SetStablePowerState, const struct _D3DKMT_SETSTABLEPOWERSTATE)

static NTSTATUS
D3dkmtDdiQueryClockCalibration(_Inout_ struct _D3DKMT_QUERYCLOCKCALIBRATION* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(QueryClockCalibration, struct _D3DKMT_QUERYCLOCKCALIBRATION)

static NTSTATUS
D3dkmtDdiSetContextInProcessSchedulingPriority(_In_ const struct _D3DKMT_SETCONTEXTINPROCESSSCHEDULINGPRIORITY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(SetContextInProcessSchedulingPriority, const struct _D3DKMT_SETCONTEXTINPROCESSSCHEDULINGPRIORITY)

static NTSTATUS
D3dkmtDdiGetContextInProcessSchedulingPriority(_Inout_ struct _D3DKMT_GETCONTEXTINPROCESSSCHEDULINGPRIORITY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(GetContextInProcessSchedulingPriority, struct _D3DKMT_GETCONTEXTINPROCESSSCHEDULINGPRIORITY)

static NTSTATUS
D3dkmtDdiRegisterTrimNotification(_Inout_ struct _D3DKMT_REGISTERTRIMNOTIFICATION* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(RegisterTrimNotification, struct _D3DKMT_REGISTERTRIMNOTIFICATION)

static NTSTATUS
D3dkmtDdiUnregisterTrimNotification(_Inout_ struct _D3DKMT_UNREGISTERTRIMNOTIFICATION* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(UnregisterTrimNotification, struct _D3DKMT_UNREGISTERTRIMNOTIFICATION)

static NTSTATUS
D3dkmtDdiRegisterBudgetChangeNotification(_Inout_ struct _D3DKMT_REGISTERBUDGETCHANGENOTIFICATION* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(RegisterBudgetChangeNotification, struct _D3DKMT_REGISTERBUDGETCHANGENOTIFICATION)

static NTSTATUS
D3dkmtDdiUnregisterBudgetChangeNotification(_Inout_ struct _D3DKMT_UNREGISTERBUDGETCHANGENOTIFICATION* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(UnregisterBudgetChangeNotification, struct _D3DKMT_UNREGISTERBUDGETCHANGENOTIFICATION)

static NTSTATUS
D3dkmtDdiInvalidateCache(_In_ const struct _D3DKMT_INVALIDATECACHE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(InvalidateCache, const struct _D3DKMT_INVALIDATECACHE)

static NTSTATUS
D3dkmtDdiGetSharedResourceAdapterLuid(_Inout_ struct _D3DKMT_GETSHAREDRESOURCEADAPTERLUID* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(GetSharedResourceAdapterLuid, struct _D3DKMT_GETSHAREDRESOURCEADAPTERLUID)

static NTSTATUS
D3dkmtDdiOpenResourceFromNtHandle(_Inout_ struct _D3DKMT_OPENRESOURCEFROMNTHANDLE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(OpenResourceFromNtHandle, struct _D3DKMT_OPENRESOURCEFROMNTHANDLE)

static NTSTATUS
D3dkmtDdiQueryResourceInfoFromNtHandle(_Inout_ struct _D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(QueryResourceInfoFromNtHandle, struct _D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE)

static NTSTATUS
D3dkmtDdiOpenSyncObjectFromNtHandle(_Inout_ struct _D3DKMT_OPENSYNCOBJECTFROMNTHANDLE* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(OpenSyncObjectFromNtHandle, struct _D3DKMT_OPENSYNCOBJECTFROMNTHANDLE)

static NTSTATUS
D3dkmtDdiOpenSyncObjectFromNtHandle2(_Inout_ struct _D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(OpenSyncObjectFromNtHandle2, struct _D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2)

static NTSTATUS
D3dkmtDdiOpenSyncObjectNtHandleFromName(_Inout_ struct _D3DKMT_OPENSYNCOBJECTNTHANDLEFROMNAME* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(OpenSyncObjectNtHandleFromName, struct _D3DKMT_OPENSYNCOBJECTNTHANDLEFROMNAME)

static NTSTATUS
D3dkmtDdiOpenNtHandleFromName(_Inout_ struct _D3DKMT_OPENNTHANDLEFROMNAME* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(OpenNtHandleFromName, struct _D3DKMT_OPENNTHANDLEFROMNAME)

static NTSTATUS
D3dkmtDdiCreateOutputDupl(_In_ const struct _D3DKMT_CREATE_OUTPUTDUPL* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(CreateOutputDupl, const struct _D3DKMT_CREATE_OUTPUTDUPL)

static NTSTATUS
D3dkmtDdiDestroyOutputDupl(_In_ const struct _D3DKMT_DESTROY_OUTPUTDUPL* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(DestroyOutputDupl, const struct _D3DKMT_DESTROY_OUTPUTDUPL)

static NTSTATUS
D3dkmtDdiOutputDuplGetFrameInfo(_Inout_ struct _D3DKMT_OUTPUTDUPL_GET_FRAMEINFO* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(OutputDuplGetFrameInfo, struct _D3DKMT_OUTPUTDUPL_GET_FRAMEINFO)

static NTSTATUS
D3dkmtDdiOutputDuplGetMetaData(_Inout_ struct _D3DKMT_OUTPUTDUPL_METADATA* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(OutputDuplGetMetaData, struct _D3DKMT_OUTPUTDUPL_METADATA)

static NTSTATUS
D3dkmtDdiOutputDuplGetPointerShapeData(_Inout_ struct _D3DKMT_OUTPUTDUPL_GET_POINTER_SHAPE_DATA* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(OutputDuplGetPointerShapeData, struct _D3DKMT_OUTPUTDUPL_GET_POINTER_SHAPE_DATA)

static NTSTATUS
D3dkmtDdiOutputDuplPresent(_In_ const struct _D3DKMT_OUTPUTDUPLPRESENT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(OutputDuplPresent, const struct _D3DKMT_OUTPUTDUPLPRESENT)

static NTSTATUS
D3dkmtDdiOutputDuplReleaseFrame(_In_ const struct _D3DKMT_OUTPUTDUPL_RELEASE_FRAME* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(OutputDuplReleaseFrame, const struct _D3DKMT_OUTPUTDUPL_RELEASE_FRAME)

static NTSTATUS
D3dkmtDdiPresentMultiPlaneOverlay(_In_ const struct _D3DKMT_PRESENT_MULTIPLANE_OVERLAY* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(PresentMultiPlaneOverlay, const struct _D3DKMT_PRESENT_MULTIPLANE_OVERLAY)

static NTSTATUS
D3dkmtDdiCheckMultiPlaneOverlaySupport(_Inout_ struct _D3DKMT_CHECKMULTIPLANEOVERLAYSUPPORT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(CheckMultiPlaneOverlaySupport, struct _D3DKMT_CHECKMULTIPLANEOVERLAYSUPPORT)

/* ---- WDDM 2.x extended contract stubs (v2 keyed mutex / MPO / misc) ---- */

static NTSTATUS
D3dkmtDdiEnumAdapters3(_Inout_ struct _D3DKMT_ENUMADAPTERS3* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(EnumAdapters3, struct _D3DKMT_ENUMADAPTERS3)

static NTSTATUS
D3dkmtDdiAcquireKeyedMutex2(_Inout_ struct _D3DKMT_ACQUIREKEYEDMUTEX2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(AcquireKeyedMutex2, struct _D3DKMT_ACQUIREKEYEDMUTEX2)

static NTSTATUS
D3dkmtDdiCreateKeyedMutex2(_Inout_ struct _D3DKMT_CREATEKEYEDMUTEX2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(CreateKeyedMutex2, struct _D3DKMT_CREATEKEYEDMUTEX2)

static NTSTATUS
D3dkmtDdiOpenKeyedMutex2(_Inout_ struct _D3DKMT_OPENKEYEDMUTEX2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(OpenKeyedMutex2, struct _D3DKMT_OPENKEYEDMUTEX2)

static NTSTATUS
D3dkmtDdiReleaseKeyedMutex2(_Inout_ struct _D3DKMT_RELEASEKEYEDMUTEX2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(ReleaseKeyedMutex2, struct _D3DKMT_RELEASEKEYEDMUTEX2)

static NTSTATUS
D3dkmtDdiCancelPresents(_In_ const struct _D3DKMT_CANCEL_PRESENTS* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(CancelPresents, const struct _D3DKMT_CANCEL_PRESENTS)

static NTSTATUS
D3dkmtDdiCreateContextVirtual(_Inout_ struct _D3DKMT_CREATECONTEXTVIRTUAL* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(CreateContextVirtual, struct _D3DKMT_CREATECONTEXTVIRTUAL)

static NTSTATUS
D3dkmtDdiGetDWMVerticalBlankEvent(_In_ const struct _D3DKMT_GETVERTICALBLANKEVENT* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(GetDWMVerticalBlankEvent, const struct _D3DKMT_GETVERTICALBLANKEVENT)

static NTSTATUS
D3dkmtDdiGetMultiPlaneOverlayCaps(_Inout_ struct _D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(GetMultiPlaneOverlayCaps, struct _D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS)

static NTSTATUS
D3dkmtDdiQueryVidPnExclusiveOwnership(_Inout_ struct _D3DKMT_QUERYVIDPNEXCLUSIVEOWNERSHIP* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(QueryVidPnExclusiveOwnership, struct _D3DKMT_QUERYVIDPNEXCLUSIVEOWNERSHIP)

static NTSTATUS
D3dkmtDdiSetSyncRefreshCountWaitTarget(_In_ const struct _D3DKMT_SETSYNCREFRESHCOUNTWAITTARGET* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(SetSyncRefreshCountWaitTarget, const struct _D3DKMT_SETSYNCREFRESHCOUNTWAITTARGET)

static NTSTATUS
D3dkmtDdiSetVidPnSourceOwner2(_In_ const struct _D3DKMT_SETVIDPNSOURCEOWNER2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(SetVidPnSourceOwner2, const struct _D3DKMT_SETVIDPNSOURCEOWNER2)

static NTSTATUS
D3dkmtDdiSignalSynchronizationObjectFromGpu(_In_ const struct _D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(SignalSynchronizationObjectFromGpu, const struct _D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU)

static NTSTATUS
D3dkmtDdiCheckMultiPlaneOverlaySupport2(_Inout_ struct _D3DKMT_CHECKMULTIPLANEOVERLAYSUPPORT2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(CheckMultiPlaneOverlaySupport2, struct _D3DKMT_CHECKMULTIPLANEOVERLAYSUPPORT2)

static NTSTATUS
D3dkmtDdiCheckMultiPlaneOverlaySupport3(_Inout_ struct _D3DKMT_CHECKMULTIPLANEOVERLAYSUPPORT3* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(CheckMultiPlaneOverlaySupport3, struct _D3DKMT_CHECKMULTIPLANEOVERLAYSUPPORT3)

static NTSTATUS
D3dkmtDdiPresentMultiPlaneOverlay2(_In_ const struct _D3DKMT_PRESENT_MULTIPLANE_OVERLAY2* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_CAPTURED_ENTRY(PresentMultiPlaneOverlay2, const struct _D3DKMT_PRESENT_MULTIPLANE_OVERLAY2)

static NTSTATUS
D3dkmtDdiPresentMultiPlaneOverlay3(_In_ const struct _D3DKMT_PRESENT_MULTIPLANE_OVERLAY3* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    return STATUS_NOT_IMPLEMENTED;
}

D3DKMT_UNIMPLEMENTED_ENTRY(PresentMultiPlaneOverlay3, const struct _D3DKMT_PRESENT_MULTIPLANE_OVERLAY3)

/*
 * D3DKMTShareObjects — multi-argument NT-handle sharing entry point.
 * Validate the documented argument contract (cObjects in [1,N], non-NULL
 * object list and output handle), then report the operation as unimplemented.
 */
NTSTATUS
APIENTRY
NtGdiDdDDIShareObjects(_In_ UINT cObjects,
                       _In_reads_(cObjects) const D3DKMT_HANDLE* hObjects,
                       _In_ PVOID pObjectAttributes,
                       _In_ DWORD dwDesiredAccess,
                       _Out_ HANDLE* phSharedNtHandle)
{
    UNREFERENCED_PARAMETER(pObjectAttributes);
    UNREFERENCED_PARAMETER(dwDesiredAccess);

    if (cObjects == 0 || hObjects == NULL || phSharedNtHandle == NULL)
        return STATUS_INVALID_PARAMETER;

    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS
D3dkmtDdiWaitForSynchronizationObjectFromGpu(_In_ const D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU* unnamedParam1)
{
    RETURN_STATUS_IF_NULL(unnamedParam1);
    D3DKMT_REQUIRE_HANDLE(unnamedParam1->hContext);
    D3DKMT_REQUIRE_SYNC_COUNT(unnamedParam1->ObjectCount,
                              D3DDDI_MAX_OBJECT_WAITED_ON);
    if (unnamedParam1->ObjectHandleArray == NULL)
        return STATUS_INVALID_PARAMETER;
    D3DKMT_CALL_CALLBACK(RxgkIntPfnWaitForSynchronizationObjectFromGpu, unnamedParam1);
}

D3DKMT_CAPTURED_ENTRY(WaitForSynchronizationObjectFromGpu, const struct _D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU)
