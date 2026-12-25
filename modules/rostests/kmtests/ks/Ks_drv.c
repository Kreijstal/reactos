/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test the device header and the irp queues of ks.sys
 * COPYRIGHT:   Copyright 2026 The ReactOS Project
 */

#include <kmt_test.h>
#include <windef.h>
#include <ks.h>
#include "KsTest.h"

typedef struct _LOCK_CONTEXT
{
    KSDEVICE_HEADER Header;
    volatile LONG Acquired;
} LOCK_CONTEXT, *PLOCK_CONTEXT;

static KMT_MESSAGE_HANDLER TestDeviceHeader;
static KMT_MESSAGE_HANDLER TestCancelableQueue;
KMT_MESSAGE_HANDLER TestPinClose;
KMT_MESSAGE_HANDLER TestPinRemoval;
KMT_MESSAGE_HANDLER TestPinCreate;
KMT_MESSAGE_HANDLER TestPinObjects;
KMT_MESSAGE_HANDLER TestPropertySize;
KMT_MESSAGE_HANDLER TestStreamPointers;
KMT_MESSAGE_HANDLER TestFilterDevice;
KMT_MESSAGE_HANDLER TestRequestDevice;

static
VOID
NTAPI
ExclusiveThread(
    _In_ PVOID Parameter)
{
    PLOCK_CONTEXT Context = Parameter;

    KsAcquireDeviceSecurityLock(Context->Header, TRUE);
    InterlockedExchange(&Context->Acquired, 1);
    KsReleaseDeviceSecurityLock(Context->Header);
}

static
NTSTATUS
TestDeviceHeader(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG ControlCode,
    _In_opt_ PVOID Buffer,
    _In_ SIZE_T InLength,
    _Inout_ PSIZE_T OutLength)
{
    NTSTATUS Status;
    KSDEVICE_HEADER Header = NULL;
    LOCK_CONTEXT Context;
    LARGE_INTEGER Delay;
    PKTHREAD Thread;

    Status = KsAllocateDeviceHeader(&Header, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status) && Header != NULL, "No device header\n"))
        return STATUS_SUCCESS;

    /* The scheduler touches the wait blocks of its locks at DISPATCH_LEVEL */
    ok(MmIsNonPagedSystemAddressValid(Header), "The device header is pageable\n");

    /* Two readers, and a writer that has to wait for them */
    KsAcquireDeviceSecurityLock(Header, FALSE);
    KsAcquireDeviceSecurityLock(Header, FALSE);

    Context.Header = Header;
    Context.Acquired = 0;
    Thread = KmtStartThread(ExclusiveThread, &Context);

    Delay.QuadPart = -100 * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    ok_eq_long(Context.Acquired, 0);

    KsReleaseDeviceSecurityLock(Header);
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    ok_eq_long(Context.Acquired, 0);

    KsReleaseDeviceSecurityLock(Header);
    KmtFinishThread(Thread, NULL);
    ok_eq_long(Context.Acquired, 1);

    KsFreeDeviceHeader(Header);

    return STATUS_SUCCESS;
}

static
NTSTATUS
TestCancelableQueue(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG ControlCode,
    _In_opt_ PVOID Buffer,
    _In_ SIZE_T InLength,
    _Inout_ PSIZE_T OutLength)
{
    LIST_ENTRY Queue;
    KSPIN_LOCK Lock;
    PDRIVER_CANCEL CancelRoutine;
    PIRP Irps[4], Irp;
    ULONG i;

    InitializeListHead(&Queue);
    KeInitializeSpinLock(&Lock);

    RtlZeroMemory(Irps, sizeof(Irps));
    for (i = 0; i < RTL_NUMBER_OF(Irps); i++)
    {
        Irps[i] = IoAllocateIrp(1, FALSE);
        if (skip(Irps[i] != NULL, "Out of memory\n"))
            goto Exit;
        IoSetNextIrpStackLocation(Irps[i]);
        IoGetCurrentIrpStackLocation(Irps[i])->MajorFunction = IRP_MJ_DEVICE_CONTROL;
        IoGetCurrentIrpStackLocation(Irps[i])->DeviceObject = DeviceObject;
        KsAddIrpToCancelableQueue(&Queue, &Lock, Irps[i], KsListEntryTail, NULL);
    }

    /* What IoCancelIrp does before it calls the cancel routine, which then
     * waits for the lock of the queue: this one is not ours to take */
    Irps[0]->Cancel = TRUE;
    CancelRoutine = IoSetCancelRoutine(Irps[0], NULL);
    ok(CancelRoutine != NULL, "No cancel routine\n");

    Irp = KsRemoveIrpFromCancelableQueue(&Queue, &Lock, KsListEntryHead, KsAcquireAndRemoveOnlySingleItem);
    ok_eq_pointer(Irp, NULL);

    /* One irp at a time */
    Irp = KsRemoveIrpFromCancelableQueue(&Queue, &Lock, KsListEntryHead, KsAcquireAndRemove);
    ok_eq_pointer(Irp, Irps[1]);
    ok(!IsListEmpty(&Queue) && Queue.Blink == &Irps[3]->Tail.Overlay.ListEntry, "The other irps are gone\n");

    /* An acquired irp stays in the queue */
    Irp = KsRemoveIrpFromCancelableQueue(&Queue, &Lock, KsListEntryTail, KsAcquireOnly);
    ok_eq_pointer(Irp, Irps[3]);
    ok(Queue.Blink == &Irps[3]->Tail.Overlay.ListEntry, "The irp was removed\n");

    Irp = KsRemoveIrpFromCancelableQueue(&Queue, &Lock, KsListEntryTail, KsAcquireAndRemove);
    ok_eq_pointer(Irp, Irps[2]);
    Irp = KsRemoveIrpFromCancelableQueue(&Queue, &Lock, KsListEntryTail, KsAcquireAndRemove);
    ok_eq_pointer(Irp, NULL);

    /* The canceled one and the acquired one are left */
    ok_eq_pointer(Queue.Flink, &Irps[0]->Tail.Overlay.ListEntry);
    ok_eq_pointer(Queue.Blink, &Irps[3]->Tail.Overlay.ListEntry);

Exit:
    for (i = 0; i < RTL_NUMBER_OF(Irps); i++)
    {
        if (Irps[i])
        {
            IoSetCancelRoutine(Irps[i], NULL);
            IoFreeIrp(Irps[i]);
        }
    }

    return STATUS_SUCCESS;
}

NTSTATUS
TestEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PCUNICODE_STRING RegistryPath,
    _Out_ PCWSTR *DeviceName,
    _Inout_ INT *Flags)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(RegistryPath);

    *DeviceName = L"Ks";
    *Flags = TESTENTRY_NO_EXCLUSIVE_DEVICE;

    KmtRegisterMessageHandler(IOCTL_TEST_DEVICE_HEADER, NULL, TestDeviceHeader);
    KmtRegisterMessageHandler(IOCTL_TEST_CANCELABLE_QUEUE, NULL, TestCancelableQueue);
    KmtRegisterMessageHandler(IOCTL_TEST_PIN_CLOSE, NULL, TestPinClose);
    KmtRegisterMessageHandler(IOCTL_TEST_PIN_NO_DISPATCH, NULL, TestPinClose);
    KmtRegisterMessageHandler(IOCTL_TEST_PIN_CREATE, NULL, TestPinCreate);
    KmtRegisterMessageHandler(IOCTL_TEST_PIN_OBJECTS, NULL, TestPinObjects);
    KmtRegisterMessageHandler(IOCTL_TEST_PROPERTY_SIZE, NULL, TestPropertySize);
    KmtRegisterMessageHandler(IOCTL_TEST_STREAM_POINTERS, NULL, TestStreamPointers);
    KmtRegisterMessageHandler(IOCTL_TEST_PIN_REMOVAL, NULL, TestPinRemoval);
    KmtRegisterMessageHandler(IOCTL_TEST_REQUEST_DEVICE, NULL, TestRequestDevice);
    KmtRegisterMessageHandler(IOCTL_TEST_FILTER_DEVICE, NULL, TestFilterDevice);

    return STATUS_SUCCESS;
}

VOID
TestUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();
}
