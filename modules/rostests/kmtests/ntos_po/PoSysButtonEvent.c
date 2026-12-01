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
 * table the test is skipped, and so are PoSleepButtonDevice and
 * PoLidDisplayState below, which use the table too.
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

static
NTSTATUS
EvalMethod(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PCSTR Method)
{
    ACPI_EVAL_INPUT_BUFFER Input;

    RtlZeroMemory(&Input, sizeof(Input));
    Input.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    RtlCopyMemory(Input.MethodName, Method, sizeof(Input.MethodName));
    return SendIoctl(DeviceObject, IOCTL_ACPI_EVAL_METHOD, &Input, sizeof(Input), NULL, 0);
}

/* The device of the interface class that is a device of the test SSDT (has TSTD) */
static
PDEVICE_OBJECT
OpenTestDevice(
    _In_ const GUID *InterfaceClass,
    _Out_ PFILE_OBJECT *FileObject)
{
    PWSTR SymbolicLinkList, Link;
    UNICODE_STRING LinkName;
    PDEVICE_OBJECT DeviceObject;
    PFILE_OBJECT File;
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

        if (NT_SUCCESS(EvalMethod(DeviceObject, "TSTD")))
        {
            ExFreePool(SymbolicLinkList);
            *FileObject = File;
            return DeviceObject;
        }

        ObDereferenceObject(File);
    }

    ExFreePool(SymbolicLinkList);
    return NULL;
}

/* The SYS_BUTTON_* capabilities of every sys button device but Except, ORed */
static
ULONG
OtherSysButtonCaps(
    _In_opt_ PDEVICE_OBJECT Except)
{
    PWSTR SymbolicLinkList, Link;
    UNICODE_STRING LinkName;
    PDEVICE_OBJECT DeviceObject;
    PFILE_OBJECT File;
    ULONG Caps, AllCaps = 0;
    NTSTATUS Status;

    Status = IoGetDeviceInterfaces(&TestGuidDeviceSysButton, NULL, 0, &SymbolicLinkList);
    if (!NT_SUCCESS(Status))
        return 0;

    for (Link = SymbolicLinkList; *Link; Link += wcslen(Link) + 1)
    {
        RtlInitUnicodeString(&LinkName, Link);
        Status = IoGetDeviceObjectPointer(&LinkName, FILE_READ_DATA, &File, &DeviceObject);
        if (!NT_SUCCESS(Status))
            continue;

        Caps = 0;
        if (DeviceObject != Except &&
            NT_SUCCESS(SendIoctl(DeviceObject, IOCTL_GET_SYS_BUTTON_CAPS, NULL, 0, &Caps, sizeof(Caps))))
        {
            trace("%wZ: buttons 0x%lx\n", &LinkName, Caps);
            AllCaps |= Caps;
        }

        ObDereferenceObject(File);
    }

    ExFreePool(SymbolicLinkList);
    return AllCaps;
}

/*
 * A fixed sleep button exists only when the FADT says so (its SLEEP_BUTTON
 * flag clear); QEMU's FADT says there is none. The control-method sleep
 * button of the test SSDT (PNP0C0E) is then the sleep button: it is a
 * GUID_DEVICE_SYS_BUTTON device reporting SYS_BUTTON_SLEEP, no other device
 * reports one, and a press completes its requests.
 */
START_TEST(PoSleepButtonDevice)
{
    PDEVICE_OBJECT LidDevice, SleepDevice;
    PFILE_OBJECT LidFile, SleepFile;
    PBUTTON_REQUEST Request;
    ULONG Caps;
    NTSTATUS Status;

    /* The lid of the test SSDT says whether the table is there */
    LidDevice = OpenTestDevice(&TestGuidDeviceLid, &LidFile);
    if (skip(LidDevice != NULL, "No lid device with TSTD: no test SSDT\n"))
        return;
    ObDereferenceObject(LidFile);

    SleepDevice = OpenTestDevice(&TestGuidDeviceSysButton, &SleepFile);
    ok(SleepDevice != NULL, "The control-method sleep button is not a sys button device\n");
    if (!SleepDevice)
    {
        trace("The sys button devices report 0x%lx\n", OtherSysButtonCaps(NULL));
        return;
    }

    Caps = 0;
    Status = SendIoctl(SleepDevice, IOCTL_GET_SYS_BUTTON_CAPS, NULL, 0, &Caps, sizeof(Caps));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_hex(Caps, SYS_BUTTON_SLEEP);

    Caps = OtherSysButtonCaps(SleepDevice);
    ok(!(Caps & SYS_BUTTON_SLEEP), "Another device reports a sleep button: 0x%lx\n", Caps);

    /* A press of the sleep button */
    Request = SendButtonRequest(SleepDevice, &Status);
    ok_eq_hex(Status, STATUS_PENDING);
    if (Request)
    {
        Status = EvalMethod(SleepDevice, "TNFY");
        ok_eq_hex(Status, STATUS_SUCCESS);

        Status = WaitButtonRequest(Request, WAIT_EVENT_SECONDS * 10000000LL);
        ok(Status == STATUS_SUCCESS, "The sleep button request did not complete\n");
        if (Status == STATUS_SUCCESS)
        {
            ok_eq_hex(Request->IoStatus.Status, STATUS_SUCCESS);
            ok_eq_hex(Request->Button, SYS_BUTTON_SLEEP);
        }
        FinishButtonRequest(Request, "Sleep button");
    }

    ObDereferenceObject(SleepFile);
}

/* Resolved at run time like in PoPowerSettingCallback, so the test calls the
 * ntoskrnl export on every NTDDI configuration */
typedef NTSTATUS
(NTAPI *PFN_SETTING_CALLBACK)(
    _In_ LPCGUID SettingGuid,
    _In_ PVOID Value,
    _In_ ULONG ValueLength,
    _Inout_opt_ PVOID Context);

typedef NTSTATUS
(NTAPI *PFN_REGISTER_SETTING)(
    _In_opt_ PDEVICE_OBJECT DeviceObject,
    _In_ LPCGUID SettingGuid,
    _In_ PFN_SETTING_CALLBACK Callback,
    _In_opt_ PVOID Context,
    _Outptr_opt_ PVOID *Handle);

typedef NTSTATUS
(NTAPI *PFN_UNREGISTER_SETTING)(
    _Inout_ PVOID Handle);

static const GUID TestGuidLidSwitch =
    { 0xba3e0f4d, 0xb817, 0x4094, { 0xa2, 0xd1, 0xd5, 0x63, 0x79, 0xe6, 0xa0, 0xf3 } };
static const GUID TestGuidConsoleDisplay =
    { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };
static const GUID TestGuidMonitorPowerOn =
    { 0x02731015, 0x4510, 0x4526, { 0x99, 0xe6, 0xe5, 0xa1, 0x7e, 0xbd, 0x1a, 0xea } };

typedef struct _SETTING_CONTEXT
{
    KEVENT Event;
    volatile LONG Calls;
    volatile ULONG Value;
} SETTING_CONTEXT, *PSETTING_CONTEXT;

static
NTSTATUS
NTAPI
SettingCallback(
    _In_ LPCGUID SettingGuid,
    _In_reads_bytes_(ValueLength) PVOID Value,
    _In_ ULONG ValueLength,
    _Inout_opt_ PVOID Context)
{
    PSETTING_CONTEXT Setting = Context;

    UNREFERENCED_PARAMETER(SettingGuid);

    if (Value && ValueLength == sizeof(ULONG))
        Setting->Value = *(PULONG)Value;
    else
        Setting->Value = 0xBADBAD;
    InterlockedIncrement(&Setting->Calls);
    KeSetEvent(&Setting->Event, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

/* Waits until the setting was reported with Expected (at most 10 s) */
static
BOOLEAN
WaitSettingValue(
    _In_ PSETTING_CONTEXT Setting,
    _In_ ULONG Expected)
{
    LARGE_INTEGER Timeout;
    ULONG Tries;

    Timeout.QuadPart = -100LL * 10000;
    for (Tries = 0; Tries < WAIT_EVENT_SECONDS * 10; Tries++)
    {
        if (Setting->Calls && Setting->Value == Expected)
            return TRUE;
        KeWaitForSingleObject(&Setting->Event, Executive, KernelMode, FALSE, &Timeout);
    }
    return Setting->Calls && Setting->Value == Expected;
}

/*
 * The console display follows the lid when its panel is the only display:
 * closing the lid turns it off (GUID_CONSOLE_DISPLAY_STATE PowerMonitorOff,
 * GUID_MONITOR_POWER_ON 0), opening it turns it on again. The lid of the test
 * SSDT closes with TCLS and opens with TOPN.
 */
START_TEST(PoLidDisplayState)
{
    static const struct
    {
        LPCGUID Guid;
        PCSTR Name;
        ULONG Open;
        ULONG Closed;
    } Settings[] =
    {
        { &TestGuidLidSwitch,      "lid switch",            1,              0 },
        { &TestGuidConsoleDisplay, "console display state", PowerMonitorOn, PowerMonitorOff },
        { &TestGuidMonitorPowerOn, "monitor power",         1,              0 },
    };
    SETTING_CONTEXT Context[RTL_NUMBER_OF(Settings)];
    PVOID Handle[RTL_NUMBER_OF(Settings)];
    PFN_REGISTER_SETTING pPoRegisterPowerSettingCallback;
    PFN_UNREGISTER_SETTING pPoUnregisterPowerSettingCallback;
    UNICODE_STRING Name;
    PDEVICE_OBJECT LidDevice;
    PFILE_OBJECT LidFile;
    BOOLEAN Closed = FALSE;
    NTSTATUS Status;
    ULONG i;

    RtlInitUnicodeString(&Name, L"PoRegisterPowerSettingCallback");
    pPoRegisterPowerSettingCallback = (PFN_REGISTER_SETTING)MmGetSystemRoutineAddress(&Name);
    RtlInitUnicodeString(&Name, L"PoUnregisterPowerSettingCallback");
    pPoUnregisterPowerSettingCallback = (PFN_UNREGISTER_SETTING)MmGetSystemRoutineAddress(&Name);
    if (skip(pPoRegisterPowerSettingCallback && pPoUnregisterPowerSettingCallback,
             "PoRegisterPowerSettingCallback is not exported\n"))
        return;

    LidDevice = OpenTestDevice(&TestGuidDeviceLid, &LidFile);
    if (skip(LidDevice != NULL, "No lid device with TSTD: no test SSDT\n"))
        return;

    RtlZeroMemory(Handle, sizeof(Handle));
    for (i = 0; i < RTL_NUMBER_OF(Settings); i++)
    {
        KeInitializeEvent(&Context[i].Event, SynchronizationEvent, FALSE);
        Context[i].Calls = 0;
        Context[i].Value = 0xDEADBEEF;
        Status = pPoRegisterPowerSettingCallback(NULL, Settings[i].Guid, SettingCallback,
                                                 &Context[i], &Handle[i]);
        ok(Status == STATUS_SUCCESS, "Registering for the %s failed: 0x%lx\n", Settings[i].Name, Status);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
    }

    /* The lid is open: the display is on */
    for (i = 0; i < RTL_NUMBER_OF(Settings); i++)
    {
        ok(WaitSettingValue(&Context[i], Settings[i].Open),
           "Lid open: %s %lu (%ld calls), expected %lu\n",
           Settings[i].Name, Context[i].Value, Context[i].Calls, Settings[i].Open);
    }

    /* Closing the lid turns the display off */
    Status = EvalMethod(LidDevice, "TCLS");
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Closed = TRUE;
    for (i = 0; i < RTL_NUMBER_OF(Settings); i++)
    {
        ok(WaitSettingValue(&Context[i], Settings[i].Closed),
           "Lid closed: %s %lu (%ld calls), expected %lu\n",
           Settings[i].Name, Context[i].Value, Context[i].Calls, Settings[i].Closed);
    }

    /* Opening it turns the display on again */
    Status = EvalMethod(LidDevice, "TOPN");
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Closed = FALSE;
    for (i = 0; i < RTL_NUMBER_OF(Settings); i++)
    {
        ok(WaitSettingValue(&Context[i], Settings[i].Open),
           "Lid open again: %s %lu (%ld calls), expected %lu\n",
           Settings[i].Name, Context[i].Value, Context[i].Calls, Settings[i].Open);
    }

Cleanup:
    if (Closed)
        EvalMethod(LidDevice, "TOPN");
    for (i = 0; i < RTL_NUMBER_OF(Settings); i++)
    {
        if (Handle[i])
            pPoUnregisterPowerSettingCallback(Handle[i]);
    }
    ObDereferenceObject(LidFile);
}
