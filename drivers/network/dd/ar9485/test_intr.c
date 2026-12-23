/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Host unit test for the interrupt registers (intr.h).
 *
 * Not built by CMake.  Build and run on the host:
 *     gcc -std=gnu99 -Wall -Wextra -o test_intr test_intr.c && ./test_intr
 *
 * A model of the chip latches causes in AR_ISR and its secondary registers
 * and drives a line, or sends a message on each rising edge.  The property
 * under test: a frame that completes at any point is noticed by the worker
 * without its timer, and nothing else keeps the line asserted.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>

typedef uint32_t u32;

static u32 ChipRead(void *Chip, u32 Offset);
static void ChipWrite(void *Chip, u32 Offset, u32 Value);

#define AR9485_INTR_READ(Chip, Offset)          ChipRead((Chip), (Offset))
#define AR9485_INTR_WRITE(Chip, Offset, Value)  ChipWrite((Chip), (Offset), (Value))
#define BIT(n) (1U << (n))

#include "ath9k/reg.h"
#include "intr.h"

typedef struct
{
    u32 Regs[0x8000 / 4];
    int Ar9002;
    int MsiMode;
    int Gone;
    int Asleep;
    int WasAsserted;
    int Messages;       /* sent and not yet delivered */
    int MsiWritesLost;  /* the next writes to AR_PCIE_MSI that do not take */
    int BadReads;       /* MAC registers read while the MAC was asleep */
} CHIP;

#define REG(Offset) Chip->Regs[(Offset) / 4]

static u32 MsiRegister(CHIP *Chip) { return Chip->Ar9002 ? 0x4094 : 0x40a4; }

/* AR_ISR as the chip shows it: the transmit causes follow the secondary ones */
static u32 Primary(CHIP *Chip)
{
    u32 Isr = REG(AR_ISR);

    if (REG(AR_ISR_S0) & REG(AR_IMR_S0) & AR_ISR_S0_QCU_TXOK)
        Isr |= AR_ISR_TXOK;
    if (REG(AR_ISR_S1) & REG(AR_IMR_S1) & AR_ISR_S1_QCU_TXERR)
        Isr |= AR_ISR_TXERR;
    return Isr;
}

static int MacIrq(CHIP *Chip)
{
    return (REG(AR_IER) & AR_IER_ENABLE) && (Primary(Chip) & REG(AR_IMR));
}

static int Asserted(CHIP *Chip)
{
    u32 Async = MacIrq(Chip) ? AR_INTR_MAC_IRQ : 0;

    return (Async & REG(0x403c) & REG(0x4030)) || (REG(0x4028) & REG(0x402c) & REG(0x4034));
}

static void Update(CHIP *Chip)
{
    int Now = Asserted(Chip);

    if (Now && !Chip->WasAsserted && Chip->MsiMode && !Chip->Gone &&
        (REG(MsiRegister(Chip)) & AR_PCIE_MSI_ENABLE) && REG(0x40d4) && REG(0x40c8))
    {
        Chip->Messages++;
    }

    /* Without MSI enabled the edge stays pending until it is */
    if (!Now || !Chip->MsiMode || (REG(MsiRegister(Chip)) & AR_PCIE_MSI_ENABLE))
        Chip->WasAsserted = Now;
}

static u32 ChipRead(void *Context, u32 Offset)
{
    CHIP *Chip = Context;
    u32 Value;

    if (Chip->Gone)
        return 0xffffffff;
    if (Chip->Asleep && Offset < 0x4000 && Offset != AR_IER)
        Chip->BadReads++;

    switch (Offset)
    {
        case AR_ISR:
            return Primary(Chip);
        case AR_ISR_RAC:
            Value = Primary(Chip);
            if (!Chip->Ar9002)
            {
                REG(AR_ISR) = REG(AR_ISR_S0) = REG(AR_ISR_S1) = 0;
                Update(Chip);
            }
            return Value;
        case 0x4038:
            return MacIrq(Chip) ? AR_INTR_MAC_IRQ : 0;
        case 0x7044:
            return Chip->Asleep ? AR_RTC_STATUS_SLEEP : AR_RTC_STATUS_ON;
        default:
            return REG(Offset);
    }
}

static void ChipWrite(void *Context, u32 Offset, u32 Value)
{
    CHIP *Chip = Context;

    switch (Offset)
    {
        /* Write one to clear */
        case AR_ISR: case AR_ISR_S0: case AR_ISR_S1: case 0x4028:
            REG(Offset) &= ~Value;
            break;
        default:
            if (Offset == MsiRegister(Chip) && Chip->MsiWritesLost > 0)
                Chip->MsiWritesLost--;
            else
                REG(Offset) = Value;
            break;
    }
    Update(Chip);
}

static void FrameReceived(CHIP *Chip) { REG(AR_ISR) |= AR_ISR_RXINTM; Update(Chip); }
static void FrameSent(CHIP *Chip) { REG(AR_ISR_S0) |= 1; Update(Chip); }

/* The kernel: calls the service routine while there is a reason to.  Returns
 * the calls it took, or -1 when the line never went quiet. */
static int Woken;

static int Deliver(CHIP *Chip, AR9485_INTR *Intr)
{
    int Calls = 0;

    while (Chip->MsiMode ? Chip->Messages > 0 : Asserted(Chip))
    {
        if (++Calls > 10)
            return -1;
        if (Chip->MsiMode)
            Chip->Messages--;
        if (AR9485IntrService(Chip, Intr))
            Woken = 1;
    }
    return Calls;
}

static int Failures;

static void Check(const char *Name, int Ok)
{
    printf("  %s  %s\n", Ok ? "PASS" : "FAIL", Name);
    Failures += !Ok;
}

static CHIP Chip0;
static AR9485_INTR Intr0;

static void Reset(int Ar9002, int Msi)
{
    memset(&Chip0, 0, sizeof(Chip0));
    memset(&Intr0, 0, sizeof(Intr0));
    Chip0.Ar9002 = Intr0.Ar9002 = Ar9002;
    Chip0.MsiMode = Intr0.Msi = Msi;
    Woken = 0;
}

static void TestChip(const char *Name, int Ar9002, int Msi)
{
    CHIP *Chip = &Chip0;
    AR9485_INTR *Intr = &Intr0;

    printf("%s\n", Name);

    Reset(Ar9002, Msi);
    FrameReceived(Chip);
    Check("silent before the worker unmasks", Deliver(Chip, Intr) == 0);
    AR9485IntrUnmask(Chip, Intr);
    Check("a frame from before the unmask interrupts", Deliver(Chip, Intr) == 1 && Woken);

    Woken = 0;
    FrameReceived(Chip);
    Check("masked until the worker is done", Deliver(Chip, Intr) == 0);
    AR9485IntrUnmask(Chip, Intr);
    Check("and noticed right after", Deliver(Chip, Intr) == 1 && Woken);

    Woken = 0;
    AR9485IntrUnmask(Chip, Intr);
    Check("quiet without traffic", Deliver(Chip, Intr) == 0 && !Woken);
    FrameSent(Chip);
    Check("a sent frame interrupts once", Deliver(Chip, Intr) == 1 && Woken && Intr->TxInterrupts == 1);
    AR9485IntrUnmask(Chip, Intr);
    Check("its cause is gone", Deliver(Chip, Intr) == 0);

    /* The host interface reports an error */
    Woken = 0;
    REG(0x4028) |= AR_INTR_SYNC_LOCAL_TIMEOUT;
    Update(Chip);
    Check("a bus error interrupts once", Deliver(Chip, Intr) == 1 && Woken && Intr->SyncInterrupts == 1);
    AR9485IntrUnmask(Chip, Intr);
    Check("its cause is gone", Deliver(Chip, Intr) == 0);

    /* Bring-up: masked, registers cleared, unmasked again */
    AR9485IntrMask(Chip, Intr);
    memset(Chip->Regs, 0, sizeof(Chip->Regs));
    Chip->WasAsserted = 0;
    Chip->MsiWritesLost = 3;
    Woken = 0;
    AR9485IntrUnmask(Chip, Intr);
    FrameReceived(Chip);
    Check("works again after a bring-up", Deliver(Chip, Intr) == 1 && Woken);

    /* Another device on the line */
    AR9485IntrUnmask(Chip, Intr);
    Check("another device's interrupt is not ours", !AR9485IntrService(Chip, Intr) && Intr->Unmasked);

    Chip->Asleep = 1;
    REG(AR_ISR) |= AR_ISR_RXINTM;
    AR9485IntrService(Chip, Intr);
    Check("no MAC register is read while it sleeps", Chip->BadReads == 0);
    Chip->Asleep = 0;

    AR9485IntrUnmask(Chip, Intr);
    Chip->Gone = 1;
    Check("a removed device's interrupt is not ours", !AR9485IntrService(Chip, Intr));
}

int main(void)
{
    TestChip("AR9300 family, line", 0, 0);
    TestChip("AR9300 family, message", 0, 1);
    TestChip("AR9002 family, line", 1, 0);
    TestChip("AR9002 family, message", 1, 1);
    printf("%d failures\n", Failures);
    return Failures != 0;
}
