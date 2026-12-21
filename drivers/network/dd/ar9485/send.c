/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     AR9300-family transmit engine.
 *
 * The AR9485 arbitrates transmission through ten DCUs feeding ten QCUs.  A
 * frame is described by an ar9003_txc control descriptor in DMA memory; the
 * descriptor's address is pushed into the QCU's hardware FIFO by writing
 * AR_QTXDP, and completion is reported into a separate DMA status ring
 * (AR_Q_STATUS_RING_START/END) rather than written back into the descriptor.
 *
 * Two register writes that the reset path does not perform are what make the
 * difference between silence and a transmitted frame, and both were found the
 * hard way on the ASUS X550DP:
 *
 *   - AR_DQCUMASK(i) must map DCU i onto QCU i (ath9k_hw_init_queues).  With
 *     it left at zero the DCU drives no QCU, AR_Q_TXE never clears, and the
 *     frame is never arbitrated onto the air.
 *   - AR_STA_ID0/AR_STA_ID1 must carry the station address, or the MAC has no
 *     identity to put in the ACK matcher.  Both read back zero after a plain
 *     PHY bring-up.
 *
 * Both are done in AR9485ProgramMacState() (mlme.c), which every reset path
 * calls.  This file owns the ring, the descriptor encoding and the status
 * ring; AR_Q_DESC_CRCCHK is left enabled and the pointer checksum is computed
 * for real, exactly as ar9003_calc_ptr_chksum() does upstream.
 *
 * The AR9002 family (AR9287) has no FIFO and no status ring.  Its QCU walks
 * a linked list of ar5416_desc descriptors that starts at AR_QTXDP, and the
 * MAC writes each frame's completion status back into the descriptor.  The
 * list's last descriptor is the QCU's holding descriptor: having found its
 * ds_link zero, the QCU waits there, and re-reads that link when AR_Q_TXE is
 * written again.  So a frame is appended by linking it from the last one
 * handed over (Adapter->TxLastSlot) and kicking AR_Q_TXE; AR_QTXDP is
 * written only when there is no holding descriptor, after a reset
 * (ath_tx_txqaddbuf() and the bf_stale logic of ath_tx_processq()).  The
 * slot ring keeps that descriptor intact for free: a new frame always goes
 * into TxHead, which is never the last slot handed over.
 */

#include "ar9485.h"
#include "ath9k/reg.h"
#include "ath9k/ath_reg.h"
#include "ath9k/mac_desc.h"

#define NDEBUG
#include <debug.h>

/* Transmit power in half-dB units, as AR_XmitPower0 wants it. */
#define AR9485_TX_POWER         0x28    /* 20 dBm */

/* Descriptor length in dwords, from ar9003_set_txdesc(); the 0x18 variant is
 * for AR9462/AR9565 only. */
#define AR9485_TXC_DESC_LEN     0x17

/* AR9002: the descriptor's per-frame power field.  The per-rate tables
 * hw_ar9002.c programs are what limit the transmitter -- TPC is disabled
 * (AR_PHY_POWER_TX_RATE_MAX without TPC_ENABLE) -- and with TPC off ath9k
 * puts MAX_RATE_POWER here (ath_get_rate_txpower()). */
#define AR9002_TX_POWER         0x3f

/* Large enough for either descriptor format. */
C_ASSERT(sizeof(AR9003_TXC) >= sizeof(AR5416_DESC));

/* ------------------------------------------------------------------ */

static ULONG
AR9485CalcPtrChecksum(_In_ PAR9003_TXC Desc)
{
    /* Verbatim ar9003_calc_ptr_chksum(): the hardware verifies this over the
     * ten pointer/length words when AR_Q_DESC_CRCCHK is enabled. */
    ULONG Checksum = Desc->info + Desc->link
                   + Desc->data0 + Desc->ctl3
                   + Desc->data1 + Desc->ctl5
                   + Desc->data2 + Desc->ctl7
                   + Desc->data3 + Desc->ctl9;

    return ((Checksum & 0xffff) + (Checksum >> 16)) & AR_TxPtrChkSum;
}

static VOID
AR9485FreeShared(
    _In_ PAR9485_ADAPTER Adapter,
    _Inout_ PVOID *Virtual,
    _In_ PNDIS_PHYSICAL_ADDRESS Physical,
    _In_ ULONG Length)
{
    if (*Virtual != NULL)
    {
        NdisMFreeSharedMemory(Adapter->MiniportAdapterHandle, Length, FALSE,
                              *Virtual, *Physical);
        *Virtual = NULL;
    }
}

/*
 * Every DMA address the AR9485 takes is a 32-bit register write, so a buffer
 * placed above 4 GiB is unusable rather than merely slow.  Fail the
 * allocation loudly instead of programming a truncated address.
 */
static BOOLEAN
AR9485AllocShared(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ ULONG Length,
    _Out_ PVOID *Virtual,
    _Out_ PNDIS_PHYSICAL_ADDRESS Physical)
{
    *Virtual = NULL;
    Physical->QuadPart = 0;

    NdisMAllocateSharedMemory(Adapter->MiniportAdapterHandle, Length, FALSE,
                              Virtual, Physical);
    if (*Virtual == NULL)
        return FALSE;
    if (Physical->HighPart != 0)
    {
        NdisMFreeSharedMemory(Adapter->MiniportAdapterHandle, Length, FALSE,
                              *Virtual, *Physical);
        *Virtual = NULL;
        return FALSE;
    }
    NdisZeroMemory(*Virtual, Length);
    return TRUE;
}

NDIS_STATUS
AR9485InitializeTransmitter(_In_ PAR9485_ADAPTER Adapter)
{
    ULONG i;
    ULONG RingBytes = AR9485_TXS_RING_COUNT * sizeof(AR9003_TXS);

    NdisAllocateSpinLock(&Adapter->TxLock);
    Adapter->TxInitialized = TRUE;

    for (i = 0; i < AR9485_TX_SLOT_COUNT; ++i)
    {
        PAR9485_TX_SLOT Slot = &Adapter->TxSlots[i];

        if (!AR9485AllocShared(Adapter, sizeof(AR9003_TXC),
                               &Slot->Descriptor, &Slot->DescriptorPa) ||
            !AR9485AllocShared(Adapter, AR9485_TX_FRAME_SIZE,
                               &Slot->Frame, &Slot->FramePa))
        {
            DPRINT1("AR9485: TX slot %lu unavailable below 4GiB\n", i);
            return NDIS_STATUS_RESOURCES;
        }
    }

    Adapter->TxLastSlot = AR9485_TX_NONE;

    /* The AR9002 family reports completion in the descriptor itself. */
    if (Adapter->Ar9002)
    {
        Adapter->TxReady = TRUE;
        return NDIS_STATUS_SUCCESS;
    }

    if (!AR9485AllocShared(Adapter, RingBytes,
                           &Adapter->TxStatusRing, &Adapter->TxStatusRingPa))
    {
        DPRINT1("AR9485: TX status ring unavailable below 4GiB\n");
        return NDIS_STATUS_RESOURCES;
    }

    /* The ring base has to be in place before the next reset, not after it:
     * ath9k programs it from inside ath9k_hw_reset() and so, now, do we. */
    ar9485_hw_set_txstatus_ring(Adapter->HwContext,
                                Adapter->TxStatusRingPa.LowPart, RingBytes);

    Adapter->TxReady = TRUE;
    return NDIS_STATUS_SUCCESS;
}

VOID
AR9485ShutdownTransmitter(_In_ PAR9485_ADAPTER Adapter)
{
    ULONG i;

    /* MiniportInitializeEx can fail before the transmitter is set up at all,
     * and its failure path unwinds everything unconditionally. */
    if (!Adapter->TxInitialized)
        return;

    Adapter->TxReady = FALSE;

    /*
     * Stop the queues before a single descriptor or frame buffer is freed.
     * A QCU still arbitrating reads DMA memory the allocator has handed to
     * somebody else, which on this machine means corrupting a filesystem
     * rather than merely losing a frame.
     */
    if (Adapter->IoBase != NULL)
    {
        AR9485_WRITE_REG(Adapter, AR_Q_TXD, AR_Q_TXD_M);
        if (!Adapter->Ar9002)
        {
            AR9485_WRITE_REG(Adapter, AR_Q_STATUS_RING_START, 0);
            AR9485_WRITE_REG(Adapter, AR_Q_STATUS_RING_END, 0);
        }
        /* The DCUs have up to a frame time of work already fetched. */
        NdisMSleep(2000);
    }

    AR9485FlushTransmitQueue(Adapter);

    for (i = 0; i < AR9485_TX_SLOT_COUNT; ++i)
    {
        PAR9485_TX_SLOT Slot = &Adapter->TxSlots[i];

        AR9485FreeShared(Adapter, &Slot->Descriptor, &Slot->DescriptorPa,
                         sizeof(AR9003_TXC));
        AR9485FreeShared(Adapter, &Slot->Frame, &Slot->FramePa,
                         AR9485_TX_FRAME_SIZE);
    }
    AR9485FreeShared(Adapter, &Adapter->TxStatusRing, &Adapter->TxStatusRingPa,
                     AR9485_TXS_RING_COUNT * sizeof(AR9003_TXS));

    Adapter->TxInitialized = FALSE;
    NdisFreeSpinLock(&Adapter->TxLock);
}

/*
 * Point the hardware at the status ring and program QCU/DCU 0 the way
 * ath9k_hw_resettxqueue() does for a data queue.  Called after every PHY
 * reset, because the reset clears all of it.
 */
VOID
AR9485ResetTransmitQueue(_In_ PAR9485_ADAPTER Adapter)
{
    ULONG RingBytes = AR9485_TXS_RING_COUNT * sizeof(AR9003_TXS);

    if (!Adapter->TxReady)
        return;

    if (!Adapter->Ar9002)
    {
        NdisZeroMemory(Adapter->TxStatusRing, RingBytes);
        Adapter->TxStatusIndex = 0;
        KeMemoryBarrier();

        AR9485_WRITE_REG(Adapter, AR_Q_STATUS_RING_START,
                         Adapter->TxStatusRingPa.LowPart);
        AR9485_WRITE_REG(Adapter, AR_Q_STATUS_RING_END,
                         Adapter->TxStatusRingPa.LowPart + RingBytes);
    }

    /* INIT_CWMIN 15, INIT_CWMAX 1023, INIT_AIFS 2 (ath9k mac.h). */
    AR9485_WRITE_REG(Adapter, AR_DLCL_IFS(AR9485_TX_DCU),
                     SM(15, AR_D_LCL_IFS_CWMIN) |
                     SM(1023, AR_D_LCL_IFS_CWMAX) |
                     SM(2, AR_D_LCL_IFS_AIFS));

    /* INIT_SSH_RETRY / INIT_SLG_RETRY are 32 upstream; the per-frame retry
     * count in ctl13 is what actually bounds a transmission. */
    AR9485_WRITE_REG(Adapter, AR_DRETRY_LIMIT(AR9485_TX_DCU),
                     SM(32, AR_D_RETRY_LIMIT_STA_SH) |
                     SM(32, AR_D_RETRY_LIMIT_STA_LG) |
                     SM(10, AR_D_RETRY_LIMIT_FR_SH));

    AR9485_WRITE_REG(Adapter, AR_QMISC(AR9485_TX_QCU),
                     AR_Q_MISC_DCU_EARLY_TERM_REQ);
    AR9485_WRITE_REG(Adapter, AR_DMISC(AR9485_TX_DCU),
                     AR_D_MISC_CW_BKOFF_EN | AR_D_MISC_FRAG_WAIT_EN | 0x2);
    AR9485_WRITE_REG(Adapter, AR_DCHNTIME(AR9485_TX_DCU), 0);

    /* AR9300 and later verify the descriptor pointer checksum. */
    if (!Adapter->Ar9002)
        AR9485_WRITE_REG(Adapter, AR_Q_DESC_CRCCHK, AR_Q_DESC_CRCCHK_EN);

    /* The reset emptied the QCU: whatever was in flight is gone, and with
     * it the AR9002 holding descriptor. */
    NdisAcquireSpinLock(&Adapter->TxLock);
    Adapter->TxHead = Adapter->TxTail = Adapter->TxPending = 0;
    Adapter->TxLastSlot = AR9485_TX_NONE;
    NdisReleaseSpinLock(&Adapter->TxLock);
}

/* ------------------------------------------------------------------ */

/*
 * AR9002 family: build the ar5416_desc for one frame (ar9002_set_txdesc())
 * and append it to QCU 0's list.  Caller holds TxLock.
 */
static VOID
AR9002SubmitDescriptor(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ PAR9485_TX_SLOT Slot,
    _In_ ULONG BufferLength,
    _In_ ULONG FrameLength,
    _In_ ULONG KeyIndex,
    _In_ ULONG EncryptType,
    _In_ ULONG RateCode,
    _In_ BOOLEAN NoAck)
{
    PAR5416_DESC Desc = (PAR5416_DESC)Slot->Descriptor;
    ULONG SlotIndex = (ULONG)(Slot - Adapter->TxSlots);
    ULONG Ctl0, Ctl1;

    NdisZeroMemory(Desc, sizeof(*Desc));

    Desc->ds_link = 0;
    Desc->ds_data = Slot->FramePa.LowPart;

    /* One buffer per frame, so this descriptor is both first and last: no
     * AR_TxMore, and the rate series are filled in. */
    Ctl0 = (FrameLength & AR_FrameLen) |
           SM(AR9002_TX_POWER, AR_XmitPower0) |
           AR_TxIntrReq |
           AR_ClrDestMask;
    Ctl1 = BufferLength & AR5416_BufLen;
    if (KeyIndex != AR9485_KEY_NONE)
    {
        Ctl0 |= AR_DestIdxValid;
        Ctl1 |= SM(KeyIndex, AR_DestIdx);
    }
    if (NoAck)
        Ctl1 |= AR_NoAck;

    Desc->ds_ctl0 = Ctl0;
    Desc->ds_ctl1 = Ctl1;
    Desc->u.tx.ctl2 = SM(4, AR_XmitDataTries0) |
                      SM(4, AR_XmitDataTries1) |
                      AR_DurUpdateEna;
    Desc->u.tx.ctl3 = SM(RateCode, AR_XmitRate0) |
                      SM(AR9485_RATE_1M, AR_XmitRate1);
    Desc->u.tx.ctl6 = SM(EncryptType, AR_EncrType);
    Desc->u.tx.ctl7 = SM(Adapter->TxChainMask, AR_ChainSel0) |
                      SM(Adapter->TxChainMask, AR_ChainSel1);

    KeMemoryBarrier();

    if (Adapter->TxLastSlot != AR9485_TX_NONE)
    {
        /* ath_tx_txqaddbuf(): *txq->axq_link = bf->bf_daddr. */
        PAR5416_DESC Last =
            (PAR5416_DESC)Adapter->TxSlots[Adapter->TxLastSlot].Descriptor;

        Last->ds_link = Slot->DescriptorPa.LowPart;
        KeMemoryBarrier();
    }
    else
    {
        /* ath9k_hw_puttxbuf() */
        AR9485_WRITE_REG(Adapter, AR_QTXDP(AR9485_TX_QCU),
                         Slot->DescriptorPa.LowPart);
    }
    Adapter->TxLastSlot = SlotIndex;

    /* ath9k_hw_txstart() */
    AR9485_WRITE_REG(Adapter, AR_Q_TXE, 1 << AR9485_TX_QCU);
}

/*
 * Build the control descriptor for one frame and push it into QCU 0's FIFO.
 * Caller holds TxLock.
 *
 * BufferLength is what the DMA engine reads out of the frame buffer;
 * FrameLength is the length the MAC puts on the air, which for an encrypted
 * frame additionally covers the MIC the hardware appends, and always covers
 * the FCS.
 */
static VOID
AR9485SubmitDescriptor(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ PAR9485_TX_SLOT Slot,
    _In_ ULONG BufferLength,
    _In_ ULONG FrameLength,
    _In_ ULONG KeyIndex,
    _In_ ULONG EncryptType,
    _In_ ULONG RateCode,
    _In_ BOOLEAN NoAck)
{
    PAR9003_TXC Desc = (PAR9003_TXC)Slot->Descriptor;
    ULONG Ctl11, Ctl12;

    if (Adapter->Ar9002)
    {
        AR9002SubmitDescriptor(Adapter, Slot, BufferLength, FrameLength,
                               KeyIndex, EncryptType, RateCode, NoAck);
        return;
    }

    NdisZeroMemory(Desc, sizeof(*Desc));

    Desc->info = (ATHEROS_VENDOR_ID << AR_DescId_S) |
                 (1 << AR_TxRxDesc_S) |
                 (1 << AR_CtrlStat_S) |
                 (AR9485_TX_QCU << AR_TxQcuNum_S) |
                 AR9485_TXC_DESC_LEN;
    Desc->link  = 0;
    Desc->data0 = Slot->FramePa.LowPart;
    Desc->ctl3  = (BufferLength << AR_BufLen_S) & AR_BufLen;
    Desc->ctl10 = AR9485CalcPtrChecksum(Desc);

    /*
     * AR_TxIntrReq is what makes the hardware write a status descriptor into
     * the ring at all.  Measured on the chip: with the bit clear the QCU
     * transmits (AR_TFCNT and AR_ACK_FAIL both move) and reports only TXEOL,
     * the ring is never touched, AR9485ReapTransmitStatus() never retires a
     * slot, and TX wedges for good once TxPending reaches
     * AR9485_TX_SLOT_COUNT.  With the bit set, the same transmit deposits one
     * 36-byte AR9003_TXS carrying AR_TxDone and the QCU additionally reports
     * TXERR.  Upstream drives it from ATH9K_TXDESC_INTREQ, which ath9k sets
     * on the last buffer it pushes; this port reaps by polling and pushes one
     * descriptor at a time, so every frame asks for it.  AR_IMR leaves the
     * interrupt masked, so this costs a status write, not an interrupt.
     */
    Ctl11 = (FrameLength & AR_FrameLen) |
            SM(AR9485_TX_POWER, AR_XmitPower0) |
            AR_TxIntrReq |
            AR_ClrDestMask;
    Ctl12 = 0;
    if (KeyIndex != AR9485_KEY_NONE)
    {
        Ctl11 |= AR_DestIdxValid;
        Ctl12 |= SM(KeyIndex, AR_DestIdx);
    }
    if (NoAck)
        Ctl12 |= AR_NoAck;

    Desc->ctl11 = Ctl11;
    Desc->ctl12 = Ctl12;

    /* Two rate series: requested rate then 6 Mbit OFDM for Direct or 1 Mbit CCK.
     * AR_DurUpdateEna lets the MAC compute the duration field itself. */
    Desc->ctl13 = SM(4, AR_XmitDataTries0) |
                  SM(4, AR_XmitDataTries1) |
                  AR_DurUpdateEna;
    Desc->ctl14 = SM(RateCode, AR_XmitRate0) |
                  SM(Adapter->P2p ? AR9485_RATE_6M : AR9485_RATE_1M, AR_XmitRate1);
    Desc->ctl17 = SM(EncryptType, AR_EncrType);
    /* Every rate series names the transmit chain (ar9003_set_txdesc:
     * set11nChainSel).  Left at 0 the MAC hands OFDM frames to the PHY with
     * no chain selected: CCK still radiates, OFDM never retires. */
    Desc->ctl18 = SM(AR9485_TX_CHAINMASK, AR_ChainSel0) |
                  SM(AR9485_TX_CHAINMASK, AR_ChainSel1);
    Desc->ctl19 = AR_Not_Sounding;

    KeMemoryBarrier();

    /*
     * On an EDMA part AR_QTXDP is a FIFO push, not a head pointer: each write
     * queues one more descriptor chain behind the ones already in flight.
     * ath9k skips AR_Q_TXE here for EDMA, but the kick is what the first
     * transmit on this chip was proven with, and it is harmless on a QCU that
     * is already running.
     */
    AR9485_WRITE_REG(Adapter, AR_QTXDP(AR9485_TX_QCU), Slot->DescriptorPa.LowPart);
    AR9485_WRITE_REG(Adapter, AR_Q_TXE, 1 << AR9485_TX_QCU);
}

static NDIS_STATUS
AR9485TransmitFrameInternal(
    _In_ PAR9485_ADAPTER Adapter,
    _In_reads_bytes_(Length) PUCHAR Frame,
    _In_ ULONG Length,
    _In_ ULONG KeyIndex,
    _In_ ULONG RateCode,
    _In_ BOOLEAN NoAck,
    _In_opt_ PNET_BUFFER_LIST Nbl,
    _In_ BOOLEAN Probe,
    _In_ ULONG Cookie)
{
    PAR9485_TX_SLOT Slot;
    ULONG BufferLength, FrameLength, EncryptType = AR_ENCR_TYPE_CLEAR;

    if (!Adapter->TxReady || (Adapter->Flags & AR9485_FLAG_HALTING))
        return NDIS_STATUS_FAILURE;
    if (Length < DOT11_MAC_HEADER_LEN)
        return NDIS_STATUS_INVALID_LENGTH;

    BufferLength = Length;
    FrameLength = Length + DOT11_FCS_LEN;

    if (KeyIndex != AR9485_KEY_NONE)
    {
        /*
         * A station uses its pairwise key, a GO can also use its GTK. The caller has
         * already written the IV (CCMP header, or TKIP IV + ExtIV and the
         * Michael MIC) -- the MAC encrypts with the PN/TSC it finds there and
         * does not generate one.  What the MAC appends (the CCMP MIC, the
         * TKIP ICV) counts towards the on-air length but not towards what
         * DMA reads.
         */
        if (Adapter->PairwiseCipher == DOT11_CIPHER_ALGO_TKIP)
        {
            EncryptType = AR_ENCR_TYPE_TKIP;
            FrameLength += AR9485_TKIP_ICV_LEN;
        }
        else
        {
            EncryptType = AR_ENCR_TYPE_AES;
            FrameLength += DOT11_CCMP_MIC_LEN;
        }
    }

    if (BufferLength > AR9485_TX_FRAME_SIZE || FrameLength > AR_FrameLen)
        return NDIS_STATUS_INVALID_LENGTH;

    NdisAcquireSpinLock(&Adapter->TxLock);

    if (Adapter->TxPending >= AR9485_TX_SLOT_COUNT)
    {
        NdisReleaseSpinLock(&Adapter->TxLock);
        return NDIS_STATUS_RESOURCES;
    }

    Slot = &Adapter->TxSlots[Adapter->TxHead];
    NT_ASSERT(!Slot->InUse);

    NdisMoveMemory(Slot->Frame, Frame, Length);

    /*
     * Number the frame here, where every transmission funnels through, so one
     * counter covers management frames built by the MLME and data frames
     * built by nwifi alike.  Twelve bits of sequence, four of fragment; we
     * never fragment.  A hardware retry reuses this descriptor and so keeps
     * the number, which is what makes the AP's duplicate filter drop the
     * duplicate rather than the frame.
     */
    {
        USHORT SeqCtl = (USHORT)
            ((InterlockedIncrement(&Adapter->SequenceNumber) & 0x0fff) << 4);

        ((PUCHAR)Slot->Frame)[22] = (UCHAR)(SeqCtl & 0xff);
        ((PUCHAR)Slot->Frame)[23] = (UCHAR)(SeqCtl >> 8);
    }

    Slot->Nbl = Nbl;
    Slot->InUse = TRUE;
    Slot->Probe = Probe;
    Slot->P2pCookie = Cookie;

    AR9485SubmitDescriptor(Adapter, Slot, BufferLength, FrameLength,
                           KeyIndex, EncryptType, RateCode, NoAck);

    Adapter->TxHead = (Adapter->TxHead + 1) % AR9485_TX_SLOT_COUNT;
    Adapter->TxPending++;

    NdisReleaseSpinLock(&Adapter->TxLock);
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS
AR9485TransmitFrame(
    _In_ PAR9485_ADAPTER Adapter,
    _In_reads_bytes_(Length) PUCHAR Frame,
    _In_ ULONG Length,
    _In_ ULONG KeyIndex,
    _In_ ULONG RateCode,
    _In_ BOOLEAN NoAck,
    _In_opt_ PNET_BUFFER_LIST Nbl)
{
    return AR9485TransmitFrameInternal(Adapter, Frame, Length, KeyIndex,
                                       RateCode, NoAck, Nbl, FALSE, 0);
}

NDIS_STATUS
AR9485P2pTransmit(PAR9485_ADAPTER Adapter, PUCHAR Frame, ULONG Length,
                  ULONG KeyIndex, ULONG Cookie, PNET_BUFFER_LIST Nbl)
{
    /* P2P uses OFDM even for discovery. */
    return AR9485TransmitFrameInternal(Adapter, Frame, Length, KeyIndex,
                                       AR9485_RATE_6M, !!(Frame[4] & 1), Nbl,
                                       FALSE, Cookie);
}

/*
 * The connection monitor's probe (linkmon.h): a null-data frame to the AP.
 * It goes out at the 1 Mbit floor, like the management frames, because its
 * only job is to be heard and acknowledged; the status the reaper sees for
 * it is what tells the monitor whether the AP is still there.
 */
NDIS_STATUS
AR9485TransmitNullData(_In_ PAR9485_ADAPTER Adapter)
{
    UCHAR Frame[AR9485_NULLDATA_LEN];
    ULONG Length;

    Length = AR9485BuildNullData(Frame, Adapter->Bssid,
                                 Adapter->CurrentMacAddress);
    return AR9485TransmitFrameInternal(Adapter, Frame, Length,
                                       AR9485_KEY_NONE, AR9485_RATE_1M,
                                       FALSE, NULL, TRUE, 0);
}

/*
 * Retire the oldest outstanding slot with the hardware's verdict on it.
 * Caller holds TxLock; an NBL to complete is chained onto *Completed.
 */
static VOID
AR9485RetireSlot(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ ULONG Status3,
    _Inout_ PNET_BUFFER_LIST *Completed)
{
    PAR9485_TX_SLOT Slot = &Adapter->TxSlots[Adapter->TxTail];

    Adapter->TxTail = (Adapter->TxTail + 1) % AR9485_TX_SLOT_COUNT;
    Adapter->TxPending--;
    Slot->InUse = FALSE;

    if (Status3 & AR_FrmXmitOK)
    {
        Adapter->TxFrameCount++;
    }
    else
    {
        Adapter->TxFailureCount++;
        DPRINT("AR9485: TX failed status 0x%08lx\n", Status3);
    }

    if (Slot->P2pCookie)
    {
        AR9485P2pTxResult(Adapter, Slot->P2pCookie, !!(Status3 & AR_FrmXmitOK));
        Slot->P2pCookie = 0;
    }

    /* Everything this station sends is addressed to the AP, so an
     * acknowledged frame of any kind proves the AP heard us.  The reaper
     * runs only on the chip worker, as does every linkmon user. */
    {
        ULONG64 Now = KeQueryInterruptTime();
        BOOLEAN Acked = (Status3 & AR_FrmXmitOK) != 0;

        AR9485LinkMonOnTxDone(&Adapter->LinkMon, Now, Acked);
        if (Slot->Probe)
        {
            Slot->Probe = FALSE;
            AR9485LinkMonOnProbeDone(&Adapter->LinkMon, Now, Acked);
        }
    }

    if (Slot->Nbl != NULL)
    {
        NET_BUFFER_LIST_STATUS(Slot->Nbl) =
            (Status3 & AR_FrmXmitOK) ? NDIS_STATUS_SUCCESS
                                     : NDIS_STATUS_FAILURE;
        NET_BUFFER_LIST_NEXT_NBL(Slot->Nbl) = *Completed;
        *Completed = Slot->Nbl;
        Slot->Nbl = NULL;
    }
}

/*
 * AR9002: the status is in the descriptors themselves.  One QCU completes
 * in order, so walk the outstanding slots from the oldest and stop at the
 * first that is not done.  A retired descriptor is left exactly as the
 * hardware wrote it -- the newest one is the QCU's holding descriptor.
 */
static VOID
AR9002ReapTransmitStatus(_In_ PAR9485_ADAPTER Adapter)
{
    PNET_BUFFER_LIST Completed = NULL;

    NdisAcquireSpinLock(&Adapter->TxLock);
    while (Adapter->TxPending != 0)
    {
        PAR5416_DESC Desc =
            (PAR5416_DESC)Adapter->TxSlots[Adapter->TxTail].Descriptor;

        KeMemoryBarrier();
        if (!(Desc->u.tx.status9 & AR_TxDone))
            break;
        KeMemoryBarrier();

        /* ds_txstatus1 carries the AR9300 status3 bits. */
        AR9485RetireSlot(Adapter, Desc->u.tx.status1, &Completed);
    }
    NdisReleaseSpinLock(&Adapter->TxLock);

    if (Completed != NULL)
        NdisMSendNetBufferListsComplete(Adapter->MiniportAdapterHandle,
                                        Completed, 0);
}

/*
 * Drain the DMA status ring.  A single QCU retires frames in the order they
 * were pushed, so the n-th completion belongs to the n-th outstanding slot.
 */
VOID
AR9485ReapTransmitStatus(_In_ PAR9485_ADAPTER Adapter)
{
    PNET_BUFFER_LIST Completed = NULL;
    PAR9003_TXS Ring;

    if (!Adapter->TxReady)
        return;

    if (Adapter->Ar9002)
    {
        AR9002ReapTransmitStatus(Adapter);
        return;
    }

    Ring = (PAR9003_TXS)Adapter->TxStatusRing;

    NdisAcquireSpinLock(&Adapter->TxLock);
    for (;;)
    {
        PAR9003_TXS Status = &Ring[Adapter->TxStatusIndex];
        ULONG Status3;

        KeMemoryBarrier();
        if (!(Status->status8 & AR_TxDone))
            break;
        /* AR_TxDone is the publication point for the whole record; the rest
         * of it must not be read from before that bit was observed. */
        KeMemoryBarrier();

        if (MS(Status->ds_info, AR_DescId) != ATHEROS_VENDOR_ID ||
            MS(Status->ds_info, AR_TxRxDesc) != 1)
        {
            /* Not a transmit completion record: the ring is out of step with
             * the hardware, which no amount of further parsing will fix. */
            DPRINT1("AR9485: bogus TX status ds_info 0x%08lx at %lu\n",
                    Status->ds_info, Adapter->TxStatusIndex);
            NdisZeroMemory(Status, sizeof(*Status));
            Adapter->TxStatusIndex =
                (Adapter->TxStatusIndex + 1) % AR9485_TXS_RING_COUNT;
            continue;
        }

        Status3 = Status->status3;
        NdisZeroMemory(Status, sizeof(*Status));
        Adapter->TxStatusIndex =
            (Adapter->TxStatusIndex + 1) % AR9485_TXS_RING_COUNT;

        if (Adapter->TxPending == 0)
        {
            /* A completion with nothing outstanding means the ring was
             * re-armed under a frame still in the FIFO; drop it. */
            continue;
        }

        AR9485RetireSlot(Adapter, Status3, &Completed);
    }
    NdisReleaseSpinLock(&Adapter->TxLock);

    if (Completed != NULL)
        NdisMSendNetBufferListsComplete(Adapter->MiniportAdapterHandle,
                                        Completed, 0);
}

/* Give every outstanding NBL back so a halt or a reset does not strand the
 * protocol stack waiting for a send completion the hardware will never
 * report. */
VOID
AR9485FlushTransmitQueue(_In_ PAR9485_ADAPTER Adapter)
{
    PNET_BUFFER_LIST Completed = NULL;
    ULONG i;

    NdisAcquireSpinLock(&Adapter->TxLock);
    for (i = 0; i < AR9485_TX_SLOT_COUNT; ++i)
    {
        PAR9485_TX_SLOT Slot = &Adapter->TxSlots[i];

        Slot->InUse = FALSE;
        Slot->Probe = FALSE;
        if (Slot->Nbl != NULL)
        {
            NET_BUFFER_LIST_STATUS(Slot->Nbl) = NDIS_STATUS_FAILURE;
            NET_BUFFER_LIST_NEXT_NBL(Slot->Nbl) = Completed;
            Completed = Slot->Nbl;
            Slot->Nbl = NULL;
        }
    }
    /* TxLastSlot survives: the QCU may still be holding on that
     * descriptor, and only a reset (AR9485ResetTransmitQueue) releases it.
     * Restart the ring just past it so the next frame cannot land on it. */
    Adapter->TxHead = Adapter->TxTail =
        (Adapter->TxLastSlot != AR9485_TX_NONE)
            ? (Adapter->TxLastSlot + 1) % AR9485_TX_SLOT_COUNT : 0;
    Adapter->TxPending = 0;
    NdisReleaseSpinLock(&Adapter->TxLock);

    if (Completed != NULL)
        NdisMSendNetBufferListsComplete(Adapter->MiniportAdapterHandle,
                                        Completed, 0);
}

/* ------------------------------------------------------------------ */

/* Copy one NET_BUFFER, which may span several MDLs, into a flat buffer. */
static ULONG
AR9485LinearizeNetBuffer(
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
AR9485FrameIsExempt(
    _In_ PAR9485_ADAPTER Adapter,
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
AR9485SendNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags)
{
    PAR9485_ADAPTER Adapter = (PAR9485_ADAPTER)MiniportAdapterContext;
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
        UCHAR Frame[AR9485_TX_FRAME_SIZE];
        ULONG Length;
        ULONG KeyIndex = AR9485_KEY_NONE;
        NDIS_STATUS Status = NDIS_STATUS_FAILURE;

        NET_BUFFER_LIST_NEXT_NBL(Current) = NULL;

        /*
         * nwifi hands down one 802.11 frame per NBL.  A chain of several
         * NET_BUFFERs would need one descriptor each and a way to complete
         * the NBL only after the last of them; nothing above us builds one,
         * so reject it rather than transmit a truncated frame.
         */
        if (NetBuffer == NULL || NET_BUFFER_NEXT_NB(NetBuffer) != NULL)
            goto Reject;

        Length = NET_BUFFER_DATA_LENGTH(NetBuffer);
        if (Length < DOT11_MAC_HEADER_LEN)
            goto Reject;

        /* Leave room for what is inserted below (the CCMP header, or the
         * TKIP IV and Michael MIC), so it never runs off the end of the
         * staging buffer. */
        if (Length + AR9485_TKIP_IV_LEN + AR9485_TKIP_MIC_LEN > sizeof(Frame))
            goto Reject;
        if (AR9485LinearizeNetBuffer(NetBuffer, Frame, sizeof(Frame)) != Length)
            goto Reject;

        if (Adapter->P2p)
        {
            Status = AR9485P2pSend(Adapter, Frame, Length, Current);
            if (Status != NDIS_STATUS_SUCCESS)
                goto Reject;
            Current = Next;
            continue;
        }
        if (Adapter->MlmeState != AR9485MlmeAssociated)
            goto Reject;

        if (Adapter->PairwiseKeyValid &&
            Adapter->PairwiseCipher == DOT11_CIPHER_ALGO_TKIP &&
            !AR9485FrameIsExempt(Adapter, Current, Frame, Length))
        {
            /* The TSC shares the PN counter: 48 bits, per key, reset on
             * install, and only one of the two ciphers is ever in use. */
            ULONG64 Tsc = (ULONG64)InterlockedIncrement64((LONG64 *)&Adapter->PairwisePn) - 1;

            Length = AR9485TkipTxEncap(Frame, Length, DOT11_MAC_HEADER_LEN,
                                       Tsc, Adapter->PairwiseTxMic);
            Frame[1] |= DOT11_FC1_PROTECTED;
            KeyIndex = AR9485_KEY_PAIRWISE;
        }
        else if (Adapter->PairwiseKeyValid &&
                 !AR9485FrameIsExempt(Adapter, Current, Frame, Length))
        {
            /* Open the CCMP header gap between the MAC header and the
             * payload and fill it in software.  ath9k hardware never
             * generates the IV: mac80211 sets IEEE80211_KEY_FLAG_GENERATE_IV
             * and ccmp_pn2hdr() writes it, the MAC then encrypts and
             * appends the MIC using the PN it finds in the frame.  Layout
             * (802.11-2012 11.4.3.2): PN0 PN1 rsvd (ExtIV|KeyID<<6) PN2..PN5.
             * A zero header would go out with PN 0 and no ExtIV bit, which
             * every receiver discards as a replay -- what kept the AP from
             * ever forwarding a single frame of ours. */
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
            KeyIndex = AR9485_KEY_PAIRWISE;
        }

        Status = AR9485TransmitFrame(Adapter, Frame, Length, KeyIndex,
                                     AR9485_RATE_11M, FALSE, Current);
        if (Status == NDIS_STATUS_SUCCESS)
        {
            /* The reaper owns the NBL now. */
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
AR9485CancelSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID CancelId)
{
    /* Frames are handed straight to the hardware and retired by the status
     * ring; there is no queue to walk for a cancel id. */
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(CancelId);
}
