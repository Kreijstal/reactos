/*
 * PROJECT: ReactOS
 * LICENSE: GPL-2.0-or-later
 * PURPOSE: Sequence USB function driver shutdown before hub power-down
 */
#pragma once

static VOID NTAPI
UsbShutdownDeviceComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ UCHAR MinorFunction,
    _In_ POWER_STATE PowerState,
    _In_opt_ PVOID Context,
    _In_ PIO_STATUS_BLOCK IoStatus)
{
    PIRP SystemIrp = Context;

    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(MinorFunction);
    UNREFERENCED_PARAMETER(PowerState);

    if (!NT_SUCCESS(IoStatus->Status))
        DbgPrint("USB: shutdown D3 failed 0x%08lx\n", IoStatus->Status);

    PoStartNextPowerIrp(SystemIrp);
    IoCompleteRequest(SystemIrp, IO_NO_INCREMENT);
}

static NTSTATUS NTAPI
UsbShutdownSystemComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_opt_ PVOID Context)
{
    POWER_STATE State;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (NT_SUCCESS(Irp->IoStatus.Status))
    {
        /* The hub must see the child's D3 transition before the power
         * manager proceeds to shut down the parent. */
        State.DeviceState = PowerDeviceD3;
        Status = PoRequestPowerIrp(Context, IRP_MN_SET_POWER, State,
                                   UsbShutdownDeviceComplete, Irp, NULL);
        if (NT_SUCCESS(Status))
            return STATUS_MORE_PROCESSING_REQUIRED;

        DbgPrint("USB: cannot request shutdown D3 0x%08lx\n", Status);
    }

    PoStartNextPowerIrp(Irp);
    return STATUS_CONTINUE_COMPLETION;
}

/* For the S5 IRP only. The caller must stop submitting I/O first.
 * The lower stack may complete either power request synchronously. */
static inline NTSTATUS
UsbForwardShutdownIrp(
    _In_ PDEVICE_OBJECT LowerDevice,
    _In_ PDEVICE_OBJECT PhysicalDevice,
    _Inout_ PIRP Irp)
{
    IoMarkIrpPending(Irp);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, UsbShutdownSystemComplete, PhysicalDevice, TRUE, TRUE, TRUE);
    PoCallDriver(LowerDevice, Irp);
    return STATUS_PENDING;
}
