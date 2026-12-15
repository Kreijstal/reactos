/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Kernel-Mode Test Suite - IoEnumerateDeviceObjectList
 */

#include <kmt_test.h>

/* Exported by ntoskrnl but not by every import library kmtest_drv links
 * with (i386, NT 5.2, MSVC), so they are resolved at run time */
typedef NTSTATUS (NTAPI *PFN_IO_CREATE_DRIVER)(PUNICODE_STRING, PDRIVER_INITIALIZE);
typedef VOID (NTAPI *PFN_IO_DELETE_DRIVER)(PDRIVER_OBJECT);

static PFN_IO_CREATE_DRIVER pIoCreateDriver;
static PFN_IO_DELETE_DRIVER pIoDeleteDriver;

static PDRIVER_OBJECT TestDriverObject;
static PDEVICE_OBJECT TestDeviceObject;
static BOOLEAN CreateDevice;

static
NTSTATUS
NTAPI
TestDriverInit(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);

    TestDriverObject = DriverObject;
    ObReferenceObject(DriverObject);

    if (!CreateDevice)
        return STATUS_SUCCESS;

    return IoCreateDevice(DriverObject, 0, NULL, FILE_DEVICE_UNKNOWN, 0, FALSE, &TestDeviceObject);
}

static
VOID
TestDriver(
    _In_ BOOLEAN WithDevice)
{
    UNICODE_STRING Name;
    PDEVICE_OBJECT Devices[2];
    ULONG Count;
    NTSTATUS Status;

    TestDriverObject = NULL;
    TestDeviceObject = NULL;
    CreateDevice = WithDevice;

    /* One name per driver, the name of a deleted driver can live on with its references */
    if (WithDevice)
        RtlInitUnicodeString(&Name, L"\\Driver\\KmtestEnumOneDevice");
    else
        RtlInitUnicodeString(&Name, L"\\Driver\\KmtestEnumNoDevice");

    Status = pIoCreateDriver(&Name, TestDriverInit);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status) || TestDriverObject == NULL)
        return;

    /* Counting only */
    Count = 0xdeadbeef;
    Status = IoEnumerateDeviceObjectList(TestDriverObject, NULL, 0, &Count);
    ok_eq_hex(Status, WithDevice ? STATUS_BUFFER_TOO_SMALL : STATUS_SUCCESS);
    ok_eq_ulong(Count, WithDevice ? 1UL : 0UL);

    /* With room for every device */
    Count = 0xdeadbeef;
    RtlFillMemory(Devices, sizeof(Devices), 0x55);
    Status = IoEnumerateDeviceObjectList(TestDriverObject, Devices, sizeof(Devices), &Count);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Count, WithDevice ? 1UL : 0UL);
    if (WithDevice && NT_SUCCESS(Status) && Count == 1)
    {
        ok_eq_pointer(Devices[0], TestDeviceObject);
        ObDereferenceObject(Devices[0]);
    }

    if (TestDeviceObject != NULL)
        IoDeleteDevice(TestDeviceObject);

    pIoDeleteDriver(TestDriverObject);
    ObDereferenceObject(TestDriverObject);
}

START_TEST(IoEnumerateDevices)
{
    pIoCreateDriver = (PFN_IO_CREATE_DRIVER)KmtGetSystemRoutineAddress(L"IoCreateDriver");
    pIoDeleteDriver = (PFN_IO_DELETE_DRIVER)KmtGetSystemRoutineAddress(L"IoDeleteDriver");
    if (skip(pIoCreateDriver != NULL && pIoDeleteDriver != NULL,
             "IoCreateDriver or IoDeleteDriver is not exported\n"))
    {
        return;
    }

    /* A driver with no device object has an empty list, not a fault */
    TestDriver(FALSE);
    TestDriver(TRUE);
}
