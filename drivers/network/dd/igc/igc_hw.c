/*
 * PROJECT:     ReactOS Intel I225/I226 Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Hardware layer: reset, PHY, link, filter and interrupts
 * COPYRIGHT:   Copyright (c) 2018 Intel Corporation (Linux igc driver)
 *              Copyright 2026 ReactOS Team
 *
 * Follows igc_base.c, igc_mac.c, igc_phy.c, igc_i225.c and igc_main.c of Linux.
 * One transmit and one receive queue are used, both number 0.
 */

#include "igc.h"

/* Makes the writes before it reach the device */
static VOID
IgcFlush(PIGC_HW Hw)
{
    (VOID)IgcRead(Hw, IGC_STATUS);
}

/* SEMAPHORES *****************************************************************/

static VOID
IgcPutSemaphore(PIGC_HW Hw)
{
    IgcWrite(Hw, IGC_SWSM, IgcRead(Hw, IGC_SWSM) & ~(IGC_SWSM_SMBI | IGC_SWSM_SWESMBI));
}

static BOOLEAN
IgcWaitSemaphoreFree(PIGC_HW Hw)
{
    ULONG i;

    /* Reading takes the semaphore if it was free */
    for (i = 0; i < 1000; i++)
    {
        if (!(IgcRead(Hw, IGC_SWSM) & IGC_SWSM_SMBI))
            return TRUE;
        IgcSleep(1);
    }
    return FALSE;
}

static BOOLEAN
IgcGetSemaphore(PIGC_HW Hw)
{
    ULONG i;

    if (!IgcWaitSemaphoreFree(Hw))
    {
        /* Something may have left it taken. Free it by force, but only once. */
        if (Hw->SemaphoreCleared)
            return FALSE;
        Hw->SemaphoreCleared = TRUE;
        IgcPutSemaphore(Hw);
        if (!IgcWaitSemaphoreFree(Hw))
            return FALSE;
    }

    for (i = 0; i < 1000; i++)
    {
        IgcWrite(Hw, IGC_SWSM, IgcRead(Hw, IGC_SWSM) | IGC_SWSM_SWESMBI);
        if (IgcRead(Hw, IGC_SWSM) & IGC_SWSM_SWESMBI)
            return TRUE;
        IgcSleep(1);
    }

    IgcPutSemaphore(Hw);
    return FALSE;
}

/* Shares the PHY with the firmware */
static BOOLEAN
IgcAcquirePhy(PIGC_HW Hw)
{
    ULONG Sync, i;

    for (i = 0; i < 200; i++)
    {
        if (!IgcGetSemaphore(Hw))
            return FALSE;

        Sync = IgcRead(Hw, IGC_SW_FW_SYNC);
        if (!(Sync & (IGC_SWFW_PHY0_SM | (IGC_SWFW_PHY0_SM << 16))))
        {
            IgcWrite(Hw, IGC_SW_FW_SYNC, Sync | IGC_SWFW_PHY0_SM);
            IgcPutSemaphore(Hw);
            return TRUE;
        }

        IgcPutSemaphore(Hw);
        IgcSleep(5);
    }
    return FALSE;
}

static VOID
IgcReleasePhy(PIGC_HW Hw)
{
    if (!IgcGetSemaphore(Hw))
        return;
    IgcWrite(Hw, IGC_SW_FW_SYNC, IgcRead(Hw, IGC_SW_FW_SYNC) & ~IGC_SWFW_PHY0_SM);
    IgcPutSemaphore(Hw);
}

/* PHY ************************************************************************/

static BOOLEAN
IgcMdic(PIGC_HW Hw, ULONG Command, PULONG Result)
{
    ULONG Mdic = 0, i;

    if (!IgcAcquirePhy(Hw))
        return FALSE;

    IgcWrite(Hw, IGC_MDIC, Command);
    for (i = 0; i < 1920; i++)
    {
        IgcStall(50);
        Mdic = IgcRead(Hw, IGC_MDIC);
        if (Mdic & IGC_MDIC_READY)
            break;
    }
    IgcReleasePhy(Hw);

    *Result = Mdic;
    return (Mdic & (IGC_MDIC_READY | IGC_MDIC_ERROR)) == IGC_MDIC_READY;
}

static BOOLEAN
IgcSelectMmd(PIGC_HW Hw, ULONG Register)
{
    USHORT Device = (USHORT)(Register >> 16);

    return IgcWritePhy(Hw, IGC_PHY_MMDAC, Device) &&
           IgcWritePhy(Hw, IGC_PHY_MMDAAD, (USHORT)Register) &&
           IgcWritePhy(Hw, IGC_PHY_MMDAC, IGC_MMDAC_FUNC_DATA | Device);
}

BOOLEAN
IgcReadPhy(PIGC_HW Hw, ULONG Register, PUSHORT Data)
{
    ULONG Result;

    if (Register >> 16)
    {
        return IgcSelectMmd(Hw, Register) &&
               IgcReadPhy(Hw, IGC_PHY_MMDAAD, Data) &&
               IgcWritePhy(Hw, IGC_PHY_MMDAC, 0);
    }

    if (!IgcMdic(Hw, (Register << IGC_MDIC_REG_SHIFT) | IGC_MDIC_OP_READ, &Result))
        return FALSE;
    *Data = (USHORT)Result;
    return TRUE;
}

BOOLEAN
IgcWritePhy(PIGC_HW Hw, ULONG Register, USHORT Data)
{
    ULONG Result;

    if (Register >> 16)
    {
        return IgcSelectMmd(Hw, Register) &&
               IgcWritePhy(Hw, IGC_PHY_MMDAAD, Data) &&
               IgcWritePhy(Hw, IGC_PHY_MMDAC, 0);
    }

    return IgcMdic(Hw, Data | (Register << IGC_MDIC_REG_SHIFT) | IGC_MDIC_OP_WRITE, &Result);
}

/* The firmware can forbid it while it uses the link */
static BOOLEAN
IgcIsPhyResetBlocked(PIGC_HW Hw)
{
    return (IgcRead(Hw, IGC_MANC) & IGC_MANC_BLK_PHY_RST_ON_IDE) != 0;
}

static BOOLEAN
IgcResetPhy(PIGC_HW Hw)
{
    ULONG Ctrl, i;

    if (IgcIsPhyResetBlocked(Hw))
        return TRUE;
    if (!IgcAcquirePhy(Hw))
        return FALSE;

    Ctrl = IgcRead(Hw, IGC_CTRL);
    IgcWrite(Hw, IGC_CTRL, Ctrl | IGC_CTRL_PHY_RST);
    IgcFlush(Hw);
    IgcStall(100);
    IgcWrite(Hw, IGC_CTRL, Ctrl);
    IgcFlush(Hw);
    IgcStall(150);

    /* An I226 only sets this after the first reset since it was powered on. So it is
     * no error if it does not come: the PHY answers, or reading its ID fails. */
    for (i = 0; i < 20 && !(IgcRead(Hw, IGC_I225_PHPM) & IGC_PHY_RST_COMP); i++)
        IgcSleep(1);
    IgcStall(150);
    IgcReleasePhy(Hw);
    return TRUE;
}

/* Offers all speeds and flow control in both directions, and starts to negotiate */
static VOID
IgcSetupLink(PIGC_HW Hw)
{
    ULONG Ctrl, HighWater;
    USHORT Data;

    if (IgcIsPhyResetBlocked(Hw))
        return;

    Ctrl = IgcRead(Hw, IGC_CTRL);
    Ctrl |= IGC_CTRL_SLU;
    Ctrl &= ~(IGC_CTRL_FRCSPD | IGC_CTRL_FRCDPX);
    IgcWrite(Hw, IGC_CTRL, Ctrl);

    if (IgcReadPhy(Hw, IGC_PHY_AUTONEG_ADV, &Data))
    {
        Data |= IGC_NWAY_10_100 | IGC_NWAY_PAUSE | IGC_NWAY_ASM_DIR;
        IgcWritePhy(Hw, IGC_PHY_AUTONEG_ADV, Data);
    }
    if (IgcReadPhy(Hw, IGC_PHY_1000T_CTRL, &Data))
    {
        Data &= ~IGC_1000T_HD_CAPS;
        IgcWritePhy(Hw, IGC_PHY_1000T_CTRL, Data | IGC_1000T_FD_CAPS);
    }
    if (IgcReadPhy(Hw, IGC_PHY_MULTIGBT_AN_CTRL, &Data))
        IgcWritePhy(Hw, IGC_PHY_MULTIGBT_AN_CTRL, Data | IGC_2500T_FD_CAPS);
    if (IgcReadPhy(Hw, IGC_PHY_CONTROL, &Data))
    {
        Data &= ~IGC_MII_CR_POWER_DOWN;
        Data |= IGC_MII_CR_AUTO_NEG_EN | IGC_MII_CR_RESTART_AUTO_NEG;
        IgcWritePhy(Hw, IGC_PHY_CONTROL, Data);
    }

    /* Pause frames, sent when less than a jumbo frame and one of ours fit in */
    HighWater = (IGC_RXPBS_DEFAULT & IGC_RXPBS_SIZE_MASK) * 1024;
    HighWater = (HighWater - IGC_MAX_FRAME - 0x2600) & ~0xF;
    IgcWrite(Hw, IGC_FCT, 0x8808);
    IgcWrite(Hw, IGC_FCAH, 0x00000100);
    IgcWrite(Hw, IGC_FCAL, 0x00C28001);
    IgcWrite(Hw, IGC_FCTTV, 0xFFFF);
    IgcWrite(Hw, IGC_FCRTL, (HighWater - 16) | IGC_FCRTL_XONE);
    IgcWrite(Hw, IGC_FCRTH, HighWater);
}

/* Uses pause frames as both sides agreed. We always offer both directions. */
static VOID
IgcSetupFlowControl(PIGC_HW Hw)
{
    USHORT Status, Partner;
    ULONG Ctrl;

    if (!IgcReadPhy(Hw, IGC_PHY_STATUS, &Status) ||
        !IgcReadPhy(Hw, IGC_PHY_STATUS, &Status) ||
        !(Status & IGC_MII_SR_AUTONEG_COMPLETE) ||
        !IgcReadPhy(Hw, IGC_PHY_LP_ABILITY, &Partner))
    {
        return;
    }

    Ctrl = IgcRead(Hw, IGC_CTRL) & ~(IGC_CTRL_RFCE | IGC_CTRL_TFCE);
    if (Hw->FullDuplex)
    {
        /* Obeying pause frames does no harm if the partner never sends any */
        Ctrl |= IGC_CTRL_RFCE;
        if (Partner & IGC_NWAY_PAUSE)
            Ctrl |= IGC_CTRL_TFCE;
    }
    IgcWrite(Hw, IGC_CTRL, Ctrl);
}

/* Tells the system how long it may take to serve us, before the receive buffer
 * of the device is full: it can sleep deeper then without losing frames */
static VOID
IgcSetLatencyTolerance(PIGC_HW Hw)
{
    ULONG Bits, Value, Scale, Ltr;

    Bits = (IgcRead(Hw, IGC_RXPBS) & IGC_RXPBS_SIZE_MASK) * 1024 * 8;
    Value = 1000 * Bits / Hw->Speed;
    Scale = Value / 1024 < 1024 ? IGC_LTR_SCALE_1024 : IGC_LTR_SCALE_32768;
    Value /= Scale == IGC_LTR_SCALE_1024 ? 1024 : 32768;
    if (Value == 0)
        return;

    Ltr = IGC_LTR_LSNP_REQ | (Value - 1) | (Scale << IGC_LTR_SCALE_SHIFT);
    if ((IgcRead(Hw, IGC_LTRMINV) & IGC_LTRV_MASK) != Value - 1)
        IgcWrite(Hw, IGC_LTRMINV, Ltr);
    if ((IgcRead(Hw, IGC_LTRMAXV) & IGC_LTRV_MASK) != Value - 1)
        IgcWrite(Hw, IGC_LTRMAXV, Ltr);
}

/* Finds out if there is a link, and sets the MAC up for a new one */
VOID
IgcHwCheckLink(PIGC_HW Hw)
{
    ULONG Status, i;
    USHORT Data;

    /* The link bit of the PHY stays clear until it was read once */
    if (!IgcReadPhy(Hw, IGC_PHY_STATUS, &Data) ||
        !IgcReadPhy(Hw, IGC_PHY_STATUS, &Data) ||
        !(Data & IGC_MII_SR_LINK_STATUS))
    {
        Hw->LinkUp = FALSE;
        return;
    }

    Status = IgcRead(Hw, IGC_STATUS);
    if (!(Status & IGC_STATUS_LU))
    {
        Hw->LinkUp = FALSE;
        return;
    }

    /* 2500 Mb/s has the bit of 1000 Mb/s set as well */
    if (Status & IGC_STATUS_SPEED_1000)
        Hw->Speed = (Status & IGC_STATUS_SPEED_2500) ? 2500 : 1000;
    else
        Hw->Speed = (Status & IGC_STATUS_SPEED_100) ? 100 : 10;
    Hw->FullDuplex = (Status & IGC_STATUS_FD) != 0;

    IgcWrite(Hw, IGC_TCTL, (IgcRead(Hw, IGC_TCTL) & ~IGC_TCTL_COLD) |
                           (IGC_COLLISION_DISTANCE << IGC_TCTL_COLD_SHIFT));
    IgcSetupFlowControl(Hw);
    IgcSetLatencyTolerance(Hw);

    /* The partner has to be ready to receive too */
    if (Hw->Speed == 1000)
    {
        for (i = 0; i < 20; i++)
        {
            if (!IgcReadPhy(Hw, IGC_PHY_1000T_STATUS, &Data) ||
                (Data & IGC_1000T_REMOTE_RX_STATUS))
            {
                break;
            }
            IgcSleep(100);
        }
    }

    Hw->LinkUp = TRUE;
}

/* RECEIVE FILTER *************************************************************/

static VOID
IgcSetAddress(PIGC_HW Hw, ULONG Index, const UCHAR *Address)
{
    ULONG Low = 0, High = 0;

    if (Address != NULL)
    {
        Low = Address[0] | (Address[1] << 8) | (Address[2] << 16) | ((ULONG)Address[3] << 24);
        High = Address[4] | (Address[5] << 8) | IGC_RAH_AV;
    }

    /* Some bridges join the two writes into one, which the device does not take */
    IgcWrite(Hw, IGC_RAL(Index), Low);
    IgcFlush(Hw);
    IgcWrite(Hw, IGC_RAH(Index), High);
    IgcFlush(Hw);
}

VOID
IgcHwSetFilter(
    PIGC_HW Hw,
    BOOLEAN Promiscuous,
    BOOLEAN AllMulticast,
    BOOLEAN Broadcast,
    const UCHAR *Addresses,
    ULONG Count)
{
    ULONG Table[IGC_MTA_ENTRIES] = { 0 };
    ULONG Rctl, i;

    /* A hash of 12 bits from the end of the address selects a bit of the table */
    for (i = 0; i < Count; i++, Addresses += IGC_MAC_LENGTH)
    {
        ULONG Hash = ((Addresses[4] >> 4) | (Addresses[5] << 4)) & 0xFFF;

        Table[Hash >> 5] |= 1UL << (Hash & 0x1F);
    }
    for (i = 0; i < IGC_MTA_ENTRIES; i++)
        IgcWrite(Hw, IGC_MTA + i * 4, Table[i]);

    Rctl = IgcRead(Hw, IGC_RCTL) & ~(IGC_RCTL_UPE | IGC_RCTL_MPE | IGC_RCTL_BAM);
    if (Promiscuous)
        Rctl |= IGC_RCTL_UPE | IGC_RCTL_MPE | IGC_RCTL_BAM;
    if (AllMulticast)
        Rctl |= IGC_RCTL_MPE;
    if (Broadcast)
        Rctl |= IGC_RCTL_BAM;
    IgcWrite(Hw, IGC_RCTL, Rctl);
}

/* INTERRUPTS *****************************************************************/

#define IGC_OTHER_CAUSES    (IGC_ICR_LSC | IGC_ICR_DOUTSYNC | IGC_ICR_DRSTA)
#define IGC_QUEUE_CAUSES    (IGC_ICR_TXDW | IGC_ICR_RXT0 | IGC_ICR_RXDMT0)

/* With MSI-X, all causes go to message 0. The device masks and clears it when it
 * sends the message. Otherwise reading ICR masks all interrupts. In both cases
 * IgcHwUnmaskQueues allows the next one. */
VOID
IgcHwEnableInterrupts(PIGC_HW Hw)
{
    IgcWrite(Hw, IGC_EITR(0), IGC_EITR_20K);

    /* MSI-X mode first, or the rest does not stick */
    if (Hw->MsiX)
    {
        IgcWrite(Hw, IGC_GPIE, IGC_GPIE_MSIX_MODE | IGC_GPIE_PBA |
                               IGC_GPIE_EIAME | IGC_GPIE_NSICR);
        IgcWrite(Hw, IGC_IVAR_MISC, IGC_IVAR_VALID << 8);
    }

    /* The queues do not interrupt without this, however the interrupts are sent */
    IgcWrite(Hw, IGC_IVAR0, (IgcRead(Hw, IGC_IVAR0) & 0xFFFF0000) |
                            IGC_IVAR_VALID | (IGC_IVAR_VALID << 8));
    IgcFlush(Hw);

    if (Hw->MsiX)
    {
        (VOID)IgcRead(Hw, IGC_ICR);
        IgcWrite(Hw, IGC_EIAC, 1);
        IgcWrite(Hw, IGC_EIAM, 1);
        IgcWrite(Hw, IGC_IMS, IGC_OTHER_CAUSES);
    }
    else
    {
        (VOID)IgcRead(Hw, IGC_ICR);
        IgcWrite(Hw, IGC_IAM, IGC_OTHER_CAUSES | IGC_QUEUE_CAUSES | IGC_ICR_RXSEQ);
    }
    IgcHwUnmaskQueues(Hw);
}

VOID
IgcHwDisableInterrupts(PIGC_HW Hw)
{
    IgcWrite(Hw, IGC_EIAM, 0);
    IgcWrite(Hw, IGC_EIMC, 0xFFFFFFFF);
    IgcWrite(Hw, IGC_EIAC, 0);
    IgcWrite(Hw, IGC_IAM, 0);
    IgcWrite(Hw, IGC_IMC, 0xFFFFFFFF);
    IgcFlush(Hw);
}

VOID
IgcHwUnmaskQueues(PIGC_HW Hw)
{
    if (Hw->MsiX)
        IgcWrite(Hw, IGC_EIMS, 1);
    else
        IgcWrite(Hw, IGC_IMS, IGC_OTHER_CAUSES | IGC_QUEUE_CAUSES | IGC_ICR_RXSEQ);
}

VOID
IgcHwTriggerInterrupt(PIGC_HW Hw)
{
    if (Hw->MsiX)
        IgcWrite(Hw, IGC_EICS, 1);
    else
        IgcWrite(Hw, IGC_ICS, IGC_ICR_RXDMT0);
}

/* START AND STOP *************************************************************/

/* Stops DMA and interrupts, at any IRQL */
VOID
IgcHwQuiesce(PIGC_HW Hw)
{
    IgcHwDisableInterrupts(Hw);
    IgcWrite(Hw, IGC_RCTL, 0);
    IgcWrite(Hw, IGC_TCTL, IGC_TCTL_PSP);
    IgcWrite(Hw, IGC_CTRL_EXT, IgcRead(Hw, IGC_CTRL_EXT) & ~IGC_CTRL_EXT_DRV_LOAD);
    IgcFlush(Hw);
}

/* Leaves the device reset, without DMA and interrupts */
VOID
IgcHwStop(PIGC_HW Hw)
{
    ULONG i;

    IgcHwQuiesce(Hw);
    Hw->LinkUp = FALSE;

    /* The device must not wait for memory while it resets */
    IgcWrite(Hw, IGC_CTRL, IgcRead(Hw, IGC_CTRL) | IGC_CTRL_GIO_MASTER_DISABLE);
    for (i = 0; i < 800 && (IgcRead(Hw, IGC_STATUS) & IGC_STATUS_GIO_MASTER_ENABLE); i++)
        IgcSleep(2);
    IgcSleep(10);

    IgcWrite(Hw, IGC_CTRL, IgcRead(Hw, IGC_CTRL) | IGC_CTRL_RST);
    IgcSleep(3);
    for (i = 0; i < 10 && !(IgcRead(Hw, IGC_EECD) & IGC_EECD_AUTO_RD); i++)
        IgcSleep(2);

    IgcWrite(Hw, IGC_IMC, 0xFFFFFFFF);
    (VOID)IgcRead(Hw, IGC_ICR);
}

/* Resets the device, and reads its address and the kind of its PHY */
BOOLEAN
IgcHwInitialize(PIGC_HW Hw)
{
    ULONG Low, High, i;
    USHORT Id1, Id2;

    if (IgcRead(Hw, IGC_STATUS) == 0xFFFFFFFF)
        return FALSE;

    /* A reset makes the device take the buffer sizes over */
    IgcWrite(Hw, IGC_RXPBS, IGC_RXPBS_DEFAULT);
    IgcWrite(Hw, IGC_TXPBS, IGC_TXPBS_DEFAULT);
    IgcHwStop(Hw);

    /* The reset loaded the address from the NVM */
    Low = IgcRead(Hw, IGC_RAL(0));
    High = IgcRead(Hw, IGC_RAH(0));
    for (i = 0; i < 4; i++)
        Hw->MacAddress[i] = (UCHAR)(Low >> (i * 8));
    for (i = 0; i < 2; i++)
        Hw->MacAddress[i + 4] = (UCHAR)(High >> (i * 8));
    if ((Hw->MacAddress[0] & 1) || (Low == 0 && (High & 0xFFFF) == 0))
        return FALSE;

    if (!IgcResetPhy(Hw) ||
        !IgcReadPhy(Hw, IGC_PHY_ID1, &Id1) ||
        !IgcReadPhy(Hw, IGC_PHY_ID2, &Id2))
    {
        return FALSE;
    }
    Hw->PhyId = ((ULONG)Id1 << 16) | Id2;
    return TRUE;
}

/* If the firmware receives too, there may be leftovers in the receive buffer */
static VOID
IgcFlushReceiveBuffer(PIGC_HW Hw)
{
    ULONG Rfctl, Rctl, Rlpml, Rxdctl, i;

    /* An erratum: do not look into IPv6 extension headers */
    Rfctl = IgcRead(Hw, IGC_RFCTL) | IGC_RFCTL_IPV6_EX_DIS;
    IgcWrite(Hw, IGC_RFCTL, Rfctl);

    if (!(IgcRead(Hw, IGC_MANC) & IGC_MANC_RCV_TCO_EN))
        return;

    Rxdctl = IgcRead(Hw, IGC_RXDCTL(0));
    IgcWrite(Hw, IGC_RXDCTL(0), Rxdctl & ~IGC_DCTL_QUEUE_ENABLE);
    for (i = 0; i < 10 && (IgcRead(Hw, IGC_RXDCTL(0)) & IGC_DCTL_QUEUE_ENABLE); i++)
        IgcSleep(1);

    /* Receive for a moment with settings that reject every frame */
    IgcWrite(Hw, IGC_RFCTL, Rfctl & ~IGC_RFCTL_LEF);
    Rlpml = IgcRead(Hw, IGC_RLPML);
    IgcWrite(Hw, IGC_RLPML, 0);
    Rctl = IgcRead(Hw, IGC_RCTL);
    IgcWrite(Hw, IGC_RCTL, (Rctl & ~(IGC_RCTL_EN | IGC_RCTL_SBP)) | IGC_RCTL_LPE);
    IgcWrite(Hw, IGC_RCTL, (Rctl & ~IGC_RCTL_SBP) | IGC_RCTL_LPE | IGC_RCTL_EN);
    IgcFlush(Hw);
    IgcSleep(2);

    IgcWrite(Hw, IGC_RXDCTL(0), Rxdctl);
    IgcWrite(Hw, IGC_RCTL, Rctl);
    IgcFlush(Hw);
    IgcWrite(Hw, IGC_RLPML, Rlpml);
    IgcWrite(Hw, IGC_RFCTL, Rfctl);
}

/* Starts both queues after IgcHwStop. The rings must be ready, with a buffer in
 * every descriptor of the receive ring. The filter and the interrupts are left
 * to the caller. */
VOID
IgcHwStart(PIGC_HW Hw)
{
    IGC_STATISTICS Statistics;
    ULONG Srrctl, i;

    IgcSetAddress(Hw, 0, Hw->MacAddress);
    for (i = 1; i < IGC_RAR_ENTRIES; i++)
        IgcSetAddress(Hw, i, NULL);
    for (i = 0; i < IGC_MTA_ENTRIES; i++)
        IgcWrite(Hw, IGC_MTA + i * 4, 0);
    for (i = 0; i < IGC_UTA_ENTRIES; i++)
        IgcWrite(Hw, IGC_UTA + i * 4, 0);

    IgcSetupLink(Hw);

    /* No Energy Efficient Ethernet */
    IgcWrite(Hw, IGC_IPCNFG, IgcRead(Hw, IGC_IPCNFG) & ~IGC_IPCNFG_EEE_AN);
    IgcWrite(Hw, IGC_EEER, IgcRead(Hw, IGC_EEER) & ~IGC_EEER_LPI);
    IgcWrite(Hw, IGC_VET, 0x8100);

    /* No scheduled transmission */
    IgcWrite(Hw, IGC_GTXOFFSET, 0);
    IgcWrite(Hw, IGC_TXPBS, IGC_TXPBS_DEFAULT);
    IgcWrite(Hw, IGC_DTXMXPKTSZ, IGC_DTXMXPKTSZ_DEFAULT);
    IgcWrite(Hw, IGC_TQAVCTRL, IgcRead(Hw, IGC_TQAVCTRL) & ~IGC_TQAVCTRL_TSN);
    for (i = 0; i < 4; i++)
    {
        IgcWrite(Hw, IGC_TXQCTL(i), 0);
        IgcWrite(Hw, IGC_STQT(i), 0);
        IgcWrite(Hw, IGC_ENDQT(i), 1000000000);
    }
    IgcWrite(Hw, IGC_QBVCYCLET_S, 0);
    IgcWrite(Hw, IGC_QBVCYCLET, 1000000000);

    /* Tell the firmware that a driver is there */
    IgcWrite(Hw, IGC_CTRL_EXT, IgcRead(Hw, IGC_CTRL_EXT) | IGC_CTRL_EXT_DRV_LOAD);

    /* Transmit */
    IgcWrite(Hw, IGC_TXDCTL(0), 0);
    IgcWrite(Hw, IGC_TCTL, (IgcRead(Hw, IGC_TCTL) & ~IGC_TCTL_CT) | IGC_TCTL_PSP |
                           IGC_TCTL_RTLC | IGC_TCTL_EN |
                           (IGC_COLLISION_THRESHOLD << IGC_TCTL_CT_SHIFT));
    IgcFlush(Hw);
    IgcWrite(Hw, IGC_TDLEN(0), Hw->TxCount * sizeof(IGC_DESCRIPTOR));
    IgcWrite(Hw, IGC_TDBAL(0), (ULONG)Hw->TxRing);
    IgcWrite(Hw, IGC_TDBAH(0), (ULONG)(Hw->TxRing >> 32));
    IgcWrite(Hw, IGC_TDH(0), 0);
    IgcWrite(Hw, IGC_TDT(0), 0);
    IgcWrite(Hw, IGC_TXDCTL(0), 8 | (1 << 8) | (16 << 16) | IGC_DCTL_QUEUE_ENABLE);

    /* Receive, everything into queue 0. Whole frames in one buffer. */
    IgcWrite(Hw, IGC_RXDCTL(0), 0);
    IgcWrite(Hw, IGC_MRQC, 0);
    IgcWrite(Hw, IGC_RLPML, IGC_MAX_FRAME);
    IgcWrite(Hw, IGC_RCTL, IGC_RCTL_EN | IGC_RCTL_LPE | IGC_RCTL_SECRC);
    IgcWrite(Hw, IGC_RDBAL(0), (ULONG)Hw->RxRing);
    IgcWrite(Hw, IGC_RDBAH(0), (ULONG)(Hw->RxRing >> 32));
    IgcWrite(Hw, IGC_RDLEN(0), Hw->RxCount * sizeof(IGC_DESCRIPTOR));
    IgcWrite(Hw, IGC_RDH(0), 0);
    IgcWrite(Hw, IGC_RDT(0), 0);
    Srrctl = IgcRead(Hw, IGC_SRRCTL(0));
    Srrctl &= ~(IGC_SRRCTL_BSIZEPKT_MASK | IGC_SRRCTL_BSIZEHDR_MASK | IGC_SRRCTL_DESCTYPE_MASK);
    Srrctl |= (IGC_BUFFER_SIZE / 1024) | ((256 / 64) << 8) | IGC_SRRCTL_DESCTYPE_ADV_ONEBUF;
    IgcWrite(Hw, IGC_SRRCTL(0), Srrctl);
    IgcWrite(Hw, IGC_RXDCTL(0), 8 | (8 << 8) | (4 << 16) | IGC_DCTL_QUEUE_ENABLE);
    IgcFlushReceiveBuffer(Hw);

    /* The tail is only taken once the queue is enabled */
    for (i = 0; i < 10 && !(IgcRead(Hw, IGC_RXDCTL(0)) & IGC_DCTL_QUEUE_ENABLE); i++)
        IgcSleep(1);
    IgcWrite(Hw, IGC_RDT(0), Hw->RxCount - 1);

    /* Do not count what came in while the device was not ready */
    Statistics = Hw->Statistics;
    IgcHwUpdateStatistics(Hw);
    Hw->Statistics = Statistics;
}

VOID
IgcHwUpdateStatistics(PIGC_HW Hw)
{
    Hw->Statistics.ReceiveErrors += IgcRead(Hw, IGC_CRCERRS);
    Hw->Statistics.ReceiveErrors += IgcRead(Hw, IGC_ALGNERRC);
    Hw->Statistics.ReceiveErrors += IgcRead(Hw, IGC_RXERRC);
    Hw->Statistics.ReceiveErrors += IgcRead(Hw, IGC_RLEC);
    Hw->Statistics.ReceiveErrors += IgcRead(Hw, IGC_RUC);
    Hw->Statistics.ReceiveErrors += IgcRead(Hw, IGC_ROC);
    Hw->Statistics.ReceiveMissed += IgcRead(Hw, IGC_MPC);
    (VOID)IgcRead(Hw, IGC_RNBC);
}
