/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test driver for the security of files
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <kmt_test.h>
#include "IoSecurity.h"

#define NDEBUG
#include <debug.h>

static KMT_IRP_HANDLER TestQuerySecurity;

NTSTATUS
TestEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PCUNICODE_STRING RegistryPath,
    _Out_ PCWSTR *DeviceName,
    _Inout_ INT *Flags)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);

    *DeviceName = L"IoSecurity";
    *Flags = TESTENTRY_NO_EXCLUSIVE_DEVICE;

    return KmtRegisterIrpHandler(IRP_MJ_QUERY_SECURITY, NULL, TestQuerySecurity);
}

VOID
TestUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DriverObject);
}

static
NTSTATUS
TestQuerySecurity(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IoStack)
{
    ULONG Case = IoStack->Parameters.QuerySecurity.Length;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    BOOLEAN Pending = FALSE;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (Case < RTL_NUMBER_OF(SecurityCases))
    {
        Status = SecurityCases[Case].Status;
        Pending = SecurityCases[Case].Pending;
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = SECURITY_LENGTH;
    if (Pending)
        IoMarkIrpPending(Irp);
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Pending ? STATUS_PENDING : Status;
}
