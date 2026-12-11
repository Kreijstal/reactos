/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Receive path: frame dispatch, data indication, scanning
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Frames arrive on the receive ring, which the hardware layer walks
 * (Rtl8723HwReceive) on the chip worker when the interrupt wakes it; each
 * one reaches RTL8723BEReceiveFrame() with its receive-descriptor facts.
 * From there on this is the ar9485 station's receive logic (by way of
 * rtw88) -- BSS bookkeeping, the MLME rendezvous, the data path to nwifi
 * -- with the cipher handling the RTL8723BE needs, which is the RTL8821C's:
 *
 *   - every frame carries its FCS (RCR APP_FCS), which goes first;
 *   - a frame the MAC decrypted keeps its IV and trailer (CCMP MIC, or
 *     TKIP MIC + ICV) exactly as under mac80211 without the *_STRIPPED
 *     flags, so the strip is the same as ar9485's;
 *   - Michael is never checked by this MAC (rtlwifi has mac80211 do it), so
 *     every TKIP frame gets the software check of tkiprx.h;
 *   - a protected frame the MAC did not decrypt has no key behind it here
 *     and is dropped.
 *
 * QoS data is accepted too: the QoS control field is removed so nwifi sees
 * the plain data frame it translates.
 */

#include "rtl8723be.h"
#include "rtlwifi/rtl8723be_hw.h"

#define NDEBUG
#include <debug.h>

/* DESC92C_RATE* (rtlwifi wifi.h) to 500 kbit/s units, legacy rates only. */
static const UCHAR RTL8723BEDescRateTo500k[12] =
{
    2, 4, 11, 22,                       /* CCK 1, 2, 5.5, 11 */
    12, 18, 24, 36, 48, 72, 96, 108     /* OFDM 6..54 */
};

static ULONG ChannelFrequency(ULONG Channel)
{
    if (Channel == 14)
        return 2484;
    if (Channel <= 13)
        return 2407 + Channel * 5;
    return 5000 + Channel * 5;
}

/* ================================================================== *
 *  Scan bookkeeping
 * ================================================================== */

static VOID RememberBss(PRTL8723BE_ADAPTER Adapter, PUCHAR Frame, ULONG Length,
                        ULONG Frequency, LONG Rssi)
{
    PRTL8723BE_BSS Bss = NULL;
    ULONG i, IeLength;
    if (Length < 36)
        return;
    for (i = 0; i < Adapter->BssCount; ++i) {
        if (RtlCompareMemory(Adapter->Bss[i].Bssid, Frame + 16, 6) == 6) {
            Bss = &Adapter->Bss[i];
            break;
        }
    }
    if (!Bss) {
        if (Adapter->BssCount == RTL8723BE_MAX_BSS)
            return;
        Bss = &Adapter->Bss[Adapter->BssCount++];
        RtlZeroMemory(Bss, sizeof(*Bss));
        RtlCopyMemory(Bss->Bssid, Frame + 16, 6);
    }
    Bss->Rssi = Rssi;
    Bss->HostTimestamp = KeQueryInterruptTime();
    Bss->BeaconPeriod = Frame[32] | ((USHORT)Frame[33] << 8);
    Bss->CapabilityInformation = Frame[34] | ((USHORT)Frame[35] << 8);
    IeLength = min(Length - 36, (ULONG)RTL8723BE_MAX_BSS_IE_SIZE);
    Bss->IeLength = IeLength;
    RtlCopyMemory(Bss->Ies, Frame + 36, IeLength);

    /* The channel a BSS lives on is the one its beacon names in the DS
     * Parameter Set IE (id 3), NOT the channel this radio was tuned to when
     * the beacon arrived: 2.4 GHz channels overlap, a strong AP is heard two
     * or three channels either side of its own, the scan sweeps 1..13 and
     * the LAST hearing used to win -- so a channel-6 AP was remembered on
     * channel 8 and the connect then tuned 10 MHz off it, where the AP never
     * decodes a frame from us.  Fall back to the receive channel only for a
     * beacon without a DS Parameter Set. */
    Bss->ChannelMHz = Frequency;
    {
        PUCHAR Ie = Bss->Ies;
        ULONG Left = IeLength;
        while (Left >= 2 && (ULONG)Ie[1] + 2 <= Left) {
            if (Ie[0] == 3 && Ie[1] == 1) {
                if (Ie[2] >= 1 && Ie[2] <= 14)
                    Bss->ChannelMHz = ChannelFrequency(Ie[2]);
                break;
            }
            Left -= Ie[1] + 2;
            Ie += Ie[1] + 2;
        }
    }
}

/* ================================================================== *
 *  Data-frame indication
 * ================================================================== */

/*
 * Hand one 802.11 data frame to NDIS.  The indication uses
 * NDIS_RECEIVE_FLAGS_RESOURCES, which makes it synchronous: NDIS copies what
 * it needs before returning, so the bulk-in buffer can be resubmitted as
 * soon as the walk over it is done.
 */
/*
 * The bring-up log's view of DHCP: one line per DHCP message this station
 * sends or receives (Payload is what follows the 802.11 header, LLC/SNAP
 * first), so a boot log shows whether the link carried an address
 * exchange and how far it got.  Nothing depends on it.
 */
VOID
RTL8723BELogDhcp(_In_ PRTL8723BE_ADAPTER Adapter, _In_reads_bytes_(Length) const UCHAR *Payload,
                 _In_ ULONG Length, _In_ BOOLEAN Transmit)
{
    static const char *Names[] = { "?", "DISCOVER", "OFFER", "REQUEST", "DECLINE",
                                   "ACK", "NAK", "RELEASE", "INFORM" };
    const UCHAR *Ip, *Udp, *Opt, *End;
    ULONG IpLength;
    UCHAR Type = 0;

    UNREFERENCED_PARAMETER(Adapter);
    /* LLC/SNAP + IPv4 header + UDP header + BOOTP (236) + cookie */
    if (Length < 8 + 20 + 8 + 236 + 4 || Payload[0] != 0xaa || Payload[1] != 0xaa ||
        Payload[6] != 0x08 || Payload[7] != 0x00)
        return;
    Ip = Payload + 8;
    IpLength = (Ip[0] & 0x0f) * 4;
    if ((Ip[0] >> 4) != 4 || Ip[9] != 17 || IpLength < 20 ||
        8 + IpLength + 8 + 236 + 4 > Length)
        return;
    Udp = Ip + IpLength;
    if (!((Udp[1] == 67 && Udp[3] == 68 && Udp[0] == 0 && Udp[2] == 0) ||
          (Udp[1] == 68 && Udp[3] == 67 && Udp[0] == 0 && Udp[2] == 0)))
        return;
    Opt = Udp + 8 + 236 + 4;
    End = Payload + Length;
    while (Opt + 2 <= End && Opt[0] != 0xff)
    {
        if (Opt[0] == 0)
        {
            Opt++;
            continue;
        }
        if (Opt[0] == 53 && Opt[1] == 1 && Opt + 3 <= End)
        {
            Type = Opt[2];
            break;
        }
        Opt += 2 + Opt[1];
    }
    DPRINT1("RTL8723BE: DHCP %s %s, yiaddr %u.%u.%u.%u%s\n",
            Type < RTL_NUMBER_OF(Names) ? Names[Type] : "?",
            Transmit ? "sent" : "received",
            Udp[8 + 16], Udp[8 + 17], Udp[8 + 18], Udp[8 + 19],
            Type == 5 ? " -- address assigned" : "");
}

static VOID IndicateDataFrame(PRTL8723BE_ADAPTER Adapter, PUCHAR Frame,
                              ULONG Length, LONG Rssi, ULONG Rate)
{
    PMDL Mdl;
    PNET_BUFFER_LIST Nbl;
    DOT11_EXTSTA_RECV_CONTEXT RecvContext;

    if (Adapter->RxNblPool == NULL)
        return;

    Mdl = NdisAllocateMdl(Adapter->MiniportAdapterHandle, Frame, Length);
    if (Mdl == NULL)
    {
        Adapter->RxErrorCount++;
        return;
    }

    Nbl = NdisAllocateNetBufferAndNetBufferList(Adapter->RxNblPool, 0, 0,
                                                Mdl, 0, Length);
    if (Nbl == NULL)
    {
        NdisFreeMdl(Mdl);
        Adapter->RxErrorCount++;
        return;
    }

    NdisZeroMemory(&RecvContext, sizeof(RecvContext));
    RecvContext.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    RecvContext.Header.Revision = DOT11_EXTSTA_RECV_CONTEXT_REVISION_1;
    RecvContext.Header.Size = sizeof(RecvContext);
    RecvContext.uPhyId = 0;
    RecvContext.uChCenterFrequency = Adapter->CurrentChannelMHz;
    RecvContext.usNumberOfMPDUsReceived = 1;
    RecvContext.lRSSI = Rssi;
    RecvContext.ucDataRate = (UCHAR)Rate;

    Nbl->SourceHandle = Adapter->MiniportAdapterHandle;
    NET_BUFFER_LIST_INFO(Nbl, MediaSpecificInformation) = &RecvContext;
    NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_SUCCESS;

    Adapter->RxFrameCount++;
    if (Length > DOT11_MAC_HEADER_LEN)
        RTL8723BELogDhcp(Adapter, Frame + DOT11_MAC_HEADER_LEN,
                         Length - DOT11_MAC_HEADER_LEN, FALSE);
    /* Split by destination.  The 802.11 header is still in front of the
     * frame here, so Address1 is the DA for every direction a station
     * receives. */
    if (Frame[4] & 0x01)
    {
        static const UCHAR Broadcast[DOT11_ADDR_LEN] =
            { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
        if (RtlCompareMemory(Frame + 4, Broadcast, DOT11_ADDR_LEN) ==
            DOT11_ADDR_LEN)
            Adapter->RxBroadcastCount++;
        else
            Adapter->RxMulticastCount++;
    }
    else
        Adapter->RxUnicastCount++;

    NdisMIndicateReceiveNetBufferLists(Adapter->MiniportAdapterHandle, Nbl,
                                       NDIS_DEFAULT_PORT_NUMBER, 1,
                                       NDIS_RECEIVE_FLAGS_RESOURCES);

    NdisFreeNetBufferList(Nbl);
    NdisFreeMdl(Mdl);
}

/* Turn a QoS data frame into the plain data frame nwifi translates: drop
 * the two-byte QoS control field after a three-address header. */
static PUCHAR
StripQos(PUCHAR Frame, PULONG Length)
{
    if (!(Frame[0] & DOT11_FC0_SUBTYPE_QOS_DATA) ||
        (Frame[1] & 0x03) == 0x03 ||          /* four-address */
        (Frame[1] & 0x80) ||                  /* +HTC: header longer still */
        *Length < DOT11_MAC_HEADER_LEN + 2)
        return Frame;

    RtlMoveMemory(Frame + 2, Frame, DOT11_MAC_HEADER_LEN);
    Frame += 2;
    Frame[0] &= (UCHAR)~DOT11_FC0_SUBTYPE_QOS_DATA;
    *Length -= 2;
    return Frame;
}

static VOID DispatchFrame(PRTL8723BE_ADAPTER Adapter, PUCHAR Frame, ULONG Length,
                          const RTL8723BE_RX_INFO *Info)
{
    UCHAR Type = Frame[0] & DOT11_FC0_TYPE_MASK;
    UCHAR Subtype = Frame[0] & DOT11_FC0_SUBTYPE_MASK;
    ULONG Frequency = Info->Frequency;
    LONG Rssi = Info->Rssi;
    ULONG Rate = Info->Rate < RTL_NUMBER_OF(RTL8723BEDescRateTo500k) ?
                 RTL8723BEDescRateTo500k[Info->Rate] : 0;

    if (Length < DOT11_MAC_HEADER_LEN || Length > RTL8723BE_MAX_RX_FRAME)
        return;

    if (Type == DOT11_FC0_TYPE_MGMT)
    {
        if (Subtype == DOT11_FC0_SUBTYPE_BEACON ||
            Subtype == DOT11_FC0_SUBTYPE_PROBE_RESP)
        {
            RememberBss(Adapter, Frame, Length, Frequency, Rssi);

            /* Feed the connection monitor while the beacon is our own
             * BSS's. */
            if (Adapter->MlmeState == RTL8723BEMlmeAssociated &&
                RtlCompareMemory(Frame + 16, Adapter->Bssid, DOT11_ADDR_LEN) ==
                    DOT11_ADDR_LEN)
                AR9485LinkMonOnBeacon(&Adapter->LinkMon, KeQueryInterruptTime());
        }

        RTL8723BEMlmeReceiveManagement(Adapter, Frame, Length, Info->Decrypted);
        return;
    }

    if (Type != DOT11_FC0_TYPE_DATA)
        return;

    /* Only frames from the BSS we hold, and only while we hold it. */
    if (Adapter->MlmeState != RTL8723BEMlmeAssociated)
        return;
    if (RtlCompareMemory(Frame + 10, Adapter->Bssid, DOT11_ADDR_LEN) !=
        DOT11_ADDR_LEN)
        return;

    /* Null data (with or without QoS) is a keep-alive with no payload. */
    if (Subtype & 0x40)
    {
        if ((++Adapter->RxDropSubtype % 1000) == 1)
            DPRINT1("RTL8723BE: dropped data subtype 0x%02x #%lu\n", Subtype,
                    Adapter->RxDropSubtype);
        return;
    }

    if (Frame[1] & DOT11_FC1_PROTECTED)
    {
        ULONG MacHeaderLen = AR9485RxMacHeaderLen(Frame, Length);
        ULONG KeyId, Cipher;
        ULONG IvLen = DOT11_CCMP_HEADER_LEN;
        ULONG TrailerLen = DOT11_CCMP_MIC_LEN;

        if (MacHeaderLen == 0)
        {
            Adapter->RxCryptoErrorCount++;
            Adapter->RxDropShort++;
            return;
        }

        if (!Info->Decrypted || Info->IcvError)
        {
            PULONG Counter = Info->IcvError ? &Adapter->RxDropDecrypt
                                            : &Adapter->RxDropKeyMiss;
            Adapter->RxCryptoErrorCount++;
            if ((++*Counter % 1000) == 1)
                DPRINT1("RTL8723BE: protected data %s #%lu, da %02x:..:%02x\n",
                        Info->IcvError ? "ICV ERROR" : "NOT DECRYPTED (no key)",
                        *Counter, Frame[4], Frame[9]);
            return;
        }

        /* The IV's key ID says which key decrypted the frame: 0 = the
         * pairwise key, 1-3 = a group key. */
        KeyId = AR9485TkipRxKeyId(Frame, Length, MacHeaderLen);
        Cipher = (KeyId == 0) ? Adapter->UnicastCipher
                              : Adapter->MulticastCipher;

        if (KeyId != 0 && !(Adapter->GroupKeyMask & (1UL << KeyId)) &&
            (++Adapter->RxGroupUnknownKeyId % 1000) == 1)
            DPRINT1("RTL8723BE: group frame under key ID %lu, slots held 0x%lx "
                    "(last installed %lu) #%lu\n",
                    KeyId, Adapter->GroupKeyMask, Adapter->LastGroupKeyId,
                    Adapter->RxGroupUnknownKeyId);

        if (Cipher == DOT11_CIPHER_ALGO_TKIP)
        {
            UCHAR Computed[8];
            int MicResult;
            const UCHAR *MicKey = AR9485TkipGroupMicGet(&Adapter->GroupRxMic, KeyId);

            IvLen = DOT11_TKIP_HEADER_LEN;
            TrailerLen = AR9485_TKIP_TRAILER_LEN;
            Adapter->RxGroupTkipCount++;

            if (MicKey == NULL)
            {
                Adapter->RxCryptoErrorCount++;
                if ((++Adapter->RxGroupNoKeyCount % 1000) == 1)
                    DPRINT1("RTL8723BE: TKIP frame but no RX MIC key #%lu (keyid %lu)\n",
                            Adapter->RxGroupNoKeyCount, KeyId);
                return;
            }

            MicResult = AR9485TkipRxCheckMic(Frame, Length, MacHeaderLen,
                                             MicKey, Computed);
            if (MicResult != AR9485_TKIPRX_OK)
            {
                Adapter->RxCryptoErrorCount++;
                if (MicResult == AR9485_TKIPRX_SHORT)
                    Adapter->RxDropShort++;
                else if ((++Adapter->RxDropMichael % 100) == 1)
                    DPRINT1("RTL8723BE: TKIP Michael MISMATCH #%lu\n",
                            Adapter->RxDropMichael);
                return;
            }
            Adapter->RxGroupMicOkCount++;
        }

        Length = AR9485RxStripCipher(Frame, Length, MacHeaderLen, IvLen,
                                     TrailerLen);
        if (Length == 0)
        {
            Adapter->RxCryptoErrorCount++;
            if ((++Adapter->RxDropShort % 1000) == 1)
                DPRINT1("RTL8723BE: protected data too short for %lu+%lu trailer #%lu\n",
                        IvLen, TrailerLen, Adapter->RxDropShort);
            return;
        }
        Frame += IvLen;
    }

    if (Frame[0] & DOT11_FC0_SUBTYPE_QOS_DATA)
    {
        PUCHAR Plain = StripQos(Frame, &Length);

        if (Plain == Frame)
        {
            if ((++Adapter->RxDropQos % 1000) == 1)
                DPRINT1("RTL8723BE: dropped QoS data with a header nwifi cannot take #%lu\n",
                        Adapter->RxDropQos);
            return;
        }
        Frame = Plain;
    }

    IndicateDataFrame(Adapter, Frame, Length, Rssi, Rate);
}

/* ================================================================== *
 *  From the bulk-in walker
 * ================================================================== */

void
RTL8723BEReceiveFrame(void *Context, unsigned char *Frame, unsigned int Length,
                  const RTL8723BE_RX_INFO *Info)
{
    PRTL8723BE_ADAPTER Adapter = (PRTL8723BE_ADAPTER)Context;

    /* A frame whose FCS failed is noise; rtlwifi drops it before mac80211
     * (_rtl_pci_rx_interrupt). */
    if (Info->CrcError || Length < DOT11_MAC_HEADER_LEN + DOT11_FCS_LEN)
    {
        Adapter->RxErrorCount++;
        return;
    }

    Adapter->RxTotalFrames++;

    /* The first few frames after bring-up, for the boot log: proof that the
     * receive path works end to end on real hardware. */
    if (Adapter->RxFirstFramesLogged < 3)
    {
        Adapter->RxFirstFramesLogged++;
        DPRINT1("RTL8723BE: rx #%lu: fc %02x%02x len %lu from %02x:%02x:%02x:%02x:%02x:%02x "
                "on %lu MHz, %ld dBm, rate %u%s\n",
                Adapter->RxFirstFramesLogged, Frame[0], Frame[1], Length,
                Frame[10], Frame[11], Frame[12], Frame[13], Frame[14], Frame[15],
                Info->Frequency, Info->Rssi, Info->Rate,
                Info->Decrypted ? " (decrypted)" : "");
    }

    DispatchFrame(Adapter, Frame, Length - DOT11_FCS_LEN, Info);
}

/*
 * The chip worker's receive step: hand every completed bulk-in buffer to
 * the hardware layer (which calls RTL8723BEReceiveFrame per frame and queues
 * C2H packets), then let it process those and run its watchdog.
 */
ULONG
RTL8723BEPollReceive(_In_ PRTL8723BE_ADAPTER Adapter)
{
    ULONG Frames;

    if (Adapter->Hw == NULL || !Adapter->HwStarted)
        return 0;

    Frames = Rtl8723HwReceive(Adapter->Hw, RTL8723BEReceiveFrame, Adapter);
    Rtl8723HwService(Adapter->Hw);

    /* A heartbeat for the boot log, once a minute. */
    {
        ULONG64 Now = KeQueryInterruptTime();

        if (Now - Adapter->LastHeartbeatTime > 600000000ULL)
        {
            unsigned int Isr, IsrRx, IsrTx;

            Adapter->LastHeartbeatTime = Now;
            Rtl8723HwInterruptCounts(Adapter->Hw, &Isr, &IsrRx, &IsrTx);
            DPRINT1("RTL8723BE: heartbeat: state %d, rx %I64u (data uc %I64u bc %I64u), "
                    "tx %I64u (ring full %lu, pending %ld), ISR calls %ld, interrupts %u "
                    "(rx %u tx %u), DPCs %ld, TX reports %lu\n",
                    Adapter->MlmeState, Adapter->RxFirstFramesLogged ?
                    Adapter->RxTotalFrames : 0, Adapter->RxUnicastCount,
                    Adapter->RxBroadcastCount, Adapter->TxFrameCount,
                    Adapter->TxRingFull, Adapter->TxPending, Adapter->IsrCalls,
                    Isr, IsrRx, IsrTx,
                    Adapter->DpcCount, Adapter->TxReportsSeen);
        }
    }
    return Frames;
}

/* ================================================================== *
 *  Scanning
 * ================================================================== */

VOID RTL8723BEIndicateScanConfirm(PRTL8723BE_ADAPTER Adapter, NDIS_STATUS ScanStatus)
{
    NDIS_STATUS_INDICATION Indication;

    NdisZeroMemory(&Indication, sizeof(Indication));
    Indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    Indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    Indication.Header.Size = sizeof(Indication);
    Indication.SourceHandle = Adapter->MiniportAdapterHandle;
    Indication.StatusCode = NDIS_STATUS_DOT11_SCAN_CONFIRM;
    Indication.StatusBuffer = &ScanStatus;
    Indication.StatusBufferSize = sizeof(ScanStatus);
    NdisMIndicateStatusEx(Adapter->MiniportAdapterHandle, &Indication);
}

/*
 * The channels a scan visits: 2.4 GHz 1-13 (the RTL8723BE has no 5 GHz
 * radio).  Probe requests go out only on 1-11, which every regulatory
 * domain allows; on 12 and 13 the scan is passive and hears beacons.
 */
static const UCHAR RTL8723BEScanChannels[] =
{
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13
};

#define RTL8723BE_SCAN_DWELL_MS     110

static VOID
RTL8723BESendProbeRequest(_In_ PRTL8723BE_ADAPTER Adapter)
{
    static const UCHAR Broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    static const UCHAR Rates[] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
    static const UCHAR ExtRates[] = { 0x30, 0x48, 0x60, 0x6c };
    UCHAR Frame[DOT11_MAC_HEADER_LEN + 2 + DOT11_SSID_MAX_LENGTH + 2 + 8 + 2 + 4];
    PDOT11_MAC_HEADER_3ADDR Header = (PDOT11_MAC_HEADER_3ADDR)Frame;
    ULONG Length = DOT11_MAC_HEADER_LEN;

    NdisZeroMemory(Frame, sizeof(Frame));
    Header->FrameControl[0] = DOT11_FC0_TYPE_MGMT | DOT11_FC0_SUBTYPE_PROBE_REQ;
    NdisMoveMemory(Header->Address1, Broadcast, 6);
    NdisMoveMemory(Header->Address2, Adapter->CurrentMacAddress, 6);
    NdisMoveMemory(Header->Address3, Broadcast, 6);

    /* The SSID nwifi asked for, so a hidden network answers too; the
     * wildcard otherwise. */
    Frame[Length++] = DOT11_IE_SSID;
    Frame[Length++] = (UCHAR)Adapter->DesiredSsid.uSSIDLength;
    NdisMoveMemory(&Frame[Length], Adapter->DesiredSsid.ucSSID,
                   Adapter->DesiredSsid.uSSIDLength);
    Length += Adapter->DesiredSsid.uSSIDLength;
    Frame[Length++] = DOT11_IE_SUPPORTED_RATES;
    Frame[Length++] = sizeof(Rates);
    NdisMoveMemory(&Frame[Length], Rates, sizeof(Rates));
    Length += sizeof(Rates);
    Frame[Length++] = DOT11_IE_EXTENDED_RATES;
    Frame[Length++] = sizeof(ExtRates);
    NdisMoveMemory(&Frame[Length], ExtRates, sizeof(ExtRates));
    Length += sizeof(ExtRates);

    (VOID)RTL8723BETransmitFrame(Adapter, Frame, Length, RTL8723BE_TX_MGMT,
                                 RTL8723BE_SEC_NONE, NULL);
}

VOID RTL8723BERunScan(PRTL8723BE_ADAPTER Adapter)
{
    ULONG i;
    NDIS_STATUS ScanStatus = NDIS_STATUS_SUCCESS;
    ULONG64 Start = KeQueryInterruptTime();

    /* The chip worker only runs a scan from MlmeIdle: retuning across the
     * band would take an association with it. */
    NT_ASSERT(Adapter->MlmeState == RTL8723BEMlmeIdle);

    Adapter->ScanInProgress = TRUE;
    Adapter->BssCount = 0;

    Rtl8723HwScanStart(Adapter->Hw);

    for (i = 0; i < RTL_NUMBER_OF(RTL8723BEScanChannels) &&
         !(Adapter->Flags & RTL8723BE_FLAG_HALTING); ++i)
    {
        UCHAR Channel = RTL8723BEScanChannels[i];
        ULONG64 Deadline;

        RTL8723BETune(Adapter, ChannelFrequency(Channel));
        /* What arrived before the retune was heard on the old channel. */
        RTL8723BEPollReceive(Adapter);

        if (Channel <= 11)
            RTL8723BESendProbeRequest(Adapter);

        Deadline = KeQueryInterruptTime() + RTL8723BE_SCAN_DWELL_MS * 10000ULL;
        while (KeQueryInterruptTime() < Deadline &&
               !(Adapter->Flags & RTL8723BE_FLAG_HALTING))
        {
            LARGE_INTEGER Interval;

            Interval.QuadPart = -10000LL * 10;
            KeWaitForSingleObject(&Adapter->ChipWake, Executive, KernelMode,
                                  FALSE, &Interval);
            RTL8723BEPollReceive(Adapter);
        }
    }

    Rtl8723HwScanComplete(Adapter->Hw);
    Adapter->ScanInProgress = FALSE;

    if (!(Adapter->Flags & RTL8723BE_FLAG_HALTING))
    {
        RTL8723BETune(Adapter, RTL8723BE_DEFAULT_CHANNEL_MHZ);

        DPRINT1("RTL8723BE: scan complete: %lu BSSes in %I64u ms\n",
                Adapter->BssCount, (KeQueryInterruptTime() - Start) / 10000ULL);
        for (i = 0; i < Adapter->BssCount && i < 8; ++i)
        {
            PRTL8723BE_BSS Bss = &Adapter->Bss[i];
            UCHAR Ssid[DOT11_SSID_MAX_LENGTH + 1];
            ULONG SsidLength = 0;

            if (Bss->IeLength >= 2 && Bss->Ies[0] == DOT11_IE_SSID)
            {
                SsidLength = min((ULONG)Bss->Ies[1], (ULONG)DOT11_SSID_MAX_LENGTH);
                NdisMoveMemory(Ssid, Bss->Ies + 2, SsidLength);
            }
            Ssid[SsidLength] = 0;
            DPRINT1("RTL8723BE:   %02x:%02x:%02x:%02x:%02x:%02x %4lu MHz %4ld dBm '%s'\n",
                    Bss->Bssid[0], Bss->Bssid[1], Bss->Bssid[2], Bss->Bssid[3],
                    Bss->Bssid[4], Bss->Bssid[5], Bss->ChannelMHz, Bss->Rssi, Ssid);
        }
        RTL8723BEIndicateScanConfirm(Adapter, ScanStatus);
    }
}

NDIS_STATUS RTL8723BEStartScan(PRTL8723BE_ADAPTER Adapter)
{
    if (Adapter->ChipThread == NULL || Adapter->ScanInProgress)
        return NDIS_STATUS_MEDIA_BUSY;
    /*
     * A scan retunes across both bands, which no association survives.
     * Refusing is better than silently dropping a link the caller did not
     * ask us to drop; nwifi retries once the user disconnects.
     */
    if (Adapter->MlmeState != RTL8723BEMlmeIdle)
        return NDIS_STATUS_MEDIA_BUSY;

    /* The command slot holds one request: a scan must not overwrite a
     * connect the worker has not picked up yet. */
    if (!AR9485CmdPostScan(&Adapter->ChipCommand))
        return NDIS_STATUS_MEDIA_BUSY;
    KeSetEvent(&Adapter->ChipWake, IO_NO_INCREMENT, FALSE);
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS RTL8723BEBuildBssList(PRTL8723BE_ADAPTER Adapter,
                               PNDIS_OID_REQUEST Request)
{
    ULONG i, Payload = 0, Total, BufferLength;
    PUCHAR Cursor;
    PDOT11_BYTE_ARRAY Array;
    BufferLength = Request->DATA.QUERY_INFORMATION.InformationBufferLength;
    for (i = 0; i < Adapter->BssCount; ++i)
        Payload += FIELD_OFFSET(DOT11_BSS_ENTRY, ucBuffer) + Adapter->Bss[i].IeLength;
    Total = FIELD_OFFSET(DOT11_BYTE_ARRAY, ucBuffer) + Payload;
    Request->DATA.QUERY_INFORMATION.BytesNeeded = Total;
    if (BufferLength < Total) {
        Request->DATA.QUERY_INFORMATION.BytesWritten = 0;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }
    Array = Request->DATA.QUERY_INFORMATION.InformationBuffer;
    RtlZeroMemory(Array, Total);
    Array->Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Array->Header.Revision = DOT11_BYTE_ARRAY_REVISION_1;
    Array->Header.Size = sizeof(DOT11_BYTE_ARRAY);
    Array->uNumOfBytes = Array->uTotalNumOfBytes = Payload;
    Cursor = Array->ucBuffer;
    for (i = 0; i < Adapter->BssCount; ++i) {
        PRTL8723BE_BSS Source = &Adapter->Bss[i];
        PDOT11_BSS_ENTRY Entry = (PDOT11_BSS_ENTRY)Cursor;
        Entry->PhySpecificInfo.uChCenterFrequency = Source->ChannelMHz;
        RtlCopyMemory(Entry->dot11BSSID, Source->Bssid, 6);
        Entry->dot11BSSType = dot11_BSS_type_infrastructure;
        Entry->lRSSI = Source->Rssi;
        Entry->uLinkQuality = Source->Rssi >= -50 ? 100 :
                              Source->Rssi <= -100 ? 0 :
                              (ULONG)(2 * (Source->Rssi + 100));
        Entry->bInRegDomain = TRUE;
        Entry->usBeaconPeriod = Source->BeaconPeriod;
        /* When it was last heard, not when it is being listed: an entry
         * from a scan minutes ago must not look fresh. */
        Entry->ullHostTimestamp = Source->HostTimestamp;
        Entry->usCapabilityInformation = Source->CapabilityInformation;
        Entry->uBufferLength = Source->IeLength;
        RtlCopyMemory(Entry->ucBuffer, Source->Ies, Source->IeLength);
        Cursor += FIELD_OFFSET(DOT11_BSS_ENTRY, ucBuffer) + Source->IeLength;
    }
    Request->DATA.QUERY_INFORMATION.BytesWritten = Total;
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS RTL8723BEInitializeReceiver(PRTL8723BE_ADAPTER Adapter)
{
    NET_BUFFER_LIST_POOL_PARAMETERS PoolParameters;

    NdisZeroMemory(&PoolParameters, sizeof(PoolParameters));
    PoolParameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    PoolParameters.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParameters.Header.Size = sizeof(PoolParameters);
    PoolParameters.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    PoolParameters.fAllocateNetBuffer = TRUE;
    PoolParameters.ContextSize = 0;
    PoolParameters.PoolTag = RTL8723BE_TAG;
    PoolParameters.DataSize = 0;

    Adapter->RxNblPool =
        NdisAllocateNetBufferListPool(Adapter->MiniportAdapterHandle,
                                      &PoolParameters);
    return Adapter->RxNblPool != NULL ? NDIS_STATUS_SUCCESS : NDIS_STATUS_RESOURCES;
}

VOID RTL8723BEShutdownReceiver(PRTL8723BE_ADAPTER Adapter)
{
    if (Adapter->RxNblPool != NULL)
    {
        NdisFreeNetBufferListPool(Adapter->RxNblPool);
        Adapter->RxNblPool = NULL;
    }
}

VOID NTAPI RTL8723BEReturnNetBufferLists(NDIS_HANDLE Context,
                                      PNET_BUFFER_LIST NetBufferLists,
                                      ULONG ReturnFlags)
{
    /*
     * Receives are indicated with NDIS_RECEIVE_FLAGS_RESOURCES, which lends
     * the NBL to the protocol only for the duration of its callback.  ROS'
     * NDIS hands ownership back through this handler synchronously, from
     * inside NdisMIndicateReceiveNetBufferLists, and the indicating code
     * frees the NBL and its MDL immediately afterwards - so there is
     * genuinely nothing to do here.
     */
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(NetBufferLists);
    UNREFERENCED_PARAMETER(ReturnFlags);
}
