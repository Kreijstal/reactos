/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Interrupt registration and service.  The service routine
 *              acknowledges and masks (intr.h), the DPC wakes the chip
 *              worker (mlme.c), which does the work and unmasks.
 */

#include "ar9485.h"
#include "ath9k/reg.h"

#define AR9485_INTR_READ(Chip, Offset)          AR9485_READ_REG((PAR9485_ADAPTER)(Chip), (Offset))
#define AR9485_INTR_WRITE(Chip, Offset, Value)  AR9485_WRITE_REG((PAR9485_ADAPTER)(Chip), (Offset), (Value))
#include "intr.h"

#define NDEBUG
#include <debug.h>

NDIS_STATUS
AR9485RegisterInterrupt(_In_ PAR9485_ADAPTER Adapter)
{
    NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS IntChars;

    KeInitializeSpinLock(&Adapter->InterruptLock);
    Adapter->Intr.Ar9002 = Adapter->Ar9002;
    Adapter->Intr.Msi = Adapter->HasMessageInterrupt;

    NdisZeroMemory(&IntChars, sizeof(IntChars));
    IntChars.Header.Type     = NDIS_OBJECT_TYPE_MINIPORT_INTERRUPT;
    IntChars.Header.Revision = NDIS_MINIPORT_INTERRUPT_REVISION_1;
    IntChars.Header.Size     = sizeof(IntChars);

    IntChars.InterruptHandler        = AR9485Isr;
    IntChars.InterruptDpcHandler     = AR9485InterruptDpc;
    IntChars.DisableInterruptHandler = AR9485DisableInterrupt;
    IntChars.EnableInterruptHandler  = AR9485EnableInterrupt;
    IntChars.MsiSupported            = Adapter->HasMessageInterrupt;
    IntChars.MsiSyncWithAllMessages  = Adapter->HasMessageInterrupt;

    return NdisMRegisterInterruptEx(Adapter->MiniportAdapterHandle,
                                    Adapter,
                                    &IntChars,
                                    &Adapter->InterruptHandle);
}

VOID
AR9485UnregisterInterrupt(_In_ PAR9485_ADAPTER Adapter)
{
    if (Adapter->InterruptHandle != NULL)
    {
        NdisMDeregisterInterruptEx(Adapter->InterruptHandle);
        Adapter->InterruptHandle = NULL;
    }
}

/* Lets the chip interrupt. Only the chip worker does this, once it has drained
 * the rings; it is needed again after every bring-up of the PHY. */
VOID
AR9485UnmaskInterrupts(_In_ PAR9485_ADAPTER Adapter)
{
    KIRQL Irql;

    if (Adapter->InterruptHandle == NULL)
        return;

    Irql = AR9485AcquireDeviceLock(&Adapter->InterruptLock, Adapter->InterruptLevel);
    AR9485IntrUnmask(Adapter, &Adapter->Intr);
    AR9485ReleaseDeviceLock(&Adapter->InterruptLock, Irql);
}

/* Keeps the chip from interrupting, and the service routine off its registers.
 * Every reset of the chip has to be bracketed by this. */
VOID
AR9485MaskInterrupts(_In_ PAR9485_ADAPTER Adapter)
{
    KIRQL Irql;

    if (Adapter->InterruptHandle == NULL)
        return;

    Irql = AR9485AcquireDeviceLock(&Adapter->InterruptLock, Adapter->InterruptLevel);
    AR9485IntrMask(Adapter, &Adapter->Intr);
    AR9485ReleaseDeviceLock(&Adapter->InterruptLock, Irql);
}

/* Brings the PHY up on a channel. The interrupts stay masked until the chip
 * worker has finished its pass. */
BOOLEAN
AR9485StartHardware(_In_ PAR9485_ADAPTER Adapter, _In_ USHORT ChannelMHz)
{
    AR9485MaskInterrupts(Adapter);

    return ar9485_hw_start(Adapter->HwContext,
                           Adapter->IoBase,
                           Adapter->IoLength,
                           Adapter->DeviceId,
                           Adapter->MacVersion,
                           (USHORT)Adapter->MacRevision,
                           ChannelMHz);
}

BOOLEAN NTAPI
AR9485Isr(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _Out_ PBOOLEAN QueueDefaultInterruptDpc,
    _Out_ PULONG TargetProcessors)
{
    PAR9485_ADAPTER Adapter = (PAR9485_ADAPTER)MiniportInterruptContext;
    BOOLEAN Ours;
    KIRQL Irql;

    Irql = AR9485AcquireDeviceLock(&Adapter->InterruptLock, Adapter->InterruptLevel);
    Ours = (AR9485IntrService(Adapter, &Adapter->Intr) != 0);
    AR9485ReleaseDeviceLock(&Adapter->InterruptLock, Irql);

    *QueueDefaultInterruptDpc = Ours;
    *TargetProcessors = 0;
    return Ours;
}

VOID NTAPI
AR9485InterruptDpc(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _In_ PVOID MiniportDpcContext,
    _In_ PVOID ReceiveThrottleParameters,
    _In_ PVOID NdisReserved2)
{
    PAR9485_ADAPTER Adapter = (PAR9485_ADAPTER)MiniportInterruptContext;

    UNREFERENCED_PARAMETER(MiniportDpcContext);
    UNREFERENCED_PARAMETER(ReceiveThrottleParameters);
    UNREFERENCED_PARAMETER(NdisReserved2);

    KeSetEvent(&Adapter->ChipWake, IO_NETWORK_INCREMENT, FALSE);
}

VOID NTAPI
AR9485DisableInterrupt(_In_ NDIS_HANDLE MiniportInterruptContext)
{
    AR9485MaskInterrupts((PAR9485_ADAPTER)MiniportInterruptContext);
}

VOID NTAPI
AR9485EnableInterrupt(_In_ NDIS_HANDLE MiniportInterruptContext)
{
    PAR9485_ADAPTER Adapter = (PAR9485_ADAPTER)MiniportInterruptContext;

    /* The worker unmasks after its next pass */
    KeSetEvent(&Adapter->ChipWake, IO_NO_INCREMENT, FALSE);
}
