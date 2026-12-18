/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     The periodic ("long") noise-floor calibration of the AR9300
 *              family: the NF half of ar9003_hw_calibrate().
 *
 *              Ported from Linux drivers/net/wireless/ath/ath9k/calib.c
 *              (ath9k_hw_getnf, ath9k_hw_loadnf, ath9k_hw_start_nfcal) and
 *              ar9003_phy.c (ar9003_hw_do_getnf, ar9003_hw_set_nf_limits).
 *              The history lives in the miniport (../nfcal.h says why).
 *
 *              Still not ported, and why: the periodic RX I/Q and
 *              temperature-compensation entries of ar9003_hw_calibrate()'s
 *              cal list (the AR9485 runs its TX I/Q cal inside the AGC
 *              calibration at every bring-up, hw_calib_tx.c).  ANI is in
 *              hw_ani.c.
 */

#include "hw_min.h"
#include "ar9003_phy.h"

#define NDEBUG
#include <debug.h>

C_ASSERT(sizeof(((struct ath_hw *)0)->nf_regs) ==
         AR9485_NF_READINGS * sizeof(u32));

/* ar9003_phy.c ar9003_hw_do_getnf(). */
#define AR_PHY_CH_MINCCA_PWR        0x1FF00000
#define AR_PHY_CH_MINCCA_PWR_S      20
#define AR_PHY_CH_EXT_MINCCA_PWR    0x01FF0000
#define AR_PHY_CH_EXT_MINCCA_PWR_S  16

/* The register value loaded after the median, so the next measurement
 * starts uncapped (calib.c ath9k_hw_loadnf). */
#define AR9485_NF_UNCAPPED          (-50)

/* ath9k_hw_loadnf() waits up to the longest frame, 22.2 ms, for the load. */
#define AR9485_NF_LOAD_POLLS        22200

static s16 sign_extend9(u32 v)
{
    return (s16)((v & 0x100) ? (s32)v - 0x200 : (s32)v);
}

/* ar9003_phy.c ar9003_hw_set_nf_limits(): the AR9485 has no arm of its
 * own there and takes the AR9300 values.  Called from every AR9300-family
 * bring-up, because ar9485_hw_start() re-attaches the context. */
void ar9003_hw_set_nf_limits(struct ath_hw *ah)
{
    static const u32 ar9300_cca_regs[AR9485_NF_READINGS] = {
        AR_PHY_CCA_0,
        AR_PHY_CCA_1,
        AR_PHY_CCA_2,
        AR_PHY_EXT_CCA,
        AR_PHY_EXT_CCA_1,
        AR_PHY_EXT_CCA_2,
    };

    ah->nf_2g.max = AR_PHY_CCA_MAX_GOOD_VAL_9300_2GHZ;
    ah->nf_2g.min = AR_PHY_CCA_MIN_GOOD_VAL_9300_2GHZ;
    ah->nf_2g.nominal = AR_PHY_CCA_NOM_VAL_9300_2GHZ;
    RtlCopyMemory(ah->nf_regs, ar9300_cca_regs, sizeof(ah->nf_regs));
}

/* Bit i set for every reading this channel produces (calib.c's
 * `chainmask' plus its HT40 test). */
static u32 ar9485_nf_reading_mask(struct ath_hw *ah)
{
    u32 mask = ah->rxchainmask & 0x7;

    if (IS_CHAN_HT40(ah->curchan))
        mask |= mask << AR9300_MAX_CHAINS;
    return mask;
}

/* ar9003_phy.c ar9003_hw_do_getnf(). */
static void ar9003_hw_do_getnf(struct ath_hw *ah, s16 nfarray[AR9485_NF_READINGS])
{
    int i;

    for (i = 0; i < AR9300_MAX_CHAINS; i++) {
        if (ah->rxchainmask & BIT(i)) {
            nfarray[i] = sign_extend9(MS(REG_READ(ah, ah->nf_regs[i]),
                                         AR_PHY_CH_MINCCA_PWR));

            if (IS_CHAN_HT40(ah->curchan)) {
                u8 ext_idx = AR9300_MAX_CHAINS + i;

                nfarray[ext_idx] =
                    sign_extend9(MS(REG_READ(ah, ah->nf_regs[ext_idx]),
                                    AR_PHY_CH_EXT_MINCCA_PWR));
            }
        }
    }
}

/* calib.c ath9k_hw_loadnf() with ah->caldata set: load each reading's
 * history value, wait for the baseband to take it, then put the uncapped
 * value back as the start of the next measurement. */
static int ar9485_hw_loadnf(struct ath_hw *ah, PAR9485_NFCAL cal)
{
    u32 mask = ar9485_nf_reading_mask(ah);
    u32 bb_agc_ctl = REG_READ(ah, AR_PHY_AGC_CONTROL(ah));
    unsigned i, j;

    for (i = 0; i < AR9485_NF_READINGS; i++) {
        if (mask & (1u << i))
            REG_RMW(ah, ah->nf_regs[i],
                    (((u32)cal->Hist[i].Priv << 1) & 0x1ff), 0x1ff);
    }

    /* Stop NF cal if ongoing to ensure NF load completes immediately
     * (or after end rx/tx frame if ongoing). */
    if (bb_agc_ctl & AR_PHY_AGC_CONTROL_NF)
        REG_CLR_BIT(ah, AR_PHY_AGC_CONTROL(ah), AR_PHY_AGC_CONTROL_NF);

    /* Load the software filtered NF value into the baseband's internal
     * minCCApwr. */
    REG_CLR_BIT(ah, AR_PHY_AGC_CONTROL(ah), AR_PHY_AGC_CONTROL_ENABLE_NF);
    REG_CLR_BIT(ah, AR_PHY_AGC_CONTROL(ah), AR_PHY_AGC_CONTROL_NO_UPDATE_NF);
    REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah), AR_PHY_AGC_CONTROL_NF);

    for (j = 0; j < AR9485_NF_LOAD_POLLS; j++) {
        if ((REG_READ(ah, AR_PHY_AGC_CONTROL(ah)) &
             AR_PHY_AGC_CONTROL_NF) == 0)
            break;
        udelay(10);
    }

    /* Restart NF so it can continue. */
    if (bb_agc_ctl & AR_PHY_AGC_CONTROL_NF) {
        if (bb_agc_ctl & AR_PHY_AGC_CONTROL_ENABLE_NF)
            REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah),
                        AR_PHY_AGC_CONTROL_ENABLE_NF);
        if (bb_agc_ctl & AR_PHY_AGC_CONTROL_NO_UPDATE_NF)
            REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah),
                        AR_PHY_AGC_CONTROL_NO_UPDATE_NF);
        REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah), AR_PHY_AGC_CONTROL_NF);
    }

    /* Timed out, probably behind an in-progress frame.  Upstream returns
     * here rather than load -50 over a load still in flight, which can
     * leave the receiver deaf.  Its caller then queues a chip reset
     * (ath_ani_calibrate, RESET_TYPE_CALIBRATION); this miniport has no
     * reset that keeps the association, so the caller counts it and the
     * next interval loads again. */
    if (j == AR9485_NF_LOAD_POLLS) {
        DPRINT1("AR9485: timeout while waiting for nf to load: "
                "AR_PHY_AGC_CONTROL=0x%x\n",
                REG_READ(ah, AR_PHY_AGC_CONTROL(ah)));
        return -1;
    }

    for (i = 0; i < AR9485_NF_READINGS; i++) {
        if (mask & (1u << i))
            REG_RMW(ah, ah->nf_regs[i],
                    (((u32)AR9485_NF_UNCAPPED << 1) & 0x1ff), 0x1ff);
    }

    return 0;
}

/* calib.c ath9k_hw_start_nfcal(). */
static void ar9485_hw_start_nfcal(struct ath_hw *ah, bool update)
{
    REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah), AR_PHY_AGC_CONTROL_ENABLE_NF);

    if (update)
        REG_CLR_BIT(ah, AR_PHY_AGC_CONTROL(ah),
                    AR_PHY_AGC_CONTROL_NO_UPDATE_NF);
    else
        REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah),
                    AR_PHY_AGC_CONTROL_NO_UPDATE_NF);

    REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah), AR_PHY_AGC_CONTROL_NF);
}

/*
 * One long-calibration pass: ar9003_hw_calibrate()'s
 *
 *     if (longcal && ath9k_hw_getnf(ah, chan)) {
 *         ath9k_hw_loadnf(ah, ah->curchan);
 *         ath9k_hw_start_nfcal(ah, false);
 *     }
 *
 * The miniport calls it every AR9485_NF_LONGCAL_MS while associated.
 * Returns false only when the AR9300-family path does not apply.
 */
bool ar9485_hw_nfcal_periodic(_Inout_ void *hwctx, _Inout_ PAR9485_NFCAL cal)
{
    struct ath_hw *ah = (struct ath_hw *)hwctx;
    s16 nfarray[AR9485_NF_READINGS] = { 0 };

    if (!AR_SREV_9300_20_OR_LATER(ah) || ah->curchan == NULL)
        return false;

    cal->Runs++;

    /* ath9k_hw_reset() re-initialises the history when the operating
     * channel changes. */
    if (cal->ChannelMHz != ah->curchan->channel)
        AR9485NfCalInit(cal, ah->curchan->channel, ah->nf_2g.nominal);

    /* ath9k_hw_getnf(): the measurement has to have finished. */
    if (REG_READ(ah, AR_PHY_AGC_CONTROL(ah)) & AR_PHY_AGC_CONTROL_NF) {
        cal->Pending++;
        return true;
    }

    ar9003_hw_do_getnf(ah, nfarray);
    AR9485NfSanitize(nfarray, ah->nf_2g.max, ah->nf_2g.min, ah->nf_2g.nominal);
    cal->LastReading = nfarray[0];
    AR9485NfHistUpdate(cal, nfarray, ar9485_nf_reading_mask(ah), ah->nf_2g.max);

    if (ar9485_hw_loadnf(ah, cal) < 0) {
        cal->LoadTimeouts++;
        return true;
    }
    cal->Loads++;
    cal->LastLoaded = cal->Hist[0].Priv;

    /* Start the next measurement, without letting the baseband adopt it. */
    ar9485_hw_start_nfcal(ah, false);
    return true;
}
