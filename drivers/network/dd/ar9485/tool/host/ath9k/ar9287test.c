/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Host test of the AR9287 (AR9002 family) hardware layer.
 *
 * The real ath9k/ sources -- every file the driver links, AR9300 ones
 * included -- run here against a simulated register file: a BAR-sized array
 * with the handful of registers that answer back (AR_SREV, the RTC status,
 * the serial EEPROM behind AR_EEPROM_STATUS_DATA, the AGC calibration bit)
 * behaving the way the chip does.  What is checked is what the driver can
 * get wrong without any hardware to say so: the EEPROM image is read from
 * the right words, validated, byte-swapped and rejected the way ath9k does
 * it; the MAC address and chain masks come out of it; the synthesiser word
 * for each channel, the per-rate transmit power with its regulatory clamps,
 * the open-loop power control and the board values land in the registers
 * upstream programs; and the whole AR9287 initvals table is written.
 *
 * Build and run: tool/host/ath9k/build-and-run.sh
 */

#include <stdarg.h>

#include "../../../ath9k/hw_ar9002.h"
#include "../../../ath9k/ar9287_initvals.h"
#include "../../../ath9k/mac_desc.h"

unsigned long long HostStalledMicroseconds;

static int Verbose;
static int Failures;
static int Checks;

int HostDbgPrint(const char *Format, ...)
{
    va_list Args;

    if (!Verbose)
        return 0;
    va_start(Args, Format);
    vprintf(Format, Args);
    va_end(Args);
    return 0;
}

#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        Checks++;                                                           \
        if (!(cond)) {                                                      \
            Failures++;                                                     \
            printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);          \
            printf(__VA_ARGS__);                                            \
            printf("\n");                                                   \
        }                                                                   \
    } while (0)

/* ------------------------------------------------------------------ */
/*  The simulated chip                                                 */
/* ------------------------------------------------------------------ */

#define BAR_LEN         0x10000         /* the AR9287's BAR0 is 64 KiB */
#define EEP_WORDS       0x400

static ULONG Bar[BAR_LEN / 4];
static USHORT Eeprom[EEP_WORDS];
static ULONG SrevValue;
static ULONG EepromStatus;
static unsigned WriteCount[BAR_LEN / 4];

/* The AR9300-family AGC control register (AR9003_PHY_AGC_CONTROL).  Its
 * noise-floor bit clears at once unless NfHold says the measurement is
 * still running; the low 9 bits of every AR_PHY_CCA_0 write are logged,
 * since the value the baseband was given is overwritten right after. */
#define AR9003_AGC      0xa2c4
#define AR_PHY_CCA_0    0x9e1c      /* ar9003_phy.h; clashes with ar9002_phy.h */
static int NfHold;
static int CcaLog[64];
static int CcaLogCount;

#define REG(off) Bar[(off) / 4]

static ULONG Offset(volatile ULONG *Address)
{
    return (ULONG)((volatile UCHAR *)Address - (volatile UCHAR *)Bar);
}

ULONG HostRegRead(volatile ULONG *Address)
{
    ULONG Off = Offset(Address);

    if (Off == 0x4020)                          /* AR_SREV */
        return SrevValue;
    if (Off == 0x7044)                          /* AR_RTC_STATUS */
        return 0x2;                             /* AR_RTC_STATUS_ON */
    if (Off >= 0x2000 && Off < 0x2000 + EEP_WORDS * 4)
    {
        /* ath_pci_eeprom_read(): the access is started by reading the
         * word's window address; the data appears in the status register
         * with BUSY and PROT_ACCESS clear. */
        EepromStatus = Eeprom[(Off - 0x2000) / 4];
        return 0;
    }
    if (Off == 0x407c)                          /* AR_EEPROM_STATUS_DATA */
        return EepromStatus;
    return *Address;
}

void HostRegWrite(volatile ULONG *Address, ULONG Value)
{
    ULONG Off = Offset(Address);

    WriteCount[Off / 4]++;
    if (Off == 0x9860)
    {
        /* AR_PHY_AGC_CONTROL: the AGC and noise-floor calibrations
         * complete instantly. */
        Value &= ~(AR_PHY_AGC_CONTROL_CAL | AR_PHY_AGC_CONTROL_NF);
    }
    if (Off == AR9003_AGC && !NfHold)
        Value &= ~(AR_PHY_AGC_CONTROL_CAL | AR_PHY_AGC_CONTROL_NF);
    if (Off == AR_PHY_CCA_0 && CcaLogCount < 64)
    {
        int v = Value & 0x1ff;
        CcaLog[CcaLogCount++] = ((v & 0x100) ? v - 0x200 : v) / 2;
    }
    *Address = Value;
}

/* AR_SREV for an AR9287 (macVersion 0x180) of the given revision, in the
 * AR9280-and-later layout (low byte 0xff); HOST_MODE set means PCI. */
static ULONG MakeSrev(ULONG Rev, int Pci)
{
    return (0x180u << AR_SREV_TYPE2_S) | (Rev << AR_SREV_REVISION2_S) |
           (Pci ? AR_SREV_TYPE2_HOST_MODE : 0) | 0xff;
}

static void ResetChip(ULONG Srev)
{
    memset(Bar, 0, sizeof(Bar));
    memset(WriteCount, 0, sizeof(WriteCount));
    SrevValue = Srev;
    NfHold = 0;
    CcaLogCount = 0;
}

/* ------------------------------------------------------------------ */
/*  A synthetic AR9287 EEPROM                                          */
/* ------------------------------------------------------------------ */

static const UCHAR TestMac[6] = { 0x00, 0x1d, 0x0f, 0x12, 0x34, 0x56 };

typedef struct
{
    UCHAR TargetPower;          /* half-dB, every rate */
    int   OpenLoop;
    int   Ctl11gEdge2412;       /* 0: no CTL entry */
    int   ByteSwapped;
    int   BadChecksum;
    int   BadVersion;
} EEP_PARAMS;

static void SetFixedChecksum(struct ar9287_eeprom *Eep)
{
    USHORT *Words = (USHORT *)Eep;
    ULONG Count = sizeof(*Eep) / 2, i;
    USHORT Sum = 0;

    Eep->baseEepHeader.checksum = 0;
    for (i = 0; i < Count; i++)
        Sum ^= Words[i];
    Eep->baseEepHeader.checksum = (USHORT)(Sum ^ 0xffff);
}

static void BuildEeprom(const EEP_PARAMS *P, struct ar9287_eeprom *Out)
{
    struct ar9287_eeprom Eep;
    struct base_eep_ar9287_header *B = &Eep.baseEepHeader;
    struct modal_eep_ar9287_header *M = &Eep.modalHeader;
    int i, c;

    memset(&Eep, 0, sizeof(Eep));
    B->length = sizeof(Eep);
    B->version = (USHORT)(((P->BadVersion ? 0xD : AR9287_EEP_VER) << 12) | 3);
    B->opCapFlags = AR5416_OPFLAGS_11G;
    B->regDmn[0] = 0x0037;
    memcpy(B->macAddr, TestMac, 6);
    B->txMask = 3;
    B->rxMask = 3;
    B->openLoopPwrCntl = (UCHAR)P->OpenLoop;
    B->pwrTableOffset = AR9287_PWR_TABLE_OFFSET_DB;
    B->tempSensSlope = 6;

    M->antCtrlChain[0] = 0x00000151;
    M->antCtrlChain[1] = 0x00000152;
    M->antCtrlCommon = 0x00000210;
    M->antennaGainCh[0] = 2;
    M->antennaGainCh[1] = 1;
    M->switchSettling = 0x2d;
    M->txRxAttenCh[0] = 0x14;
    M->txRxAttenCh[1] = 0x15;
    M->rxTxMarginCh[0] = 0x0e;
    M->rxTxMarginCh[1] = 0x0f;
    M->adcDesiredSize = -30;
    M->txEndToXpaOff = 0;
    M->txEndToRxOn = 2;
    M->txFrameToXpaOn = 0x0e;
    M->thresh62 = 0x1c;
    M->xpdGain = 0x0c;              /* PD gains 2 and 3 */
    M->pdGainOverlap = 10;
    M->xpaBiasLvl = 2;
    M->txFrameToDataStart = 0x0e;
    M->txFrameToPaOn = 0x0e;
    M->bswAtten[0] = M->bswAtten[1] = 0;
    M->bswMargin[0] = M->bswMargin[1] = 0;
    M->db1 = 5;
    M->db2 = 4;
    M->ob_cck = 3;
    M->ob_psk = 3;
    M->ob_qam = 3;
    M->ob_pal_off = 3;
    for (i = 0; i < AR_EEPROM_MODAL_SPURS; i++)
        M->spurChans[i].spurChan = 0x8000;      /* AR_NO_SPUR */

    Eep.calFreqPier2G[0] = FREQ2FBIN(2412, 1);
    Eep.calFreqPier2G[1] = FREQ2FBIN(2437, 1);
    Eep.calFreqPier2G[2] = FREQ2FBIN(2472, 1);
    for (c = 0; c < AR9287_MAX_CHAINS; c++)
    {
        for (i = 0; i < AR9287_NUM_2G_CAL_PIERS; i++)
        {
            union cal_data_per_freq_ar9287_u *Pier = &Eep.calPierData2G[c][i];

            if (P->OpenLoop)
            {
                Pier->calDataOpen.pwrPdg[0][0] = (UCHAR)(20 + 2 * i + c);
                Pier->calDataOpen.vpdPdg[0][0] = (UCHAR)(90 + i);
            }
            else
            {
                int g;
                for (g = 0; g < AR5416_NUM_PD_GAINS; g++)
                {
                    Pier->calDataClose.pwrPdg[g][0] = (UCHAR)(10 + 8 * g);
                    Pier->calDataClose.vpdPdg[g][0] = (UCHAR)(40 + 30 * g);
                }
            }
        }
    }

    for (i = 0; i < AR9287_NUM_2G_CCK_TARGET_POWERS; i++)
    {
        Eep.calTargetPowerCck[i].bChannel = Eep.calFreqPier2G[i];
        memset(Eep.calTargetPowerCck[i].tPow2x, P->TargetPower, 4);
        Eep.calTargetPower2G[i].bChannel = Eep.calFreqPier2G[i];
        memset(Eep.calTargetPower2G[i].tPow2x, P->TargetPower, 4);
        Eep.calTargetPower2GHT20[i].bChannel = Eep.calFreqPier2G[i];
        memset(Eep.calTargetPower2GHT20[i].tPow2x, P->TargetPower, 8);
        Eep.calTargetPower2GHT40[i].bChannel = Eep.calFreqPier2G[i];
        memset(Eep.calTargetPower2GHT40[i].tPow2x, P->TargetPower, 8);
    }

    if (P->Ctl11gEdge2412)
    {
        /* One FCC 11g CTL (0x10 | CTL_11G): a band edge at 2412 MHz that
         * caps the OFDM rates there, the same for both chain counts. */
        Eep.ctlIndex[0] = 0x10 | CTL_11G;
        for (c = 0; c < AR9287_MAX_CHAINS; c++)
        {
            Eep.ctlData[0].ctlEdges[c][0].bChannel = FREQ2FBIN(2412, 1);
            Eep.ctlData[0].ctlEdges[c][0].ctl = (UCHAR)P->Ctl11gEdge2412;
            Eep.ctlData[0].ctlEdges[c][1].bChannel = FREQ2FBIN(2472, 1);
            Eep.ctlData[0].ctlEdges[c][1].ctl = 0x40 | 60;
            for (i = 2; i < AR9287_NUM_BAND_EDGES; i++)
                Eep.ctlData[0].ctlEdges[c][i].bChannel = AR5416_BCHAN_UNUSED;
        }
    }

    SetFixedChecksum(&Eep);
    if (P->BadChecksum)
        Eep.baseEepHeader.checksum ^= 0x0100;
    *Out = Eep;
}

static void LoadEeprom(const EEP_PARAMS *P)
{
    struct ar9287_eeprom Eep;
    const USHORT *Words = (const USHORT *)&Eep;
    ULONG i, Count = sizeof(Eep) / 2;

    BuildEeprom(P, &Eep);
    memset(Eeprom, 0xff, sizeof(Eeprom));
    Eeprom[0] = AR5416_EEPROM_MAGIC;
    for (i = 0; i < Count; i++)
        Eeprom[AR9287_EEP_START_LOC + i] = Words[i];

    if (P->ByteSwapped)
    {
        /* A big-endian programmed part: every word swapped, the magic
         * included, and EEPMISC says so. */
        for (i = 0; i < EEP_WORDS; i++)
            Eeprom[i] = (USHORT)((Eeprom[i] >> 8) | (Eeprom[i] << 8));
    }
}

/* ------------------------------------------------------------------ */
/*  Driving the layer the way init.c and the scan/connect paths do     */
/* ------------------------------------------------------------------ */

static void *Ctx;

static int Bringup(const EEP_PARAMS *P, ULONG Srev, USHORT Devid,
                   u32 *MacVersion, u16 *MacRev)
{
    bool Pcie = false;

    ResetChip(Srev);
    LoadEeprom(P);

    if (!ar9485_read_revisions(Bar, BAR_LEN, Devid, MacVersion, MacRev, &Pcie))
        return -1;
    if (!ar9485_hw_context_init(Ctx, Bar, BAR_LEN, Devid, *MacVersion, *MacRev))
        return 0;
    return 1;
}

static ULONG ExpectedSynth(ULONG Freq)
{
    /* ar9002_hw_set_channel(): bMode (29), fracMode (28), and the 2 GHz
     * channel select CHANSEL_2G = freq * 2^16 / 15. */
    return (1u << 29) | (1u << 28) | (Freq * 0x10000 / 15);
}

static ULONG Pow4(int v)
{
    ULONG b = (ULONG)v & 0x3f;
    return b | (b << 8) | (b << 16) | (b << 24);
}

static void TestIdentification(void)
{
    u32 MacVersion;
    u16 MacRev;
    bool Pcie;

    ResetChip(MakeSrev(3, 1));
    CHECK(ar9485_read_revisions(Bar, BAR_LEN, 0x002d, &MacVersion, &MacRev, &Pcie),
          "read_revisions");
    CHECK(MacVersion == 0x180, "macVersion 0x%x", MacVersion);
    CHECK(MacRev == 3, "macRev %u", MacRev);
    CHECK(!Pcie, "PCI part reported as PCIe");

    ResetChip(MakeSrev(2, 0));
    ar9485_read_revisions(Bar, BAR_LEN, 0x002e, &MacVersion, &MacRev, &Pcie);
    CHECK(MacRev == 2 && Pcie, "PCIe part rev %u pcie %d", MacRev, Pcie);
}

static void TestEepromAndInit(void)
{
    EEP_PARAMS P = { 30, 0, 0, 0, 0, 0 };
    AR9485_HW_INFO Info;
    u32 MacVersion;
    u16 MacRev;
    ULONG i;
    int Missing = 0;

    CHECK(Bringup(&P, MakeSrev(3, 1), 0x002d, &MacVersion, &MacRev) == 1,
          "context init with a good EEPROM");
    ar9485_hw_query_info(Ctx, &Info);
    CHECK(Info.EepromValid, "EEPROM not valid");
    CHECK(Info.MacAddressValid && !memcmp(Info.MacAddress, TestMac, 6),
          "MAC %02x:%02x:%02x:%02x:%02x:%02x",
          Info.MacAddress[0], Info.MacAddress[1], Info.MacAddress[2],
          Info.MacAddress[3], Info.MacAddress[4], Info.MacAddress[5]);
    CHECK(Info.EepromVersion == 14 && Info.EepromRevision == 3,
          "EEPROM %u.%u", Info.EepromVersion, Info.EepromRevision);
    CHECK(Info.TxChainMask == 3 && Info.RxChainMask == 3,
          "chainmask tx %x rx %x", Info.TxChainMask, Info.RxChainMask);

    /* The self-test must have put the two scratch registers back. */
    CHECK(WriteCount[AR_STA_ID0 / 4] >= 0x104, "STA_ID0 pattern test not run");

    /* Byte-swapped part: still the same MAC. */
    P.ByteSwapped = 1;
    CHECK(Bringup(&P, MakeSrev(3, 1), 0x002d, &MacVersion, &MacRev) == 1,
          "context init with a byte-swapped EEPROM");
    ar9485_hw_query_info(Ctx, &Info);
    CHECK(Info.MacAddressValid && !memcmp(Info.MacAddress, TestMac, 6),
          "byte-swapped MAC");
    P.ByteSwapped = 0;

    P.BadChecksum = 1;
    CHECK(Bringup(&P, MakeSrev(3, 1), 0x002d, &MacVersion, &MacRev) == 0,
          "bad checksum accepted");
    P.BadChecksum = 0;

    P.BadVersion = 1;
    CHECK(Bringup(&P, MakeSrev(3, 1), 0x002d, &MacVersion, &MacRev) == 0,
          "wrong EEPROM major version accepted");
    P.BadVersion = 0;

    /* No EEPROM at all: the magic word reads back as erased flash. */
    ResetChip(MakeSrev(3, 1));
    memset(Eeprom, 0xff, sizeof(Eeprom));
    CHECK(!ar9485_hw_context_init(Ctx, Bar, BAR_LEN, 0x002d, 0x180, 3),
          "blank EEPROM accepted");

    /* A first bring-up on channel 1 writes every iniCommon register. */
    CHECK(Bringup(&P, MakeSrev(3, 1), 0x002d, &MacVersion, &MacRev) == 1,
          "re-init");
    memset(WriteCount, 0, sizeof(WriteCount));
    CHECK(ar9485_hw_start(Ctx, Bar, BAR_LEN, 0x002d, MacVersion, MacRev, 2412),
          "hw_start 2412");
    for (i = 0; i < ARRAY_SIZE(ar9287Common_9287_1_1); i++)
        if (WriteCount[ar9287Common_9287_1_1[i][0] / 4] == 0)
            Missing++;
    for (i = 0; i < ARRAY_SIZE(ar9287Modes_9287_1_1); i++)
        if (WriteCount[ar9287Modes_9287_1_1[i][0] / 4] == 0)
            Missing++;
    CHECK(Missing == 0, "%d initvals registers never written", Missing);
    CHECK(REG(AR_PHY_ACTIVE) == AR_PHY_ACTIVE_EN, "baseband not activated");
    CHECK(REG(AR_RTC_PLL_CONTROL(&(struct ath_hw){ .hw_version.macVersion = 0x180 }))
          == ((5u << 10) | 0x2c), "PLL 0x%08x",
          REG(AR_RTC_PLL_CONTROL(&(struct ath_hw){ .hw_version.macVersion = 0x180 })));
    /* AR9287 1.3: async FIFO and the 117 MHz MAC clock in AR_USEC. */
    CHECK((REG(AR_USEC) & AR_USEC_USEC) == 116, "AR_USEC 0x%08x", REG(AR_USEC));
    CHECK(REG(AR_MAC_PCU_ASYNC_FIFO_REG3) & AR_MAC_PCU_ASYNC_FIFO_REG3_DATAPATH_SEL,
          "async FIFO not enabled");
    /* Polling driver: no interrupt may be enabled. */
    CHECK(REG(AR_IER) == 0 && REG(AR_IMR) == 0, "interrupts enabled");
    CHECK(REG(AR_PHY_RX_CHAINMASK) == 3, "rx chainmask reg %x",
          REG(AR_PHY_RX_CHAINMASK));
}

static void TestChannels(void)
{
    EEP_PARAMS P = { 30, 0, 0, 0, 0, 0 };
    static const ULONG Freq[] = { 2412, 2437, 2462, 2472, 2484 };
    u32 MacVersion;
    u16 MacRev;
    ULONG i;

    Bringup(&P, MakeSrev(3, 1), 0x002d, &MacVersion, &MacRev);
    for (i = 0; i < ARRAY_SIZE(Freq); i++)
    {
        CHECK(ar9485_hw_start(Ctx, Bar, BAR_LEN, 0x002d, MacVersion, MacRev,
                              (USHORT)Freq[i]), "hw_start %u", Freq[i]);
        CHECK((REG(AR_PHY_SYNTH_CONTROL) & 0x3fffffff) == ExpectedSynth(Freq[i]),
              "%u MHz synth 0x%08x want 0x%08x", Freq[i],
              REG(AR_PHY_SYNTH_CONTROL), ExpectedSynth(Freq[i]));
        /* Channel 14 gets the Japanese CCK spectral mask. */
        CHECK(REG(ar9287Common_japan_2484_cck_fir_coeff_9287_1_1[0][0]) ==
              (Freq[i] == 2484 ? ar9287Common_japan_2484_cck_fir_coeff_9287_1_1[0][1]
                               : ar9287Common_normal_cck_fir_coeff_9287_1_1[0][1]),
              "%u MHz CCK FIR 0x%08x", Freq[i],
              REG(ar9287Common_japan_2484_cck_fir_coeff_9287_1_1[0][0]));
    }
}

static void TestTxPowerAndBoard(void)
{
    EEP_PARAMS P = { 30, 0, 0, 0, 0, 0 };
    u32 MacVersion;
    u16 MacRev;
    ULONG v;

    /* Targets below every limit: programmed as-is, plus the 5 dB table
     * offset (AR9287_PWR_TABLE_OFFSET_DB) in half-dB. */
    Bringup(&P, MakeSrev(3, 1), 0x002d, &MacVersion, &MacRev);
    ar9485_hw_start(Ctx, Bar, BAR_LEN, 0x002d, MacVersion, MacRev, 2437);
    CHECK(REG(AR_PHY_POWER_TX_RATE1) == Pow4(30 + 10), "RATE1 0x%08x",
          REG(AR_PHY_POWER_TX_RATE1));
    CHECK(REG(AR_PHY_POWER_TX_RATE5) == Pow4(30 + 10), "RATE5 0x%08x",
          REG(AR_PHY_POWER_TX_RATE5));
    CHECK(REG(AR_PHY_POWER_TX_RATE_MAX) == MAX_RATE_POWER,
          "TPC must stay disabled: 0x%08x", REG(AR_PHY_POWER_TX_RATE_MAX));

    /* Targets above the limit: 2 x 20 dBm less the larger antenna gain (2)
     * less 3 dB for two chains = 32 half-dB per chain. */
    P.TargetPower = 36;
    Bringup(&P, MakeSrev(3, 1), 0x002d, &MacVersion, &MacRev);
    ar9485_hw_start(Ctx, Bar, BAR_LEN, 0x002d, MacVersion, MacRev, 2437);
    CHECK(REG(AR_PHY_POWER_TX_RATE1) == Pow4(32 + 10), "clamped RATE1 0x%08x",
          REG(AR_PHY_POWER_TX_RATE1));
    CHECK(REG(AR_PHY_POWER_TX_RATE4) == Pow4(32 + 10), "clamped RATE4 0x%08x",
          REG(AR_PHY_POWER_TX_RATE4));

    /* A CTL band edge of 20 half-dB at 2412 MHz binds the OFDM rates there
     * (SD_NO_CTL takes the minimum over every group) but not CCK. */
    P.Ctl11gEdge2412 = 20;
    Bringup(&P, MakeSrev(3, 1), 0x002d, &MacVersion, &MacRev);
    ar9485_hw_start(Ctx, Bar, BAR_LEN, 0x002d, MacVersion, MacRev, 2412);
    CHECK(REG(AR_PHY_POWER_TX_RATE1) == Pow4(20 + 10), "CTL RATE1 0x%08x",
          REG(AR_PHY_POWER_TX_RATE1));
    CHECK((REG(AR_PHY_POWER_TX_RATE3) & 0x3f) == 32 + 10, "CTL leaked into CCK "
          "RATE3 0x%08x", REG(AR_PHY_POWER_TX_RATE3));
    P.Ctl11gEdge2412 = 0;

    /* Closed loop: two PD gains from xpdGain 0x0c. */
    v = REG(AR_PHY_TPCRG1);
    CHECK(MS(v, AR_PHY_TPCRG1_NUM_PD_GAIN) == 1, "NUM_PD_GAIN %u",
          MS(v, AR_PHY_TPCRG1_NUM_PD_GAIN));
    CHECK(MS(v, AR_PHY_TPCRG1_PD_GAIN_1) == 3 && MS(v, AR_PHY_TPCRG1_PD_GAIN_2) == 2,
          "PD gains %u %u", MS(v, AR_PHY_TPCRG1_PD_GAIN_1),
          MS(v, AR_PHY_TPCRG1_PD_GAIN_2));

    /* Board values. */
    CHECK(REG(AR_PHY_SWITCH_COM) == 0x210, "SWITCH_COM 0x%08x",
          REG(AR_PHY_SWITCH_COM));
    CHECK(REG(AR_PHY_SWITCH_CHAIN_0) == 0x151 &&
          REG(AR_PHY_SWITCH_CHAIN_0 + 0x1000) == 0x152, "SWITCH_CHAIN");
    v = REG(AR9287_AN_RF2G3_CH1);
    CHECK(MS(v, AR9287_AN_RF2G3_DB1) == 5 && MS(v, AR9287_AN_RF2G3_DB2) == 4 &&
          MS(v, AR9287_AN_RF2G3_OB_CCK) == 3, "RF2G3_CH1 0x%08x", v);
    CHECK(MS(REG(AR9287_AN_TOP2), AR9287_AN_TOP2_XPABIAS_LVL) == 2,
          "XPA bias 0x%08x", REG(AR9287_AN_TOP2));
    CHECK(MS(REG(AR_PHY_RXGAIN + 0x1000), AR9280_PHY_RXGAIN_TXRX_ATTEN) == 0x15,
          "chain 1 txrx atten");

    /* Open loop: OLPC enabled on both chains and the reference power is the
     * calibration pier's for this channel (2437 = pier 1). */
    P.OpenLoop = 1;
    P.TargetPower = 30;
    Bringup(&P, MakeSrev(3, 1), 0x002d, &MacVersion, &MacRev);
    ar9485_hw_start(Ctx, Bar, BAR_LEN, 0x002d, MacVersion, MacRev, 2437);
    CHECK(((REG(0xa270) >> 24) & 3) == 3 && ((REG(0xb270) >> 24) & 3) == 3,
          "OLPC enable 0x%08x 0x%08x", REG(0xa270), REG(0xb270));
    CHECK(((REG(0xa398) >> 16) & 0xff) == 22 && ((REG(0xb398) >> 16) & 0xff) == 23,
          "OLPC ref power %u %u", (REG(0xa398) >> 16) & 0xff,
          (REG(0xb398) >> 16) & 0xff);
    CHECK(MS(REG(AR9287_AN_TXPC0), AR9287_AN_TXPC0_TXPCMODE) ==
          AR9287_AN_TXPC0_TXPCMODE_TEMPSENSE, "TXPC mode");
}

static void TestDescriptors(void)
{
    /* The AR5416 descriptor words the miniport reads must be the ones
     * ar9002_mac.c reads. */
    CHECK(FIELD_OFFSET(AR5416_DESC, ds_ctl1) == 12, "ds_ctl1");
    CHECK(FIELD_OFFSET(AR5416_DESC, u.tx.ctl7) == 4 * 9, "ctl7");
    CHECK(FIELD_OFFSET(AR5416_DESC, u.tx.status1) == 4 * 15, "txstatus1");
    CHECK(FIELD_OFFSET(AR5416_DESC, u.rx.status4) == 4 * 8, "rxstatus4");
    CHECK(AR5416_BufLen == 0xfff && AR_DestIdx == 0x000fe000 &&
          AR_EncrType == 0x0c000000 && AR_TxDone == 1 && AR_RxDone == 1,
          "control/status bits");
}

/* ------------------------------------------------------------------ */
/*  The AR9300-family long noise-floor calibration (#338)              */
/* ------------------------------------------------------------------ */

/* What the baseband measured: AR_PHY_CCA_0's minCCApwr field, 9-bit
 * two's complement at bit 20. */
static void SetMeasuredNf(int Nf)
{
    REG(AR_PHY_CCA_0) = (REG(AR_PHY_CCA_0) & ~0x1ff00000u) |
                        (((ULONG)Nf & 0x1ff) << 20);
}

/* One pass; returns the value the baseband was loaded with, or 1 if no
 * load happened. */
static int NfPass(PAR9485_NFCAL Cal, int Nf)
{
    SetMeasuredNf(Nf);
    CcaLogCount = 0;
    CHECK(ar9485_hw_nfcal_periodic(Ctx, Cal), "periodic pass refused");
    if (CcaLogCount == 0)
        return 1;
    /* Loaded value first, then the uncapped -50 for the next measurement. */
    CHECK(CcaLogCount == 2 && CcaLog[1] == -50, "CCA writes %d, last %d",
          CcaLogCount, CcaLog[CcaLogCount - 1]);
    return CcaLog[0];
}

static void TestNoiseFloorCalibration(void)
{
    struct ath_hw *ah = Ctx;
    AR9485_NFCAL Cal;
    ULONG Agc;
    int Loaded, i;
    static const int Seq[] = { -100, -112, -96, -108, -104 };

    memset(&Cal, 0, sizeof(Cal));

    /* An AR9485 brought up on channel 1, the way ar9485_hw_phy_bringup()
     * leaves the context. */
    ResetChip(0);
    ar9485_hw_attach(ah, Bar, BAR_LEN, 0x0032, AR_SREV_VERSION_9485, 1);
    ah->channel_store.channel = 2412;
    ah->curchan = &ah->channel_store;
    ah->rxchainmask = 1;
    ar9003_hw_set_nf_limits(ah);
    CHECK(ah->nf_2g.max == -60 && ah->nf_2g.min == -125 &&
          ah->nf_2g.nominal == -110, "AR9300 2 GHz NF limits");

    /* The measurement is still running: nothing read, nothing loaded. */
    REG(AR9003_AGC) = AR_PHY_AGC_CONTROL_NF | AR_PHY_AGC_CONTROL_ENABLE_NF;
    NfHold = 1;
    CHECK(NfPass(&Cal, -90) == 1, "loaded while the measurement ran");
    CHECK(Cal.Pending == 1 && Cal.Loads == 0, "pending %u loads %u",
          Cal.Pending, Cal.Loads);
    CHECK(Cal.ChannelMHz == 2412 && Cal.Hist[0].Priv == -110,
          "history not started on the channel at the nominal NF");
    NfHold = 0;
    REG(AR9003_AGC) = AR_PHY_AGC_CONTROL_ENABLE_NF;

    /* The first FILTER_WINDOW readings are loaded as measured. */
    for (i = 0; i < 5; i++)
    {
        Loaded = NfPass(&Cal, Seq[i]);
        CHECK(Loaded == Seq[i], "reading %d: loaded %d, measured %d",
              i, Loaded, Seq[i]);
    }

    /* Then the median of the last five: a loud reading (-70) replaces the
     * oldest (-100), and -70 -96 -104 -108 -112 loads -104, not -70. */
    Loaded = NfPass(&Cal, -70);
    CHECK(Loaded == -104, "median after a spike: %d", Loaded);
    CHECK(Cal.LastReading == -70 && Cal.LastLoaded == -104,
          "last read %d loaded %d", Cal.LastReading, Cal.LastLoaded);

    /* After a load the next measurement is started without letting the
     * baseband adopt it (ath9k_hw_start_nfcal(ah, false)). */
    Agc = REG(AR9003_AGC);
    CHECK((Agc & AR_PHY_AGC_CONTROL_ENABLE_NF) &&
          (Agc & AR_PHY_AGC_CONTROL_NO_UPDATE_NF), "AGC control 0x%x", Agc);

    /* Sanitising: above the maximum is capped, below the minimum is
     * replaced by the nominal value. */
    NfPass(&Cal, -40);
    CHECK(Cal.LastReading == -60, "-40 sanitised to %d", Cal.LastReading);
    NfPass(&Cal, -127);
    CHECK(Cal.LastReading == -110, "-127 sanitised to %d", Cal.LastReading);

    /* A new channel starts its history over. */
    ah->channel_store.channel = 2437;
    Loaded = NfPass(&Cal, -99);
    CHECK(Loaded == -99 && Cal.ChannelMHz == 2437 && Cal.Hist[0].Invalid == 4,
          "new channel: loaded %d invalid %u", Loaded, Cal.Hist[0].Invalid);

    /* The load never completes: no -50 over it, counted as a timeout. */
    NfHold = 1;
    SetMeasuredNf(-101);
    REG(AR9003_AGC) = AR_PHY_AGC_CONTROL_ENABLE_NF;     /* measurement done */
    CcaLogCount = 0;
    i = Cal.LoadTimeouts;
    ar9485_hw_nfcal_periodic(Ctx, &Cal);
    CHECK(Cal.LoadTimeouts == (unsigned)i + 1 && CcaLogCount == 1,
          "timeouts %u, CCA writes %d", Cal.LoadTimeouts, CcaLogCount);
    NfHold = 0;

    CHECK(Cal.Runs == 11 && Cal.Loads == 9, "runs %u loads %u",
          Cal.Runs, Cal.Loads);
}

/* ------------------------------------------------------------------ */
/*  The AR9300-family adaptive noise immunity (#338)                   */
/* ------------------------------------------------------------------ */

/* ar9003_phy.h, spelled out here because the AR9002 map is included. */
#define A3_TIMING5      0x9810      /* CYCPWR_THR1 bits 7:1 */
#define A3_FIND_SIG_LOW 0x9820      /* FIRSTEP_LOW bits 11:6 */
#define A3_SFCORR       0x9824
#define A3_SFCORR_LOW   0x9828
#define A3_SFCORR_EXT   0x982c
#define A3_EXT_CCA      0x9830      /* EXT_CYCPWR_THR1 bits 15:9 */
#define A3_FIND_SIG     0x9e10      /* FIRSTEP bits 17:12 */

static ULONG Field(ULONG Off, ULONG Mask, int Shift)
{
    return (REG(Off) & Mask) >> Shift;
}

#define FIRSTEP()       Field(A3_FIND_SIG, 0x0003f000, 12)
#define FIRSTEP_LOW()   Field(A3_FIND_SIG_LOW, 0x00000fc0, 6)
#define CYCPWR()        Field(A3_TIMING5, 0x000000fe, 1)
#define CYCPWR_EXT()    Field(A3_EXT_CCA, 0x0000fe00, 9)
#define M1_THRESH()     Field(A3_SFCORR, 0x00fe0000, 17)
#define M2_THRESH()     Field(A3_SFCORR, 0x7f000000, 24)
#define M2COUNT()       Field(A3_SFCORR, 0x0000001f, 0)
#define M2COUNT_LOW()   Field(A3_SFCORR_LOW, 0x00003f00, 8)
#define SELF_CORR_LOW() Field(A3_SFCORR_LOW, 0x00000001, 0)
#define EXT_M2_LOW()    Field(A3_SFCORR_EXT, 0x0fe00000, 21)

/* What the initvals leave in the detector registers, with a neighbour bit
 * set in each so a read-modify-write that clobbers it shows. */
static void SeedAniIni(void)
{
    REG(A3_FIND_SIG) = (8u << 12) | 0x1;
    REG(A3_FIND_SIG_LOW) = (10u << 6) | 0x1;
    REG(A3_TIMING5) = (10u << 1) | 0x1;
    REG(A3_EXT_CCA) = (12u << 9) | 0x1;
    REG(A3_SFCORR) = (0x60u << 24) | (0x50u << 17) | 0x10;
    REG(A3_SFCORR_LOW) = (0x40u << 21) | (0x30u << 14) | (0x20u << 8) | 0x1;
    REG(A3_SFCORR_EXT) = (0x55u << 21) | (0x44u << 14) | (0x33u << 7) | 0x22;
}

/* One ANI poll after Ms of listening with the given PHY timing errors. */
static void AniPoll(PAR9485_ANI Ani, ULONG Ms, ULONG Ofdm, ULONG Cck)
{
    REG(0x80f8) = Ms * 44000;           /* AR_CCCNT: 44 MHz MAC clock */
    REG(0x80f0) = 0;                    /* AR_RFCNT */
    REG(0x80ec) = 0;                    /* AR_TFCNT */
    REG(0x812c) = Ofdm;                 /* AR_PHY_ERR_1 */
    REG(0x8134) = Cck;                  /* AR_PHY_ERR_2 */
    ar9485_hw_ani_monitor(Ctx, Ani);
    CHECK(REG(0x812c) == 0 && REG(0x8134) == 0 && REG(0x80f8) == 0,
          "counters not zeroed after the read");
}

static void TestAdaptiveNoiseImmunity(void)
{
    struct ath_hw *ah = Ctx;
    AR9485_ANI Ani;
    int i;

    /* The beacon RSSI filter (common.c ath9k_cmn_process_rssi). */
    memset(&Ani, 0, sizeof(Ani));
    AR9485AniInit(&Ani);
    AR9485AniOnBeacon(&Ani, 30);
    CHECK(Ani.BeaconRssi == 30, "first beacon %d", Ani.BeaconRssi);
    AR9485AniOnBeacon(&Ani, 60);
    CHECK(Ani.BeaconRssi == 33, "filtered beacon %d", Ani.BeaconRssi);
    AR9485AniOnBeacon(&Ani, -30);
    CHECK(Ani.BeaconRssi == 33, "sub-threshold beacon moved it to %d",
          Ani.BeaconRssi);

    /* An AR9485 just brought up on channel 1. */
    ResetChip(0);
    ar9485_hw_attach(ah, Bar, BAR_LEN, 0x0032, AR_SREV_VERSION_9485, 1);
    ah->channel_store.channel = 2412;
    ah->curchan = &ah->channel_store;
    SeedAniIni();
    REG(AR_MIBC) = AR_MIBC_FMC | AR_MIBC_CMC;
    memset(&Ani, 0, sizeof(Ani));
    AR9485AniInit(&Ani);
    for (i = 0; i < 20; i++)
        AR9485AniOnBeacon(&Ani, 50);    /* close to the AP */
    CHECK(Ani.BeaconRssi == 50, "beacon rssi %d", Ani.BeaconRssi);

    CHECK(ar9485_hw_ani_start(Ctx, &Ani), "ANI start refused");
    CHECK(Ani.Started && Ani.OfdmLevel == 3 && Ani.CckLevel == 2,
          "start levels ofdm %u cck %u", Ani.OfdmLevel, Ani.CckLevel);
    CHECK(FIRSTEP() == 8 && FIRSTEP_LOW() == 10 && CYCPWR() == 10 &&
          CYCPWR_EXT() == 12 && M1_THRESH() == 0x50 && SELF_CORR_LOW() == 1,
          "default levels changed the INI values");
    CHECK(REG(AR_MIBC) == 0 && REG(0x8130) == 0x00020000 &&
          REG(0x8138) == 0x02000000, "MIB counters not enabled: mibc %lx",
          (unsigned long)REG(AR_MIBC));

    /* 5000 OFDM timing errors/s, over the 3500 trigger: one level up --
     * spur immunity 4 (cycpwr +2), FIR step 3 (+2). */
    AniPoll(&Ani, 1000, 5000, 0);
    CHECK(Ani.OfdmLevel == 4 && Ani.OfdmRaises == 1, "ofdm level %u",
          Ani.OfdmLevel);
    CHECK(CYCPWR() == 12 && CYCPWR_EXT() == 14 && FIRSTEP() == 10 &&
          FIRSTEP_LOW() == 12, "level 4: cycpwr %lu/%lu firstep %lu/%lu",
          (unsigned long)CYCPWR(), (unsigned long)CYCPWR_EXT(),
          (unsigned long)FIRSTEP(), (unsigned long)FIRSTEP_LOW());
    CHECK((REG(A3_FIND_SIG) & 1) && (REG(A3_TIMING5) & 1) &&
          (REG(A3_EXT_CCA) & 1) && (REG(A3_FIND_SIG_LOW) & 1),
          "read-modify-write clobbered a neighbour bit");
    CHECK(Ani.OfdmTrigLow == 900 && Ani.OfdmTrigHigh == 3500,
          "trigger pair %u/%u", Ani.OfdmTrigLow, Ani.OfdmTrigHigh);

    /* Under 300 ms of listening nothing is judged; the counts add up
     * across polls (each read zeroes the counters). */
    AniPoll(&Ani, 200, 1000, 0);
    CHECK(Ani.OfdmLevel == 4 && Ani.ListenTime == 200 &&
          Ani.OfdmPhyErrCount == 1000, "short period judged: lvl %u lt %u",
          Ani.OfdmLevel, Ani.ListenTime);
    AniPoll(&Ani, 200, 1000, 0);            /* 2000 in 400 ms = 5000/s */
    CHECK(Ani.OfdmLevel == 5 && Ani.ListenTime == 0, "accumulated: lvl %u",
          Ani.OfdmLevel);

    /* Up to the top: level 9 turns weak-signal detection off with a strong
     * beacon -- the correlator thresholds go to their "off" values. */
    for (i = 0; i < 5; i++)
        AniPoll(&Ani, 1000, 5000, 0);
    CHECK(Ani.OfdmLevel == 9 && Ani.OfdmRaises == 6, "top: lvl %u raises %u",
          Ani.OfdmLevel, Ani.OfdmRaises);
    CHECK(CYCPWR() == 18 && FIRSTEP() == 20 && FIRSTEP_LOW() == 20,
          "level 9: cycpwr %lu firstep %lu/%lu (clamped at 20)",
          (unsigned long)CYCPWR(), (unsigned long)FIRSTEP(),
          (unsigned long)FIRSTEP_LOW());
    CHECK(!Ani.WeakSig && M1_THRESH() == 127 && M2_THRESH() == 127 &&
          M2COUNT() == 31 && M2COUNT_LOW() == 63 && EXT_M2_LOW() == 127 &&
          SELF_CORR_LOW() == 0, "weak signal still on at level 9");

    /* Quiet again: one of OFDM/CCK per turn.  The last raise left the turn
     * with CCK, which goes 2 -> 1 without touching the FIR step (OFDM's
     * is higher); then OFDM 9 -> 8 re-enables weak-signal detection. */
    AniPoll(&Ani, 1000, 100, 50);
    CHECK(Ani.CckLevel == 1 && Ani.OfdmLevel == 9 && FIRSTEP() == 20,
          "first lower: cck %u ofdm %u", Ani.CckLevel, Ani.OfdmLevel);
    AniPoll(&Ani, 1000, 100, 50);
    CHECK(Ani.OfdmLevel == 8 && Ani.WeakSig && M1_THRESH() == 0x50 &&
          M2_THRESH() == 0x60 && M2COUNT() == 0x10 &&
          M2COUNT_LOW() == 0x20 && EXT_M2_LOW() == 0x55 &&
          SELF_CORR_LOW() == 1 && FIRSTEP() == 18,
          "second lower: ofdm %u weak %u m1 %lx firstep %lu", Ani.OfdmLevel,
          Ani.WeakSig, (unsigned long)M1_THRESH(), (unsigned long)FIRSTEP());
    CHECK(Ani.Lowers == 2, "lowers %u", Ani.Lowers);

    /* Between the triggers nothing changes and the period keeps running
     * (upstream returns without the restart). */
    AniPoll(&Ani, 1000, 2000, 0);
    CHECK(Ani.OfdmLevel == 8 && Ani.CckLevel == 1 && Ani.ListenTime == 1000,
          "mid-band moved: ofdm %u cck %u lt %u", Ani.OfdmLevel, Ani.CckLevel,
          Ani.ListenTime);

    /* A period the receiver spent entirely receiving: no listen time, the
     * period restarts. */
    REG(0x80f0) = 44000;
    REG(0x80f8) = 1000;
    ar9485_hw_ani_monitor(Ctx, &Ani);
    CHECK(Ani.ListenNegative == 1 && Ani.ListenTime == 0,
          "negative listen time %u", Ani.ListenNegative);

    /* A weak beacon keeps weak-signal detection on even at level 9. */
    for (i = 0; i < 60; i++)
        AR9485AniOnBeacon(&Ani, 20);
    AniPoll(&Ani, 1000, 5000, 0);
    CHECK(Ani.OfdmLevel == 9 && Ani.WeakSig && SELF_CORR_LOW() == 1,
          "weak beacon: level %u weak %u", Ani.OfdmLevel, Ani.WeakSig);

    /* CCK errors: 700/s over the 600 trigger.  Level 2's FIR step (2) is
     * below OFDM's (8), so the register keeps OFDM's. */
    AniPoll(&Ani, 1000, 0, 700);
    CHECK(Ani.CckLevel == 2 && Ani.CckRaises == 1 && FIRSTEP() == 20,
          "cck raise: %u", Ani.CckLevel);

    /* A new bring-up (initvals rewritten): the levels carry over and are
     * applied relative to the fresh INI values. */
    SeedAniIni();
    CHECK(ar9485_hw_ani_start(Ctx, &Ani), "restart refused");
    CHECK(Ani.OfdmLevel == 9 && Ani.CckLevel == 2 && CYCPWR() == 18 &&
          FIRSTEP() == 20, "history not restored: ofdm %u cycpwr %lu",
          Ani.OfdmLevel, (unsigned long)CYCPWR());

    /* Under the INI default the levels are raised back to it. */
    Ani.OfdmLevel = 0;
    Ani.CckLevel = 0;
    SeedAniIni();
    CHECK(ar9485_hw_ani_start(Ctx, &Ani), "restart refused");
    CHECK(Ani.OfdmLevel == 3 && Ani.CckLevel == 2 && CYCPWR() == 10 &&
          FIRSTEP() == 8, "below default after start: %u/%u",
          Ani.OfdmLevel, Ani.CckLevel);

    /* No ANI for the AR9002 family. */
    ResetChip(MakeSrev(2, 1));
    ar9485_hw_attach(ah, Bar, BAR_LEN, 0x002d, AR_SREV_VERSION_9287, 2);
    ah->curchan = &ah->channel_store;
    CHECK(!ar9485_hw_ani_start(Ctx, &Ani) && !Ani.Started,
          "AR9287 got AR9300 ANI");
}

/* ar9287test -eeprom FILE [open]: write the synthetic EEPROM -- the image
 * the checks above validate, closed-loop unless "open" -- as the 0x400
 * little-endian words the AR_EEPROM_STATUS_DATA window serves, for the
 * vfio-user device model in ../vfio/. */
static int DumpEeprom(const char *Path, int OpenLoop)
{
    EEP_PARAMS P = { 30, 0, 0, 0, 0, 0 };
    FILE *File;

    P.OpenLoop = OpenLoop;
    LoadEeprom(&P);
    File = fopen(Path, "wb");
    if (!File || fwrite(Eeprom, sizeof(Eeprom), 1, File) != 1)
    {
        perror(Path);
        return 1;
    }
    fclose(File);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "-eeprom"))
        return DumpEeprom(argv[2], argc > 3 && !strcmp(argv[3], "open"));

    Verbose = (argc > 1 && !strcmp(argv[1], "-v"));
    Ctx = calloc(1, ar9485_hw_context_size());

    TestIdentification();
    TestEepromAndInit();
    TestChannels();
    TestTxPowerAndBoard();
    TestDescriptors();
    TestNoiseFloorCalibration();
    TestAdaptiveNoiseImmunity();

    printf("ar9287test: %d checks, %d failures (%llu us of simulated stall)\n",
           Checks, Failures, HostStalledMicroseconds);
    free(Ctx);
    return Failures ? 1 : 0;
}
