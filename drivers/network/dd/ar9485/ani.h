/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Adaptive noise immunity (ANI) state: ath9k's ar5416AniState
 *              (ani.h), owned by the miniport.
 *
 * The baseband decides that a frame is starting from a handful of detector
 * thresholds (weak-signal correlators, the FIR step, the cyclic-power
 * threshold).  The initvals pick values for a quiet channel.  On a busy or
 * noisy one the detectors fire on noise, every false start is a PHY error,
 * and while the receiver is chasing it a real frame can be missed.  ath9k
 * therefore polls the OFDM and CCK timing-error counters once a second
 * (link.c ath_ani_calibrate -> ani.c ath9k_hw_ani_monitor) and walks an
 * immunity level up while the error rate is high and back down once it is
 * low.  This driver had none of it (#338).
 *
 * Upstream keeps the levels in ah->ani, which outlives ath9k_hw_reset().
 * ar9485_hw_start() zeroes the whole struct ath_hw on every bring-up
 * (hw_reset.c), so the levels live in the adapter instead and are handed to
 * ar9485_hw_ani_start() and ar9485_hw_ani_monitor() (ath9k/hw_ani.c).
 *
 * No NDIS or kernel dependency: tool/host/ath9k/ar9287test.c runs it.
 */

#ifndef _AR9485_ANI_H_
#define _AR9485_ANI_H_

/* ani.h: errors per second. */
#define AR9485_ANI_OFDM_TRIG_HIGH           3500
#define AR9485_ANI_OFDM_TRIG_HIGH_BELOW_INI 1000
#define AR9485_ANI_OFDM_TRIG_LOW            400
#define AR9485_ANI_OFDM_TRIG_LOW_ABOVE_INI  900
#define AR9485_ANI_CCK_TRIG_HIGH            600
#define AR9485_ANI_CCK_TRIG_LOW             300

/* ani.h: the beacon RSSI (dB over the noise floor) below which weak-signal
 * detection is never switched off, and below which the CCK level stays
 * clear of its top two steps. */
#define AR9485_ANI_RSSI_THR_HIGH            40
#define AR9485_ANI_RSSI_THR_LOW             7

/* ani.h ATH9K_ANI_PERIOD: listen time (ms) before the rates are judged;
 * ATH9K_ANI_POLLINTERVAL: how often they are read. */
#define AR9485_ANI_PERIOD_MS                300
#define AR9485_ANI_POLL_MS                  1000

/* ani.c: the level tables' sizes and defaults (the INI settings). */
#define AR9485_ANI_OFDM_NUM_LEVEL           10
#define AR9485_ANI_OFDM_DEF_LEVEL           3
#define AR9485_ANI_CCK_NUM_LEVEL            9
#define AR9485_ANI_CCK_DEF_LEVEL            2
#define AR9485_ANI_SPUR_IMMUNE_LVL          3
#define AR9485_ANI_FIRSTEP_LVL              2

/* common.h ATH_RSSI_*: the beacon-RSSI low-pass filter. */
#define AR9485_ANI_RSSI_DUMMY               127
#define AR9485_ANI_RSSI_LPF_LEN             10
#define AR9485_ANI_RSSI_LPF_THRESHOLD       (-20)
#define AR9485_ANI_RSSI_EP_MULTIPLIER       (1 << 7)

/* ani.h struct ath9k_ani_default: the detector fields as the initvals
 * left them, read back after each bring-up. */
typedef struct _AR9485_ANI_INI
{
    unsigned short M1ThreshLow, M2ThreshLow, M1Thresh, M2Thresh;
    unsigned short M2CountThr, M2CountThrLow;
    unsigned short M1ThreshLowExt, M2ThreshLowExt, M1ThreshExt, M2ThreshExt;
    unsigned short Firstep, FirstepLow, CycPwrThr1, CycPwrThr1Ext;
} AR9485_ANI_INI;

typedef struct _AR9485_ANI
{
    /* The immunity levels (ar5416AniState): kept across bring-ups. */
    unsigned char  OfdmLevel;
    unsigned char  CckLevel;
    unsigned char  OfdmsTurn;
    unsigned char  Initialized;

    /* What the detector registers hold now; the initvals reset them to
     * the defaults at every bring-up (ar9003_hw_ani_cache_ini_regs). */
    unsigned char  SpurLevel;
    unsigned char  FirstepLevel;
    unsigned char  WeakSig;
    unsigned char  Started;     /* IniDef is this bring-up's */
    AR9485_ANI_INI IniDef;

    /* ah->config.*_trig_*: the OFDM pair moves with the OFDM level. */
    unsigned int   OfdmTrigHigh, OfdmTrigLow;
    unsigned int   CckTrigHigh, CckTrigLow;

    /* The current measurement period. */
    unsigned int   ListenTime;  /* ms */
    unsigned int   OfdmPhyErrCount;
    unsigned int   CckPhyErrCount;

    /* common->last_rssi, in EP units; BeaconRssi = ah->stats.avgbrssi. */
    int            LastRssi;
    int            BeaconRssi;

    /* Cumulative, for IOCTL_AR9485LAB_LINK_STATUS. */
    unsigned int   Polls;
    unsigned int   ListenNegative;  /* ast_ani_lneg_or_lzero */
    unsigned int   OfdmRaises;
    unsigned int   CckRaises;
    unsigned int   Lowers;
    unsigned int   OfdmErrs;        /* ast_ani_ofdmerrs */
    unsigned int   CckErrs;         /* ast_ani_cckerrs */
    unsigned int   LastOfdmRate;    /* errors/s at the last judgement */
    unsigned int   LastCckRate;
} AR9485_ANI, *PAR9485_ANI;

/* ani.c ath9k_hw_ani_init() for the AR9300 family: the INI levels and the
 * AR9300 trigger rates.  Once per adapter; the levels then carry over
 * from link to link the way ah->ani carries over resets. */
static __inline void
AR9485AniInit(PAR9485_ANI Ani)
{
    Ani->OfdmTrigHigh = AR9485_ANI_OFDM_TRIG_HIGH;
    Ani->OfdmTrigLow = AR9485_ANI_OFDM_TRIG_LOW;
    Ani->CckTrigHigh = AR9485_ANI_CCK_TRIG_HIGH;
    Ani->CckTrigLow = AR9485_ANI_CCK_TRIG_LOW;
    Ani->SpurLevel = AR9485_ANI_SPUR_IMMUNE_LVL;
    Ani->FirstepLevel = AR9485_ANI_FIRSTEP_LVL;
    Ani->WeakSig = 1;
    Ani->OfdmsTurn = 1;
    Ani->CckLevel = AR9485_ANI_CCK_DEF_LEVEL;
    Ani->OfdmLevel = AR9485_ANI_OFDM_DEF_LEVEL;
    Ani->LastRssi = AR9485_ANI_RSSI_DUMMY;
    Ani->BeaconRssi = 0;
    Ani->Initialized = 1;
}

/* common.c ath9k_cmn_process_rssi(): fold one of our own BSS's beacons
 * into the averaged beacon RSSI.  Rssi is the descriptor's combined RSSI,
 * dB above the noise floor; the caller skips ATH9K_RSSI_BAD, as upstream
 * returns before this point for it. */
static __inline void
AR9485AniOnBeacon(PAR9485_ANI Ani, int Rssi)
{
    int Last = Rssi;

    if (Rssi >= AR9485_ANI_RSSI_LPF_THRESHOLD)
    {
        int In = Rssi * AR9485_ANI_RSSI_EP_MULTIPLIER;

        Ani->LastRssi = (Ani->LastRssi != AR9485_ANI_RSSI_DUMMY)
            ? (Ani->LastRssi * (AR9485_ANI_RSSI_LPF_LEN - 1) + In) /
                  AR9485_ANI_RSSI_LPF_LEN
            : In;
    }

    if (Ani->LastRssi != AR9485_ANI_RSSI_DUMMY)
        Last = (Ani->LastRssi + AR9485_ANI_RSSI_EP_MULTIPLIER / 2) /
               AR9485_ANI_RSSI_EP_MULTIPLIER;
    Ani->BeaconRssi = (Last < 0) ? 0 : Last;
}

#endif /* _AR9485_ANI_H_ */
