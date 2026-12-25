/*
 * PROJECT:     ReactOS Intel PRO/1000 Driver
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     NDIS 6.x Pause/Restart and Reset handlers
 * COPYRIGHT:       2026 Ahmed ARIF (arif.ing@outlook.com)
 *
 * This file implements adapter control functions:
 *   - E1000MiniportPause - Pause data path
 *   - E1000MiniportRestart - Resume data path
 *   - E1000MiniportResetEx - Reset adapter
 *   - E1000MiniportCheckForHangEx - Hung check
 */

#include "e1000.h"

/**
 * @brief
 * Waits for those that looked at the flags of the adapter before they were changed,
 * and still use the rings.
 */
VOID
E1000WaitForQueueUsers(
    _In_ PE1000_ADAPTER Adapter)
{
    NdisAcquireSpinLock(&Adapter->TxQueues[0].Lock);
    NdisReleaseSpinLock(&Adapter->TxQueues[0].Lock);
    NdisAcquireSpinLock(&Adapter->RxQueues[0].Lock);
    NdisReleaseSpinLock(&Adapter->RxQueues[0].Lock);
}

/**
 * @brief
 * Resets the device and gives it all of its settings again. Nobody may use the
 * rings, see E1000WaitForQueueUsers. The interrupts are off afterwards.
 */
NDIS_STATUS
E1000RestartHardware(
    _In_ PE1000_ADAPTER Adapter)
{
    NDIS_STATUS Status;

    Status = E1000ResetHardware(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("E1000: The reset failed, 0x%08x\n", Status);
        return Status;
    }

    E1000StartTxQueue(&Adapter->TxQueues[0]);
    E1000StartRxQueue(&Adapter->RxQueues[0]);
    E1000RestoreInterruptSetup(Adapter);

    /* This turns the transmitter and the receiver on */
    E1000SetupLink(Adapter);
    E1000SetPacketFilter(Adapter, Adapter->PacketFilter);
    E1000SetMulticastList(Adapter, Adapter->MulticastList[0], Adapter->MulticastCount);
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS
NTAPI
E1000MiniportPause(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters)
{
    PE1000_ADAPTER Adapter = MiniportAdapterContext;
    ULONG i;

    UNREFERENCED_PARAMETER(PauseParameters);

    /* No new frames from now on, in both directions */
    InterlockedOr(&Adapter->Flags, E1000_FLAG_ADAPTER_PAUSED);
    E1000WaitForQueueUsers(Adapter);

    /* Let the device send what it has */
    for (i = 0; i < 50 && E1000IsAdapterStarted(Adapter) &&
                Adapter->MediaState == MediaConnectStateConnected &&
                !E1000IsTxQueueIdle(&Adapter->TxQueues[0]); i++)
    {
        NdisMSleep(10 * 1000);
    }
    E1000FlushTxQueue(&Adapter->TxQueues[0], NDIS_STATUS_PAUSED);

    /* The pause is only complete when all frames are back */
    while (!E1000IsRxQueueIdle(&Adapter->RxQueues[0]))
        NdisMSleep(1000);

    DPRINT("E1000: Paused\n");
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS
NTAPI
E1000MiniportRestart(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters)
{
    PE1000_ADAPTER Adapter = MiniportAdapterContext;

    UNREFERENCED_PARAMETER(RestartParameters);

    InterlockedAnd(&Adapter->Flags, ~E1000_FLAG_ADAPTER_PAUSED);

    /* For the frames that have arrived in the meantime */
    E1000TriggerInterrupt(Adapter);

    DPRINT("E1000: Restarted\n");
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS
NTAPI
E1000MiniportResetEx(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _Out_ PBOOLEAN AddressingReset)
{
    PE1000_ADAPTER Adapter = MiniportAdapterContext;
    NDIS_STATUS Status;

    DPRINT1("E1000: Resetting\n");

    /* E1000RestartHardware restores the filter and the multicast list */
    *AddressingReset = FALSE;

    InterlockedOr(&Adapter->Flags, E1000_FLAG_ADAPTER_RESET);
    E1000DisableInterrupts(Adapter);
    E1000WaitForQueueUsers(Adapter);
    E1000FlushTxQueue(&Adapter->TxQueues[0], NDIS_STATUS_RESET_IN_PROGRESS);

    Status = E1000RestartHardware(Adapter);

    InterlockedAnd(&Adapter->Flags, ~E1000_FLAG_ADAPTER_RESET);
    if (Status == NDIS_STATUS_SUCCESS)
        E1000EnableInterrupts(Adapter);
    return Status;
}


/* ============================================================================
 * E1000MiniportCheckForHangEx - Check if adapter is hung
 *
 * Called periodically by NDIS to check adapter health.
 * Return TRUE to trigger a reset.
 * ============================================================================ */

BOOLEAN
NTAPI
E1000MiniportCheckForHangEx(
    _In_ NDIS_HANDLE MiniportAdapterContext
    )
{
    PE1000_ADAPTER Adapter = (PE1000_ADAPTER)MiniportAdapterContext;
    PE1000_TX_QUEUE TxQueue;
    LARGE_INTEGER CurrentTime;
    LARGE_INTEGER Timeout;
    BOOLEAN Hung = FALSE;

    /* Don't check if paused or resetting */
    if (InterlockedCompareExchange(&Adapter->Flags, 0, 0) &
        (E1000_FLAG_ADAPTER_PAUSED | E1000_FLAG_ADAPTER_RESET))
    {
        return FALSE;
    }

    /* Check for TX stuck condition */
    TxQueue = &Adapter->TxQueues[0];

    if (TxQueue->Head != TxQueue->Tail && Adapter->MediaState == MediaConnectStateConnected)
    {
        /* There are pending transmits - check if too old */
        KeQuerySystemTime(&CurrentTime);

        /* Timeout after 10 seconds of no progress */
        Timeout.QuadPart = TxQueue->LastCompletionTime.QuadPart + (10 * 10000000LL);

        if (CurrentTime.QuadPart > Timeout.QuadPart)
        {
            DPRINT1("E1000: TX appears hung - Head=%u, Tail=%u\n",
                     TxQueue->Head, TxQueue->Tail);
            Hung = TRUE;
        }
    }

    /* Check hardware status */
    if (Adapter->IoBase != NULL && !Hung)
    {
        ULONG StatusReg;

        StatusReg = E1000_READ_REG(Adapter, E1000_REG_STATUS);

        /* Check for PHY reset stuck */
        if (StatusReg == 0xFFFFFFFF)
        {
            DPRINT1("E1000: Hardware not responding (STATUS=0xFFFFFFFF)\n");
            Hung = TRUE;
        }
    }

    return Hung;
}
