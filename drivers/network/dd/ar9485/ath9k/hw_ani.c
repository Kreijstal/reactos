/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Adaptive noise immunity for the AR9300 family.
 *
 *              Ported from Linux drivers/net/wireless/ath/ath9k/ani.c
 *              (ath9k_hw_ani_monitor and the level machinery under it,
 *              ath9k_ani_reset, ath9k_enable_mib_counters), ar9003_phy.c
 *              (ar9003_hw_ani_control, ar9003_hw_ani_cache_ini_regs) and
 *              ath/hw.c (ath_hw_cycle_counters_update,
 *              ath_hw_get_listen_time).  The levels live in the miniport
 *              (../ani.h says why).
 *
 *              Left out, and why:
 *              - MRC-CCK: ath9k_hw_set_cck_nil() skips it for the AR9485,
 *                and ar9003_hw_ani_control() ignores it on a one-chain part.
 *              - ath9k_hw_update_mibstats(): it only feeds debugfs, and on
 *                this chip AR_ACK_FAIL and friends clear when read, so
 *                reading them here would blind every other reader.
 *              - The AR9002 family (ar5008_hw_ani_control_new): the AR9287
 *                path gets no ANI yet; ar9485_hw_ani_start() says so.
 */

#include "hw_min.h"
#include "ar9003_phy.h"

#define NDEBUG
#include <debug.h>

/* ani.c ofdm_level_table: spur immunity, FIR step, weak-signal detection. */
static const struct {
    u8 spur_immunity_level;
    u8 fir_step_level;
    u8 ofdm_weak_signal_on;
} ofdm_level_table[AR9485_ANI_OFDM_NUM_LEVEL] = {
    {  0,  0,  1  }, /* lvl 0 */
    {  1,  1,  1  }, /* lvl 1 */
    {  2,  2,  1  }, /* lvl 2 */
    {  3,  2,  1  }, /* lvl 3  (default) */
    {  4,  3,  1  }, /* lvl 4 */
    {  5,  4,  1  }, /* lvl 5 */
    {  6,  5,  1  }, /* lvl 6 */
    {  7,  6,  1  }, /* lvl 7 */
    {  7,  7,  1  }, /* lvl 8 */
    {  7,  8,  0  }  /* lvl 9 */
};

/* ani.c cck_level_table: FIR step (MRC-CCK not used on the AR9485). */
static const u8 cck_fir_step_table[AR9485_ANI_CCK_NUM_LEVEL] = {
    0, 1, 2 /* default */, 3, 4, 5, 6, 7, 8
};

/* ani.c ATH9K_ANI_CCK_MAX_LEVEL_LOW_RSSI. */
#define ANI_CCK_MAX_LEVEL_LOW_RSSI  (AR9485_ANI_CCK_NUM_LEVEL - 3)

/* ar9003_phy.c: register values relative to the INI default. */
static const int firstep_table[] =
/* level:  0   1   2   3   4   5   6   7   8  */
    { -4, -2,  0,  2,  4,  6,  8, 10, 12 }; /* lvl 0-8, default 2 */
static const int cycpwrThr1_table[] =
/* level:  0   1   2   3   4   5   6   7  */
    { -6, -4, -2,  0,  2,  4,  6,  8 };     /* lvl 0-7, default 3 */

/* ar9003_phy.c: weak-signal detection switched off. */
#define M1_THRESH_LOW_OFF       127
#define M2_THRESH_LOW_OFF       127
#define M1_THRESH_OFF           127
#define M2_THRESH_OFF           127
#define M2_COUNT_THR_OFF        31
#define M2_COUNT_THR_LOW_OFF    63
#define M1_THRESH_LOW_EXT_OFF   127
#define M2_THRESH_LOW_EXT_OFF   127
#define M1_THRESH_EXT_OFF       127
#define M2_THRESH_EXT_OFF       127

/* ani.h. */
#define ATH9K_SIG_FIRSTEP_SETTING_MIN   0
#define ATH9K_SIG_FIRSTEP_SETTING_MAX   20
#define ATH9K_SIG_SPUR_IMM_SETTING_MIN  0
#define ATH9K_SIG_SPUR_IMM_SETTING_MAX  22

/* hw.c ath9k_hw_set_clockrate(): the MAC clock in MHz, which the cycle
 * counters count. */
#define ATH9K_CLOCK_RATE_2GHZ_OFDM      44

static int clamp_int(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* ar9003_phy.c ar9003_hw_ani_control(ATH9K_ANI_OFDM_WEAK_SIGNAL_DETECTION). */
static void ar9003_ani_set_weak_sig(struct ath_hw *ah, PAR9485_ANI ani, bool on)
{
    const AR9485_ANI_INI *d = &ani->IniDef;

    REG_RMW_FIELD(ah, AR_PHY_SFCORR_LOW, AR_PHY_SFCORR_LOW_M1_THRESH_LOW,
                  on ? d->M1ThreshLow : M1_THRESH_LOW_OFF);
    REG_RMW_FIELD(ah, AR_PHY_SFCORR_LOW, AR_PHY_SFCORR_LOW_M2_THRESH_LOW,
                  on ? d->M2ThreshLow : M2_THRESH_LOW_OFF);
    REG_RMW_FIELD(ah, AR_PHY_SFCORR, AR_PHY_SFCORR_M1_THRESH,
                  on ? d->M1Thresh : M1_THRESH_OFF);
    REG_RMW_FIELD(ah, AR_PHY_SFCORR, AR_PHY_SFCORR_M2_THRESH,
                  on ? d->M2Thresh : M2_THRESH_OFF);
    REG_RMW_FIELD(ah, AR_PHY_SFCORR, AR_PHY_SFCORR_M2COUNT_THR,
                  on ? d->M2CountThr : M2_COUNT_THR_OFF);
    REG_RMW_FIELD(ah, AR_PHY_SFCORR_LOW, AR_PHY_SFCORR_LOW_M2COUNT_THR_LOW,
                  on ? d->M2CountThrLow : M2_COUNT_THR_LOW_OFF);
    REG_RMW_FIELD(ah, AR_PHY_SFCORR_EXT, AR_PHY_SFCORR_EXT_M1_THRESH_LOW,
                  on ? d->M1ThreshLowExt : M1_THRESH_LOW_EXT_OFF);
    REG_RMW_FIELD(ah, AR_PHY_SFCORR_EXT, AR_PHY_SFCORR_EXT_M2_THRESH_LOW,
                  on ? d->M2ThreshLowExt : M2_THRESH_LOW_EXT_OFF);
    REG_RMW_FIELD(ah, AR_PHY_SFCORR_EXT, AR_PHY_SFCORR_EXT_M1_THRESH,
                  on ? d->M1ThreshExt : M1_THRESH_EXT_OFF);
    REG_RMW_FIELD(ah, AR_PHY_SFCORR_EXT, AR_PHY_SFCORR_EXT_M2_THRESH,
                  on ? d->M2ThreshExt : M2_THRESH_EXT_OFF);

    if (on)
        REG_SET_BIT(ah, AR_PHY_SFCORR_LOW, AR_PHY_SFCORR_LOW_USE_SELF_CORR_LOW);
    else
        REG_CLR_BIT(ah, AR_PHY_SFCORR_LOW, AR_PHY_SFCORR_LOW_USE_SELF_CORR_LOW);

    ani->WeakSig = on ? 1 : 0;
}

/* ar9003_phy.c ar9003_hw_ani_control(ATH9K_ANI_FIRSTEP_LEVEL). */
static void ar9003_ani_set_firstep(struct ath_hw *ah, PAR9485_ANI ani, u32 level)
{
    int value, value2;

    if (level >= ARRAY_SIZE(firstep_table))
        return;

    value = clamp_int(firstep_table[level] -
                      firstep_table[AR9485_ANI_FIRSTEP_LVL] +
                      ani->IniDef.Firstep,
                      ATH9K_SIG_FIRSTEP_SETTING_MIN,
                      ATH9K_SIG_FIRSTEP_SETTING_MAX);
    REG_RMW_FIELD(ah, AR_PHY_FIND_SIG, AR_PHY_FIND_SIG_FIRSTEP, value);

    value2 = clamp_int(firstep_table[level] -
                       firstep_table[AR9485_ANI_FIRSTEP_LVL] +
                       ani->IniDef.FirstepLow,
                       ATH9K_SIG_FIRSTEP_SETTING_MIN,
                       ATH9K_SIG_FIRSTEP_SETTING_MAX);
    REG_RMW_FIELD(ah, AR_PHY_FIND_SIG_LOW, AR_PHY_FIND_SIG_LOW_FIRSTEP_LOW,
                  value2);

    ani->FirstepLevel = (u8)level;
}

/* ar9003_phy.c ar9003_hw_ani_control(ATH9K_ANI_SPUR_IMMUNITY_LEVEL). */
static void ar9003_ani_set_spur(struct ath_hw *ah, PAR9485_ANI ani, u32 level)
{
    int value, value2;

    if (level >= ARRAY_SIZE(cycpwrThr1_table))
        return;

    value = clamp_int(cycpwrThr1_table[level] -
                      cycpwrThr1_table[AR9485_ANI_SPUR_IMMUNE_LVL] +
                      ani->IniDef.CycPwrThr1,
                      ATH9K_SIG_SPUR_IMM_SETTING_MIN,
                      ATH9K_SIG_SPUR_IMM_SETTING_MAX);
    REG_RMW_FIELD(ah, AR_PHY_TIMING5, AR_PHY_TIMING5_CYCPWR_THR1, value);

    value2 = clamp_int(cycpwrThr1_table[level] -
                       cycpwrThr1_table[AR9485_ANI_SPUR_IMMUNE_LVL] +
                       ani->IniDef.CycPwrThr1Ext,
                       ATH9K_SIG_SPUR_IMM_SETTING_MIN,
                       ATH9K_SIG_SPUR_IMM_SETTING_MAX);
    REG_RMW_FIELD(ah, AR_PHY_EXT_CCA, AR_PHY_EXT_CYCPWR_THR1, value2);

    ani->SpurLevel = (u8)level;
}

/* ar9003_phy.c ar9003_hw_ani_cache_ini_regs(): what the initvals wrote,
 * and the levels those values stand for. */
static void ar9003_hw_ani_cache_ini_regs(struct ath_hw *ah, PAR9485_ANI ani)
{
    AR9485_ANI_INI *d = &ani->IniDef;
    u32 val;

    val = REG_READ(ah, AR_PHY_SFCORR);
    d->M1Thresh = MS(val, AR_PHY_SFCORR_M1_THRESH);
    d->M2Thresh = MS(val, AR_PHY_SFCORR_M2_THRESH);
    d->M2CountThr = MS(val, AR_PHY_SFCORR_M2COUNT_THR);

    val = REG_READ(ah, AR_PHY_SFCORR_LOW);
    d->M1ThreshLow = MS(val, AR_PHY_SFCORR_LOW_M1_THRESH_LOW);
    d->M2ThreshLow = MS(val, AR_PHY_SFCORR_LOW_M2_THRESH_LOW);
    d->M2CountThrLow = MS(val, AR_PHY_SFCORR_LOW_M2COUNT_THR_LOW);

    val = REG_READ(ah, AR_PHY_SFCORR_EXT);
    d->M1ThreshExt = MS(val, AR_PHY_SFCORR_EXT_M1_THRESH);
    d->M2ThreshExt = MS(val, AR_PHY_SFCORR_EXT_M2_THRESH);
    d->M1ThreshLowExt = MS(val, AR_PHY_SFCORR_EXT_M1_THRESH_LOW);
    d->M2ThreshLowExt = MS(val, AR_PHY_SFCORR_EXT_M2_THRESH_LOW);

    d->Firstep = REG_READ_FIELD(ah, AR_PHY_FIND_SIG, AR_PHY_FIND_SIG_FIRSTEP);
    d->FirstepLow = REG_READ_FIELD(ah, AR_PHY_FIND_SIG_LOW,
                                   AR_PHY_FIND_SIG_LOW_FIRSTEP_LOW);
    d->CycPwrThr1 = REG_READ_FIELD(ah, AR_PHY_TIMING5,
                                   AR_PHY_TIMING5_CYCPWR_THR1);
    d->CycPwrThr1Ext = REG_READ_FIELD(ah, AR_PHY_EXT_CCA,
                                      AR_PHY_EXT_CYCPWR_THR1);

    /* These levels just got reset to defaults by the INI. */
    ani->SpurLevel = AR9485_ANI_SPUR_IMMUNE_LVL;
    ani->FirstepLevel = AR9485_ANI_FIRSTEP_LVL;
    ani->WeakSig = 1;
}

/* ani.c ath9k_hw_set_ofdm_nil(), station mode, AR9300 family. */
static void ath9k_hw_set_ofdm_nil(struct ath_hw *ah, PAR9485_ANI ani, u8 level)
{
    u8 ofdm_fs, cck_fs;
    bool weak_sig;

    ani->OfdmLevel = level;
    ofdm_fs = ofdm_level_table[ani->OfdmLevel].fir_step_level;
    cck_fs = cck_fir_step_table[ani->CckLevel];

    if (ani->SpurLevel != ofdm_level_table[ani->OfdmLevel].spur_immunity_level)
        ar9003_ani_set_spur(ah, ani,
                            ofdm_level_table[ani->OfdmLevel].spur_immunity_level);

    if (ani->FirstepLevel != ofdm_fs && ofdm_fs >= cck_fs)
        ar9003_ani_set_firstep(ah, ani, ofdm_fs);

    /* A station near its AP keeps weak-signal detection: only with a
     * strong beacon is it worth trading sensitivity for immunity. */
    weak_sig = ofdm_level_table[ani->OfdmLevel].ofdm_weak_signal_on;
    if (ani->BeaconRssi <= AR9485_ANI_RSSI_THR_HIGH)
        weak_sig = true;

    if (ani->WeakSig != (u8)weak_sig)
        ar9003_ani_set_weak_sig(ah, ani, weak_sig);

    if (ani->OfdmLevel >= AR9485_ANI_OFDM_DEF_LEVEL) {
        ani->OfdmTrigHigh = AR9485_ANI_OFDM_TRIG_HIGH;
        ani->OfdmTrigLow = AR9485_ANI_OFDM_TRIG_LOW_ABOVE_INI;
    } else {
        ani->OfdmTrigHigh = AR9485_ANI_OFDM_TRIG_HIGH_BELOW_INI;
        ani->OfdmTrigLow = AR9485_ANI_OFDM_TRIG_LOW;
    }
}

/* ani.c ath9k_hw_set_cck_nil(), station mode, AR9485 (no MRC-CCK). */
static void ath9k_hw_set_cck_nil(struct ath_hw *ah, PAR9485_ANI ani, u8 level)
{
    u8 ofdm_fs, cck_fs;

    if (ani->BeaconRssi <= AR9485_ANI_RSSI_THR_LOW &&
        level > ANI_CCK_MAX_LEVEL_LOW_RSSI)
        level = ANI_CCK_MAX_LEVEL_LOW_RSSI;

    ani->CckLevel = level;
    ofdm_fs = ofdm_level_table[ani->OfdmLevel].fir_step_level;
    cck_fs = cck_fir_step_table[ani->CckLevel];

    if (ani->FirstepLevel != cck_fs && cck_fs >= ofdm_fs)
        ar9003_ani_set_firstep(ah, ani, cck_fs);
}

/* ani.c ath9k_hw_ani_lower_immunity(): one of the two per turn. */
static void ath9k_hw_ani_lower_immunity(struct ath_hw *ah, PAR9485_ANI ani)
{
    if (ani->OfdmLevel > 0 && (ani->OfdmsTurn || ani->CckLevel == 0)) {
        ath9k_hw_set_ofdm_nil(ah, ani, ani->OfdmLevel - 1);
        return;
    }

    if (ani->CckLevel > 0)
        ath9k_hw_set_cck_nil(ah, ani, ani->CckLevel - 1);
}

/*
 * ani.c ath9k_ani_restart().  The PHY error counters are zeroed here and,
 * unlike upstream, after every read too (ath9k_hw_ani_read_counters below):
 * upstream reads them as running totals since the restart, which is only
 * right if a read leaves them alone, and on this chip several MIB counters
 * have been seen to clear when read (AR_ACK_FAIL, AR_TFCNT).  Read-and-zero
 * gives the same totals either way.
 */
static void ath9k_ani_restart(struct ath_hw *ah, PAR9485_ANI ani)
{
    ani->ListenTime = 0;

    REG_WRITE(ah, AR_PHY_ERR_1, 0);
    REG_WRITE(ah, AR_PHY_ERR_2, 0);
    REG_WRITE(ah, AR_PHY_ERR_MASK_1, AR_PHY_ERR_OFDM_TIMING);
    REG_WRITE(ah, AR_PHY_ERR_MASK_2, AR_PHY_ERR_CCK_TIMING);

    ani->OfdmPhyErrCount = 0;
    ani->CckPhyErrCount = 0;
}

/*
 * ath/hw.c ath_hw_cycle_counters_update() + ath_hw_get_listen_time(), and
 * the PHY error counters taken in the same freeze: how many ms the
 * receiver spent listening (neither receiving a frame nor sending one)
 * since the last read, or <= 0.
 */
static int ar9485_ani_read_cycles(struct ath_hw *ah, u32 *phy1, u32 *phy2)
{
    u32 cycles, rx, tx, clockrate;

    REG_WRITE(ah, AR_MIBC, AR_MIBC_FMC);

    cycles = REG_READ(ah, AR_CCCNT);
    (void)REG_READ(ah, AR_RCCNT);
    rx = REG_READ(ah, AR_RFCNT);
    tx = REG_READ(ah, AR_TFCNT);
    *phy1 = REG_READ(ah, AR_PHY_ERR_1);
    *phy2 = REG_READ(ah, AR_PHY_ERR_2);

    REG_WRITE(ah, AR_CCCNT, 0);
    REG_WRITE(ah, AR_RFCNT, 0);
    REG_WRITE(ah, AR_RCCNT, 0);
    REG_WRITE(ah, AR_TFCNT, 0);
    REG_WRITE(ah, AR_PHY_ERR_1, 0);
    REG_WRITE(ah, AR_PHY_ERR_2, 0);

    REG_WRITE(ah, AR_MIBC, 0);

    clockrate = ATH9K_CLOCK_RATE_2GHZ_OFDM;
    if (IS_CHAN_HT40(ah->curchan))
        clockrate *= 2;

    return (int)((s32)(cycles - rx - tx) / (s32)(clockrate * 1000));
}

/* ani.c ath9k_hw_ani_read_counters(). */
static bool ath9k_hw_ani_read_counters(struct ath_hw *ah, PAR9485_ANI ani)
{
    u32 phy1, phy2;
    int listen = ar9485_ani_read_cycles(ah, &phy1, &phy2);

    if (listen <= 0) {
        ani->ListenNegative++;
        ath9k_ani_restart(ah, ani);
        return false;
    }

    ani->ListenTime += listen;
    ani->OfdmPhyErrCount += phy1;
    ani->CckPhyErrCount += phy2;
    ani->OfdmErrs += phy1;
    ani->CckErrs += phy2;
    return true;
}

/* ani.c ath9k_enable_mib_counters(), without the mibstats read. */
static void ath9k_enable_mib_counters(struct ath_hw *ah)
{
    REG_WRITE(ah, AR_FILT_OFDM, 0);
    REG_WRITE(ah, AR_FILT_CCK, 0);
    REG_WRITE(ah, AR_MIBC,
              ~(AR_MIBC_COW | AR_MIBC_FMC | AR_MIBC_CMC | AR_MIBC_MCS) & 0x0f);
    REG_WRITE(ah, AR_PHY_ERR_MASK_1, AR_PHY_ERR_OFDM_TIMING);
    REG_WRITE(ah, AR_PHY_ERR_MASK_2, AR_PHY_ERR_CCK_TIMING);
}

/*
 * ath9k_hw_reset() + ath9k_hw_startpcureceive(ah, false) for a station
 * that just joined: cache what the bring-up's initvals left in the
 * detector registers, start the MIB counters and put back the immunity
 * the levels call for (never below the INI default, ath9k_ani_reset).
 * Call once after every bring-up the link will run on.  Returns false
 * where there is no ANI (the AR9002 family).
 */
bool ar9485_hw_ani_start(_Inout_ void *hwctx, _Inout_ PAR9485_ANI ani)
{
    struct ath_hw *ah = (struct ath_hw *)hwctx;

    ani->Started = 0;
    if (!AR_SREV_9300_20_OR_LATER(ah) || ah->curchan == NULL)
        return false;

    if (!ani->Initialized)
        AR9485AniInit(ani);

    ar9003_hw_ani_cache_ini_regs(ah, ani);
    ath9k_enable_mib_counters(ah);

    ath9k_hw_set_ofdm_nil(ah, ani,
                          max_t(u8, AR9485_ANI_OFDM_DEF_LEVEL, ani->OfdmLevel));
    ath9k_hw_set_cck_nil(ah, ani,
                         max_t(u8, AR9485_ANI_CCK_DEF_LEVEL, ani->CckLevel));
    ath9k_ani_restart(ah, ani);

    /* Throw away whatever the cycle counters gathered before now. */
    {
        u32 phy1, phy2;
        (void)ar9485_ani_read_cycles(ah, &phy1, &phy2);
    }

    ani->Started = 1;
    return true;
}

/*
 * ani.c ath9k_hw_ani_monitor(): once per AR9485_ANI_POLL_MS while
 * associated.  Once more than AR9485_ANI_PERIOD_MS of listening has
 * gathered, raise the OFDM or CCK immunity if its error rate is over the
 * high trigger, lower one of them if both are under the low one.
 */
void ar9485_hw_ani_monitor(_Inout_ void *hwctx, _Inout_ PAR9485_ANI ani)
{
    struct ath_hw *ah = (struct ath_hw *)hwctx;
    u32 ofdmPhyErrRate, cckPhyErrRate;

    if (!ani->Started)
        return;

    ani->Polls++;
    if (!ath9k_hw_ani_read_counters(ah, ani))
        return;

    ofdmPhyErrRate = ani->OfdmPhyErrCount * 1000 / ani->ListenTime;
    cckPhyErrRate = ani->CckPhyErrCount * 1000 / ani->ListenTime;

    if (ani->ListenTime > AR9485_ANI_PERIOD_MS) {
        ani->LastOfdmRate = ofdmPhyErrRate;
        ani->LastCckRate = cckPhyErrRate;

        if (cckPhyErrRate < ani->CckTrigLow &&
            ofdmPhyErrRate < ani->OfdmTrigLow) {
            u8 Ofdm = ani->OfdmLevel, Cck = ani->CckLevel;

            ath9k_hw_ani_lower_immunity(ah, ani);
            if (ani->OfdmLevel != Ofdm || ani->CckLevel != Cck)
                ani->Lowers++;
            ani->OfdmsTurn = !ani->OfdmsTurn;
        } else if (ofdmPhyErrRate > ani->OfdmTrigHigh) {
            if (ani->OfdmLevel < AR9485_ANI_OFDM_NUM_LEVEL - 1) {
                ath9k_hw_set_ofdm_nil(ah, ani, ani->OfdmLevel + 1);
                ani->OfdmRaises++;
            }
            ani->OfdmsTurn = false;
        } else if (cckPhyErrRate > ani->CckTrigHigh) {
            if (ani->CckLevel < AR9485_ANI_CCK_NUM_LEVEL - 1) {
                u8 Cck = ani->CckLevel;

                /* A weak beacon caps the CCK level (set_cck_nil). */
                ath9k_hw_set_cck_nil(ah, ani, ani->CckLevel + 1);
                if (ani->CckLevel != Cck)
                    ani->CckRaises++;
            }
            ani->OfdmsTurn = true;
        } else {
            return;
        }

        ath9k_ani_restart(ah, ani);
    }
}
