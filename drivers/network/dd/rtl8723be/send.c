/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Transmit path: frames onto the PCIe transmit rings
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * One frame is one descriptor: the hardware layer copies the MPDU into the
 * descriptor's buffer and builds the descriptor (rtl8723be_tx_fill_desc);
 * management frames go on the MGNT queue at 1 Mbit/s, data on the BE
 * queue with the firmware's rate adaptation for the AP's MAC ID (EAPOL,
 * DHCP and ARP at the lowest rate, as rtlwifi's rate control has them).
 * rtlwifi has mac80211 generate the CCMP IV (GENERATE_IV) and the MAC
 * encrypts and appends the MIC, exactly as ath9k and rtw88 do, so the IV
 * insertion below is the ar9485 driver's.
 *
 * The descriptor comes back when the DMA engine is done with it; the
 * hardware layer reports that (RTL8723BEOnTxDone) on the chip worker, and
 * the NBL completes there.  Null-data and EAPOL frames also get a
 * firmware transmit report (RTL8723BEOnTxReport) saying whether the AP
 * acknowledged them.
 *
 * Every frame this station sends is numbered here, from one counter; the
 * MAC renumbers non-QoS data itself (rtl8723be sets HWSEQ_EN for it).
 */

#include "rtl8723be.h"

#define NDEBUG
#include <debug.h>

NDIS_STATUS
RTL8723BETransmitFrame(
    _In_ PRTL8723BE_ADAPTER Adapter,
    _In_reads_bytes_(Length) PUCHAR Frame,
    _In_ ULONG Length,
    _In_ ULONG Kind,
    _In_ ULONG Security,
    _In_opt_ PVOID Cookie)
{
    USHORT SeqCtl;
    USHORT Sn = 0xffff;
    BOOLEAN Probe = (Cookie == RTL8723BE_COOKIE_PROBE);

    if (!Adapter->HwStarted ||
        (Adapter->Flags & (RTL8723BE_FLAG_HALTING | RTL8723BE_FLAG_SURPRISE_REMOVED)))
        return NDIS_STATUS_FAILURE;
    if (Length < DOT11_MAC_HEADER_LEN || Length > RTL8723BE_TX_BUFFER_SIZE)
        return NDIS_STATUS_INVALID_LENGTH;

    /*
     * Twelve bits of sequence, four of fragment; we never fragment.  A
     * hardware retry resends this descriptor and so keeps the number, which
     * is what makes the AP's duplicate filter drop the duplicate rather
     * than the frame.  The frame is the caller's: the number goes into the
     * copy the hardware layer makes, through a local header copy.
     */
    SeqCtl = (USHORT)((InterlockedIncrement(&Adapter->SequenceNumber) & 0x0fff) << 4);
    Frame[22] = (UCHAR)(SeqCtl & 0xff);
    Frame[23] = (UCHAR)(SeqCtl >> 8);

    InterlockedIncrement(&Adapter->TxPending);
    KeClearEvent(&Adapter->TxIdleEvent);
    if (Probe)
        Adapter->ProbeOutstanding = TRUE;
    if (Rtl8723HwTransmit(Adapter->Hw, Frame, Length, Kind, Security,
                          Cookie, &Sn) != 0)
    {
        if (Probe)
            Adapter->ProbeOutstanding = FALSE;
        Adapter->TxRingFull++;
        if (InterlockedDecrement(&Adapter->TxPending) == 0)
            KeSetEvent(&Adapter->TxIdleEvent, IO_NO_INCREMENT, FALSE);
        return NDIS_STATUS_RESOURCES;
    }
    if (Probe)
        Adapter->ProbeSn = Sn;
    return NDIS_STATUS_SUCCESS;
}

/*
 * The connection monitor's probe (linkmon.h): a null-data frame to the AP,
 * at the management rate because its only job is to be heard.  Its fate
 * comes back as a firmware transmit report (C2H TX report), matched by the
 * report sequence number.
 */
NDIS_STATUS
RTL8723BETransmitNullData(_In_ PRTL8723BE_ADAPTER Adapter)
{
    UCHAR Frame[AR9485_NULLDATA_LEN];
    ULONG Length;

    Length = AR9485BuildNullData(Frame, Adapter->Bssid,
                                 Adapter->CurrentMacAddress);
    return RTL8723BETransmitFrame(Adapter, Frame, Length,
                                  RTL8723BE_TX_DATA_LOWRATE,
                                  RTL8723BE_SEC_NONE, RTL8723BE_COOKIE_PROBE);
}

/* Firmware transmit report, on the chip worker (Rtl8723HwService). */
void
RTL8723BEOnTxReport(void *Context, unsigned short Sn, int Acked)
{
    PRTL8723BE_ADAPTER Adapter = (PRTL8723BE_ADAPTER)Context;
    ULONG64 Now = KeQueryInterruptTime();

    if (Adapter->TxReportsSeen++ == 0)
        DPRINT1("RTL8723BE: first firmware TX report: sn %02x %s\n", Sn,
                Acked ? "acked" : "not acked");

    AR9485LinkMonOnTxDone(&Adapter->LinkMon, Now, Acked);
    if (Adapter->ProbeOutstanding && Sn == Adapter->ProbeSn)
    {
        Adapter->ProbeOutstanding = FALSE;
        AR9485LinkMonOnProbeDone(&Adapter->LinkMon, Now, Acked);
    }
}

/* The descriptor came back (Rtl8723HwReceive / Rtl8723HwStop), on the chip
 * worker or the halt path, at PASSIVE_LEVEL. */
void
RTL8723BEOnTxDone(void *Context, void *Cookie)
{
    PRTL8723BE_ADAPTER Adapter = (PRTL8723BE_ADAPTER)Context;

    Adapter->TxFrameCount++;

    /*
     * A firmware that sends no transmit reports would make every keep-alive
     * look unanswered and end the link every half minute.  Until the first
     * report has been seen, the probe counts as delivered when the DMA
     * engine took it; beacon loss still ends a link whose AP has gone.
     */
    if (Cookie == RTL8723BE_COOKIE_PROBE && Adapter->TxReportsSeen == 0 &&
        Adapter->ProbeOutstanding)
    {
        ULONG64 Now = KeQueryInterruptTime();

        Adapter->ProbeOutstanding = FALSE;
        AR9485LinkMonOnTxDone(&Adapter->LinkMon, Now, TRUE);
        AR9485LinkMonOnProbeDone(&Adapter->LinkMon, Now, TRUE);
    }

    if (Cookie != NULL && Cookie != RTL8723BE_COOKIE_PROBE)
    {
        PNET_BUFFER_LIST Nbl = (PNET_BUFFER_LIST)Cookie;

        NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_SUCCESS;
        NdisMSendNetBufferListsComplete(Adapter->MiniportAdapterHandle, Nbl,
                                        KeGetCurrentIrql() == DISPATCH_LEVEL ?
                                        NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0);
    }

    if (InterlockedDecrement(&Adapter->TxPending) == 0)
        KeSetEvent(&Adapter->TxIdleEvent, IO_NO_INCREMENT, FALSE);
}

/* Pause and halt: everything handed to the rings has come back.  The chip
 * worker reclaims descriptors; if it is gone, nothing will, so stop
 * waiting after a while (Rtl8723HwStop gives the rest back). */
VOID
RTL8723BEWaitTxIdle(_In_ PRTL8723BE_ADAPTER Adapter)
{
    LARGE_INTEGER Timeout;

    Timeout.QuadPart = -10000LL * 2000;
    if (InterlockedCompareExchange(&Adapter->TxPending, 0, 0) != 0 &&
        KeWaitForSingleObject(&Adapter->TxIdleEvent, Executive, KernelMode,
                              FALSE, &Timeout) == STATUS_TIMEOUT)
        DPRINT1("RTL8723BE: %ld frames still on the rings\n", Adapter->TxPending);
}

/* Copy one NET_BUFFER, which may span several MDLs, into a flat buffer. */
static ULONG
RTL8723BELinearizeNetBuffer(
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
RTL8723BEFrameIsExempt(
    _In_ PRTL8723BE_ADAPTER Adapter,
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
RTL8723BESendNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags)
{
    PRTL8723BE_ADAPTER Adapter = (PRTL8723BE_ADAPTER)MiniportAdapterContext;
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
        UCHAR Frame[RTL8723BE_TX_BUFFER_SIZE];
        ULONG Length;
        ULONG Kind = RTL8723BE_TX_DATA;
        ULONG Security = RTL8723BE_SEC_NONE;
        NDIS_STATUS Status = NDIS_STATUS_FAILURE;

        NET_BUFFER_LIST_NEXT_NBL(Current) = NULL;

        /*
         * nwifi hands down one 802.11 frame per NBL.  A chain of several
         * NET_BUFFERs would need one transfer each and a way to complete
         * the NBL only after the last of them; nothing above us builds one,
         * so reject it rather than transmit a truncated frame.
         */
        if (Adapter->MlmeState != RTL8723BEMlmeAssociated ||
            NetBuffer == NULL || NET_BUFFER_NEXT_NB(NetBuffer) != NULL)
            goto Reject;

        Length = NET_BUFFER_DATA_LENGTH(NetBuffer);
        if (Length < DOT11_MAC_HEADER_LEN)
            goto Reject;

        /* Leave room for the CCMP header inserted below. */
        if (Length + DOT11_CCMP_HEADER_LEN > sizeof(Frame))
            goto Reject;
        if (RTL8723BELinearizeNetBuffer(NetBuffer, Frame, sizeof(Frame)) != Length)
            goto Reject;

        RTL8723BELogDhcp(Adapter, Frame + DOT11_MAC_HEADER_LEN,
                         Length - DOT11_MAC_HEADER_LEN, TRUE);

        if (RTL8723BEFrameIsExempt(Adapter, Current, Frame, Length))
        {
            /* EAPOL and friends: the lowest rate, like mac80211's
             * IEEE80211_TX_CTL_USE_MINRATE, so the handshake survives a
             * marginal link. */
            Kind = RTL8723BE_TX_DATA_LOWRATE;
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
            Security = RTL8723BE_SEC_CCMP;
        }

        Status = RTL8723BETransmitFrame(Adapter, Frame, Length, Kind, Security,
                                        Current);
        if (Status == NDIS_STATUS_SUCCESS)
        {
            /* The TX-done callback owns the NBL now. */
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
RTL8723BECancelSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID CancelId)
{
    /* Frames go straight onto the rings; there is no queue to walk for a
     * cancel id. */
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(CancelId);
}
