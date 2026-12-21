/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     AR9300-EDMA receive path: beacon scanning, management-frame
 *              delivery to the MLME, and data-frame indication to NDIS.
 *
 * The AR9300 family receives into a FIFO of host buffers whose addresses are
 * handed to AR_LP_RXDP one at a time.  Each buffer carries a 48-byte status
 * block ahead of the frame; the hardware retires them in the order they were
 * posted, so a single index is enough to walk the ring, and a buffer is
 * re-posted the moment its frame has been consumed.
 *
 * The AR9002 family (AR9287) has no receive FIFO.  It walks a linked list of
 * ar5416_desc descriptors that starts at AR_RXDP and writes each frame's
 * status back into its descriptor.  Here every 4 KiB buffer carries its own
 * descriptor in its first AR9002_RX_DESC_SPACE bytes, with ds_data pointing
 * just past it, so the two families share the buffer pool and everything
 * above the descriptor.  A consumed AR9002 buffer is re-appended to the end
 * of the list one round late: the DMA engine may still re-read the link word
 * of the descriptor it completed last (ath9k's rx.buf_hold).
 *
 * Everything here runs on the chip worker (mlme.c).  That is what lets the
 * MLME poll for an authentication response inline instead of needing a
 * rendezvous with a separate receive thread.
 */

#include "ar9485.h"
#include "ath9k/reg.h"
#include "ath9k/ath_reg.h"
#include "ath9k/mac_desc.h"
#include "tkiprx.h"

#define NDEBUG
#include <debug.h>

/* ath9k_rx_filter: unicast, multicast, broadcast, beacons.  Probe responses
 * are management frames addressed to us and need no filter bit of their
 * own. */
#define RX_FILTER_STATION   (0x1 | 0x2 | 0x4 | 0x10)
/* Scanning additionally wants other stations' probe requests, which is how a
 * hidden network can still be spotted. */
#define RX_FILTER_SCAN      (RX_FILTER_STATION | 0x80)

#define RX_DESC_ID          0x168c
#define RX_DESC_ID_MASK     0xffff0000
#define RX_DESC_ID_SHIFT    16
#define RX_DESC_CONTROL_STATUS  0x00004000
#define RX_DESC_TX          0x00008000

/*
 * AR_RxRSSICombined is dB above the noise floor, not dBm.  The scan on boot 66
 * produced 4..49 for 37 real BSSes, and everything downstream -- lRSSI,
 * uLinkQuality here, and WlanSvcRssiToQuality() in wlansvc -- reads its input
 * as dBm, so passing the raw value pinned every network in the list at 100%
 * signal.  ath9k converts identically in ath9k_hw_process_rxdesc_edma():
 * rxs->rs_rssi is the same field, and ath9k_process_rssi() then reports
 * rxs->signal = ah->noise + rs_rssi.
 *
 * We do not read the calibrated noise floor back out of AR_PHY_CCA yet, so
 * this uses ath9k's own fallback for that case, ATH_DEFAULT_NOISE_FLOOR.
 * 0x80 is ATH9K_RSSI_BAD: the hardware could not measure this frame, which is
 * reported as the noise floor rather than as a plausible-looking level.
 */
#define AR9485_DEFAULT_NOISE_FLOOR  (-95)
#define AR9485_RSSI_BAD             0x80

static LONG RssiToDbm(ULONG Combined)
{
    if (Combined == AR9485_RSSI_BAD)
        return AR9485_DEFAULT_NOISE_FLOOR;
    return AR9485_DEFAULT_NOISE_FLOOR + (LONG)(CHAR)Combined;
}

typedef struct _AR9485_RX_STATUS {
    ULONG Info, S1, S2, S3, S4, S5, S6, S7, S8, S9, S10;
    volatile ULONG S11;
} AR9485_RX_STATUS, *PAR9485_RX_STATUS;

C_ASSERT(sizeof(AR9485_RX_STATUS) <= AR9485_RX_STATUS_SIZE);

static ULONG ChannelFrequency(ULONG Channel)
{
    return Channel == 14 ? 2484 : 2407 + Channel * 5;
}

/* ================================================================== *
 *  Ring management
 * ================================================================== */

static VOID PostRxBuffer(PAR9485_ADAPTER Adapter, ULONG Index)
{
    RtlZeroMemory(Adapter->RxBuffers[Index].VirtualAddress,
                  AR9485_RX_STATUS_SIZE);
    KeMemoryBarrier();
    AR9485_WRITE_REG(Adapter, AR_LP_RXDP,
                     Adapter->RxBuffers[Index].PhysicalAddress.LowPart);
}

/* ath9k_hw_setuprxdesc() plus the ds_link/ds_data ath_rx_buf_link() sets:
 * an AR9002 descriptor that ends the list, empty and ready to fill. */
static VOID AR9002SetupRxDesc(PAR9485_ADAPTER Adapter, ULONG Index)
{
    PAR5416_DESC Desc = Adapter->RxBuffers[Index].VirtualAddress;

    Desc->ds_link = 0;
    Desc->ds_data = Adapter->RxBuffers[Index].PhysicalAddress.LowPart +
                    AR9002_RX_DESC_SPACE;
    Desc->ds_ctl0 = 0;
    Desc->ds_ctl1 = (AR9485_RX_BUFFER_SIZE - AR9002_RX_DESC_SPACE) &
                    AR5416_BufLen;
    RtlZeroMemory(&Desc->u.rx, sizeof(Desc->u.rx));
}

/* ath_rx_buf_relink(): put a consumed buffer back at the end of the list
 * and restart the receive engine in case it had run off the old end. */
static VOID AR9002RecycleRxBuffer(PAR9485_ADAPTER Adapter, ULONG Index)
{
    PAR5416_DESC Tail = Adapter->RxBuffers[Adapter->RxTail].VirtualAddress;

    AR9002SetupRxDesc(Adapter, Index);
    KeMemoryBarrier();
    Tail->ds_link = Adapter->RxBuffers[Index].PhysicalAddress.LowPart;
    Adapter->RxTail = Index;
    KeMemoryBarrier();
    /* ath9k_hw_rxena() */
    AR9485_WRITE_REG(Adapter, AR_CR, 0x00000004 /* AR_CR_RXE, pre-AR9300 */);
}

/* ath_startrecv() for the AR9002 family: chain every buffer, point AR_RXDP
 * at the head, enable receive, then open the PCU. */
static VOID AR9002ArmReceiver(PAR9485_ADAPTER Adapter, ULONG Filter)
{
    ULONG i;

    for (i = 0; i < Adapter->RxBufferCount; ++i)
    {
        PAR5416_DESC Desc = Adapter->RxBuffers[i].VirtualAddress;

        AR9002SetupRxDesc(Adapter, i);
        if (i + 1 < Adapter->RxBufferCount)
            Desc->ds_link = Adapter->RxBuffers[i + 1].PhysicalAddress.LowPart;
    }
    KeMemoryBarrier();

    Adapter->RxIndex = 0;
    Adapter->RxTail = Adapter->RxBufferCount - 1;
    Adapter->RxHeld = AR9485_RX_NONE;
    Adapter->RxArmed = TRUE;

    AR9485_WRITE_REG(Adapter, AR_RXDP,
                     Adapter->RxBuffers[0].PhysicalAddress.LowPart);
    AR9485_WRITE_REG(Adapter, AR_CR, 0x00000004 /* AR_CR_RXE, pre-AR9300 */);

    AR9485_WRITE_REG(Adapter, AR_RX_FILTER, Filter);
    AR9485_WRITE_REG(Adapter, AR_MCAST_FIL0, MAXULONG);
    AR9485_WRITE_REG(Adapter, AR_MCAST_FIL1, MAXULONG);
    /* ath9k_hw_startpcureceive() */
    AR9485_WRITE_REG(Adapter, AR_DIAG_SW,
                     AR9485_READ_REG(Adapter, AR_DIAG_SW) &
                     ~(AR_DIAG_RX_DIS | AR_DIAG_RX_ABORT));
}

VOID AR9485ArmReceiver(PAR9485_ADAPTER Adapter)
{
    ULONG i;
    ULONG Filter = (Adapter->ScanInProgress || Adapter->P2p) ? RX_FILTER_SCAN : RX_FILTER_STATION;

    if (Adapter->Ar9002)
    {
        if (Adapter->RxBufferCount != 0)
            AR9002ArmReceiver(Adapter, Filter);
        return;
    }

    AR9485_WRITE_REG(Adapter, AR_DATABUF_SIZE,
                     AR9485_RX_BUFFER_SIZE - AR9485_RX_STATUS_SIZE);
    AR9485_WRITE_REG(Adapter, AR_RX_FILTER, Filter);
    AR9485_WRITE_REG(Adapter, AR_MCAST_FIL0, MAXULONG);
    AR9485_WRITE_REG(Adapter, AR_MCAST_FIL1, MAXULONG);
    AR9485_WRITE_REG(Adapter, AR_DIAG_SW,
                     AR9485_READ_REG(Adapter, AR_DIAG_SW) &
                     ~(AR_DIAG_RX_DIS | AR_DIAG_RX_ABORT));

    for (i = 0; i < Adapter->RxBufferCount; ++i)
        RtlZeroMemory(Adapter->RxBuffers[i].VirtualAddress,
                      AR9485_RX_STATUS_SIZE);
    KeMemoryBarrier();
    for (i = 0; i < Adapter->RxBufferCount; ++i)
        AR9485_WRITE_REG(Adapter, AR_LP_RXDP,
                         Adapter->RxBuffers[i].PhysicalAddress.LowPart);

    Adapter->RxIndex = 0;
    Adapter->RxArmed = TRUE;

    /* ar9003_hw_rx_enable() writes zero here; on an AR9300 part that is what
     * starts the receive engine, not AR_CR_RXE. */
    AR9485_WRITE_REG(Adapter, AR_CR, 0);
}

/* ================================================================== *
 *  Scan bookkeeping
 * ================================================================== */

static VOID RememberBss(PAR9485_ADAPTER Adapter, PUCHAR Frame, ULONG Length,
                        ULONG Frequency, LONG Rssi)
{
    PAR9485_BSS Bss = NULL;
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
        if (Adapter->BssCount == AR9485_MAX_BSS)
            return;
        Bss = &Adapter->Bss[Adapter->BssCount++];
        RtlZeroMemory(Bss, sizeof(*Bss));
        RtlCopyMemory(Bss->Bssid, Frame + 16, 6);
    }
    Bss->Rssi = Rssi;
    Bss->HostTimestamp = KeQueryInterruptTime();
    Bss->BeaconPeriod = Frame[32] | ((USHORT)Frame[33] << 8);
    Bss->CapabilityInformation = Frame[34] | ((USHORT)Frame[35] << 8);
    IeLength = min(Length - 36, (ULONG)AR9485_MAX_BSS_IE_SIZE);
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
 * it needs before returning and never calls MiniportReturnNetBufferLists, so
 * the DMA buffer can go straight back onto the ring afterwards and there is
 * no in-flight-buffer lifetime to track.
 */
static VOID IndicateDataFrame(PAR9485_ADAPTER Adapter, PUCHAR Frame,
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

static VOID DispatchFrame(PAR9485_ADAPTER Adapter, PUCHAR Frame, ULONG Length,
                          ULONG Frequency, ULONG RssiCombined, ULONG Rate,
                          ULONG Status11)
{
    LONG Rssi = RssiToDbm(RssiCombined);
    UCHAR Type = Frame[0] & DOT11_FC0_TYPE_MASK;
    UCHAR Subtype = Frame[0] & DOT11_FC0_SUBTYPE_MASK;

    if (Length < DOT11_MAC_HEADER_LEN || Length > AR9485_MAX_RX_FRAME)
        return;

    if (Adapter->P2p)
    {
        Length = AR9485P2pReceive(Adapter, Frame, Length, Rssi, Status11);
        if (Length)
            IndicateDataFrame(Adapter, Frame, Length, Rssi, Rate);
        return;
    }

    if (Type == DOT11_FC0_TYPE_MGMT)
    {
        if (Subtype == DOT11_FC0_SUBTYPE_BEACON ||
            Subtype == DOT11_FC0_SUBTYPE_PROBE_RESP)
        {
            RememberBss(Adapter, Frame, Length, Frequency, Rssi);

            /* Feed the connection monitor while the frame is our own BSS's,
             * and ANI's beacon RSSI (dB over the noise floor,
             * ath9k_cmn_process_rssi) from its beacons. */
            if (Adapter->MlmeState == AR9485MlmeAssociated &&
                RtlCompareMemory(Frame + 16, Adapter->Bssid, DOT11_ADDR_LEN) ==
                    DOT11_ADDR_LEN)
            {
                AR9485LinkMonOnBeacon(&Adapter->LinkMon, KeQueryInterruptTime());
                if (Subtype == DOT11_FC0_SUBTYPE_BEACON &&
                    RssiCombined != AR9485_RSSI_BAD)
                    AR9485AniOnBeacon(&Adapter->Ani, (CHAR)RssiCombined);
            }
        }

        /* A management frame the AP retransmitted (a deauthentication, an
         * action frame) is acted on once. */
        if (Adapter->MlmeState == AR9485MlmeAssociated &&
            RtlCompareMemory(Frame + 10, Adapter->Bssid, DOT11_ADDR_LEN) ==
                DOT11_ADDR_LEN &&
            AR9485RxDupIsDuplicate(&Adapter->RxDup, Frame, Length))
            return;

        AR9485MlmeReceiveManagement(Adapter, Frame, Length);
        return;
    }

    if (Type != DOT11_FC0_TYPE_DATA)
        return;

    /* Only frames from the BSS we hold, and only while we hold it. */
    if (Adapter->MlmeState != AR9485MlmeAssociated)
        return;
    if (RtlCompareMemory(Frame + 10, Adapter->Bssid, DOT11_ADDR_LEN) !=
        DOT11_ADDR_LEN)
        return;

    /* The AP sends a frame again, Retry set and Sequence Control unchanged,
     * whenever our ACK is lost; the MAC hands us every copy.  Without this
     * tcpip answered one ping up to four times (boot 64, rxdup.h). */
    if (AR9485RxDupIsDuplicate(&Adapter->RxDup, Frame, Length))
        return;

    /* Only plain data frames carry a payload nwifi can translate.  A
     * null-data frame is a keep-alive with nothing above the MAC header, and
     * a QoS data frame has a wider header that neither this driver nor
     * nwifi's translator parses yet. */
    if (Subtype != DOT11_FC0_SUBTYPE_DATA)
    {
        PULONG Counter = (Subtype & DOT11_FC0_SUBTYPE_QOS_DATA) ? &Adapter->RxDropQos
                                                           : &Adapter->RxDropSubtype;
        if ((++*Counter % 1000) == 1)
            DPRINT1("AR9485: dropped data subtype 0x%02x (%s) #%lu, %lu bytes\n",
                    Subtype, (Subtype & DOT11_FC0_SUBTYPE_QOS_DATA) ? "QoS" : "other",
                    *Counter, Length);
        return;
    }

    if (Frame[1] & DOT11_FC1_PROTECTED)
    {
        /* Where the IV starts: the header is 24 bytes only for a plain
         * three-address data frame (#434). */
        ULONG MacHeaderLen = AR9485RxMacHeaderLen(Frame, Length);

        /*
         * Which key the MAC used, and how much of the crypto work it did,
         * is decided exactly as ath9k decides it.
         *
         * ar9003_hw_process_rxdesc_edma() turns status11 into AT MOST ONE
         * error, in this priority order, and reports the key index only when
         * AR_RxKeyIdxValid says the key search hit.  ath9k_cmn_rx_accept()
         * then throws two of those errors away again:
         *
         *   - AR_KeyMiss counts only for a UNICAST frame whose descriptor
         *     named a valid CCMP pairwise slot ("!is_mc && ccmp_keymap").
         *     A station's group key is written with an all-zero address
         *     (ath_hw_keysetmac(), mac == NULL), so the transmitter-address
         *     key search always misses on group frames -- while the MAC
         *     still decrypts, picking a default key by the IV's key ID.
         *     Boot 85 proved that trusting AR_KeyMiss drops every broadcast.
         *
         *   - AR_MichaelErr counts only when the descriptor named a slot
         *     that really holds a TKIP key ("mic_error = is_valid_tkip &&
         *     ..."), because the hardware Michael check lives in that cache
         *     entry.  On the group key-miss path it never ran, so whatever
         *     the bit says about it is meaningless.
         */
        BOOLEAN IsMulticast = (Frame[4] & 0x01) != 0;
        BOOLEAN KeyIdxValid = (Status11 & AR_RxKeyIdxValid) != 0;
        ULONG KeyIdx = MS(Status11, AR_KeyIdx);
        BOOLEAN ValidPairwise = KeyIdxValid &&
                                KeyIdx == AR9485_KEY_PAIRWISE &&
                                Adapter->PairwiseKeyValid;
        /* ath9k's tkip_keymap / ccmp_keymap, for a cache holding at most the
         * pairwise slot and one group slot. */
        BOOLEAN ValidTkip = (ValidPairwise &&
                             Adapter->UnicastCipher == DOT11_CIPHER_ALGO_TKIP) ||
                            (KeyIdxValid && KeyIdx < DOT11_MAX_NUM_DEFAULT_KEY &&
                             Adapter->GroupKeyValid &&
                             Adapter->MulticastCipher == DOT11_CIPHER_ALGO_TKIP);
        BOOLEAN ValidCcmp = ValidPairwise &&
                            Adapter->UnicastCipher == DOT11_CIPHER_ALGO_CCMP;
        ULONG Error = (Status11 & AR_DecryptCRCErr) ? AR_DecryptCRCErr :
                      (Status11 & AR_MichaelErr)    ? AR_MichaelErr :
                      (Status11 & AR_KeyMiss)       ? AR_KeyMiss : 0;

        if (Error == AR_KeyMiss && (IsMulticast || !ValidCcmp))
            Error = 0;
        if (Error == AR_MichaelErr && !ValidTkip)
            Error = 0;

        if (Error != 0)
        {
            PULONG Counter = (Error == AR_KeyMiss)    ? &Adapter->RxDropKeyMiss :
                             (Error == AR_MichaelErr) ? &Adapter->RxDropMichael :
                                                        &Adapter->RxDropDecrypt;
            Adapter->RxCryptoErrorCount++;
            if ((++*Counter % 1000) == 1)
                DPRINT1("AR9485: protected data %s #%lu: s11 0x%08lx keyidx %lu%s da %02x:..:%02x\n",
                        (Error == AR_KeyMiss) ? "KEY MISS" :
                        (Error == AR_MichaelErr) ? "MICHAEL ERR" : "DECRYPT ERR",
                        *Counter, Status11, KeyIdx,
                        KeyIdxValid ? "" : " (idx invalid)",
                        Frame[4], Frame[9]);
            return;
        }

        /* The IV's key ID says which key decrypted the frame (ath9k
         * common.c ath9k_cmn_rx_skb_postprocess): 0 = the pairwise key,
         * 1-3 = a default/group key.  On a WPA/WPA2-mixed AP that is the
         * authoritative cipher discriminator; the DA multicast bit is not
         * (a group-keyed frame can be unicast-addressed). */
        ULONG KeyId;
        ULONG Cipher;
        ULONG IvLen = DOT11_CCMP_HEADER_LEN;
        ULONG TrailerLen = DOT11_CCMP_MIC_LEN;

        if (MacHeaderLen == 0)
        {
            Adapter->RxCryptoErrorCount++;
            Adapter->RxDropShort++;
            return;
        }

        KeyId = AR9485TkipRxKeyId(Frame, Length, MacHeaderLen);
        Cipher = (KeyId == 0) ? Adapter->UnicastCipher
                              : Adapter->MulticastCipher;

        /* A group frame under a key ID no slot holds: the AP rekeyed and the
         * new GTK never reached us.  Counted, not dropped here -- the crypto
         * checks below reject it either way. */
        if (KeyId != 0 && !(Adapter->GroupKeyMask & (1UL << KeyId)) &&
            (++Adapter->RxGroupUnknownKeyId % 1000) == 1)
            DPRINT1("AR9485: group frame under key ID %lu, slots held 0x%lx "
                    "(last installed %lu) #%lu\n",
                    KeyId, Adapter->GroupKeyMask, Adapter->LastGroupKeyId,
                    Adapter->RxGroupUnknownKeyId);

        if (Cipher == DOT11_CIPHER_ALGO_TKIP)
        {
            /*
             * The MAC never removes anything: ath9k trims the 8-byte Michael
             * MIC in SOFTWARE (ath_rx_tasklet, "if (rxs->flag &
             * RX_FLAG_MMIC_STRIPPED) skb_trim(skb, skb->len - 8)") after the
             * hardware verified it, and mac80211 trims it after verifying it
             * itself when the hardware could not.  Either way the trailer to
             * cut is MIC(8) + ICV(4) -- cutting only the ICV, as this used
             * to, hands nwifi eight bytes of MIC as if they were payload.
             */
            IvLen = DOT11_TKIP_HEADER_LEN;
            TrailerLen = AR9485_TKIP_TRAILER_LEN;

            if (!ValidTkip)
            {
                /* The key search missed, so the MAC decrypted by IV key ID
                 * but could not run Michael.  Do what
                 * ieee80211_rx_h_michael_mic_verify() does. */
                UCHAR Computed[8];
                int MicResult;
                const UCHAR *MicKey = AR9485TkipGroupMicGet(&Adapter->GroupRxMic,
                                                            KeyId);

                Adapter->RxGroupTkipCount++;

                if (MicKey == NULL)
                {
                    /* No group Michael key under this key ID means no way to
                     * check, and an unchecked TKIP frame is exactly what
                     * Michael exists to refuse. */
                    Adapter->RxCryptoErrorCount++;
                    if ((++Adapter->RxGroupNoKeyCount % 1000) == 1)
                        DPRINT1("AR9485: group TKIP but no RX MIC key #%lu "
                                "(keyid %lu, mcast cipher 0x%08lx)\n",
                                Adapter->RxGroupNoKeyCount, KeyId,
                                Adapter->MulticastCipher);
                    return;
                }

                MicResult = AR9485TkipRxCheckMic(Frame, Length,
                                                 MacHeaderLen,
                                                 MicKey,
                                                 Computed);

                /*
                 * Ring diagnostic, first three group frames of the link only
                 * (the AP sends about 1.5/s; the ring is 16 KB).  The SNAP
                 * bytes are the discriminator the next boot needs: if the
                 * MAC really decrypted this frame the payload opens with the
                 * RFC-1042 header aa aa 03 00 00 00, and if it handed us
                 * ciphertext instead they are noise -- which would mean the
                 * Michael check is running over ciphertext and can never
                 * pass, rather than the key being wrong.
                 */
                if (Adapter->RxGroupTkipCount <= 3 &&
                    Length > MacHeaderLen + IvLen + 6)
                {
                    const UCHAR *Snap = Frame + MacHeaderLen + IvLen;
                    DPRINT1("AR9485: group TKIP #%lu len %lu s11 0x%08lx snap "
                            "%02x%02x%02x%02x%02x%02x mic %s\n",
                            Adapter->RxGroupTkipCount, Length, Status11,
                            Snap[0], Snap[1], Snap[2], Snap[3], Snap[4], Snap[5],
                            (MicResult == AR9485_TKIPRX_OK) ? "OK" :
                            (MicResult == AR9485_TKIPRX_SHORT) ? "SHORT" : "FAIL");
                }

                if (MicResult == AR9485_TKIPRX_SHORT)
                {
                    /* No trailer to compare against; there is nothing to
                     * print but the length. */
                    Adapter->RxCryptoErrorCount++;
                    if ((++Adapter->RxDropShort % 1000) == 1)
                        DPRINT1("AR9485: group TKIP frame too short for a "
                                "trailer #%lu, %lu bytes\n",
                                Adapter->RxDropShort, Length);
                    return;
                }
                if (MicResult != AR9485_TKIPRX_OK)
                {
                    /* Length > header + IV + trailer is guaranteed here:
                     * anything shorter came back SHORT above. */
                    const UCHAR *Got = Frame + Length - TrailerLen;
                    Adapter->RxCryptoErrorCount++;
                    if ((++Adapter->RxDropMichael % 100) == 1)
                        DPRINT1("AR9485: group TKIP Michael MISMATCH #%lu: want "
                                "%02x%02x%02x%02x%02x%02x%02x%02x got "
                                "%02x%02x%02x%02x%02x%02x%02x%02x\n",
                                Adapter->RxDropMichael,
                                Computed[0], Computed[1], Computed[2], Computed[3],
                                Computed[4], Computed[5], Computed[6], Computed[7],
                                Got[0], Got[1], Got[2], Got[3],
                                Got[4], Got[5], Got[6], Got[7]);
                    return;
                }
                Adapter->RxGroupMicOkCount++;
            }
        }

        Length = AR9485RxStripCipher(Frame, Length, MacHeaderLen, IvLen,
                                     TrailerLen);
        if (Length == 0)
        {
            Adapter->RxCryptoErrorCount++;
            if ((++Adapter->RxDropShort % 1000) == 1)
                DPRINT1("AR9485: protected data too short for %lu+%lu trailer #%lu\n",
                        IvLen, TrailerLen, Adapter->RxDropShort);
            return;
        }
        Frame += IvLen;
    }

    IndicateDataFrame(Adapter, Frame, Length, Rssi, Rate);
}


/* ================================================================== *
 *  Ring drain
 * ================================================================== */

/*
 * One completed receive, whatever the descriptor format: the frame and the
 * four status words the rest of this file reads, in their AR9300 spelling
 * (S1 rate, S2 length/more, S5 combined RSSI, S11 flags) -- the AR5416
 * descriptor carries the same bits in rxstatus0/1/4/8.
 */
static VOID ProcessRxFrame(PAR9485_ADAPTER Adapter, PUCHAR FrameBase,
                           ULONG MaxLength, ULONG Frequency,
                           ULONG S1, ULONG S2, ULONG S5, ULONG S11)
{
    ULONG Length;

    /*
     * A frame too long for one buffer is split across several, with
     * AR_RxMore set on every part but the last.  Nothing we ask for can
     * legally arrive that way -- a non-aggregated MPDU tops out at 2346
     * bytes and the buffer is larger -- so a split frame means the air
     * carried something we do not handle, and half of it is worse than
     * none.  The tail buffer is left to DispatchFrame(), whose BSSID check
     * rejects it.
     */
    if (S2 & AR_RxMore)
    {
        Adapter->RxErrorCount++;
        return;
    }

    /*
     * AR_DataLen counts the FCS.  ath9k declares RX_INCLUDES_FCS and
     * mac80211 trims FCS_LEN off every frame before anything looks at it
     * (ieee80211_rx_monitor), so nothing past this point wants the four
     * CRC bytes: left in, the group-TKIP Michael check MICs them as MSDU
     * and reads the sender's MIC four bytes late (every group frame
     * "mismatched" on the FRITZ!Box 7330, boot 90), and the cipher strip
     * hands nwifi four bytes of CRC as payload on every unicast frame.
     */
    Length = S2 & AR_DataLen;
    if ((S11 & AR_RxFrameOK) &&
        Length >= DOT11_MAC_HEADER_LEN + DOT11_FCS_LEN &&
        Length <= MaxLength)
    {
        DispatchFrame(Adapter, FrameBase, Length - DOT11_FCS_LEN, Frequency,
                      MS(S5, AR_RxRSSICombined), MS(S1, AR_RxRate), S11);
    }
    else if (!(S11 & AR_RxFrameOK))
    {
        Adapter->RxErrorCount++;
        /*
         * Cheap, no printing: was this junk one of OUR AP's group frames,
         * or the 2.4 GHz noise floor?  "InErr climbs ~25/s" carried no
         * answer to that, and the air capture says the AP sends group
         * frames at only ~1.5/s -- so this counter is what decides whether
         * the group traffic dies here, before any of the crypto path, or
         * reaches DispatchFrame at all.
         */
        if (Length >= DOT11_MAC_HEADER_LEN &&
            Adapter->MlmeState == AR9485MlmeAssociated)
        {
            const UCHAR *Frame = FrameBase;
            if ((Frame[4] & 0x01) &&
                (Frame[0] & DOT11_FC0_TYPE_MASK) == DOT11_FC0_TYPE_DATA &&
                RtlCompareMemory(Frame + 10, Adapter->Bssid,
                                 DOT11_ADDR_LEN) == DOT11_ADDR_LEN)
                Adapter->RxHwErrGroupCount++;
        }
    }
}

/* ath_rx_tasklet() over the AR9002 descriptor list. */
static ULONG AR9002PollReceive(PAR9485_ADAPTER Adapter)
{
    ULONG Consumed = 0;
    ULONG Frequency = Adapter->CurrentChannelMHz;

    while (Consumed < Adapter->RxBufferCount)
    {
        ULONG Index = Adapter->RxIndex;
        PAR5416_DESC Desc = Adapter->RxBuffers[Index].VirtualAddress;

        KeMemoryBarrier();
        if (!(Desc->u.rx.status8 & AR_RxDone))
            break;
        KeMemoryBarrier();

        ++Consumed;
        Adapter->RxIndex = (Index + 1) % Adapter->RxBufferCount;

        ProcessRxFrame(Adapter,
                       (PUCHAR)Desc + AR9002_RX_DESC_SPACE,
                       AR9485_RX_BUFFER_SIZE - AR9002_RX_DESC_SPACE,
                       Frequency,
                       Desc->u.rx.status0, Desc->u.rx.status1,
                       Desc->u.rx.status4, Desc->u.rx.status8);

        /* Hold this one; give back the one held before it. */
        if (Adapter->RxHeld != AR9485_RX_NONE)
            AR9002RecycleRxBuffer(Adapter, Adapter->RxHeld);
        Adapter->RxHeld = Index;
    }

    return Consumed;
}

ULONG AR9485PollReceive(PAR9485_ADAPTER Adapter)
{
    ULONG Consumed = 0;
    ULONG Frequency = Adapter->CurrentChannelMHz;

    if (!Adapter->RxArmed || Adapter->RxBufferCount == 0)
        return 0;

    if (Adapter->Ar9002)
        return AR9002PollReceive(Adapter);

    while (Consumed < Adapter->RxBufferCount)
    {
        ULONG Index = Adapter->RxIndex;
        PAR9485_RX_STATUS Rx = Adapter->RxBuffers[Index].VirtualAddress;

        KeMemoryBarrier();
        if (!(Rx->S11 & AR_RxDone))
            break;

        ++Consumed;
        Adapter->RxIndex = (Index + 1) % Adapter->RxBufferCount;

        if (((Rx->Info & RX_DESC_ID_MASK) >> RX_DESC_ID_SHIFT) != RX_DESC_ID ||
            (Rx->Info & (RX_DESC_TX | RX_DESC_CONTROL_STATUS)))
        {
            Adapter->RxErrorCount++;
            PostRxBuffer(Adapter, Index);
            continue;
        }

        ProcessRxFrame(Adapter,
                       (PUCHAR)Rx + AR9485_RX_STATUS_SIZE,
                       AR9485_RX_BUFFER_SIZE - AR9485_RX_STATUS_SIZE,
                       Frequency, Rx->S1, Rx->S2, Rx->S5, Rx->S11);

        PostRxBuffer(Adapter, Index);
    }

    return Consumed;
}

/* ================================================================== *
 *  Scan
 * ================================================================== */

VOID AR9485IndicateScanConfirm(PAR9485_ADAPTER Adapter, NDIS_STATUS ScanStatus)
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

VOID AR9485RunScan(PAR9485_ADAPTER Adapter)
{
    ULONG Channel;
    NDIS_STATUS ScanStatus = NDIS_STATUS_SUCCESS;
    /* The chip worker only runs a scan from MlmeIdle: the PHY reset on each
     * of thirteen channels would destroy an association. */
    NT_ASSERT(Adapter->MlmeState == AR9485MlmeIdle);

    Adapter->ScanInProgress = TRUE;
    Adapter->BssCount = 0;

    for (Channel = 1; Channel <= 13 &&
         !(Adapter->Flags & AR9485_FLAG_HALTING); ++Channel) {
        ULONG Frequency = ChannelFrequency(Channel);
        if (!ar9485_hw_start(Adapter->HwContext, Adapter->IoBase,
                             Adapter->IoLength, Adapter->DeviceId,
                             Adapter->MacVersion, (USHORT)Adapter->MacRevision,
                             (USHORT)Frequency)) {
            ScanStatus = NDIS_STATUS_FAILURE;
            break;
        }
        Adapter->CurrentChannelMHz = (USHORT)Frequency;
        AR9485ProgramMacState(Adapter);
        AR9485ArmReceiver(Adapter);
        NdisMSleep(150000);
        AR9485PollReceive(Adapter);
    }

    Adapter->ScanInProgress = FALSE;

    if (!(Adapter->Flags & AR9485_FLAG_HALTING)) {
        if (!ar9485_hw_start(Adapter->HwContext, Adapter->IoBase,
                             Adapter->IoLength, Adapter->DeviceId,
                             Adapter->MacVersion, (USHORT)Adapter->MacRevision,
                             AR9485_DEFAULT_CHANNEL_MHZ))
            ScanStatus = NDIS_STATUS_FAILURE;
        Adapter->CurrentChannelMHz = AR9485_DEFAULT_CHANNEL_MHZ;
        AR9485ProgramMacState(Adapter);
        AR9485ArmReceiver(Adapter);

        DPRINT1("AR9485: real scan complete: %lu BSSes status 0x%08x\n",
                Adapter->BssCount, ScanStatus);
        AR9485IndicateScanConfirm(Adapter, ScanStatus);
    }
}

/* ================================================================== *
 *  Setup and teardown
 * ================================================================== */

NDIS_STATUS AR9485InitializeReceiver(PAR9485_ADAPTER Adapter)
{
    NET_BUFFER_LIST_POOL_PARAMETERS PoolParameters;
    ULONG i;

    NdisZeroMemory(&PoolParameters, sizeof(PoolParameters));
    PoolParameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    PoolParameters.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParameters.Header.Size = sizeof(PoolParameters);
    PoolParameters.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    PoolParameters.fAllocateNetBuffer = TRUE;
    PoolParameters.ContextSize = 0;
    PoolParameters.PoolTag = AR9485_TAG;
    PoolParameters.DataSize = AR9485_MAX_RX_FRAME;

    Adapter->RxNblPool =
        NdisAllocateNetBufferListPool(Adapter->MiniportAdapterHandle,
                                      &PoolParameters);
    if (Adapter->RxNblPool == NULL)
        return NDIS_STATUS_RESOURCES;

    for (i = 0; i < AR9485_RX_BUFFER_COUNT; ++i) {
        NdisMAllocateSharedMemory(Adapter->MiniportAdapterHandle,
                                  AR9485_RX_BUFFER_SIZE, FALSE,
                                  &Adapter->RxBuffers[i].VirtualAddress,
                                  &Adapter->RxBuffers[i].PhysicalAddress);
        if (!Adapter->RxBuffers[i].VirtualAddress ||
            Adapter->RxBuffers[i].PhysicalAddress.HighPart) {
            DPRINT1("AR9485: RX DMA allocation %lu unavailable below 4GiB\n", i);
            AR9485ShutdownReceiver(Adapter);
            return NDIS_STATUS_RESOURCES;
        }
        ++Adapter->RxBufferCount;
    }
    return NDIS_STATUS_SUCCESS;
}

VOID AR9485ShutdownReceiver(PAR9485_ADAPTER Adapter)
{
    ULONG i;
    if (!Adapter)
        return;

    /* Block the receive engine before the buffers it is filling go back to
     * the allocator.  AR_DIAG_RX_ABORT kills the frame currently crossing
     * from the MAC, AR_DIAG_RX_DIS stops any new one from starting. */
    if (Adapter->IoBase != NULL && Adapter->RxArmed) {
        AR9485_WRITE_REG(Adapter, AR_DIAG_SW,
                         AR9485_READ_REG(Adapter, AR_DIAG_SW) |
                         AR_DIAG_RX_DIS | AR_DIAG_RX_ABORT);
        AR9485_WRITE_REG(Adapter, AR_CR, AR_CR_RXD);
        NdisMSleep(2000);
    }

    Adapter->RxArmed = FALSE;
    for (i = 0; i < Adapter->RxBufferCount; ++i) {
        if (Adapter->RxBuffers[i].VirtualAddress)
            NdisMFreeSharedMemory(Adapter->MiniportAdapterHandle,
                                  AR9485_RX_BUFFER_SIZE, FALSE,
                                  Adapter->RxBuffers[i].VirtualAddress,
                                  Adapter->RxBuffers[i].PhysicalAddress);
        Adapter->RxBuffers[i].VirtualAddress = NULL;
    }
    Adapter->RxBufferCount = 0;

    if (Adapter->RxNblPool != NULL) {
        NdisFreeNetBufferListPool(Adapter->RxNblPool);
        Adapter->RxNblPool = NULL;
    }
}

NDIS_STATUS AR9485StartScan(PAR9485_ADAPTER Adapter)
{
    /* A lab tool holding the chip is mid-experiment.  Refusing here is what
     * keeps wlansvc's scan requests from resetting the PHY underneath it. */
    if (AR9485LabOwnsChip())
        return NDIS_STATUS_MEDIA_BUSY;
    if (Adapter->ChipThread == NULL || Adapter->ScanInProgress)
        return NDIS_STATUS_MEDIA_BUSY;
    /*
     * A scan resets the PHY on each of thirteen channels, which no
     * association survives.  Refusing is better than silently dropping a
     * link the caller did not ask us to drop; nwifi retries once the user
     * disconnects.
     */
    if (Adapter->MlmeState != AR9485MlmeIdle)
        return NDIS_STATUS_MEDIA_BUSY;

    /* The command slot holds one request: a scan must not overwrite a
     * connect the worker has not picked up yet. */
    if (!AR9485CmdPostScan(&Adapter->ChipCommand))
        return NDIS_STATUS_MEDIA_BUSY;
    KeSetEvent(&Adapter->ChipWake, IO_NO_INCREMENT, FALSE);
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS AR9485BuildBssList(PAR9485_ADAPTER Adapter,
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
        PAR9485_BSS Source = &Adapter->Bss[i];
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

VOID NTAPI AR9485ReturnNetBufferLists(NDIS_HANDLE Context,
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

#ifdef AR9485_LAB
/* Exposed to lab.c so a user-mode sequence can be compared against the
 * miniport's own RX arming and harvest without rebuilding the driver. */
VOID AR9485LabQueueRx(PAR9485_ADAPTER Adapter)
{
    AR9485ArmReceiver(Adapter);
}

ULONG AR9485LabHarvestRx(PAR9485_ADAPTER Adapter, ULONG Frequency)
{
    UNREFERENCED_PARAMETER(Frequency);
    return AR9485PollReceive(Adapter);
}
#endif /* AR9485_LAB */
