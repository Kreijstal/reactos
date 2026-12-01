/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Each system button device reports the events of its own buttons
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * IOCTL_GET_SYS_BUTTON_EVENT waits for an event of the button device it is
 * sent to: a lid switch completes the requests of the lid device with
 * SYS_BUTTON_LID, while a request on the power button device stays pending
 * until the power button is pressed or the request is cancelled.
 *
 * This test needs a QEMU guest with a test SSDT (rostests kmtests
 * ntos_po/PoSysButtonEvent.asl, given to QEMU with -acpitable): its lid
 * device has a method TNFY that makes the lid notify a change. Without the
 * table the test is skipped.
 */

#include <kmt_test.h>
#include <poclass.h>
#include <acpiioct.h>

static const GUID TestGuidDeviceLid =
    { 0x4AFA3D52L, 0x74A7, 0x11d0, { 0xbe, 0x5e, 0x00, 0xA0, 0xC9, 0x06, 0x28, 0x57 } };
static const GUID TestGuidDeviceSysButton =
    { 0x4AFA3D53L, 0x74A7, 0x11d0, { 0xbe, 0x5e, 0x00, 0xA0, 0xC9, 0x06, 0x28, 0x57 } };

#define WAIT_EVENT_SECONDS      10
#define WAIT_PENDING_MS         1000

typedef struct _BUTTON_REQUEST
{
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    ULONG Button;
    PIRP Irp;
} BUTTON_REQUEST, *PBUTTON_REQUEST;

static
NTSTATUS
SendIoctl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG IoControlCode,
    _In_reads_bytes_opt_(InputLength) PVOID Input,
    _In_ ULONG InputLength,
    _Out_writes_bytes_opt_(OutputLength) PVOID Output,
    _In_ ULONG OutputLength)
{
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    PIRP Irp;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(IoControlCode, DeviceObject,
                                        Input, InputLength, Output, OutputLength,
                                        FALSE, &Event, &IoStatus);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = IoCallDriver(DeviceObject, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }
    return Status;
}

/* The first device of the interface class that reports one of the Buttons */
static
PDEVICE_OBJECT
OpenButtonDevice(
    _In_ const GUID *InterfaceClass,
    _In_ ULONG Buttons,
    _Out_ PFILE_OBJECT *FileObject)
{
    PWSTR SymbolicLinkList, Link;
    UNICODE_STRING LinkName;
    PDEVICE_OBJECT DeviceObject;
    PFILE_OBJECT File;
    ULONG Caps;
    NTSTATUS Status;

    *FileObject = NULL;

    Status = IoGetDeviceInterfaces(InterfaceClass, NULL, 0, &SymbolicLinkList);
    if (!NT_SUCCESS(Status))
        return NULL;

    for (Link = SymbolicLinkList; *Link; Link += wcslen(Link) + 1)
    {
        RtlInitUnicodeString(&LinkName, Link);
        Status = IoGetDeviceObjectPointer(&LinkName, FILE_READ_DATA, &File, &DeviceObject);
        if (!NT_SUCCESS(Status))
            continue;

        Caps = 0;
        Status = SendIoctl(DeviceObject, IOCTL_GET_SYS_BUTTON_CAPS, NULL, 0, &Caps, sizeof(Caps));
        if (NT_SUCCESS(Status) && (Caps & Buttons))
        {
            trace("%wZ: buttons 0x%lx\n", &LinkName, Caps);
            ExFreePool(SymbolicLinkList);
            *FileObject = File;
            return DeviceObject;
        }

        ObDereferenceObject(File);
    }

    ExFreePool(SymbolicLinkList);
    return NULL;
}

static
PBUTTON_REQUEST
SendButtonRequest(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Out_ PNTSTATUS Status)
{
    PBUTTON_REQUEST Request;

    Request = ExAllocatePoolZero(NonPagedPool, sizeof(*Request), 'tBmK');
    if (!Request)
    {
        *Status = STATUS_INSUFFICIENT_RESOURCES;
        return NULL;
    }

    KeInitializeEvent(&Request->Event, NotificationEvent, FALSE);
    Request->Button = 0xDEADBEEF;
    Request->Irp = IoBuildDeviceIoControlRequest(IOCTL_GET_SYS_BUTTON_EVENT, DeviceObject,
                                                 NULL, 0, &Request->Button, sizeof(Request->Button),
                                                 FALSE, &Request->Event, &Request->IoStatus);
    if (!Request->Irp)
    {
        ExFreePoolWithTag(Request, 'tBmK');
        *Status = STATUS_INSUFFICIENT_RESOURCES;
        return NULL;
    }

    *Status = IoCallDriver(DeviceObject, Request->Irp);
    return Request;
}

static
NTSTATUS
WaitButtonRequest(
    _In_ PBUTTON_REQUEST Request,
    _In_ LONGLONG Timeout100ns)
{
    LARGE_INTEGER Timeout;

    Timeout.QuadPart = -Timeout100ns;
    return KeWaitForSingleObject(&Request->Event, Executive, KernelMode, FALSE, &Timeout);
}

/* Cancels a request that is still pending and returns its final status; the
 * request is freed only once it completed, a request that never does is leaked */
static
NTSTATUS
FinishButtonRequest(
    _In_ PBUTTON_REQUEST Request,
    _In_ PCSTR Name)
{
    KIRQL OldIrql;
    NTSTATUS Status, IrpStatus = STATUS_PENDING;

    /* At APC_LEVEL the I/O manager cannot free the IRP under IoCancelIrp */
    KeRaiseIrql(APC_LEVEL, &OldIrql);
    if (!KeReadStateEvent(&Request->Event))
        IoCancelIrp(Request->Irp);
    KeLowerIrql(OldIrql);

    Status = WaitButtonRequest(Request, WAIT_EVENT_SECONDS * 10000000LL);
    ok(Status == STATUS_SUCCESS, "%s request did not complete after its cancellation\n", Name);
    if (Status == STATUS_SUCCESS)
    {
        IrpStatus = Request->IoStatus.Status;
        ExFreePoolWithTag(Request, 'tBmK');
    }
    return IrpStatus;
}

START_TEST(PoSysButtonEvent)
{
    PDEVICE_OBJECT LidDevice, PowerDevice;
    PFILE_OBJECT LidFile, PowerFile;
    PBUTTON_REQUEST LidRequest = NULL, PowerRequest = NULL;
    ACPI_EVAL_INPUT_BUFFER Input;
    NTSTATUS Status;

    LidDevice = OpenButtonDevice(&TestGuidDeviceLid, SYS_BUTTON_LID, &LidFile);
    if (skip(LidDevice != NULL, "No lid device\n"))
        return;

    PowerDevice = OpenButtonDevice(&TestGuidDeviceSysButton, SYS_BUTTON_POWER, &PowerFile);
    if (skip(PowerDevice != NULL, "No power button device\n"))
    {
        ObDereferenceObject(LidFile);
        return;
    }

    /* A request on each device */
    PowerRequest = SendButtonRequest(PowerDevice, &Status);
    ok_eq_hex(Status, STATUS_PENDING);
    LidRequest = SendButtonRequest(LidDevice, &Status);
    ok_eq_hex(Status, STATUS_PENDING);
    if (!PowerRequest || !LidRequest)
        goto Cleanup;

    /* The lid notifies a change */
    RtlZeroMemory(&Input, sizeof(Input));
    Input.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    RtlCopyMemory(Input.MethodName, "TNFY", sizeof(Input.MethodName));
    Status = SendIoctl(LidDevice, IOCTL_ACPI_EVAL_METHOD, &Input, sizeof(Input), NULL, 0);
    if (skip(NT_SUCCESS(Status), "The lid has no TNFY method (0x%lx): no test SSDT\n", Status))
        goto Cleanup;

    /* The lid request completes with the lid event */
    Status = WaitButtonRequest(LidRequest, WAIT_EVENT_SECONDS * 10000000LL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (Status == STATUS_SUCCESS)
    {
        ok_eq_hex(LidRequest->IoStatus.Status, STATUS_SUCCESS);
        ok_eq_ulongptr(LidRequest->IoStatus.Information, sizeof(ULONG));
        ok_eq_hex(LidRequest->Button, SYS_BUTTON_LID);
    }

    /* The power button request is not completed with it */
    Status = WaitButtonRequest(PowerRequest, WAIT_PENDING_MS * 10000LL);
    ok(Status == STATUS_TIMEOUT,
       "Power button request completed by the lid: status 0x%lx, button 0x%lx\n",
       PowerRequest->IoStatus.Status, PowerRequest->Button);

    /* ... until it is cancelled */
    if (Status == STATUS_TIMEOUT)
    {
        Status = FinishButtonRequest(PowerRequest, "Power button");
        ok_eq_hex(Status, STATUS_CANCELLED);
        PowerRequest = NULL;
    }

Cleanup:
    if (PowerRequest)
        FinishButtonRequest(PowerRequest, "Power button");
    if (LidRequest)
        FinishButtonRequest(LidRequest, "Lid");
    ObDereferenceObject(PowerFile);
    ObDereferenceObject(LidFile);
}
