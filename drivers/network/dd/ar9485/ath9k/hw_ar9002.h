/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Private interface between the two AR9002-family sources,
 *              hw_ar9002.c (reset, PHY, calibration) and eeprom_ar9287.c
 *              (EEPROM, board values, transmit power), plus the generic
 *              AR5416-generation definitions both need from Linux
 *              ath9k/eeprom.h and hw.h.
 *
 *              Only AR9002 sources include this: it pulls in ar9002_phy.h,
 *              whose register names collide with ar9003_phy.h.
 */

#ifndef _AR9485_ATH9K_HW_AR9002_H_
#define _AR9485_ATH9K_HW_AR9002_H_

#include "hw_min.h"
#include "ar9002_phy.h"

/* Everything the AR9002 layer logs also goes to the driver's log ring
 * (log.c), as the miniport's own DPRINT1s do: on a box without a kernel
 * debugger attached that ring, read with ar9485lab, is the boot log.  The
 * host test provides its own DbgPrint. */
#ifndef AR9485_HOST_TEST
ULONG __cdecl AR9485DbgPrint(_In_ PCSTR Format, ...);
#undef DbgPrint
#define DbgPrint AR9485DbgPrint
#endif

/* ---- eeprom.h ------------------------------------------------------- */

#define SD_NO_CTL               0xE0
#define NO_CTL                  0xff
#define CTL_MODE_M              0xf
#define CTL_11A                 0
#define CTL_11B                 1
#define CTL_11G                 2
#define CTL_2GHT20              5
#define CTL_5GHT20              6
#define CTL_2GHT40              7
#define CTL_5GHT40              8

#define EXT_ADDITIVE (0x8000)
#define CTL_11A_EXT (CTL_11A | EXT_ADDITIVE)
#define CTL_11G_EXT (CTL_11G | EXT_ADDITIVE)
#define CTL_11B_EXT (CTL_11B | EXT_ADDITIVE)

#define SUB_NUM_CTL_MODES_AT_5G_40 2
#define SUB_NUM_CTL_MODES_AT_2G_40 3

#define POWER_CORRECTION_FOR_TWO_CHAIN		6  /* 10*log10(2)*2 */
#define POWER_CORRECTION_FOR_THREE_CHAIN	10 /* 10*log10(3)*2 */

#define ATH9K_POW_SM(_r, _s)	(((_r) & 0x3f) << (_s))
#define FREQ2FBIN(x, y)		(u8)((y) ? ((x) - 2300) : (((x) - 4800) / 5))

#define AR9280_TX_GAIN_TABLE_SIZE 22

enum eeprom_param {
	EEP_NFTHRESH_5,
	EEP_NFTHRESH_2,
	EEP_MAC_MSW,
	EEP_MAC_MID,
	EEP_MAC_LSW,
	EEP_REG_0,
	EEP_OP_CAP,
	EEP_OP_MODE,
	EEP_RF_SILENT,
	EEP_OB_5,
	EEP_DB_5,
	EEP_OB_2,
	EEP_DB_2,
	EEP_TX_MASK,
	EEP_RX_MASK,
	EEP_FSTCLK_5G,
	EEP_RXGAIN_TYPE,
	EEP_OL_PWRCTRL,
	EEP_TXGAIN_TYPE,
	EEP_RC_CHAIN_MASK,
	EEP_DAC_HPWR_5G,
	EEP_FRAC_N_5G,
	EEP_DEV_TYPE,
	EEP_TEMPSENSE_SLOPE,
	EEP_TEMPSENSE_SLOPE_PAL_ON,
	EEP_PWR_TABLE_OFFSET,
	EEP_PAPRD,
	EEP_MODAL_VER,
	EEP_ANT_DIV_CTL1,
	EEP_CHAIN_MASK_REDUCE,
	EEP_ANTENNA_GAIN_2G,
	EEP_ANTENNA_GAIN_5G,
};

enum ar5416_rates {
	rate6mb, rate9mb, rate12mb, rate18mb,
	rate24mb, rate36mb, rate48mb, rate54mb,
	rate1l, rate2l, rate2s, rate5_5l,
	rate5_5s, rate11l, rate11s, rateXr,
	rateHt20_0, rateHt20_1, rateHt20_2, rateHt20_3,
	rateHt20_4, rateHt20_5, rateHt20_6, rateHt20_7,
	rateHt40_0, rateHt40_1, rateHt40_2, rateHt40_3,
	rateHt40_4, rateHt40_5, rateHt40_6, rateHt40_7,
	rateDupCck, rateDupOfdm, rateExtCck, rateExtOfdm,
	Ar5416RateSize
};

#define ar5416_get_ntxchains(_txchainmask)			\
	(((_txchainmask >> 2) & 1) +                            \
	 ((_txchainmask >> 1) & 1) + (_txchainmask & 1))

#define OLC_FOR_AR9287_10_LATER(_ah) (AR_SREV_9287_11_OR_LATER(_ah) && \
				 ath9k_hw_ar9287_get_eeprom(_ah, EEP_OL_PWRCTRL))

/* ---- hw.h ----------------------------------------------------------- */

/* hw.h:446.  With HT40 off (see IS_CHAN_HT40 in hw_min.h) all three
 * centres are the channel itself; the HT40 arithmetic upstream carries is
 * folded away. */
struct chan_centers {
	u16 synth_center;
	u16 ctl_center;
	u16 ext_center;
};

static __inline void
ath9k_hw_get_channel_centers(struct ath_hw *ah, struct ath9k_channel *chan,
			     struct chan_centers *centers)
{
	UNREFERENCED_PARAMETER(ah);
	centers->ctl_center = centers->ext_center =
		centers->synth_center = chan->channel;
}

/* hw.h:1027 ATH9K_CLOCK_RATE_* (MHz). */
#define ATH9K_CLOCK_RATE_CCK		22
#define ATH9K_CLOCK_RATE_2GHZ_OFDM	44

/* hw.h:132,133 INIT_RSSI_THR / AR_STA_ID1 defaults are applied by the
 * miniport (AR9485ProgramMacState). */

/* hw.h:173 - the transmit FIFO trigger ceiling. */
#define MAX_TX_FIFO_THRESHOLD   ((4096 / 64) - 1)

/* calib.h:33 - noise-floor readings: three chains, control and extension. */
#define NUM_NF_READINGS         6

/* ---- eeprom.c / eeprom_9287.c, implemented in eeprom_ar9287.c ------- */

void ath9k_hw_analog_shift_regwrite(struct ath_hw *ah, u32 reg, u32 val);
void ath9k_hw_analog_shift_rmw(struct ath_hw *ah, u32 reg, u32 mask,
			       u32 shift, u32 val);

int ath9k_hw_ar9287_get_eeprom_ver(struct ath_hw *ah);
int ath9k_hw_ar9287_get_eeprom_rev(struct ath_hw *ah);
u32 ath9k_hw_ar9287_get_eeprom(struct ath_hw *ah, enum eeprom_param param);
u16 ath9k_hw_ar9287_get_spur_channel(struct ath_hw *ah, u16 i, bool is2GHz);
void ath9k_hw_ar9287_set_board_values(struct ath_hw *ah,
				      struct ath9k_channel *chan);
void ath9k_hw_ar9287_set_txpower(struct ath_hw *ah,
				 struct ath9k_channel *chan, u16 cfgCtl,
				 u8 twiceAntennaReduction,
				 u8 powerLimit, bool test);

/* Read the EEPROM image into ah->eeprom.map9287 and validate it
 * (ath9k_hw_eeprom_init() with eep_ar9287_ops).  Logs why on failure. */
bool ar9287_hw_eeprom_restore(struct ath_hw *ah);

/* Log the EEPROM fields a bring-up post-mortem needs. */
void ar9287_hw_eeprom_dump(struct ath_hw *ah);

#endif /* _AR9485_ATH9K_HW_AR9002_H_ */
