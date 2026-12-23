/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test the locks in the device header of ks.sys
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

    return STATUS_SUCCESS;
}

VOID
TestUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();
}
