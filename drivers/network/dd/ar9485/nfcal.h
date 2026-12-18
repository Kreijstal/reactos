/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Noise-floor calibration history: ath9k's per-channel
 *              ath9k_nfcal_hist (calib.c), owned by the miniport.
 *
 * The baseband measures the noise floor (the minimum CCA power) when told
 * to, and uses a loaded value as the clear-channel threshold.  At every
 * PHY bring-up ar9485_hw_init_cal() starts one measurement and lets the
 * chip adopt it; nothing measured again afterwards, so on a link that
 * lives for hours the threshold stayed whatever the air was like in the
 * 150 ms the join took.  ath9k re-measures every ATH_LONG_CALINTERVAL
 * (30 s, link.c ath_ani_calibrate -> ar9003_hw_calibrate longcal) and
 * loads the median of the last ATH9K_NF_CAL_HIST_MAX readings rather than
 * the newest one, so a single burst of interference cannot raise it.
 *
 * Upstream keeps this history in ah->caldata, which belongs to the channel
 * context and outlives ath9k_hw_reset().  Here ar9485_hw_start() zeroes
 * the whole struct ath_hw on every bring-up (hw_reset.c), so the history
 * lives in the adapter instead and is handed to ar9485_hw_nfcal_periodic().
 *
 * The functions below are calib.c's ath9k_init_nfcal_hist_buffer(),
 * ath9k_hw_get_nf_hist_mid(), ath9k_hw_nf_sanitize() and
 * ath9k_hw_update_nfcal_hist_buffer().  The one omission is NFCAL_INTF:
 * upstream lets the median exceed the maximum after stuck beacons, which
 * only its beaconing (AP/IBSS) modes report; a station always clamps.
 *
 * No NDIS or kernel dependency: tool/host/ath9k/ar9287test.c runs it.
 */

#ifndef _AR9485_NFCAL_H_
#define _AR9485_NFCAL_H_

/* calib.h NUM_NF_READINGS: three control chains, then three extension. */
#define AR9485_NF_READINGS          6
/* calib.h ATH9K_NF_CAL_HIST_MAX. */
#define AR9485_NF_HIST_MAX          5
/* calib.h AR_PHY_CCA_FILTERWINDOW_LENGTH: how many readings are taken as
 * they are before the median is trusted. */
#define AR9485_NF_FILTER_WINDOW     5
/* ath9k.h ATH_LONG_CALINTERVAL. */
#define AR9485_NF_LONGCAL_MS        30000

typedef struct _AR9485_NF_HIST
{
    short          Buffer[AR9485_NF_HIST_MAX];
    unsigned char  Index;
    unsigned char  Invalid;     /* readings still taken without the median */
    short          Priv;        /* the value loaded into the baseband */
} AR9485_NF_HIST;

typedef struct _AR9485_NFCAL
{
    /* The channel the history describes; 0 = none yet. */
    unsigned int   ChannelMHz;
    AR9485_NF_HIST Hist[AR9485_NF_READINGS];

    /* Cumulative, for IOCTL_AR9485LAB_LINK_STATUS. */
    unsigned int   Runs;        /* periodic passes */
    unsigned int   Pending;     /* passes that found the measurement running */
    unsigned int   Loads;       /* medians loaded into the baseband */
    unsigned int   LoadTimeouts;
    short          LastReading; /* chain 0, after sanitising */
    short          LastLoaded;  /* chain 0 */
} AR9485_NFCAL, *PAR9485_NFCAL;

/* calib.c ath9k_init_nfcal_hist_buffer(): a new channel starts from the
 * default noise floor, and the next FILTER_WINDOW readings go in raw. */
static __inline void
AR9485NfCalInit(PAR9485_NFCAL Cal, unsigned int ChannelMHz, short DefaultNf)
{
    int i, j;

    Cal->ChannelMHz = ChannelMHz;
    for (i = 0; i < AR9485_NF_READINGS; i++)
    {
        Cal->Hist[i].Index = 0;
        Cal->Hist[i].Priv = DefaultNf;
        Cal->Hist[i].Invalid = AR9485_NF_FILTER_WINDOW;
        for (j = 0; j < AR9485_NF_HIST_MAX; j++)
            Cal->Hist[i].Buffer[j] = DefaultNf;
    }
}

/* calib.c ath9k_hw_get_nf_hist_mid(). */
static __inline short
AR9485NfHistMid(const short *Buffer)
{
    short Sort[AR9485_NF_HIST_MAX];
    short Swap;
    int i, j;

    for (i = 0; i < AR9485_NF_HIST_MAX; i++)
        Sort[i] = Buffer[i];

    for (i = 0; i < AR9485_NF_HIST_MAX - 1; i++)
    {
        for (j = 1; j < AR9485_NF_HIST_MAX - i; j++)
        {
            if (Sort[j] > Sort[j - 1])
            {
                Swap = Sort[j];
                Sort[j] = Sort[j - 1];
                Sort[j - 1] = Swap;
            }
        }
    }

    return Sort[(AR9485_NF_HIST_MAX - 1) >> 1];
}

/* calib.c ath9k_hw_nf_sanitize(): a reading above the part's maximum is
 * capped, one below its minimum is not believed at all.  Zero means "no
 * reading on this chain". */
static __inline void
AR9485NfSanitize(short *Nf, short Max, short Min, short Nominal)
{
    int i;

    for (i = 0; i < AR9485_NF_READINGS; i++)
    {
        if (!Nf[i])
            continue;
        if (Nf[i] > Max)
            Nf[i] = Max;
        else if (Nf[i] < Min)
            Nf[i] = Nominal;
    }
}

/* calib.c ath9k_hw_update_nfcal_hist_buffer().  ReadingMask has bit i set
 * for every reading the chip produced (its chains, extension ones only on
 * an HT40 channel). */
static __inline void
AR9485NfHistUpdate(PAR9485_NFCAL Cal, const short *Nf,
                   unsigned int ReadingMask, short Max)
{
    AR9485_NF_HIST *H;
    int i;

    for (i = 0; i < AR9485_NF_READINGS; i++)
    {
        if (!(ReadingMask & (1u << i)))
            continue;

        H = &Cal->Hist[i];
        H->Buffer[H->Index] = Nf[i];
        if (++H->Index >= AR9485_NF_HIST_MAX)
            H->Index = 0;

        if (H->Invalid > 0)
        {
            H->Invalid--;
            H->Priv = Nf[i];
        }
        else
        {
            H->Priv = AR9485NfHistMid(H->Buffer);
        }

        if (H->Priv && H->Priv > Max)
            H->Priv = Max;
    }
}

#endif /* _AR9485_NFCAL_H_ */
