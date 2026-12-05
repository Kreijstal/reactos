/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     AR9002-family (AR9287) chip bring-up: power-on and MAC
 *              reset, PLL, initvals, synthesiser, board values, transmit
 *              power, baseband activation and the initial calibration.
 *
 * This is the pre-AR9300 half of ath9k_hw_reset() as upstream runs it on an
 * AR9287: hw.c with every AR_SREV_9300_20_OR_LATER arm false, the AR5008
 * PHY ops (ar5008_phy.c) with the AR9002 overrides (ar9002_phy.c), and the
 * AR9002 init calibration (ar9002_calib.c, calib.c).  Sources: Linux 6.12.
 * Bodies are upstream's.  What is left out is named at the site, and is
 * always one of:
 *
 *   - another chip's SREV arm: AR5416/AR9100/AR9160 (external radio, RF
 *     banks, ADDAC tables), AR9280 (open-loop reset type, AN_TOP2 fixup),
 *     AR9285/AR9271 (4k EEPROM, carrier-leak cal), the AR9300 family;
 *   - 5 GHz, HT40, half/quarter rate and fast clock: the AR9287 is a 2.4 GHz
 *     part and this driver runs it HT20, as it does the AR9485 (hw_min.h);
 *   - mac80211 plumbing with no counterpart here: TSF save/restore across
 *     the reset (no beaconing), the caldata NF history, ANI, btcoex, MCI,
 *     rfkill GPIO, DFS radar, dynack;
 *   - the periodic calibration (ar9002_hw_calibrate): IQ mismatch, ADC DC
 *     offset, the open-loop temperature compensation and the NF history
 *     update.  ath9k runs those from a timer once the link is up; this
 *     driver re-runs the whole reset on every channel change instead, which
 *     re-does the init calibration each time.
 *
 * Every channel change performs a full power-on reset, exactly like the
 * AR9485 path (hw_reset.c): ar9485_hw_start() re-attaches the context, so
 * reset_power_on is false and ath9k_hw_set_reset_reg() takes the POWER_ON
 * arm.  Upstream does the same for an AR9280 with open-loop power control.
 */

#include "hw_ar9002.h"
#include "ar9287_initvals.h"

#define NDEBUG
#include <debug.h>

/* hw.h:166,182,192 and 313-317. */
#define COEF_SCALE_S                24
#define SPUR_RSSI_THRESH            40
#define INIT_RSSI_THR               0x00000700
#define AR_NO_SPUR                  0x8000
#define AR_BASE_FREQ_2GHZ           2300
#define AR_SPUR_FEEQ_BOUND_HT20     10
/* calib.h:103 */
#define MAX_PACAL_SKIPCOUNT         8
/* eeprom.h: the high-power transmit gain table, for which the PA cal is
 * skipped.  The AR9287 EEPROM has no txGainType field, so
 * ath9k_hw_ar9287_get_eeprom(EEP_TXGAIN_TYPE) is always 0 (original). */
#define AR5416_EEP_TXGAIN_HIGH_POWER 1

/* --------------------------------------------------------------------
 *  Small hw.c helpers
 * -------------------------------------------------------------------- */

static u32 ath9k_hw_reverse_bits(u32 val, u32 n)
{
	u32 retval;
	u32 i;

	for (i = 0, retval = 0; i < n; i++) {
		retval = (retval << 1) | (val & 1);
		val >>= 1;
	}
	return retval;
}

static void ath9k_hw_synth_delay(struct ath_hw *ah, struct ath9k_channel *chan,
				 int hw_delay)
{
	UNREFERENCED_PARAMETER(ah);
	UNREFERENCED_PARAMETER(chan);

	hw_delay /= 10;

	/* Half/quarter rate scaling: constant-false (hw_min.h). */

	udelay(hw_delay + BASE_ACTIVATE_DELAY);
}

static void ath9k_hw_get_delta_slope_vals(struct ath_hw *ah, u32 coef_scaled,
					  u32 *coef_mantissa, u32 *coef_exponent)
{
	u32 coef_exp, coef_man;

	UNREFERENCED_PARAMETER(ah);

	for (coef_exp = 31; coef_exp > 0; coef_exp--)
		if ((coef_scaled >> coef_exp) & 0x1)
			break;

	coef_exp = 14 - (coef_exp - COEF_SCALE_S);

	coef_man = coef_scaled + (1 << (COEF_SCALE_S - coef_exp - 1));

	*coef_mantissa = coef_man >> (COEF_SCALE_S - coef_exp);
	*coef_exponent = coef_exp - 16;
}

/* --------------------------------------------------------------------
 *  ar9002_hw.c: initvals wiring, AR9287 1.1+ arms
 *
 *  AR_SREV_9287_11_OR_LATER() is `macVersion >= AR_SREV_VERSION_9287' with
 *  no revision test, so upstream takes these arms for every AR9287 there
 *  is.  iniPcieSerdes (ar9280PciePhy_clkreq_always_on_L1_9280) is wired
 *  upstream but only written by ar9002_hw_configpcipowersave() when ASPM is
 *  enabled on the link, which this driver never does.
 * -------------------------------------------------------------------- */

static void ar9002_hw_init_mode_regs(struct ath_hw *ah)
{
	INIT_INI_ARRAY(&ah->iniModes, ar9287Modes_9287_1_1);
	INIT_INI_ARRAY(&ah->iniCommon, ar9287Common_9287_1_1);

	INIT_INI_ARRAY(&ah->iniCckfirNormal,
		       ar9287Common_normal_cck_fir_coeff_9287_1_1);
	INIT_INI_ARRAY(&ah->iniCckfirJapan2484,
		       ar9287Common_japan_2484_cck_fir_coeff_9287_1_1);
}

static void ar9002_hw_init_mode_gain_regs(struct ath_hw *ah)
{
	INIT_INI_ARRAY(&ah->iniModesRxGain,
		       ar9287Modes_rx_gain_9287_1_1);
	INIT_INI_ARRAY(&ah->iniModesTxGain,
		       ar9287Modes_tx_gain_9287_1_1);
}

static int ar9002_hw_get_radiorev(struct ath_hw *ah)
{
	u32 val;
	int i;

	ENABLE_REGWRITE_BUFFER(ah);

	REG_WRITE(ah, AR_PHY(0x36), 0x00007058);
	for (i = 0; i < 8; i++)
		REG_WRITE(ah, AR_PHY(0x20), 0x00010000);

	REGWRITE_BUFFER_FLUSH(ah);

	val = (REG_READ(ah, AR_PHY(256)) >> 24) & 0xff;
	val = ((val & 0xf0) >> 4) | ((val & 0x0f) << 4);

	return ath9k_hw_reverse_bits(val, 8);
}

static bool ar9002_hw_rf_claim(struct ath_hw *ah)
{
	u32 val;

	REG_WRITE(ah, AR_PHY(0), 0x00000007);

	val = ar9002_hw_get_radiorev(ah);
	switch (val & AR_RADIO_SREV_MAJOR) {
	case 0:
		val = AR_RAD5133_SREV_MAJOR;
		break;
	case AR_RAD5133_SREV_MAJOR:
	case AR_RAD5122_SREV_MAJOR:
	case AR_RAD2133_SREV_MAJOR:
	case AR_RAD2122_SREV_MAJOR:
		break;
	default:
		ath_err(ath9k_hw_common(ah),
			"Radio Chip Rev 0x%02X not supported",
			val & AR_RADIO_SREV_MAJOR);
		return false;
	}

	ah->hw_version.analog5GhzRev = (u16)val;

	return true;
}

/* ar9002_hw_enable_async_fifo(): AR9287 1.3 and later run the MAC behind
 * an asynchronous FIFO at 117 MHz. */
static void ar9002_hw_enable_async_fifo(struct ath_hw *ah)
{
	if (AR_SREV_9287_13_OR_LATER(ah)) {
		REG_SET_BIT(ah, AR_MAC_PCU_ASYNC_FIFO_REG3,
				AR_MAC_PCU_ASYNC_FIFO_REG3_DATAPATH_SEL);
		REG_SET_BIT(ah, AR_PHY_MODE, AR_PHY_MODE_ASYNCFIFO);
		REG_CLR_BIT(ah, AR_MAC_PCU_ASYNC_FIFO_REG3,
				AR_MAC_PCU_ASYNC_FIFO_REG3_SOFT_RESET);
		REG_SET_BIT(ah, AR_MAC_PCU_ASYNC_FIFO_REG3,
				AR_MAC_PCU_ASYNC_FIFO_REG3_SOFT_RESET);
	}
}

/* --------------------------------------------------------------------
 *  hw.c: reset and power, pre-AR9300 arms
 * -------------------------------------------------------------------- */

/* ar9002_hw_compute_pll_control().  5 GHz / half / quarter arms dropped. */
static u32 ar9002_hw_compute_pll_control(struct ath_hw *ah,
					 struct ath9k_channel *chan)
{
	int ref_div = 5;
	int pll_div = 0x2c;
	u32 pll;

	UNREFERENCED_PARAMETER(ah);
	UNREFERENCED_PARAMETER(chan);

	pll = SM(ref_div, AR_RTC_9160_PLL_REFDIV);
	pll |= SM(pll_div, AR_RTC_9160_PLL_DIV);

	return pll;
}

/* ath9k_hw_init_pll(), the generic arm every pre-AR9300 part takes. */
static void ath9k_hw_init_pll(struct ath_hw *ah, struct ath9k_channel *chan)
{
	u32 pll;

	pll = ar9002_hw_compute_pll_control(ah, chan);

	REG_WRITE(ah, AR_RTC_PLL_CONTROL(ah), pll);

	udelay(RTC_PLL_SETTLE_DELAY);

	REG_WRITE(ah, AR_RTC_SLEEP_CLK(ah), AR_RTC_FORCE_DERIVED_CLK);
}

static bool ath9k_hw_set_reset(struct ath_hw *ah, int type)
{
	u32 rst_flags;
	u32 tmpReg;

	ENABLE_REGWRITE_BUFFER(ah);

	/* AR_WA is AR9300-and-later here. */

	REG_WRITE(ah, AR_RTC_FORCE_WAKE(ah), AR_RTC_FORCE_WAKE_EN |
		  AR_RTC_FORCE_WAKE_ON_INT);

	tmpReg = REG_READ(ah, AR_INTR_SYNC_CAUSE(ah));
	tmpReg &= AR_INTR_SYNC_LOCAL_TIMEOUT |
		  AR_INTR_SYNC_RADM_CPL_TIMEOUT;

	if (tmpReg) {
		u32 val;
		REG_WRITE(ah, AR_INTR_SYNC_ENABLE(ah), 0);

		val = AR_RC_HOSTIF;
		val |= AR_RC_AHB;
		REG_WRITE(ah, AR_RC, val);

	} else {
		REG_WRITE(ah, AR_RC, AR_RC_AHB);
	}

	rst_flags = AR_RTC_RC_MAC_WARM;
	if (type == ATH9K_RESET_COLD)
		rst_flags |= AR_RTC_RC_MAC_COLD;

	REG_WRITE(ah, AR_RTC_RC(ah), rst_flags);

	REGWRITE_BUFFER_FLUSH(ah);

	udelay(100);

	REG_WRITE(ah, AR_RTC_RC(ah), 0);
	if (!ath9k_hw_wait(ah, AR_RTC_RC(ah), AR_RTC_RC_M, 0, AH_WAIT_TIMEOUT)) {
		DPRINT1("AR9287: RTC stuck in MAC reset, AR_RTC_RC=0x%08x\n",
			REG_READ(ah, AR_RTC_RC(ah)));
		return false;
	}

	REG_WRITE(ah, AR_RC, 0);

	return true;
}

static bool ath9k_hw_set_reset_power_on(struct ath_hw *ah)
{
	ENABLE_REGWRITE_BUFFER(ah);

	REG_WRITE(ah, AR_RTC_FORCE_WAKE(ah), AR_RTC_FORCE_WAKE_EN |
		  AR_RTC_FORCE_WAKE_ON_INT);

	REG_WRITE(ah, AR_RC, AR_RC_AHB);

	REG_WRITE(ah, AR_RTC_RESET(ah), 0);

	REGWRITE_BUFFER_FLUSH(ah);

	udelay(2);

	REG_WRITE(ah, AR_RC, 0);

	REG_WRITE(ah, AR_RTC_RESET(ah), 1);

	if (!ath9k_hw_wait(ah,
			   AR_RTC_STATUS(ah),
			   AR_RTC_STATUS_M(ah),
			   AR_RTC_STATUS_ON,
			   AH_WAIT_TIMEOUT)) {
		DPRINT1("AR9287: RTC not waking up, AR_RTC_STATUS=0x%08x\n",
			REG_READ(ah, AR_RTC_STATUS(ah)));
		return false;
	}

	return ath9k_hw_set_reset(ah, ATH9K_RESET_WARM);
}

static bool ath9k_hw_set_reset_reg(struct ath_hw *ah, u32 type)
{
	bool ret = false;

	REG_WRITE(ah, AR_RTC_FORCE_WAKE(ah),
		  AR_RTC_FORCE_WAKE_EN | AR_RTC_FORCE_WAKE_ON_INT);

	if (!ah->reset_power_on)
		type = ATH9K_RESET_POWER_ON;

	switch (type) {
	case ATH9K_RESET_POWER_ON:
		ret = ath9k_hw_set_reset_power_on(ah);
		if (ret)
			ah->reset_power_on = true;
		break;
	case ATH9K_RESET_WARM:
	case ATH9K_RESET_COLD:
		ret = ath9k_hw_set_reset(ah, type);
		break;
	default:
		break;
	}

	return ret;
}

static bool ath9k_hw_set_power_awake(struct ath_hw *ah)
{
	u32 val;
	int i;

	if ((REG_READ(ah, AR_RTC_STATUS(ah)) &
	     AR_RTC_STATUS_M(ah)) == AR_RTC_STATUS_SHUTDOWN) {
		if (!ath9k_hw_set_reset_reg(ah, ATH9K_RESET_POWER_ON)) {
			return false;
		}
		ath9k_hw_init_pll(ah, NULL);
	}

	REG_SET_BIT(ah, AR_RTC_FORCE_WAKE(ah),
		    AR_RTC_FORCE_WAKE_EN);
	udelay(50);

	for (i = POWER_UP_TIME / 50; i > 0; i--) {
		val = REG_READ(ah, AR_RTC_STATUS(ah)) & AR_RTC_STATUS_M(ah);
		if (val == AR_RTC_STATUS_ON)
			break;
		udelay(50);
		REG_SET_BIT(ah, AR_RTC_FORCE_WAKE(ah),
			    AR_RTC_FORCE_WAKE_EN);
	}
	if (i == 0) {
		ath_err(ath9k_hw_common(ah),
			"Failed to wakeup in %uus",
			POWER_UP_TIME / 20);
		return false;
	}

	REG_CLR_BIT(ah, AR_STA_ID1, AR_STA_ID1_PWR_SAV);

	return true;
}

/* ath9k_hw_chip_reset().  The AR9280 open-loop arm is another chip's. */
static bool ath9k_hw_chip_reset(struct ath_hw *ah, struct ath9k_channel *chan)
{
	int reset_type = ATH9K_RESET_WARM;

	if (REG_READ(ah, AR_Q_TXE) ||
	    (REG_READ(ah, AR_CR) & AR_CR_RXE(ah)))
		reset_type = ATH9K_RESET_COLD;

	if (!ath9k_hw_set_reset_reg(ah, reset_type))
		return false;

	if (!ath9k_hw_set_power_awake(ah))
		return false;

	ath9k_hw_init_pll(ah, chan);

	return true;
}

/* hw.c ath9k_hw_chip_test(): walk patterns through a MAC register and a
 * baseband register.  A part whose register file does not hold what is
 * written to it is not one to keep driving. */
static bool ath9k_hw_chip_test(struct ath_hw *ah)
{
	u32 regAddr[2] = { AR_STA_ID0 };
	u32 regHold[2];
	static const u32 patternData[4] = {
		0x55555555, 0xaaaaaaaa, 0x66666666, 0x99999999
	};
	int i, j, loop_max;

	loop_max = 2;
	regAddr[1] = AR_PHY_BASE + (8 << 2);

	for (i = 0; i < loop_max; i++) {
		u32 addr = regAddr[i];
		u32 wrData, rdData;

		regHold[i] = REG_READ(ah, addr);
		for (j = 0; j < 0x100; j++) {
			wrData = (j << 16) | j;
			REG_WRITE(ah, addr, wrData);
			rdData = REG_READ(ah, addr);
			if (rdData != wrData) {
				ath_err(ath9k_hw_common(ah),
					"address test failed addr: 0x%08x - wr:0x%08x != rd:0x%08x",
					addr, wrData, rdData);
				return false;
			}
		}
		for (j = 0; j < 4; j++) {
			wrData = patternData[j];
			REG_WRITE(ah, addr, wrData);
			rdData = REG_READ(ah, addr);
			if (wrData != rdData) {
				ath_err(ath9k_hw_common(ah),
					"address test failed addr: 0x%08x - wr:0x%08x != rd:0x%08x",
					addr, wrData, rdData);
				return false;
			}
		}
		REG_WRITE(ah, regAddr[i], regHold[i]);
	}
	udelay(100);

	return true;
}

/* --------------------------------------------------------------------
 *  ar5008_phy.c with the ar9002_phy.c overrides
 * -------------------------------------------------------------------- */

static void ath9k_hw_set11nmac2040(struct ath_hw *ah, struct ath9k_channel *chan)
{
	UNREFERENCED_PARAMETER(chan);

	/* HT40 is constant-false, so the MAC never joins the extension
	 * channel's clear-channel assessment. */
	REG_WRITE(ah, AR_2040_MODE, 0);
}

static void ar5008_hw_init_chain_masks(struct ath_hw *ah)
{
	int rx_chainmask, tx_chainmask;

	rx_chainmask = ah->rxchainmask;
	tx_chainmask = ah->txchainmask;


	switch (rx_chainmask) {
	case 0x5:
		REG_SET_BIT(ah, AR_PHY_ANALOG_SWAP,
			    AR_PHY_SWAP_ALT_CHAIN);
		/* fallthrough */
	case 0x3:
		/* The AR5416 1.0 arm compares macVersion against a revision
		 * constant and is false for every AR9287. */
		/* fallthrough */
	case 0x1:
	case 0x2:
	case 0x7:
		ENABLE_REGWRITE_BUFFER(ah);
		REG_WRITE(ah, AR_PHY_RX_CHAINMASK, rx_chainmask);
		REG_WRITE(ah, AR_PHY_CAL_CHAINMASK, rx_chainmask);
		break;
	default:
		ENABLE_REGWRITE_BUFFER(ah);
		break;
	}

	REG_WRITE(ah, AR_SELFGEN_MASK, tx_chainmask);

	REGWRITE_BUFFER_FLUSH(ah);

	if (tx_chainmask == 0x5) {
		REG_SET_BIT(ah, AR_PHY_ANALOG_SWAP,
			    AR_PHY_SWAP_ALT_CHAIN);
	}
}

static void ar5008_hw_override_ini(struct ath_hw *ah,
				   struct ath9k_channel *chan)
{
	u32 val;

	UNREFERENCED_PARAMETER(chan);

	/*
	 * Set the RX_ABORT and RX_DIS and clear if off only after
	 * RXE is set for MAC. This prevents frames with corrupted
	 * descriptor status.
	 */
	REG_SET_BIT(ah, AR_DIAG_SW, (AR_DIAG_RX_DIS | AR_DIAG_RX_ABORT));

	/*
	 * For AR9280 and above, there is a new feature that allows
	 * Multicast search based on both MAC Address and Key ID.
	 * By default, this feature is enabled. But since the driver
	 * is not using this feature, we switch it off; otherwise
	 * multicast search based on MAC addr only will fail.
	 */
	val = REG_READ(ah, AR_PCU_MISC_MODE2) &
		(~AR_ADHOC_MCAST_KEYID_ENABLE);

	val &= ~AR_PCU_MISC_MODE2_HWWAR1;	/* !AR_SREV_9271 */

	if (AR_SREV_9287_11_OR_LATER(ah))
		val = val & (~AR_PCU_MISC_MODE2_HWWAR2);

	val |= AR_PCU_MISC_MODE2_CFP_IGNORE;

	REG_WRITE(ah, AR_PCU_MISC_MODE2, val);

	/* AR_SREV_9280_20_OR_LATER: the AR5416 clock-gating and RIFS
	 * workarounds that follow upstream are skipped. */
}

static void ar5008_hw_set_channel_regs(struct ath_hw *ah,
				       struct ath9k_channel *chan)
{
	u32 phymode;
	u32 enableDacFifo = 0;

	/* AR_SREV_9285_12_OR_LATER() is `macVersion >= 0xC0', true here. */
	enableDacFifo = (REG_READ(ah, AR_PHY_TURBO) &
			 AR_PHY_FC_ENABLE_DAC_FIFO);

	phymode = AR_PHY_FC_HT_EN | AR_PHY_FC_SHORT_GI_40
		| AR_PHY_FC_SINGLE_HT_LTF1 | AR_PHY_FC_WALSH | enableDacFifo;

	/* The HT40 dynamic 20/40 arm is constant-false. */

	ENABLE_REGWRITE_BUFFER(ah);
	REG_WRITE(ah, AR_PHY_TURBO, phymode);

	ath9k_hw_set11nmac2040(ah, chan);

	REG_WRITE(ah, AR_GTXTO, 25 << AR_GTXTO_TIMEOUT_LIMIT_S);
	REG_WRITE(ah, AR_CST, 0xF << AR_CST_TIMEOUT_LIMIT_S);

	REGWRITE_BUFFER_FLUSH(ah);
}

/* ar9002_olc_init(), the AR9287 arm: open-loop power control measures
 * through the temperature sensor. */
static void ar9002_olc_init(struct ath_hw *ah)
{
	if (!OLC_FOR_AR9287_10_LATER(ah))
		return;

	REG_SET_BIT(ah, AR_PHY_TX_PWRCTRL9,
			AR_PHY_TX_PWRCTRL9_RES_DC_REMOVAL);
	ath9k_hw_analog_shift_rmw(ah, AR9287_AN_TXPC0,
			AR9287_AN_TXPC0_TXPCMODE,
			AR9287_AN_TXPC0_TXPCMODE_S,
			AR9287_AN_TXPC0_TXPCMODE_TEMPSENSE);
	udelay(100);
}

/*
 * ar9002_hw_apply_txpower() (hw.c) for a driver with no regulatory database,
 * the same situation hw_txpower.c documents for the AR9485.  What upstream
 * would pass for a world-roaming SKU:
 *
 *   ctl:       SD_NO_CTL.  ath_regd_get_band_ctl() returns it for a
 *              CTRY_DEFAULT world SKU; with it the CTL walk takes the
 *              MINIMUM band-edge power over every regulatory group the
 *              EEPROM carries, the most conservative reading.
 *   powerLimit: 2 x 20 dBm, the cfg80211 world regdomain's 2.4 GHz limit
 *              (and the ETSI EIRP limit), in half-dB.
 *   antenna:   the larger per-chain antenna gain (get_antenna_gain()).
 */
#define AR9287_TXPOWER_LIMIT_2X 40

static void ar9002_hw_apply_txpower(struct ath_hw *ah, struct ath9k_channel *chan,
				   bool test)
{
	if (!chan)
		return;

	if (!ah->eeprom_valid) {
		DPRINT1("AR9287: no EEPROM image; transmit power left at initvals "
			"defaults\n");
		return;
	}

	ath9k_hw_ar9287_set_txpower(ah, chan, SD_NO_CTL,
				    (u8)ath9k_hw_ar9287_get_eeprom(ah, EEP_ANTENNA_GAIN_2G),
				    AR9287_TXPOWER_LIMIT_2X, test);
}

/* ar5008_hw_process_ini().  modesIndex 4 (2 GHz HT20), freqIndex 2.  The
 * ADDAC table, the RF gain table, the fast-clock table and the analog bank
 * writes (ar5008_hw_set_rf_regs) are all unwired for an AR9280-or-later
 * single-chip part, exactly as upstream leaves them. */
static int ar5008_hw_process_ini(struct ath_hw *ah,
				 struct ath9k_channel *chan)
{
	int i;
	unsigned int regWrites = 0;
	u32 modesIndex;

	modesIndex = 4;

	/*
	 * Set correct baseband to analog shift setting to
	 * access analog chips.
	 */
	REG_WRITE(ah, AR_PHY(0), 0x00000007);

	/* Write ADDAC shifts */
	REG_WRITE(ah, AR_PHY_ADC_SERIAL_CTL, AR_PHY_SEL_EXTERNAL_RADIO);
	/* No set_addac op for the AR9287 EEPROM, and iniAddac is empty. */
	REG_WRITE(ah, AR_PHY_ADC_SERIAL_CTL, AR_PHY_SEL_INTERNAL_ADDAC);

	ENABLE_REGWRITE_BUFFER(ah);

	for (i = 0; i < (int)ah->iniModes.ia_rows; i++) {
		u32 reg = INI_RA(&ah->iniModes, i, 0);
		u32 val = INI_RA(&ah->iniModes, i, modesIndex);

		REG_WRITE(ah, reg, val);

		if (reg >= 0x7800 && reg < 0x78a0
		    && ah->analog_shiftreg) {
			udelay(100);
		}

		DO_DELAY(regWrites);
	}

	REGWRITE_BUFFER_FLUSH(ah);

	REG_WRITE_ARRAY(&ah->iniModesRxGain, modesIndex, regWrites);
	REG_WRITE_ARRAY(&ah->iniModesTxGain, modesIndex, regWrites);

	ENABLE_REGWRITE_BUFFER(ah);

	/* Write common array parameters */
	for (i = 0; i < (int)ah->iniCommon.ia_rows; i++) {
		u32 reg = INI_RA(&ah->iniCommon, i, 0);
		u32 val = INI_RA(&ah->iniCommon, i, 1);

		REG_WRITE(ah, reg, val);

		if (reg >= 0x7800 && reg < 0x78a0
		    && ah->analog_shiftreg) {
			udelay(100);
		}

		DO_DELAY(regWrites);
	}

	REGWRITE_BUFFER_FLUSH(ah);

	ar5008_hw_override_ini(ah, chan);
	ar5008_hw_set_channel_regs(ah, chan);
	ar5008_hw_init_chain_masks(ah);
	ar9002_olc_init(ah);
	ar9002_hw_apply_txpower(ah, chan, false);

	return 0;
}

static void ar5008_hw_set_rfmode(struct ath_hw *ah, struct ath9k_channel *chan)
{
	u32 rfMode = 0;

	if (chan == NULL)
		return;

	rfMode |= AR_PHY_MODE_DYNAMIC;

	/* AR_PHY_MODE_RF2GHZ is for the external-radio parts only. */

	REG_WRITE(ah, AR_PHY_MODE, rfMode);
}

static void ar5008_hw_mark_phy_inactive(struct ath_hw *ah)
{
	REG_WRITE(ah, AR_PHY_ACTIVE, AR_PHY_ACTIVE_DIS);
}

static void ar5008_hw_set_delta_slope(struct ath_hw *ah,
				      struct ath9k_channel *chan)
{
	u32 coef_scaled, ds_coef_exp, ds_coef_man;
	u32 clockMhzScaled = 0x64000000;
	struct chan_centers centers;

	ath9k_hw_get_channel_centers(ah, chan, &centers);
	coef_scaled = clockMhzScaled / centers.synth_center;

	ath9k_hw_get_delta_slope_vals(ah, coef_scaled, &ds_coef_man,
				      &ds_coef_exp);

	REG_RMW_FIELD(ah, AR_PHY_TIMING3,
		      AR_PHY_TIMING3_DSC_MAN, ds_coef_man);
	REG_RMW_FIELD(ah, AR_PHY_TIMING3,
		      AR_PHY_TIMING3_DSC_EXP, ds_coef_exp);

	coef_scaled = (9 * coef_scaled) / 10;

	ath9k_hw_get_delta_slope_vals(ah, coef_scaled, &ds_coef_man,
				      &ds_coef_exp);

	REG_RMW_FIELD(ah, AR_PHY_HALFGI,
		      AR_PHY_HALFGI_DSC_MAN, ds_coef_man);
	REG_RMW_FIELD(ah, AR_PHY_HALFGI,
		      AR_PHY_HALFGI_DSC_EXP, ds_coef_exp);
}

static void ar5008_hw_cmn_spur_mitigate(struct ath_hw *ah,
					struct ath9k_channel *chan, int bin)
{
	int cur_bin;
	int upper, lower, cur_vit_mask;
	int i;
	int8_t mask_m[123];
	int8_t mask_p[123];
	int8_t mask_amt;
	int tmp_mask;
	static const int pilot_mask_reg[4] = {
		AR_PHY_TIMING7, AR_PHY_TIMING8,
		AR_PHY_PILOT_MASK_01_30, AR_PHY_PILOT_MASK_31_60
	};
	static const int chan_mask_reg[4] = {
		AR_PHY_TIMING9, AR_PHY_TIMING10,
		AR_PHY_CHANNEL_MASK_01_30, AR_PHY_CHANNEL_MASK_31_60
	};
	static const int inc[4] = { 0, 100, 0, 0 };

	UNREFERENCED_PARAMETER(chan);

	RtlZeroMemory(mask_m, sizeof(mask_m));
	RtlZeroMemory(mask_p, sizeof(mask_p));

	cur_bin = -6000;
	upper = bin + 100;
	lower = bin - 100;

	for (i = 0; i < 4; i++) {
		int pilot_mask = 0;
		int chan_mask = 0;
		int bp = 0;

		for (bp = 0; bp < 30; bp++) {
			if ((cur_bin > lower) && (cur_bin < upper)) {
				pilot_mask = pilot_mask | 0x1 << bp;
				chan_mask = chan_mask | 0x1 << bp;
			}
			cur_bin += 100;
		}
		cur_bin += inc[i];
		REG_WRITE(ah, pilot_mask_reg[i], pilot_mask);
		REG_WRITE(ah, chan_mask_reg[i], chan_mask);
	}

	cur_vit_mask = 6100;
	upper = bin + 120;
	lower = bin - 120;

	for (i = 0; i < (int)ARRAY_SIZE(mask_m); i++) {
		if ((cur_vit_mask > lower) && (cur_vit_mask < upper)) {
			/* workaround for gcc bug #37014 */
			volatile int tmp_v = ATH_ABS(cur_vit_mask - bin);

			if (tmp_v < 75)
				mask_amt = 1;
			else
				mask_amt = 0;
			if (cur_vit_mask < 0)
				mask_m[ATH_ABS(cur_vit_mask / 100)] = mask_amt;
			else
				mask_p[cur_vit_mask / 100] = mask_amt;
		}
		cur_vit_mask -= 100;
	}

	tmp_mask = (mask_m[46] << 30) | (mask_m[47] << 28)
		| (mask_m[48] << 26) | (mask_m[49] << 24)
		| (mask_m[50] << 22) | (mask_m[51] << 20)
		| (mask_m[52] << 18) | (mask_m[53] << 16)
		| (mask_m[54] << 14) | (mask_m[55] << 12)
		| (mask_m[56] << 10) | (mask_m[57] << 8)
		| (mask_m[58] << 6) | (mask_m[59] << 4)
		| (mask_m[60] << 2) | (mask_m[61] << 0);
	REG_WRITE(ah, AR_PHY_BIN_MASK_1, tmp_mask);
	REG_WRITE(ah, AR_PHY_VIT_MASK2_M_46_61, tmp_mask);

	tmp_mask = (mask_m[31] << 28)
		| (mask_m[32] << 26) | (mask_m[33] << 24)
		| (mask_m[34] << 22) | (mask_m[35] << 20)
		| (mask_m[36] << 18) | (mask_m[37] << 16)
		| (mask_m[48] << 14) | (mask_m[39] << 12)
		| (mask_m[40] << 10) | (mask_m[41] << 8)
		| (mask_m[42] << 6) | (mask_m[43] << 4)
		| (mask_m[44] << 2) | (mask_m[45] << 0);
	REG_WRITE(ah, AR_PHY_BIN_MASK_2, tmp_mask);
	REG_WRITE(ah, AR_PHY_MASK2_M_31_45, tmp_mask);

	tmp_mask = (mask_m[16] << 30) | (mask_m[16] << 28)
		| (mask_m[18] << 26) | (mask_m[18] << 24)
		| (mask_m[20] << 22) | (mask_m[20] << 20)
		| (mask_m[22] << 18) | (mask_m[22] << 16)
		| (mask_m[24] << 14) | (mask_m[24] << 12)
		| (mask_m[25] << 10) | (mask_m[26] << 8)
		| (mask_m[27] << 6) | (mask_m[28] << 4)
		| (mask_m[29] << 2) | (mask_m[30] << 0);
	REG_WRITE(ah, AR_PHY_BIN_MASK_3, tmp_mask);
	REG_WRITE(ah, AR_PHY_MASK2_M_16_30, tmp_mask);

	tmp_mask = (mask_m[0] << 30) | (mask_m[1] << 28)
		| (mask_m[2] << 26) | (mask_m[3] << 24)
		| (mask_m[4] << 22) | (mask_m[5] << 20)
		| (mask_m[6] << 18) | (mask_m[7] << 16)
		| (mask_m[8] << 14) | (mask_m[9] << 12)
		| (mask_m[10] << 10) | (mask_m[11] << 8)
		| (mask_m[12] << 6) | (mask_m[13] << 4)
		| (mask_m[14] << 2) | (mask_m[15] << 0);
	REG_WRITE(ah, AR_PHY_MASK_CTL, tmp_mask);
	REG_WRITE(ah, AR_PHY_MASK2_M_00_15, tmp_mask);

	tmp_mask = (mask_p[15] << 28)
		| (mask_p[14] << 26) | (mask_p[13] << 24)
		| (mask_p[12] << 22) | (mask_p[11] << 20)
		| (mask_p[10] << 18) | (mask_p[9] << 16)
		| (mask_p[8] << 14) | (mask_p[7] << 12)
		| (mask_p[6] << 10) | (mask_p[5] << 8)
		| (mask_p[4] << 6) | (mask_p[3] << 4)
		| (mask_p[2] << 2) | (mask_p[1] << 0);
	REG_WRITE(ah, AR_PHY_BIN_MASK2_1, tmp_mask);
	REG_WRITE(ah, AR_PHY_MASK2_P_15_01, tmp_mask);

	tmp_mask = (mask_p[30] << 28)
		| (mask_p[29] << 26) | (mask_p[28] << 24)
		| (mask_p[27] << 22) | (mask_p[26] << 20)
		| (mask_p[25] << 18) | (mask_p[24] << 16)
		| (mask_p[23] << 14) | (mask_p[22] << 12)
		| (mask_p[21] << 10) | (mask_p[20] << 8)
		| (mask_p[19] << 6) | (mask_p[18] << 4)
		| (mask_p[17] << 2) | (mask_p[16] << 0);
	REG_WRITE(ah, AR_PHY_BIN_MASK2_2, tmp_mask);
	REG_WRITE(ah, AR_PHY_MASK2_P_30_16, tmp_mask);

	tmp_mask = (mask_p[45] << 28)
		| (mask_p[44] << 26) | (mask_p[43] << 24)
		| (mask_p[42] << 22) | (mask_p[41] << 20)
		| (mask_p[40] << 18) | (mask_p[39] << 16)
		| (mask_p[38] << 14) | (mask_p[37] << 12)
		| (mask_p[36] << 10) | (mask_p[35] << 8)
		| (mask_p[34] << 6) | (mask_p[33] << 4)
		| (mask_p[32] << 2) | (mask_p[31] << 0);
	REG_WRITE(ah, AR_PHY_BIN_MASK2_3, tmp_mask);
	REG_WRITE(ah, AR_PHY_MASK2_P_45_31, tmp_mask);

	tmp_mask = (mask_p[61] << 30) | (mask_p[60] << 28)
		| (mask_p[59] << 26) | (mask_p[58] << 24)
		| (mask_p[57] << 22) | (mask_p[56] << 20)
		| (mask_p[55] << 18) | (mask_p[54] << 16)
		| (mask_p[53] << 14) | (mask_p[52] << 12)
		| (mask_p[51] << 10) | (mask_p[50] << 8)
		| (mask_p[49] << 6) | (mask_p[48] << 4)
		| (mask_p[47] << 2) | (mask_p[46] << 0);
	REG_WRITE(ah, AR_PHY_BIN_MASK2_4, tmp_mask);
	REG_WRITE(ah, AR_PHY_MASK2_P_61_45, tmp_mask);
}

/* ar9002_hw_spur_mitigate(), HT20 2.4 GHz. */
static void ar9002_hw_spur_mitigate(struct ath_hw *ah,
				    struct ath9k_channel *chan)
{
	int bb_spur = AR_NO_SPUR;
	int freq;
	int bin;
	int bb_spur_off, spur_subchannel_sd;
	int spur_freq_sd;
	int spur_delta_phase;
	int denominator;
	int tmp, newVal;
	int i;
	struct chan_centers centers;

	int cur_bb_spur;
	bool is2GHz = IS_CHAN_2GHZ(chan);

	ath9k_hw_get_channel_centers(ah, chan, &centers);
	freq = centers.synth_center;

	for (i = 0; i < AR_EEPROM_MODAL_SPURS; i++) {
		cur_bb_spur = ath9k_hw_ar9287_get_spur_channel(ah, (u16)i, is2GHz);

		if (AR_NO_SPUR == cur_bb_spur)
			break;

		cur_bb_spur = (cur_bb_spur / 10) + AR_BASE_FREQ_2GHZ;

		cur_bb_spur = cur_bb_spur - freq;

		if ((cur_bb_spur > -AR_SPUR_FEEQ_BOUND_HT20) &&
		    (cur_bb_spur < AR_SPUR_FEEQ_BOUND_HT20)) {
			bb_spur = cur_bb_spur;
			break;
		}
	}

	if (AR_NO_SPUR == bb_spur) {
		REG_CLR_BIT(ah, AR_PHY_FORCE_CLKEN_CCK,
			    AR_PHY_FORCE_CLKEN_CCK_MRC_MUX);
		return;
	} else {
		REG_CLR_BIT(ah, AR_PHY_FORCE_CLKEN_CCK,
			    AR_PHY_FORCE_CLKEN_CCK_MRC_MUX);
	}

	DPRINT1("AR9287: EEPROM spur at %d MHz from centre; mitigating\n",
		bb_spur);

	bin = bb_spur * 320;

	tmp = REG_READ(ah, AR_PHY_TIMING_CTRL4(0));

	ENABLE_REGWRITE_BUFFER(ah);

	newVal = tmp | (AR_PHY_TIMING_CTRL4_ENABLE_SPUR_RSSI |
			AR_PHY_TIMING_CTRL4_ENABLE_SPUR_FILTER |
			AR_PHY_TIMING_CTRL4_ENABLE_CHAN_MASK |
			AR_PHY_TIMING_CTRL4_ENABLE_PILOT_MASK);
	REG_WRITE(ah, AR_PHY_TIMING_CTRL4(0), newVal);

	newVal = (AR_PHY_SPUR_REG_MASK_RATE_CNTL |
		  AR_PHY_SPUR_REG_ENABLE_MASK_PPM |
		  AR_PHY_SPUR_REG_MASK_RATE_SELECT |
		  AR_PHY_SPUR_REG_ENABLE_VIT_SPUR_RSSI |
		  SM(SPUR_RSSI_THRESH, AR_PHY_SPUR_REG_SPUR_RSSI_THRESH));
	REG_WRITE(ah, AR_PHY_SPUR_REG, newVal);

	spur_subchannel_sd = 0;
	bb_spur_off = bb_spur;

	spur_delta_phase =
		((bb_spur * 524288) /
		 10) & AR_PHY_TIMING11_SPUR_DELTA_PHASE;

	denominator = IS_CHAN_2GHZ(chan) ? 44 : 40;
	spur_freq_sd = ((bb_spur_off * 2048) / denominator) & 0x3ff;

	newVal = (AR_PHY_TIMING11_USE_SPUR_IN_AGC |
		  SM(spur_freq_sd, AR_PHY_TIMING11_SPUR_FREQ_SD) |
		  SM(spur_delta_phase, AR_PHY_TIMING11_SPUR_DELTA_PHASE));
	REG_WRITE(ah, AR_PHY_TIMING11, newVal);

	newVal = spur_subchannel_sd << AR_PHY_SFCORR_SPUR_SUBCHNL_SD_S;
	REG_WRITE(ah, AR_PHY_SFCORR_EXT, newVal);

	ar5008_hw_cmn_spur_mitigate(ah, chan, bin);

	REGWRITE_BUFFER_FLUSH(ah);
}

/* ar9002_hw_set_channel(), 2 GHz fractional-mode arm. */
static int ar9002_hw_set_channel(struct ath_hw *ah, struct ath9k_channel *chan)
{
	u16 bMode, fracMode, aModeRefSel = 0;
	u32 freq, channelSel = 0, reg32 = 0;
	struct chan_centers centers;
	unsigned int regWrites = 0;

	ath9k_hw_get_channel_centers(ah, chan, &centers);
	freq = centers.synth_center;

	reg32 = REG_READ(ah, AR_PHY_SYNTH_CONTROL);
	reg32 &= 0xc0000000;

	bMode = 1;
	fracMode = 1;
	aModeRefSel = 0;
	channelSel = CHANSEL_2G(freq);

	if (freq == 2484) {
		/* Enable channel spreading for channel 14 */
		REG_WRITE_ARRAY(&ah->iniCckfirJapan2484,
				1, regWrites);
	} else {
		REG_WRITE_ARRAY(&ah->iniCckfirNormal,
				1, regWrites);
	}

	reg32 = reg32 |
	    (bMode << 29) |
	    (fracMode << 28) | (aModeRefSel << 26) | (channelSel);

	REG_WRITE(ah, AR_PHY_SYNTH_CONTROL, reg32);

	ah->curchan = chan;

	return 0;
}

static void ar5008_hw_init_bb(struct ath_hw *ah,
			      struct ath9k_channel *chan)
{
	u32 synthDelay;

	synthDelay = REG_READ(ah, AR_PHY_RX_DELAY) & AR_PHY_RX_DELAY_DELAY;

	REG_WRITE(ah, AR_PHY_ACTIVE, AR_PHY_ACTIVE_EN);

	ath9k_hw_synth_delay(ah, chan, synthDelay);
}

static void ar5008_restore_chainmask(struct ath_hw *ah)
{
	int rx_chainmask = ah->rxchainmask;

	if ((rx_chainmask == 0x5) || (rx_chainmask == 0x3)) {
		REG_WRITE(ah, AR_PHY_RX_CHAINMASK, rx_chainmask);
		REG_WRITE(ah, AR_PHY_CAL_CHAINMASK, rx_chainmask);
	}
}

/* --------------------------------------------------------------------
 *  hw.c: MAC-side settings ath9k_hw_reset() makes
 * -------------------------------------------------------------------- */

static void ath9k_hw_init_mfp(struct ath_hw *ah)
{
	/* AR_SREV_9280_20_OR_LATER arm: CCMP AAD masks Retry, PwrMgt and
	 * MoreData in management frames; management crypto stays in software
	 * (sw_mgmt_crypto_* are false only for the frame paths the MAC
	 * handles, and this driver never hands it a protected management
	 * frame). */
	REG_RMW_FIELD(ah, AR_AES_MUTE_MASK1, AR_AES_MUTE_MASK1_FC_MGMT,
		      0xc7ffU);
}

static void ath9k_hw_set_operating_mode_sta(struct ath_hw *ah)
{
	u32 mask = AR_STA_ID1_STA_AP | AR_STA_ID1_ADHOC;
	u32 set = AR_STA_ID1_KSRCH_MODE;

	REG_CLR_BIT(ah, AR_CFG, AR_CFG_AP_ADHOC_INDICATION);
	REG_RMW(ah, AR_STA_ID1, set, mask);
}

static void ath9k_hw_set_clockrate(struct ath_hw *ah)
{
	struct ath9k_channel *chan = ah->curchan;
	unsigned int clockrate;

	/* AR9287 v1.3+ uses async FIFO and runs the MAC at 117 MHz */
	if (AR_SREV_9287(ah) && AR_SREV_9287_13_OR_LATER(ah))
		clockrate = 117;
	else if (!chan) /* should really check for CCK instead */
		clockrate = ATH9K_CLOCK_RATE_CCK;
	else
		clockrate = ATH9K_CLOCK_RATE_2GHZ_OFDM;

	ah->clockrate = clockrate;
}

static u32 ath9k_hw_mac_to_clks(struct ath_hw *ah, u32 usecs)
{
	return usecs * ah->clockrate;
}

static void ath9k_hw_init_global_settings(struct ath_hw *ah)
{
	const struct ath9k_channel *chan = ah->curchan;
	int acktimeout, ctstimeout, ack_offset = 0;
	int slottime;
	int sifstime;
	int rx_lat = 0, tx_lat = 0, eifs = 0;
	u32 reg, val;

	if (!chan)
		return;

	if (ah->misc_mode != 0)
		REG_SET_BIT(ah, AR_PCU_MISC, ah->misc_mode);

	sifstime = 10;

	if (AR_SREV_9287(ah) && AR_SREV_9287_13_OR_LATER(ah)) {
		eifs = AR_D_GBL_IFS_EIFS_ASYNC_FIFO;
		reg = AR_USEC_ASYNC_FIFO;
	} else {
		eifs = REG_READ(ah, AR_D_GBL_IFS_EIFS) / ah->clockrate;
		reg = REG_READ(ah, AR_USEC);
	}
	rx_lat = MS(reg, AR_USEC_RX_LAT);
	tx_lat = MS(reg, AR_USEC_TX_LAT);

	slottime = ah->slottime;

	/* As defined by IEEE 802.11-2007 17.3.8.6; coverage class 0. */
	acktimeout = slottime + sifstime + ack_offset;
	ctstimeout = acktimeout;

	/*
	 * Workaround for early ACK timeouts, add an offset to match the
	 * initval's 64us ack timeout value. Use 48us for the CTS timeout.
	 */
	acktimeout += 64 - sifstime - ah->slottime;
	ctstimeout += 48 - sifstime - ah->slottime;

	/* ath9k_hw_set_sifs_time() */
	val = ath9k_hw_mac_to_clks(ah, sifstime - 2);
	val = min(val, (u32) 0xFFFF);
	REG_WRITE(ah, AR_D_GBL_IFS_SIFS, val);
	/* ath9k_hw_setslottime() */
	val = ath9k_hw_mac_to_clks(ah, slottime);
	val = min(val, (u32) 0xFFFF);
	REG_WRITE(ah, AR_D_GBL_IFS_SLOT, val);
	/* ath9k_hw_set_ack_timeout() */
	val = ath9k_hw_mac_to_clks(ah, acktimeout);
	val = min(val, (u32) MS(0xFFFFFFFF, AR_TIME_OUT_ACK));
	REG_RMW_FIELD(ah, AR_TIME_OUT, AR_TIME_OUT_ACK, val);
	/* ath9k_hw_set_cts_timeout() */
	val = ath9k_hw_mac_to_clks(ah, ctstimeout);
	val = min(val, (u32) MS(0xFFFFFFFF, AR_TIME_OUT_CTS));
	REG_RMW_FIELD(ah, AR_TIME_OUT, AR_TIME_OUT_CTS, val);

	REG_WRITE(ah, AR_D_GBL_IFS_EIFS, ath9k_hw_mac_to_clks(ah, eifs));
	REG_RMW(ah, AR_USEC,
		(ah->clockrate - 1) |
		SM(rx_lat, AR_USEC_RX_LAT) |
		SM(tx_lat, AR_USEC_TX_LAT),
		AR_USEC_TX_LAT | AR_USEC_RX_LAT | AR_USEC_USEC);
}

static void ath9k_hw_init_qos(struct ath_hw *ah)
{
	ENABLE_REGWRITE_BUFFER(ah);

	REG_WRITE(ah, AR_MIC_QOS_CONTROL, 0x100aa);
	REG_WRITE(ah, AR_MIC_QOS_SELECT, 0x3210);

	REG_WRITE(ah, AR_QOS_NO_ACK,
		  SM(2, AR_QOS_NO_ACK_TWO_BIT) |
		  SM(5, AR_QOS_NO_ACK_BIT_OFF) |
		  SM(0, AR_QOS_NO_ACK_BYTE_OFF));

	REG_WRITE(ah, AR_TXOP_X, AR_TXOP_X_VAL);
	REG_WRITE(ah, AR_TXOP_0_3, 0xFFFFFFFF);
	REG_WRITE(ah, AR_TXOP_4_7, 0xFFFFFFFF);
	REG_WRITE(ah, AR_TXOP_8_11, 0xFFFFFFFF);
	REG_WRITE(ah, AR_TXOP_12_15, 0xFFFFFFFF);

	REGWRITE_BUFFER_FLUSH(ah);
}

/* ath9k_hw_set_dma(), pre-AR9300 arms: no RX buffer-size register, no
 * transmit status ring, and the AHB prefetch and FIFO trigger level. */
static void ath9k_hw_set_dma(struct ath_hw *ah)
{
	ENABLE_REGWRITE_BUFFER(ah);

	/*
	 * set AHB_MODE not to do cacheline prefetches
	*/
	REG_SET_BIT(ah, AR_AHB_MODE, AR_AHB_PREFETCH_RD_EN);

	/*
	 * let mac dma reads be in 128 byte chunks
	 */
	REG_RMW(ah, AR_TXCFG, AR_TXCFG_DMASZ_128B, AR_TXCFG_DMASZ_MASK);

	REGWRITE_BUFFER_FLUSH(ah);

	/*
	 * Restore TX Trigger Level to its pre-reset value.
	 */
	REG_RMW_FIELD(ah, AR_TXCFG, AR_FTRIG, ah->tx_trig_level);

	ENABLE_REGWRITE_BUFFER(ah);

	/*
	 * let mac dma writes be in 128 byte chunks
	 */
	REG_RMW(ah, AR_RXCFG, AR_RXCFG_DMASZ_128B, AR_RXCFG_DMASZ_MASK);

	/*
	 * Setup receive FIFO threshold to hold off TX activities
	 */
	REG_WRITE(ah, AR_RXFIFO_CFG, 0x200);

	/*
	 * reduce the number of usable entries in PCU TXBUF to avoid
	 * wrap around issues.
	 */
	REG_WRITE(ah, AR_PCU_TXBUF_CTRL, AR_PCU_TXBUF_CTRL_USABLE_SIZE);

	REGWRITE_BUFFER_FLUSH(ah);
}

/* ath9k_hw_init_interrupt_masks().  The miniport polls the descriptors and
 * never takes an interrupt from this chip, so where upstream programs an
 * IMR it is cleared and the global enable stays off: a line-based PCI card
 * that asserted INTA# with nobody acknowledging it would storm the line it
 * shares.  The sync-cause bookkeeping is kept, because the reset path
 * reads it (ath9k_hw_set_reset). */
static void ath9k_hw_init_interrupt_masks(struct ath_hw *ah)
{
	REG_WRITE(ah, AR_IER, AR_IER_DISABLE);
	REG_WRITE(ah, AR_IMR, 0);
	REG_WRITE(ah, AR_IMR_S2, 0);

	REG_WRITE(ah, AR_INTR_SYNC_CAUSE(ah), 0xFFFFFFFF);
	REG_WRITE(ah, AR_INTR_SYNC_ENABLE(ah), AR_INTR_SYNC_DEFAULT);
	REG_WRITE(ah, AR_INTR_SYNC_MASK(ah), 0);
}

/* --------------------------------------------------------------------
 *  Calibration: ar9002_hw_init_cal() and calib.c
 * -------------------------------------------------------------------- */

/* ar9285_hw_pa_cal(), which ar9002_hw_pa_cal() runs for every part with
 * AR_SREV_9285_12_OR_LATER(), a `macVersion >= 0xC0' test the AR9287
 * (0x180) passes.  is_reset is always true here, so the skip-count
 * bookkeeping of the periodic arm collapses. */
static void ar9285_hw_pa_cal(struct ath_hw *ah, bool is_reset)
{
	u32 regVal;
	int i, offset, offs_6_1, offs_0;
	u32 ccomp_org, reg_field;
	u32 regList[][2] = {
		{ 0x786c, 0 },
		{ 0x7854, 0 },
		{ 0x7820, 0 },
		{ 0x7824, 0 },
		{ 0x7868, 0 },
		{ 0x783c, 0 },
		{ 0x7838, 0 },
	};

	UNREFERENCED_PARAMETER(is_reset);

	/* PA CAL is not needed for high power solution.  The AR9287 EEPROM
	 * reports EEP_TXGAIN_TYPE as 0, so this never returns early. */
	if (ath9k_hw_ar9287_get_eeprom(ah, EEP_TXGAIN_TYPE) ==
	    AR5416_EEP_TXGAIN_HIGH_POWER)
		return;

	for (i = 0; i < (int)ARRAY_SIZE(regList); i++)
		regList[i][1] = REG_READ(ah, regList[i][0]);

	regVal = REG_READ(ah, 0x7834);
	regVal &= (~(0x1));
	REG_WRITE(ah, 0x7834, regVal);
	regVal = REG_READ(ah, 0x9808);
	regVal |= (0x1 << 27);
	REG_WRITE(ah, 0x9808, regVal);

	REG_RMW_FIELD(ah, AR9285_AN_TOP3, AR9285_AN_TOP3_PWDDAC, 1);
	REG_RMW_FIELD(ah, AR9285_AN_RXTXBB1, AR9285_AN_RXTXBB1_PDRXTXBB1, 1);
	REG_RMW_FIELD(ah, AR9285_AN_RXTXBB1, AR9285_AN_RXTXBB1_PDV2I, 1);
	REG_RMW_FIELD(ah, AR9285_AN_RXTXBB1, AR9285_AN_RXTXBB1_PDDACIF, 1);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G2, AR9285_AN_RF2G2_OFFCAL, 0);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G7, AR9285_AN_RF2G7_PWDDB, 0);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G1, AR9285_AN_RF2G1_ENPACAL, 0);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G1, AR9285_AN_RF2G1_PDPADRV1, 0);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G1, AR9285_AN_RF2G1_PDPADRV2, 0);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G1, AR9285_AN_RF2G1_PDPAOUT, 0);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G8, AR9285_AN_RF2G8_PADRVGN2TAB0, 7);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G7, AR9285_AN_RF2G7_PADRVGN2TAB0, 0);
	ccomp_org = MS(REG_READ(ah, AR9285_AN_RF2G6), AR9285_AN_RF2G6_CCOMP);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G6, AR9285_AN_RF2G6_CCOMP, 0xf);

	REG_WRITE(ah, AR9285_AN_TOP2, 0xca0358a0);
	udelay(30);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G6, AR9285_AN_RF2G6_OFFS, 0);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_PDVCCOMP, 0);

	for (i = 6; i > 0; i--) {
		regVal = REG_READ(ah, 0x7834);
		regVal |= (1 << (19 + i));
		REG_WRITE(ah, 0x7834, regVal);
		udelay(1);
		regVal = REG_READ(ah, 0x7834);
		regVal &= (~(0x1 << (19 + i)));
		reg_field = MS(REG_READ(ah, 0x7840), AR9285_AN_RXTXBB1_SPARE9);
		regVal |= (reg_field << (19 + i));
		REG_WRITE(ah, 0x7834, regVal);
	}

	REG_RMW_FIELD(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_PDVCCOMP, 1);
	udelay(1);
	reg_field = MS(REG_READ(ah, AR9285_AN_RF2G9), AR9285_AN_RXTXBB1_SPARE9);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_PDVCCOMP, reg_field);
	offs_6_1 = MS(REG_READ(ah, AR9285_AN_RF2G6), AR9285_AN_RF2G6_OFFS);
	offs_0   = MS(REG_READ(ah, AR9285_AN_RF2G3), AR9285_AN_RF2G3_PDVCCOMP);

	offset = (offs_6_1<<1) | offs_0;
	offset = offset - 0;
	offs_6_1 = offset>>1;
	offs_0 = offset & 1;

	REG_RMW_FIELD(ah, AR9285_AN_RF2G6, AR9285_AN_RF2G6_OFFS, offs_6_1);
	REG_RMW_FIELD(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_PDVCCOMP, offs_0);

	regVal = REG_READ(ah, 0x7834);
	regVal |= 0x1;
	REG_WRITE(ah, 0x7834, regVal);
	regVal = REG_READ(ah, 0x9808);
	regVal &= (~(0x1 << 27));
	REG_WRITE(ah, 0x9808, regVal);

	for (i = 0; i < (int)ARRAY_SIZE(regList); i++)
		REG_WRITE(ah, regList[i][0], regList[i][1]);

	REG_RMW_FIELD(ah, AR9285_AN_RF2G6, AR9285_AN_RF2G6_CCOMP, ccomp_org);

	if (ah->log_detail)
		DPRINT1("AR9287: PA calibration offset %d\n", offset);
}

static void ath9k_hw_start_nfcal(struct ath_hw *ah, bool update)
{
	REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah),
		    AR_PHY_AGC_CONTROL_ENABLE_NF);

	if (update)
		REG_CLR_BIT(ah, AR_PHY_AGC_CONTROL(ah),
		    AR_PHY_AGC_CONTROL_NO_UPDATE_NF);
	else
		REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah),
		    AR_PHY_AGC_CONTROL_NO_UPDATE_NF);

	REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah), AR_PHY_AGC_CONTROL_NF);
}

/* calib.c ath9k_hw_loadnf() with no caldata: every chain is seeded with
 * the nominal noise floor (no per-chain calibrated value is known). */
static int ath9k_hw_loadnf(struct ath_hw *ah, struct ath9k_channel *chan)
{
	unsigned i, j;
	u8 chainmask = (ah->rxchainmask << 3) | ah->rxchainmask;
	s16 default_nf = ah->nf_2g.nominal;
	u32 bb_agc_ctl = REG_READ(ah, AR_PHY_AGC_CONTROL(ah));

	UNREFERENCED_PARAMETER(chan);

	for (i = 0; i < NUM_NF_READINGS; i++) {
		if (chainmask & (1 << i)) {
			s16 nfval;

			if ((i >= AR5416_MAX_CHAINS) && !IS_CHAN_HT40(chan))
				continue;

			nfval = default_nf;

			REG_RMW(ah, ah->nf_regs[i],
				(((u32) nfval << 1) & 0x1ff), 0x1ff);
		}
	}

	/*
	 * stop NF cal if ongoing to ensure NF load completes immediately
	 * (or after end rx/tx frame if ongoing)
	 */
	if (bb_agc_ctl & AR_PHY_AGC_CONTROL_NF) {
		REG_CLR_BIT(ah, AR_PHY_AGC_CONTROL(ah), AR_PHY_AGC_CONTROL_NF);
	}

	/*
	 * Load software filtered NF value into baseband internal minCCApwr
	 * variable.
	 */
	REG_CLR_BIT(ah, AR_PHY_AGC_CONTROL(ah),
		    AR_PHY_AGC_CONTROL_ENABLE_NF);
	REG_CLR_BIT(ah, AR_PHY_AGC_CONTROL(ah),
		    AR_PHY_AGC_CONTROL_NO_UPDATE_NF);
	REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah), AR_PHY_AGC_CONTROL_NF);

	/*
	 * Wait for load to complete, should be fast, a few 10s of us.
	 * The max delay was changed from an original 250us to 22.2 msec.
	 * This would increase timeout to the longest possible frame
	 * (11n max length 22.1 msec)
	 */
	for (j = 0; j < 22200; j++) {
		if ((REG_READ(ah, AR_PHY_AGC_CONTROL(ah)) &
			      AR_PHY_AGC_CONTROL_NF) == 0)
			break;
		udelay(10);
	}

	/*
	 * Restart NF so it can continue.
	 */
	if (bb_agc_ctl & AR_PHY_AGC_CONTROL_NF) {
		if (bb_agc_ctl & AR_PHY_AGC_CONTROL_ENABLE_NF)
			REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah),
				    AR_PHY_AGC_CONTROL_ENABLE_NF);
		if (bb_agc_ctl & AR_PHY_AGC_CONTROL_NO_UPDATE_NF)
			REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah),
				    AR_PHY_AGC_CONTROL_NO_UPDATE_NF);
		REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah), AR_PHY_AGC_CONTROL_NF);
	}

	if (j == 22200) {
		DPRINT1("AR9287: timeout while waiting for nf to load: "
			"AR_PHY_AGC_CONTROL=0x%x\n",
			REG_READ(ah, AR_PHY_AGC_CONTROL(ah)));
		return -1;
	}

	/*
	 * Restore maxCCAPower register parameter again so that we're not capped
	 * by the median we just loaded.  This will be initial (and max) value
	 * of next noise floor calibration the baseband does.
	 */
	for (i = 0; i < NUM_NF_READINGS; i++) {
		if (chainmask & (1 << i)) {
			if ((i >= AR5416_MAX_CHAINS) && !IS_CHAN_HT40(chan))
				continue;

			REG_RMW(ah, ah->nf_regs[i],
					(((u32) (-50) << 1) & 0x1ff), 0x1ff);
		}
	}

	return 0;
}

/* ar9002_hw_init_cal(), the AR9280-and-later arm.  The periodic IQ and
 * ADC DC calibrations it queues at the end are not run (see the header). */
static bool ar9002_hw_init_cal(struct ath_hw *ah, struct ath9k_channel *chan)
{
	REG_SET_BIT(ah, AR_PHY_AGC_CONTROL(ah),
		    AR_PHY_AGC_CONTROL_FLTR_CAL);

	/* Calibrate the AGC */
	REG_WRITE(ah, AR_PHY_AGC_CONTROL(ah),
		  REG_READ(ah, AR_PHY_AGC_CONTROL(ah)) |
		  AR_PHY_AGC_CONTROL_CAL);

	/* Poll for offset calibration complete */
	if (!ath9k_hw_wait(ah, AR_PHY_AGC_CONTROL(ah),
			   AR_PHY_AGC_CONTROL_CAL,
			   0, AH_WAIT_TIMEOUT)) {
		DPRINT1("AR9287: offset calibration failed to complete in %d ms; "
			"noisy environment?  AR_PHY_AGC_CONTROL=0x%08x\n",
			AH_WAIT_TIMEOUT / 1000,
			REG_READ(ah, AR_PHY_AGC_CONTROL(ah)));
		return false;
	}

	REG_CLR_BIT(ah, AR_PHY_AGC_CONTROL(ah),
		    AR_PHY_AGC_CONTROL_FLTR_CAL);

	/* Do PA Calibration */
	ar9285_hw_pa_cal(ah, true);
	ath9k_hw_loadnf(ah, chan);
	ath9k_hw_start_nfcal(ah, true);

	return true;
}

/* --------------------------------------------------------------------
 *  Context setup shared by init and every bring-up
 * -------------------------------------------------------------------- */

/* hw.c fixup_chainmask(). */
static u8 fixup_chainmask(u8 chip_chainmask, u8 eeprom_chainmask)
{
	eeprom_chainmask &= chip_chainmask;
	if (eeprom_chainmask)
		return eeprom_chainmask;
	else
		return chip_chainmask;
}

/* The parts of ath9k_hw_init_defaults(), ath9k_hw_init_config(),
 * ar9002_hw_attach_ops() and ath9k_hw_fill_cap_info() a reset depends on.
 * Cheap and derived only from the chip revision and the EEPROM image, so it
 * is redone after every re-attach rather than carried across it. */
static void ar9002_hw_setup_context(struct ath_hw *ah)
{
	/* AR_SREV_9280_20_OR_LATER and not AR9300: two chains. */
	const u8 chip_chainmask = 3;
	static const u32 ar5416_cca_regs[6] = {
		AR_PHY_CCA,
		AR_PHY_CH1_CCA,
		AR_PHY_CH2_CCA,
		AR_PHY_EXT_CCA,
		AR_PHY_CH1_EXT_CCA,
		AR_PHY_CH2_EXT_CCA
	};

	ah->analog_shiftreg = true;
	ah->slottime = 9;
	ah->tx_trig_level = (AR_FTRIG_512B >> AR_FTRIG_S);
	ah->misc_mode = AR_PCU_MIC_NEW_LOC_ENA;

	ar9002_hw_init_mode_regs(ah);
	ar9002_hw_init_mode_gain_regs(ah);

	/* ar9002_hw_set_nf_limits(), AR9287 arm */
	ah->nf_2g.max = AR_PHY_CCA_MAX_GOOD_VAL_9287_2GHZ;
	ah->nf_2g.min = AR_PHY_CCA_MIN_GOOD_VAL_9287_2GHZ;
	ah->nf_2g.nominal = AR_PHY_CCA_NOM_VAL_9287_2GHZ;
	RtlCopyMemory(ah->nf_regs, ar5416_cca_regs, sizeof(ah->nf_regs));

	if (ah->eeprom_valid) {
		ah->caps.tx_chainmask = fixup_chainmask(chip_chainmask,
			(u8)ath9k_hw_ar9287_get_eeprom(ah, EEP_TX_MASK));
		ah->caps.rx_chainmask = fixup_chainmask(chip_chainmask,
			(u8)ath9k_hw_ar9287_get_eeprom(ah, EEP_RX_MASK));
	} else {
		ah->caps.tx_chainmask = chip_chainmask;
		ah->caps.rx_chainmask = chip_chainmask;
	}
	ah->txchainmask = ah->caps.tx_chainmask;
	ah->rxchainmask = ah->caps.rx_chainmask;
}

/* --------------------------------------------------------------------
 *  Entry points (hw_reset.c dispatches here for !AR_SREV_9300_20_OR_LATER)
 * -------------------------------------------------------------------- */

/*
 * The one-time part of ath9k_hw_init() for an AR9002 part: power-on reset,
 * wake, the register self-test, the radio claim and the EEPROM.  Every step
 * logs its outcome, because on the target machine the boot log is all there
 * is.  Returns false if the chip cannot be driven at all; an EEPROM that
 * does not validate is reported through ah->eeprom_valid instead, and the
 * caller decides (no EEPROM means no MAC address, which is fatal there).
 */
bool ar9002_hw_context_init(struct ath_hw *ah)
{
	u32 phyRev;

	DPRINT1("AR9287: init: macVersion 0x%03x macRev %u devid 0x%04x "
		"pciexpress %d\n",
		ah->hw_version.macVersion, ah->hw_version.macRev,
		ah->hw_version.devid, ah->is_pciexpress ? 1 : 0);

	if (!ath9k_hw_set_reset_reg(ah, ATH9K_RESET_POWER_ON)) {
		DPRINT1("AR9287: init: power-on reset failed\n");
		return false;
	}

	if (!ath9k_hw_set_power_awake(ah)) {
		DPRINT1("AR9287: init: chip will not wake, AR_RTC_STATUS=0x%08x\n",
			REG_READ(ah, AR_RTC_STATUS(ah)));
		return false;
	}

	phyRev = REG_READ(ah, AR_PHY_CHIP_ID);
	ah->hw_version.phyRev = (u16)phyRev;

	if (!ath9k_hw_chip_test(ah)) {
		DPRINT1("AR9287: init: register self-test failed\n");
		return false;
	}

	if (!ar9002_hw_rf_claim(ah)) {
		DPRINT1("AR9287: init: radio not claimed\n");
		return false;
	}

	DPRINT1("AR9287: init: AR_SREV=0x%08x AR_PHY_CHIP_ID=0x%08x "
		"radio rev 0x%02x\n",
		REG_READ(ah, AR_SREV(ah)), phyRev,
		ah->hw_version.analog5GhzRev);

	if (!ar9287_hw_eeprom_restore(ah))
		DPRINT1("AR9287: init: no usable EEPROM image\n");

	ar9002_hw_setup_context(ah);

	DPRINT1("AR9287: init: chainmask tx 0x%x rx 0x%x, MAC clock %s\n",
		ah->txchainmask, ah->rxchainmask,
		AR_SREV_9287_13_OR_LATER(ah) ? "117 MHz async FIFO" : "44 MHz");
	return true;
}

/* The MAC address ath9k_hw_init_macaddr() reads, big-endian per word. */
bool ar9002_hw_get_macaddr(struct ath_hw *ah, u8 *mac)
{
	static const u32 EEP_MAC[] = { EEP_MAC_LSW, EEP_MAC_MID, EEP_MAC_MSW };
	u16 eeval;
	int i;

	if (!ah->eeprom_valid)
		return false;

	for (i = 0; i < 3; i++) {
		eeval = (u16)ath9k_hw_ar9287_get_eeprom(ah, EEP_MAC[i]);
		mac[2 * i] = (u8)(eeval >> 8);
		mac[2 * i + 1] = (u8)(eeval & 0xff);
	}

	/* is_valid_ether_addr(): not multicast, not all-zero. */
	if ((mac[0] & 0x01) ||
	    (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0)
		return false;

	return true;
}

/*
 * ath9k_hw_reset() for an AR9002 part, condensed to what a station that
 * polls its rings needs, in upstream order.  The miniport afterwards
 * programs the station address, BSSID, queue 0 and the receive ring
 * (AR9485ProgramMacState / AR9485ArmReceiver), the parts ath9k does from
 * ath9k_hw_reset_opmode()/ath9k_hw_init_queues() and the RX start path.
 */
/* Channels whose first bring-up has been logged in detail (bit n for
 * 2.4 GHz channel n).  Driver-global on purpose: the context is wiped on
 * every bring-up. */
static ULONG ar9002_logged_channels;

bool ar9002_hw_phy_bringup(struct ath_hw *ah, u16 channel_mhz)
{
	struct ath9k_channel *chan = &ah->channel_store;
	u32 saveDefAntenna, saveLedState, macStaId1;
	ULONG chbit = (channel_mhz == 2484) ? (1u << 14) :
		      (channel_mhz > 2407 && channel_mhz < 2484) ?
		      (1u << ((channel_mhz - 2407) / 5)) : (1u << 15);

	chan->channel = channel_mhz;
	chan->channelFlags = 0;
	ah->curchan = chan;

	ah->log_detail = !(ar9002_logged_channels & chbit);
	ar9002_logged_channels |= chbit;

	ar9002_hw_setup_context(ah);

	if (!ath9k_hw_set_power_awake(ah)) {
		DPRINT1("AR9287: chip will not wake up\n");
		return false;
	}

	saveDefAntenna = REG_READ(ah, AR_DEF_ANTENNA);
	if (saveDefAntenna == 0)
		saveDefAntenna = 1;

	macStaId1 = REG_READ(ah, AR_STA_ID1) & AR_STA_ID1_BASE_RATE_11B;

	saveLedState = REG_READ(ah, AR_CFG_LED) &
		(AR_CFG_LED_ASSOC_CTL | AR_CFG_LED_MODE_SEL |
		 AR_CFG_LED_BLINK_THRESH_SEL | AR_CFG_LED_BLINK_SLOW);

	ar5008_hw_mark_phy_inactive(ah);

	if (!ath9k_hw_chip_reset(ah, chan)) {
		DPRINT1("AR9287: chip reset failed\n");
		return false;
	}

	/* AR_SREV_9280_20_OR_LATER */
	REG_SET_BIT(ah, AR_GPIO_INPUT_EN_VAL(ah), AR_GPIO_JTAG_DISABLE);

	ar9002_hw_enable_async_fifo(ah);

	if (ar5008_hw_process_ini(ah, chan) != 0) {
		DPRINT1("AR9287: initvals programming failed\n");
		return false;
	}

	ar5008_hw_set_rfmode(ah, chan);

	ath9k_hw_init_mfp(ah);

	ar5008_hw_set_delta_slope(ah, chan);
	ar9002_hw_spur_mitigate(ah, chan);

	if (ah->eeprom_valid)
		ath9k_hw_ar9287_set_board_values(ah, chan);
	else
		DPRINT1("AR9287: no EEPROM image; board values not applied\n");

	/* ath9k_hw_reset_opmode(): the station address, BSSID mask and AID
	 * are the miniport's; the antenna, the base-rate bit and the opmode
	 * are restored here. */
	REG_RMW(ah, AR_STA_ID1, macStaId1, 0);
	REG_WRITE(ah, AR_DEF_ANTENNA, saveDefAntenna);
	ath9k_hw_set_operating_mode_sta(ah);

	ar9002_hw_set_channel(ah, chan);

	ath9k_hw_set_clockrate(ah);

	ath9k_hw_init_interrupt_masks(ah);
	ath9k_hw_init_qos(ah);

	ath9k_hw_init_global_settings(ah);

	if (AR_SREV_9287(ah) && AR_SREV_9287_13_OR_LATER(ah)) {
		REG_SET_BIT(ah, AR_MAC_PCU_LOGIC_ANALYZER,
			    AR_MAC_PCU_LOGIC_ANALYZER_DISBUG20768);
		REG_RMW_FIELD(ah, AR_AHB_MODE, AR_AHB_CUSTOM_BURST_EN,
			      AR_AHB_CUSTOM_BURST_ASYNC_FIFO_VAL);
		REG_SET_BIT(ah, AR_PCU_MISC_MODE2,
			    AR_PCU_MISC_MODE2_ENABLE_AGGWEP);
	}

	REG_SET_BIT(ah, AR_STA_ID1, AR_STA_ID1_PRESERVE_SEQNUM);

	ath9k_hw_set_dma(ah);

	REG_WRITE(ah, AR_OBS(ah), 8);

	/* ah->config.rx_intr_mitigation is true upstream. */
	REG_RMW_FIELD(ah, AR_RIMT, AR_RIMT_LAST, 250);
	REG_RMW_FIELD(ah, AR_RIMT, AR_RIMT_FIRST, 700);

	ar5008_hw_init_bb(ah, chan);

	if (!ar9002_hw_init_cal(ah, chan)) {
		DPRINT1("AR9287: init calibration failed on %u MHz\n",
			channel_mhz);
		return false;
	}

	ar5008_restore_chainmask(ah);
	REG_WRITE(ah, AR_CFG_LED, saveLedState | AR_CFG_SCLK_32KHZ);

	if (ah->log_detail) {
		DPRINT1("AR9287: PHY up %u MHz SYNTH 0x%08x ACTIVE %u AGC 0x%08x "
			"RTC 0x%x\n",
			channel_mhz,
			REG_READ(ah, AR_PHY_SYNTH_CONTROL),
			REG_READ(ah, AR_PHY_ACTIVE),
			REG_READ(ah, AR_PHY_AGC_CONTROL(ah)),
			REG_READ(ah, AR_RTC_STATUS(ah)));
		DPRINT1("AR9287: CCA 0x%08x/0x%08x TX_RATE1 0x%08x RATE3 0x%08x "
			"TPCRG1 0x%08x\n",
			REG_READ(ah, AR_PHY_CCA),
			REG_READ(ah, AR_PHY_CH1_CCA),
			REG_READ(ah, AR_PHY_POWER_TX_RATE1),
			REG_READ(ah, AR_PHY_POWER_TX_RATE3),
			REG_READ(ah, AR_PHY_TPCRG1));
	}

	return true;
}
