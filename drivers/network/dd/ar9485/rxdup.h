/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Receive duplicate detection (802.11 retransmissions).
 *
 * An AP that misses our ACK sends the same MPDU again with the Retry bit set
 * and the same Sequence Control.  The MAC acknowledges and delivers every
 * copy; it is the receiver's job to discard the repeats (IEEE 802.11-2020
 * 10.3.2.14, "Duplicate detection and recovery": a cache of <Address 2,
 * sequence number, fragment number> per transmitter, and per TID for QoS
 * data).  Without it every copy reached tcpip: the boot-64 40-minute soak
 * saw 335 duplicate ICMP echo replies in 11936 pings, and a host capture
 * showed each duplicate carrying its own IP ID -- the box had answered the
 * same echo request twice, up to four times, ~1.5 ms apart.
 *
 * This is mac80211's ieee80211_rx_h_check_dup() for the one peer a station
 * has, its AP: skip control, null-data and group-addressed frames; drop a
 * frame with Retry set whose Sequence Control equals the last one seen in
 * its slot; otherwise remember it.  The slot is the QoS TID for QoS data and
 * one shared slot for everything else (IEEE80211_NUM_TIDS).  The cache
 * starts at 0xffff (sta_info_alloc) and is reset at every association.
 *
 * No NDIS or kernel dependency: test_rxdup.c builds this on the host.
 */

#ifndef _AR9485_RXDUP_H_
#define _AR9485_RXDUP_H_

/* 16 QoS TIDs plus the non-QoS slot. */
#define AR9485_RXDUP_NON_QOS_SLOT   16
#define AR9485_RXDUP_SLOTS          17

typedef struct _AR9485_RXDUP
{
    unsigned short LastSeqCtrl[AR9485_RXDUP_SLOTS];
    unsigned long  Dropped;
} AR9485_RXDUP;

static __inline void AR9485RxDupReset(AR9485_RXDUP *D)
{
    unsigned int i;

    for (i = 0; i < AR9485_RXDUP_SLOTS; i++)
        D->LastSeqCtrl[i] = 0xffff;
}

/*
 * Returns nonzero when Frame (an 802.11 MPDU, header first, from the AP we
 * are associated with) is a retransmission of the previous frame in its
 * slot and must be discarded.  Updates the cache otherwise.
 */
static __inline int AR9485RxDupIsDuplicate(AR9485_RXDUP *D,
                                           const unsigned char *Frame,
                                           unsigned long Length)
{
    unsigned char Fc0, Fc1, Type, Subtype;
    unsigned short SeqCtrl;
    unsigned int Slot = AR9485_RXDUP_NON_QOS_SLOT;

    if (Length < 24)
        return 0;

    Fc0 = Frame[0];
    Fc1 = Frame[1];
    Type = Fc0 & 0x0c;
    Subtype = Fc0 & 0xf0;

    /* Control frames carry no sequence number. */
    if (Type == 0x04)
        return 0;
    /* Null-data and QoS null (subtype bit 2 = no data): mac80211's
     * ieee80211_is_any_nullfunc(). */
    if (Type == 0x08 && (Subtype & 0x40))
        return 0;
    /* Group-addressed frames are not acknowledged, so never retried. */
    if (Frame[4] & 0x01)
        return 0;

    if (Type == 0x08 && (Subtype & 0x80))
    {
        /* QoS Control follows Address 3 + Sequence Control, or Address 4
         * when both DS bits are set. */
        unsigned long QosOff = ((Fc1 & 0x03) == 0x03) ? 30 : 24;

        if (Length < QosOff + 2)
            return 0;
        Slot = Frame[QosOff] & 0x0f;
    }

    SeqCtrl = (unsigned short)(Frame[22] | (Frame[23] << 8));

    if ((Fc1 & 0x08) && D->LastSeqCtrl[Slot] == SeqCtrl)
    {
        D->Dropped++;
        return 1;
    }

    /* mac80211 skips this for all but the last subframe of an A-MSDU; this
     * driver never sees a split A-MSDU. */
    D->LastSeqCtrl[Slot] = SeqCtrl;
    return 0;
}

#endif /* _AR9485_RXDUP_H_ */
