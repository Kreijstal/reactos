/*
 * PROJECT: ReactOS i8042 port driver
 * LICENSE: GPL-2.0-or-later
 * PURPOSE: Touchpad preferences and read-only information for Mouse Properties
 */

#include "i8042prt.h"

static NTSTATUS NTAPI
ReadScrollValue(
    PWSTR Name,
    ULONG Type,
    PVOID Data,
    ULONG Length,
    PVOID Context,
    PVOID EntryContext)
{
    ULONG Options, Speed;

    UNREFERENCED_PARAMETER(Name);
    UNREFERENCED_PARAMETER(EntryContext);

    if (Type == REG_DWORD && Length == sizeof(ULONG))
    {
        RtlCopyMemory(&Options, Data, sizeof(Options));
        Speed = Options >> TOUCHPAD_SPEED_SHIFT;
        if (Speed >= TOUCHPAD_SPEED_MIN && Speed <= TOUCHPAD_SPEED_MAX)
            *(PULONG)Context = Options;
    }
    return STATUS_SUCCESS;
}

ULONG
ElantechReadOptions(VOID)
{
    ULONG Options = TOUCHPAD_DEFAULT;
    RTL_QUERY_REGISTRY_TABLE Query[2] = {0};

    PAGED_CODE();
    Query[0].Name = TOUCHPAD_SCROLL_VALUE;
    Query[0].QueryRoutine = ReadScrollValue;
    RtlQueryRegistryValues(RTL_REGISTRY_SERVICES | RTL_REGISTRY_OPTIONAL,
                           TOUCHPAD_PARAMETERS, Query, &Options, NULL);
    return Options;
}

NTSTATUS NTAPI
ElantechDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PI8042_MOUSE_EXTENSION Mouse = DeviceObject->DeviceExtension;
    PPORT_DEVICE_EXTENSION Port = Mouse->Common.PortDeviceExtension;
    PELANTECH_EXTENSION Pad = &Mouse->ElantechData;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG Code = Stack->Parameters.DeviceIoControl.IoControlCode;
    TOUCHPAD_INFO Info = {0};
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;
    KIRQL Irql;
    ULONG Options = 0;

    Irp->IoStatus.Information = 0;
    if (Code != IOCTL_MOUSE_QUERY_TOUCHPAD && Code != IOCTL_MOUSE_RELOAD_TOUCHPAD)
        goto Done;

    if (!(Port->Flags & MOUSE_INITIALIZED) || !Port->HighestDIRQLInterrupt)
    {
        Status = STATUS_DEVICE_NOT_READY;
        goto Done;
    }

    if (Code == IOCTL_MOUSE_RELOAD_TOUCHPAD)
    {
        /* Only the protected registry key can set preferences. Never take
         * a user-provided address, byte stream or hardware command. */
        if (KeGetCurrentIrql() != PASSIVE_LEVEL)
            goto Done;
        Options = ElantechReadOptions();
    }
    else if (Stack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(Info))
    {
        Status = STATUS_BUFFER_TOO_SMALL;
        goto Done;
    }

    Irql = KeAcquireInterruptSpinLock(Port->HighestDIRQLInterrupt);
    if (Mouse->MouseType == Elantech)
    {
        if (Code == IOCTL_MOUSE_RELOAD_TOUCHPAD && Port->Settings.TouchpadScroll != Options)
        {
            Port->Settings.TouchpadScroll = Options;
            Pad->EdgeScroll = FALSE;
            Pad->ScrollAccum = Pad->LastStep = Pad->Fling = 0;
            Pad->FlingDue = 0;
        }
        Info.HardwareVersion = Pad->HwVersion;
        Info.FirmwareVersion = Pad->FwVersion;
        Info.EdgeStart = Pad->EdgeStart;
        Info.TwoFingerReports = Pad->TwoFingerReports;
        Info.WheelReports = Pad->WheelReports;
        Status = STATUS_SUCCESS;
    }
    else if (Mouse->ElantechHint && Code == IOCTL_MOUSE_QUERY_TOUCHPAD)
    {
        /* The port is usable as a plain PS/2 mouse only. */
        Status = STATUS_SUCCESS;
    }
    Info.Options = Port->Settings.TouchpadScroll;
    KeReleaseInterruptSpinLock(Port->HighestDIRQLInterrupt, Irql);

    if (NT_SUCCESS(Status) && Code == IOCTL_MOUSE_QUERY_TOUCHPAD)
    {
        RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, &Info, sizeof(Info));
        Irp->IoStatus.Information = sizeof(Info);
    }

Done:
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}
