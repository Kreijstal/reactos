/*
 * ReactOS Realtek 8139 Driver
 *
 * Copyright (C) 2013 Cameron Gutman
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 *
 */

#include "nic.h"

#define NDEBUG
#include <debug.h>

VOID
NTAPI
MiniportISR (
    OUT PBOOLEAN InterruptRecognized,
    OUT PBOOLEAN QueueMiniportHandleInterrupt,
    IN NDIS_HANDLE MiniportAdapterContext
    )
{
    PRTL_ADAPTER adapter = (PRTL_ADAPTER)MiniportAdapterContext;
    ULONG csConfig;
    USHORT status;

    /* MiniportHandleInterrupt takes InterruptPending and LinkChange
     * synchronized with us (RtlConsumePendingInterrupts) */
    status = NICInterruptRecognized(adapter, InterruptRecognized);
    if (!(*InterruptRecognized))
    {
        //
        // This is not ours.
        //
        *QueueMiniportHandleInterrupt = FALSE;
        return;
    }

    //
    // We have to check for a special link change interrupt before acknowledging
    //
    if (status & R_I_RXUNDRUN)
    {
        NdisRawReadPortUlong(adapter->IoBase + R_CSCFG, &csConfig);
        if (csConfig & R_CSCR_LINKCHNG)
        {
            adapter->LinkChange = TRUE;
            NICUpdateLinkStatus(adapter);
        }
    }

    //
    // Acknowledge the interrupt and mark the events pending service
    //
    adapter->InterruptPending |= status;
    NICAcknowledgeInterrupts(adapter, status);
    *QueueMiniportHandleInterrupt = TRUE;
}

/* NdisMSynchronizeWithInterrupt callback context */
typedef struct _RTL_ISR_SYNC_CONTEXT {
    PRTL_ADAPTER Adapter;
    USHORT Pending;
    BOOLEAN LinkChange;
} RTL_ISR_SYNC_CONTEXT, *PRTL_ISR_SYNC_CONTEXT;

/* Takes the events the ISR noted, at its IRQL: the ISR runs on any
 * processor, also while MiniportHandleInterrupt runs, and an event it
 * notes between a read and a write of InterruptPending would be lost.
 * A lost TXOK leaves the transmit ring full for good: the NIC has nothing
 * left to send, so no further transmit interrupt comes to free it. */
static
BOOLEAN
NTAPI
RtlConsumePendingInterrupts (
    IN PVOID SynchronizeContext
    )
{
    PRTL_ISR_SYNC_CONTEXT ctx = (PRTL_ISR_SYNC_CONTEXT)SynchronizeContext;
    PRTL_ADAPTER adapter = ctx->Adapter;

    ctx->Pending = adapter->InterruptPending;
    ctx->LinkChange = adapter->LinkChange;
    adapter->InterruptPending = 0;
    adapter->LinkChange = FALSE;
    return TRUE;
}

VOID
NTAPI
MiniportHandleInterrupt (
    IN NDIS_HANDLE MiniportAdapterContext
    )
{
    PRTL_ADAPTER adapter = (PRTL_ADAPTER)MiniportAdapterContext;
    ULONG txStatus;
    UCHAR command;
    PPACKET_HEADER nicHeader;
    PETH_HEADER ethHeader;
    BOOLEAN sendResourcesFreed = FALSE;
    RTL_ISR_SYNC_CONTEXT sync;

    NdisDprAcquireSpinLock(&adapter->Lock);

    /* Every event is taken once; one the ISR notes from now on queues
     * another run of this handler */
    sync.Adapter = adapter;
    sync.Pending = 0;
    sync.LinkChange = FALSE;
    NdisMSynchronizeWithInterrupt(&adapter->Interrupt,
                                  RtlConsumePendingInterrupts,
                                  &sync);

    NDIS_DbgPrint(MAX_TRACE, ("Interrupts pending: 0x%x\n", sync.Pending));

    //
    // Handle a link change
    //
    if (sync.LinkChange)
    {
        NdisDprReleaseSpinLock(&adapter->Lock);
        NdisMIndicateStatus(adapter->MiniportAdapterHandle,
                            adapter->MediaState == NdisMediaStateConnected ?
                                NDIS_STATUS_MEDIA_CONNECT : NDIS_STATUS_MEDIA_DISCONNECT,
                            NULL,
                            0);
        NdisMIndicateStatusComplete(adapter->MiniportAdapterHandle);
        NdisDprAcquireSpinLock(&adapter->Lock);
    }

    //
    // Handle a TX interrupt
    //
    if (sync.Pending & (R_I_TXOK | R_I_TXERR))
    {
        while (adapter->TxFull || adapter->DirtyTxDesc != adapter->CurrentTxDesc)
        {
            NdisRawReadPortUlong(adapter->IoBase + R_TXSTS0 +
                                 (adapter->DirtyTxDesc * sizeof(ULONG)), &txStatus);

            if (!(txStatus & (R_TXS_STATOK | R_TXS_UNDERRUN | R_TXS_ABORTED)))
            {
                //
                // Not sent yet
                //
                break;
            }

            NDIS_DbgPrint(MAX_TRACE, ("Transmission for desc %d complete: 0x%x\n",
                                      adapter->DirtyTxDesc, txStatus));

            if (txStatus & R_TXS_STATOK)
            {
                adapter->TransmitOk++;
            }
            else
            {
                adapter->TransmitError++;
            }

            adapter->DirtyTxDesc++;
            adapter->DirtyTxDesc %= TX_DESC_COUNT;
            if (adapter->TxFull)
            {
                /* MiniportSend refused a packet with NDIS_STATUS_RESOURCES */
                sendResourcesFreed = TRUE;
                adapter->TxFull = FALSE;
            }
        }
    }

    //
    // Handle a good RX interrupt
    //
    if (sync.Pending & (R_I_RXOK | R_I_RXERR | R_I_RXOVRFLW | R_I_FIFOOVR))
    {
        for (;;)
        {
            NdisRawReadPortUchar(adapter->IoBase + R_CMD, &command);
            if (command & R_CMD_RXEMPTY)
            {
                //
                // The buffer is empty
                //
                break;
            }

            adapter->ReceiveOffset %= RECEIVE_BUFFER_SIZE;

            NDIS_DbgPrint(MAX_TRACE, ("Looking for a packet at offset 0x%x\n",
                            adapter->ReceiveOffset));
            nicHeader = (PPACKET_HEADER)(adapter->ReceiveBuffer + adapter->ReceiveOffset);
            if (!(nicHeader->Status & RSR_ROK))
            {
                //
                // Receive failed
                //
                NDIS_DbgPrint(MIN_TRACE, ("Receive failed: 0x%x\n", nicHeader->Status));

                if (nicHeader->Status & RSR_FAE)
                {
                    adapter->ReceiveAlignmentError++;
                }
                else if (nicHeader->Status & RSR_CRC)
                {
                    adapter->ReceiveCrcError++;
                }
                adapter->ReceiveError++;

                goto NextPacket;
            }

            NDIS_DbgPrint(MAX_TRACE, ("Indicating %d byte packet to NDIS\n",
                           nicHeader->PacketLength - RECV_CRC_LENGTH));

            ethHeader = (PETH_HEADER)(nicHeader + 1);
            NdisMEthIndicateReceive(adapter->MiniportAdapterHandle,
                                    NULL,
                                    (PVOID)(ethHeader),
                                    sizeof(ETH_HEADER),
                                    (PVOID)(ethHeader + 1),
                                    nicHeader->PacketLength - sizeof(ETH_HEADER) - RECV_CRC_LENGTH,
                                    nicHeader->PacketLength - sizeof(ETH_HEADER) - RECV_CRC_LENGTH);
            adapter->ReceiveOk++;

        NextPacket:
            adapter->ReceiveOffset += nicHeader->PacketLength + sizeof(PACKET_HEADER);
            adapter->ReceiveOffset = (adapter->ReceiveOffset + 3) & ~3;
            NdisRawWritePortUshort(adapter->IoBase + R_CAPR, adapter->ReceiveOffset - 0x10);
        }

        if (sync.Pending & (R_I_RXOVRFLW | R_I_FIFOOVR))
        {
            //
            // We can only clear these interrupts once CAPR has been reset
            //
            NdisRawWritePortUshort(adapter->IoBase + R_IS, R_I_RXOVRFLW | R_I_FIFOOVR);
        }

        NdisMEthIndicateReceiveComplete(adapter->MiniportAdapterHandle);
    }

    NdisDprReleaseSpinLock(&adapter->Lock);

    /* NDIS holds back the send we refused, and every send after it, until
     * we say a descriptor is free again: we never call NdisMSendComplete */
    if (sendResourcesFreed)
        NdisMSendResourcesAvailable(adapter->MiniportAdapterHandle);
}
