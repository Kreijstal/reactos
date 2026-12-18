/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel-Mode Test Suite for PoSetPowerState
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <kmt_test.h>

static
POWER_STATE
SetDeviceState(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ DEVICE_POWER_STATE DeviceState)
{
    POWER_STATE State;

    State.DeviceState = DeviceState;
    return PoSetPowerState(DeviceObject, DevicePowerState, State);
}

static
POWER_STATE
SetSystemState(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ SYSTEM_POWER_STATE SystemState)
{
    POWER_STATE State;

    State.SystemState = SystemState;
    return PoSetPowerState(DeviceObject, SystemPowerState, State);
}

START_TEST(PoSetPowerState)
{
    PDEVICE_OBJECT DeviceObject;
    POWER_STATE Old;
    NTSTATUS Status;
    KIRQL Irql;

    Status = IoCreateDevice(KmtDriverObject, 0, NULL, FILE_DEVICE_UNKNOWN,
                            0, FALSE, &DeviceObject);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "No device object\n"))
        return;

    /* A new device object has no recorded state; each call returns the previous one */
    Old = SetDeviceState(DeviceObject, PowerDeviceD0);
    ok_eq_int(Old.DeviceState, PowerDeviceUnspecified);
    Old = SetDeviceState(DeviceObject, PowerDeviceD3);
    ok_eq_int(Old.DeviceState, PowerDeviceD0);
    Old = SetDeviceState(DeviceObject, PowerDeviceD2);
    ok_eq_int(Old.DeviceState, PowerDeviceD3);

    /* The system state is recorded separately from the device state */
    Old = SetSystemState(DeviceObject, PowerSystemWorking);
    ok_eq_int(Old.SystemState, PowerSystemUnspecified);
    Old = SetSystemState(DeviceObject, PowerSystemSleeping3);
    ok_eq_int(Old.SystemState, PowerSystemWorking);
    Old = SetDeviceState(DeviceObject, PowerDeviceD0);
    ok_eq_int(Old.DeviceState, PowerDeviceD2);
    Old = SetSystemState(DeviceObject, PowerSystemWorking);
    ok_eq_int(Old.SystemState, PowerSystemSleeping3);

    /* Drivers call it from their power completion routines, at DISPATCH_LEVEL */
    KeRaiseIrql(DISPATCH_LEVEL, &Irql);
    Old = SetDeviceState(DeviceObject, PowerDeviceD1);
    KeLowerIrql(Irql);
    ok_eq_int(Old.DeviceState, PowerDeviceD0);
    Old = SetDeviceState(DeviceObject, PowerDeviceD1);
    ok_eq_int(Old.DeviceState, PowerDeviceD1);

    IoDeleteDevice(DeviceObject);
}
