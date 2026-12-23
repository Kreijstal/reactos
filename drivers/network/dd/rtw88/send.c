/*
 * PROJECT:     ReactOS Realtek RTL8821CU Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Transmit path: frames onto the bulk-out pipes
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * One frame is one bulk-out transfer: the 48-byte descriptor the hardware
 * layer builds (rtw_tx_fill_tx_desc + checksum), then the MPDU.  The
 * descriptor names the queue, and the queue decides the pipe
 * (rqpn_table_8821c).  Management frames go at the band's lowest rate with
 * no fallback; data goes with the firmware's rate adaptation for the AP's
 * MAC ID.  rtw88 has mac80211 generate the CCMP IV (GENERATE_IV) and the
 * MAC encrypts and appends the MIC, exactly as ath9k does, so the IV
 * insertion below is the ar9485 driver's.
 *
 * Every frame this station sends is numbered here, from one counter: the
 * descriptor carries the number (SW_SEQ, EN_HWSEQ clear) and so does the
 * header.
 */

#include "rtw88.h"

#define NDEBUG
#include <debug.h>

NDIS_STATUS
RTW88TransmitFrame(
    _In_ PRTW88_ADAPTER Adapter,
    _In_reads_bytes_(Length) PUCHAR Frame,
    _In_ ULONG Length,
    _In_ ULONG Kind,
    _In_ ULONG Security,
    _In_opt_ PNET_BUFFER_LIST Nbl,
    _In_ BOOLEAN Probe)
{
    PRTW88_TX_CONTEXT Tx;
    USHORT SeqCtl;
    UCHAR Sn = 0;
    int Pipe;
    NDIS_STATUS Status;

    if (!Adapter->HwStarted ||
        (Adapter->Flags & (RTW88_FLAG_HALTING | RTW88_FLAG_SURPRISE_REMOVED)))
        return NDIS_STATUS_FAILURE;
    /* The descriptor is the chip's size (48 or 40 bytes); the buffer has
     * room for the largest. */
    if (Length < DOT11_MAC_HEADER_LEN ||
        RTW88_TX_DESC_SIZE + Length > RTW88_TX_BUFFER_SIZE)
        return NDIS_STATUS_INVALID_LENGTH;

    Tx = RTW88UsbAllocateTx(Adapter);
    if (Tx == NULL)
        return NDIS_STATUS_RESOURCES;

    NdisMoveMemory(Tx->Buffer + Adapter->TxDescSize, Frame, Length);

    /*
     * Twelve bits of sequence, four of fragment; we never fragment.  A
     * hardware retry resends this descriptor and so keeps the number, which
     * is what makes the AP's duplicate filter drop the duplicate rather
     * than the frame.
     */
    SeqCtl = (USHORT)((InterlockedIncrement(&Adapter->SequenceNumber) & 0x0fff) << 4);
    Tx->Buffer[Adapter->TxDescSize + 22] = (UCHAR)(SeqCtl & 0xff);
    Tx->Buffer[Adapter->TxDescSize + 23] = (UCHAR)(SeqCtl >> 8);

    Pipe = Rtw88HwFillTxDesc(Adapter->Hw, Tx->Buffer,
                             Tx->Buffer + Adapter->TxDescSize, Length,
                             Kind, Security, Probe, &Sn);
    if (Pipe < 0)
    {
        RTW88UsbFreeTx(Adapter, Tx);
        return NDIS_STATUS_FAILURE;
    }

    Tx->Pipe = (ULONG)Pipe;
    Tx->Length = Adapter->TxDescSize + Length;
    Tx->Nbl = Nbl;
    Tx->Probe = Probe;
    if (Probe)
    {
        Adapter->ProbeSn = Sn;
        Adapter->ProbeOutstanding = TRUE;
    }

    Status = RTW88UsbSubmitTx(Adapter, Tx);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        if (Probe)
            Adapter->ProbeOutstanding = FALSE;
        RTW88UsbFreeTx(Adapter, Tx);
    }
    return Status;
}

/*
 * The connection monitor's probe (linkmon.h): a null-data frame to the AP,
 * at the management rate because its only job is to be heard.  Its fate
 * comes back as a firmware transmit report (C2H CCX), matched by the
 * report sequence number.
 */
NDIS_STATUS
RTW88TransmitNullData(_In_ PRTW88_ADAPTER Adapter)
{
    UCHAR Frame[AR9485_NULLDATA_LEN];
    ULONG Length;

    Length = AR9485BuildNullData(Frame, Adapter->Bssid,
                                 Adapter->CurrentMacAddress);
    return RTW88TransmitFrame(Adapter, Frame, Length, RTW88_TX_DATA_LOWRATE,
                              RTW88_SEC_NONE, NULL, TRUE);
}

/* Firmware transmit report, on the chip worker (Rtw88HwService). */
VOID
RTW88OnTxReport(_In_ PVOID Context, _In_ UCHAR Sn, _In_ int Acked)
{
    PRTW88_ADAPTER Adapter = (PRTW88_ADAPTER)Context;
    ULONG64 Now = KeQueryInterruptTime();

    if (Adapter->TxReportsSeen++ == 0)
        DPRINT1("rtw88: first firmware TX report: sn %02x %s\n", Sn,
                Acked ? "acked" : "not acked");

    AR9485LinkMonOnTxDone(&Adapter->LinkMon, Now, Acked);
    if (Adapter->ProbeOutstanding && Sn == Adapter->ProbeSn)
    {
        Adapter->ProbeOutstanding = FALSE;
        AR9485LinkMonOnProbeDone(&Adapter->LinkMon, Now, Acked);
    }
}

/* Bulk-out completion, at DISPATCH_LEVEL or below (usb.c). */
VOID
RTW88TxComplete(_In_ PRTW88_ADAPTER Adapter, _In_ PRTW88_TX_CONTEXT Tx,
                _In_ BOOLEAN Success)
{
    PNET_BUFFER_LIST Nbl = Tx->Nbl;

    if (Success)
        Adapter->TxFrameCount++;
    else
        Adapter->TxFailureCount++;

    /*
     * A firmware that sends no transmit reports would make every keep-alive
     * look unanswered and end the link every half minute.  Until the first
     * report has been seen, the probe counts as delivered when the device
     * took it; beacon loss still ends a link whose AP has gone.
     */
    if (Tx->Probe && Adapter->TxReportsSeen == 0 && Adapter->ProbeOutstanding)
    {
        ULONG64 Now = KeQueryInterruptTime();

        Adapter->ProbeOutstanding = FALSE;
        /* As with a report: the transmit completion first (it is what
         * moves LastAck, and so what ends the idle-probe condition), then
         * the probe's own verdict. */
        AR9485LinkMonOnTxDone(&Adapter->LinkMon, Now, Success);
        AR9485LinkMonOnProbeDone(&Adapter->LinkMon, Now, Success);
    }

    RTW88UsbFreeTx(Adapter, Tx);

    if (Nbl != NULL)
    {
        NET_BUFFER_LIST_STATUS(Nbl) = Success ? NDIS_STATUS_SUCCESS
                                              : NDIS_STATUS_FAILURE;
        /* A URB can complete synchronously, at the caller's IRQL. */
        NdisMSendNetBufferListsComplete(Adapter->MiniportAdapterHandle, Nbl,
                                        KeGetCurrentIrql() == DISPATCH_LEVEL ?
                                        NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0);
    }
}

/* Copy one NET_BUFFER, which may span several MDLs, into a flat buffer. */
static ULONG
RTW88LinearizeNetBuffer(
    _In_ PNET_BUFFER NetBuffer,
    _Out_writes_bytes_(MaxLength) PUCHAR Destination,
    _In_ ULONG MaxLength)
{
    PMDL Mdl = NET_BUFFER_CURRENT_MDL(NetBuffer);
    ULONG Offset = NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer);
    ULONG Remaining = NET_BUFFER_DATA_LENGTH(NetBuffer);
    ULONG Copied = 0;

    if (Remaining > MaxLength)
        return 0;

    while (Mdl != NULL && Remaining > 0)
    {
        PUCHAR Va = MmGetSystemAddressForMdlSafe(Mdl, LowPagePriority);
        ULONG MdlLength = MmGetMdlByteCount(Mdl);
        ULONG Chunk;

        if (Va == NULL)
            return 0;
        if (Offset >= MdlLength)
        {
            Offset -= MdlLength;
            Mdl = Mdl->Next;
            continue;
        }

        Chunk = MdlLength - Offset;
        if (Chunk > Remaining)
            Chunk = Remaining;
        NdisMoveMemory(Destination + Copied, Va + Offset, Chunk);
        Copied += Chunk;
        Remaining -= Chunk;
        Offset = 0;
        Mdl = Mdl->Next;
    }

    return Copied;
}

/*
 * Does this outbound data frame have to leave in the clear?
 *
 * The send context's exemption action decides, with the WDK meanings:
 * DOT11_EXEMPT_ALWAYS is always clear, DOT11_EXEMPT_ON_KEY_MAPPING_KEY_-
 * UNAVAILABLE is clear only while no pairwise key is installed -- what EAPOL
 * wants: the initial 4-way handshake travels unprotected, and every EAPOL-Key
 * frame after the PTK is installed (group-key message 2, a PTK rekey) is
 * protected with it.  Sending those in the clear, as this did for anything
 * exempt, leaves the AP free to drop our group-key reply.
 *
 * nwifi's ordinary 802.3 translation path hardcodes DOT11_EXEMPT_NO_EXEMPTION,
 * so an EAPOL frame from it is recognised by the SNAP EtherType and given the
 * EAPOL treatment; getting that wrong would encrypt message 2 of the 4-way
 * handshake with a key the AP does not have yet.
 */
static BOOLEAN
RTW88FrameIsExempt(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ PNET_BUFFER_LIST Nbl,
    _In_reads_bytes_(Length) PUCHAR Frame,
    _In_ ULONG Length)
{
    PDOT11_EXTSTA_SEND_CONTEXT SendContext =
        (PDOT11_EXTSTA_SEND_CONTEXT)NET_BUFFER_LIST_INFO(Nbl,
                                                         MediaSpecificInformation);
    PDOT11_SNAP_HEADER Snap;

    if (SendContext != NULL)
    {
        switch (SendContext->usExemptionActionType)
        {
            case DOT11_EXEMPT_ALWAYS:
                return TRUE;
            case DOT11_EXEMPT_ON_KEY_MAPPING_KEY_UNAVAILABLE:
                return !Adapter->PairwiseKeyValid;
            default:
                break;
        }
    }

    if (Length < DOT11_MAC_HEADER_LEN + sizeof(DOT11_SNAP_HEADER))
        return FALSE;

    Snap = (PDOT11_SNAP_HEADER)(Frame + DOT11_MAC_HEADER_LEN);
    if (Snap->Dsap != 0xAA || Snap->Ssap != 0xAA || Snap->Control != 0x03)
        return FALSE;

    if (RtlUshortByteSwap(Snap->EtherType) != DOT11_ETHERTYPE_EAPOL)
        return FALSE;
    return !Adapter->PairwiseKeyValid;
}

VOID NTAPI
RTW88SendNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags)
{
    PRTW88_ADAPTER Adapter = (PRTW88_ADAPTER)MiniportAdapterContext;
    PNET_BUFFER_LIST Current = NetBufferLists;
    PNET_BUFFER_LIST Failed = NULL;
    ULONG CompleteFlags = 0;

    UNREFERENCED_PARAMETER(PortNumber);

    if (SendFlags & NDIS_SEND_FLAGS_DISPATCH_LEVEL)
        CompleteFlags |= NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL;

    while (Current != NULL)
    {
        PNET_BUFFER_LIST Next = NET_BUFFER_LIST_NEXT_NBL(Current);
        PNET_BUFFER NetBuffer = NET_BUFFER_LIST_FIRST_NB(Current);
        UCHAR Frame[RTW88_TX_BUFFER_SIZE - RTW88_TX_DESC_SIZE];
        ULONG Length;
        ULONG Kind = RTW88_TX_DATA;
        ULONG Security = RTW88_SEC_NONE;
        NDIS_STATUS Status = NDIS_STATUS_FAILURE;

        NET_BUFFER_LIST_NEXT_NBL(Current) = NULL;

        /*
         * nwifi hands down one 802.11 frame per NBL.  A chain of several
         * NET_BUFFERs would need one transfer each and a way to complete
         * the NBL only after the last of them; nothing above us builds one,
         * so reject it rather than transmit a truncated frame.
         */
        if (Adapter->MlmeState != RTW88MlmeAssociated ||
            NetBuffer == NULL || NET_BUFFER_NEXT_NB(NetBuffer) != NULL)
            goto Reject;

        Length = NET_BUFFER_DATA_LENGTH(NetBuffer);
        if (Length < DOT11_MAC_HEADER_LEN)
            goto Reject;

        /* Leave room for the CCMP header inserted below. */
        if (Length + DOT11_CCMP_HEADER_LEN > sizeof(Frame))
            goto Reject;
        if (RTW88LinearizeNetBuffer(NetBuffer, Frame, sizeof(Frame)) != Length)
            goto Reject;

        if (RTW88FrameIsExempt(Adapter, Current, Frame, Length))
        {
            /* EAPOL and friends: the lowest rate, like mac80211's
             * IEEE80211_TX_CTL_USE_MINRATE, so the handshake survives a
             * marginal link. */
            Kind = RTW88_TX_DATA_LOWRATE;
        }
        else if (Adapter->PairwiseKeyValid)
        {
            /* Open the CCMP header gap between the MAC header and the
             * payload and fill it in software (802.11-2012 11.4.3.2:
             * PN0 PN1 rsvd (ExtIV|KeyID<<6) PN2..PN5); the MAC encrypts
             * with the PN it finds there and appends the MIC. */
            PUCHAR Ccmp = Frame + DOT11_MAC_HEADER_LEN;
            ULONG64 Pn = (ULONG64)InterlockedIncrement64((LONG64 *)&Adapter->PairwisePn) - 1;

            NdisMoveMemory(Ccmp + DOT11_CCMP_HEADER_LEN, Ccmp,
                           Length - DOT11_MAC_HEADER_LEN);
            Ccmp[0] = (UCHAR)Pn;
            Ccmp[1] = (UCHAR)(Pn >> 8);
            Ccmp[2] = 0;
            Ccmp[3] = DOT11_CCMP_EXT_IV;      /* pairwise key id 0 */
            Ccmp[4] = (UCHAR)(Pn >> 16);
            Ccmp[5] = (UCHAR)(Pn >> 24);
            Ccmp[6] = (UCHAR)(Pn >> 32);
            Ccmp[7] = (UCHAR)(Pn >> 40);
            Frame[1] |= DOT11_FC1_PROTECTED;
            Length += DOT11_CCMP_HEADER_LEN;
            Security = RTW88_SEC_CCMP;
        }

        Status = RTW88TransmitFrame(Adapter, Frame, Length, Kind, Security,
                                    Current, FALSE);
        if (Status == NDIS_STATUS_SUCCESS)
        {
            /* The bulk-out completion owns the NBL now. */
            Current = Next;
            continue;
        }

Reject:
        NET_BUFFER_LIST_STATUS(Current) = Status;
        NET_BUFFER_LIST_NEXT_NBL(Current) = Failed;
        Failed = Current;
        Current = Next;
    }

    if (Failed != NULL)
        NdisMSendNetBufferListsComplete(Adapter->MiniportAdapterHandle,
                                        Failed, CompleteFlags);
}

VOID NTAPI
RTW88CancelSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID CancelId)
{
    /* Frames go straight into bulk-out URBs; there is no queue to walk for
     * a cancel id. */
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(CancelId);
}
