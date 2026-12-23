/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Interrupt registers of the MAC and the host interface.
 *
 * Follows ath9k: ath9k_hw_set_interrupts(), __ath9k_hw_enable_interrupts(),
 * ath9k_hw_kill_interrupts() and ar9002/ar9003_hw_get_isr().
 *
 * The service routine only acknowledges and masks; the chip worker does the
 * work and unmasks when the rings are empty.  So the chip raises at most one
 * interrupt for each pass of the worker, and one that arrives while masked
 * stays latched in AR_ISR and asserts on the unmask.
 *
 * The callers serialise these functions with the service routine.  They are
 * there when AR9485_INTR_READ and AR9485_INTR_WRITE are defined (test_intr.c
 * has a model of the chip behind them) and need ath9k/reg.h.
 */

#ifndef AR9485_INTR_TYPES
#define AR9485_INTR_TYPES

typedef struct _AR9485_INTR
{
    /* Fixed at initialization */
    unsigned char Ar9002;
    unsigned char Msi;

    /* The chip may interrupt.  While clear, an interrupt is not ours. */
    unsigned char Unmasked;

    /* Cumulative, for IOCTL_AR9485LAB_LINK_STATUS */
    unsigned int Interrupts;
    unsigned int RxInterrupts;
    unsigned int TxInterrupts;
    unsigned int SyncInterrupts;
    unsigned int NotOurs;
} AR9485_INTR, *PAR9485_INTR;

#endif /* AR9485_INTR_TYPES */

#if defined(AR9485_INTR_READ) && !defined(AR9485_INTR_FUNCTIONS)
#define AR9485_INTR_FUNCTIONS

/* Host interface registers.  The macros of ath9k/reg.h pick between chips
 * from struct ath_hw, which the miniport does not see. */
#define AR9485_INTR_SYNC_CAUSE          0x4028
#define AR9485_INTR_SYNC_ENABLE         0x402c
#define AR9485_INTR_ASYNC_MASK          0x4030
#define AR9485_INTR_SYNC_MASK           0x4034
#define AR9485_INTR_ASYNC_CAUSE         0x4038
#define AR9485_INTR_ASYNC_ENABLE        0x403c
#define AR9485_INTR_PRIO_ASYNC_MASK     0x40c8
#define AR9485_INTR_PRIO_ASYNC_ENABLE   0x40d4
#define AR9485_PCIE_MSI_AR9300          0x40a4
#define AR9485_PCIE_MSI_AR9002          0x4094
#define AR9485_RTC_STATUS               0x7044
#define AR9485_RTC_STATUS_MASK          0x0000000f

/* Receive completions are signalled 500 us after the last frame of a burst or
 * 2 ms after its first, the values ath9k uses for the AR9300 family.  The
 * AR9002 reset programs its own. */
#define AR9485_RIMT_AR9300              ((2000 << AR_RIMT_FIRST_S) | 500)

/* All frames leave through queue 0. */
#define AR9485_INTR_TX_QUEUES           0x00000001

#define AR9485_INTR_RX_CAUSES \
    (AR_ISR_RXMINTR | AR_ISR_RXINTM | AR_ISR_RXOK | AR_ISR_RXDESC | AR_ISR_RXERR)
#define AR9485_INTR_TX_CAUSES \
    (AR_ISR_TXOK | AR_ISR_TXDESC | AR_ISR_TXERR | AR_ISR_TXEOL)

static __inline void
AR9485IntrMask(void *Chip, PAR9485_INTR Intr)
{
    Intr->Unmasked = 0;

    AR9485_INTR_WRITE(Chip, AR_IER, AR_IER_DISABLE);
    (void)AR9485_INTR_READ(Chip, AR_IER);
    AR9485_INTR_WRITE(Chip, AR9485_INTR_ASYNC_ENABLE, 0);
    (void)AR9485_INTR_READ(Chip, AR9485_INTR_ASYNC_ENABLE);
    AR9485_INTR_WRITE(Chip, AR9485_INTR_SYNC_ENABLE, 0);
    (void)AR9485_INTR_READ(Chip, AR9485_INTR_SYNC_ENABLE);
}

/* Programs everything, because every bring-up of the PHY clears it. */
static __inline void
AR9485IntrUnmask(void *Chip, PAR9485_INTR Intr)
{
    unsigned int Mask = AR_IMR_RXMINTR | AR_IMR_RXINTM | AR_IMR_TXOK | AR_IMR_TXERR;

    if (!Intr->Ar9002)
    {
        /* The high priority queue has no mitigation */
        Mask |= AR_IMR_RXERR | AR_IMR_RXOK_HP;
        AR9485_INTR_WRITE(Chip, AR_RIMT, AR9485_RIMT_AR9300);
    }

    AR9485_INTR_WRITE(Chip, AR_IMR_S0, AR9485_INTR_TX_QUEUES << AR_IMR_S0_QCU_TXOK_S);
    AR9485_INTR_WRITE(Chip, AR_IMR_S1, AR9485_INTR_TX_QUEUES << AR_IMR_S1_QCU_TXERR_S);
    AR9485_INTR_WRITE(Chip, AR_IMR_S2, 0);
    AR9485_INTR_WRITE(Chip, AR_IMR, Mask);

    if (Intr->Msi)
    {
        AR9485_INTR_WRITE(Chip, AR_INTCFG, AR_INTCFG_MSI_RXINTM | AR_INTCFG_MSI_RXMINTR);
    }

    Intr->Unmasked = 1;

    AR9485_INTR_WRITE(Chip, AR_IER, AR_IER_ENABLE);
    AR9485_INTR_WRITE(Chip, AR9485_INTR_ASYNC_ENABLE, AR_INTR_MAC_IRQ);
    AR9485_INTR_WRITE(Chip, AR9485_INTR_ASYNC_MASK, AR_INTR_MAC_IRQ);
    AR9485_INTR_WRITE(Chip, AR9485_INTR_SYNC_ENABLE, AR_INTR_SYNC_DEFAULT);
    AR9485_INTR_WRITE(Chip, AR9485_INTR_SYNC_MASK, AR_INTR_SYNC_DEFAULT);

    if (Intr->Msi)
    {
        unsigned int Register = Intr->Ar9002 ? AR9485_PCIE_MSI_AR9002 : AR9485_PCIE_MSI_AR9300;
        unsigned int Priorities = AR_INTR_PRIO_TX | AR_INTR_PRIO_RXLP | AR_INTR_PRIO_RXHP;
        unsigned int Value, Try;

        AR9485_INTR_WRITE(Chip, AR9485_INTR_PRIO_ASYNC_ENABLE, Priorities);
        AR9485_INTR_WRITE(Chip, AR9485_INTR_PRIO_ASYNC_MASK, Priorities);

        Value = AR9485_INTR_READ(Chip, Register) | AR_PCIE_MSI_HW_DBI_WR_EN | AR_PCIE_MSI_ENABLE;
        Value &= AR_PCIE_MSI_HW_INT_PENDING_ADDR_MSI_64;

        /* The write does not always take */
        for (Try = 0; Try < 200; Try++)
        {
            AR9485_INTR_WRITE(Chip, Register, Value);
            if (AR9485_INTR_READ(Chip, Register) & AR_PCIE_MSI_ENABLE)
                break;
        }
    }
}

/*
 * The service routine.  Returns nonzero if the interrupt was the chip's; it is
 * then acknowledged and masked, and the worker has to run.
 */
static __inline int
AR9485IntrService(void *Chip, PAR9485_INTR Intr)
{
    unsigned int Async, Sync, Isr = 0;

    /* Masked, or in the middle of a reset: another device on the line */
    if (!Intr->Unmasked)
    {
        Intr->NotOurs++;
        return 0;
    }

    Async = AR9485_INTR_READ(Chip, AR9485_INTR_ASYNC_CAUSE);
    Sync = AR9485_INTR_READ(Chip, AR9485_INTR_SYNC_CAUSE);

    /* All ones: the device is gone */
    if (Async == AR_INTR_SPURIOUS || Sync == AR_INTR_SPURIOUS)
    {
        Intr->NotOurs++;
        return 0;
    }

    Sync &= AR_INTR_SYNC_DEFAULT;
    Async &= AR_INTR_MAC_IRQ;

    if (Async == 0 && Sync == 0)
    {
        Intr->NotOurs++;
        return 0;
    }

    /* The registers of the MAC answer only while it is awake */
    if (Async != 0 &&
        (AR9485_INTR_READ(Chip, AR9485_RTC_STATUS) & AR9485_RTC_STATUS_MASK) == AR_RTC_STATUS_ON)
    {
        if (!Intr->Ar9002)
        {
            /* Reading this one clears the primary and secondary registers */
            Isr = AR9485_INTR_READ(Chip, AR_ISR_RAC);
        }
        else
        {
            /* The primary causes follow the secondary ones: clear those first */
            Isr = AR9485_INTR_READ(Chip, AR_ISR);
            if (Isr & AR9485_INTR_TX_CAUSES)
            {
                AR9485_INTR_WRITE(Chip, AR_ISR_S0, AR9485_INTR_READ(Chip, AR_ISR_S0));
                AR9485_INTR_WRITE(Chip, AR_ISR_S1, AR9485_INTR_READ(Chip, AR_ISR_S1));
            }
            AR9485_INTR_WRITE(Chip, AR_ISR, Isr);
            (void)AR9485_INTR_READ(Chip, AR_ISR);
        }
    }

    if (Sync != 0)
    {
        if (Sync & AR_INTR_SYNC_RADM_CPL_TIMEOUT)
        {
            AR9485_INTR_WRITE(Chip, AR_RC, AR_RC_HOSTIF);
            AR9485_INTR_WRITE(Chip, AR_RC, 0);
        }
        AR9485_INTR_WRITE(Chip, AR9485_INTR_SYNC_CAUSE, Sync);
        (void)AR9485_INTR_READ(Chip, AR9485_INTR_SYNC_CAUSE);
        Intr->SyncInterrupts++;
    }

    Intr->Interrupts++;
    if (Isr & AR9485_INTR_RX_CAUSES)
        Intr->RxInterrupts++;
    if (Isr & AR9485_INTR_TX_CAUSES)
        Intr->TxInterrupts++;

    AR9485IntrMask(Chip, Intr);
    return 1;
}

#endif /* AR9485_INTR_READ */
