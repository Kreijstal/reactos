/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host test for aruba_dpm.c: PPLib and IntegratedSystemInfo parsing from a
 * synthetic VBIOS, the level, divider and VID computation, and the
 * register writes of the enable through a model of the MMIO and SMC
 * spaces, against values worked out by hand from Linux trinity_dpm.c.
 *
 *   cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      test_aruba_dpm.c -o "$TMPDIR/dpm" && "$TMPDIR/dpm"
 *
 * -DARUBA_DPM_STUB builds it against a stub that never enables DPM; that
 * build must fail.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint16_t USHORT;
typedef uint8_t UCHAR;
typedef int8_t CHAR;
typedef int16_t SHORT;
#define FIELD_OFFSET(T, F) ((ULONG)offsetof(T, F))
#define RtlZeroMemory(P, N) memset((P), 0, (N))
#define RADEON_HOST_TEST
#define ATOM_BIG_ENDIAN 0
#include "atombios.h"

#ifdef ARUBA_DPM_STUB
#include "pptable.h"
#include "aruba_dpm.h"
int RadeonArubaDpmParse(ARUBA_DPM *D, const unsigned char *Bios, ULONG Length, ULONG Master)
{
    (void)Bios; (void)Length; (void)Master;
    D->Failure = "stub";
    return 0;
}
int RadeonArubaDpmStart(ARUBA_DPM *D, const ARUBA_DPM_IO *Io)
{
    (void)Io;
    D->Failure = "stub";
    return 0;
}
ULONG RadeonArubaDpmVid7(const ARUBA_DPM *D, ULONG Vid2)
{
    (void)D; (void)Vid2;
    return 0;
}
#else
#include "aruba_dpm.c"
#endif

static unsigned Passed, Failed;
#define CHECK(c) Check(!!(c), #c, __LINE__)
static void Check(int Ok, const char *What, int Line)
{
    if (Ok)
        ++Passed;
    else
    {
        ++Failed;
        printf("FAIL line %d: %s\n", Line, What);
    }
}

/* Synthetic VBIOS ********************************************************/

#define MASTER 0x100u
#define IGP_BASE 0x400u
#define PPT_BASE 0x800u
static unsigned char Bios[4096];

static void Put8(ULONG O, ULONG V) { Bios[O] = (unsigned char)V; }
static void Put16(ULONG O, ULONG V) { Put8(O, V); Put8(O + 1, V >> 8); }
static void Put32(ULONG O, ULONG V) { Put16(O, V); Put16(O + 2, V >> 16); }
#define IGP(F) (IGP_BASE + FIELD_OFFSET(ATOM_INTEGRATED_SYSTEM_INFO_V1_7, F))
#define PPT(F) (PPT_BASE + FIELD_OFFSET(ATOM_PPLIB_POWERPLAYTABLE, F))

static void Sclk(ULONG i, ULONG Clock, ULONG Index, ULONG Vid)
{
    ULONG O = IGP(sAvail_SCLK) + i * sizeof(ATOM_AVAILABLE_SCLK_LIST);
    Put32(O, Clock);
    Put16(O + FIELD_OFFSET(ATOM_AVAILABLE_SCLK_LIST, usVoltageIndex), Index);
    Put16(O + FIELD_OFFSET(ATOM_AVAILABLE_SCLK_LIST, usVoltageID), Vid);
}

#define STATES 0x40u
#define CLOCKS 0x80u
#define NONCLOCKS 0xc0u
#define CLOCK_SIZE 8u
static void Clock(ULONG i, ULONG Sclk10k, ULONG Vddc)
{
    ULONG O = PPT_BASE + CLOCKS + 2 + i * CLOCK_SIZE;
    Put16(O + FIELD_OFFSET(ATOM_PPLIB_SUMO_CLOCK_INFO, usEngineClockLow), Sclk10k & 0xffff);
    Put8(O + FIELD_OFFSET(ATOM_PPLIB_SUMO_CLOCK_INFO, ucEngineClockHigh), Sclk10k >> 16);
    Put8(O + FIELD_OFFSET(ATOM_PPLIB_SUMO_CLOCK_INFO, vddcIndex), Vddc);
}

static void NonClock(ULONG i, ULONG Class, ULONG Caps)
{
    ULONG O = PPT_BASE + NONCLOCKS + 2 + i * sizeof(ATOM_PPLIB_NONCLOCK_INFO);
    Put16(O + FIELD_OFFSET(ATOM_PPLIB_NONCLOCK_INFO, usClassification), Class);
    Put32(O + FIELD_OFFSET(ATOM_PPLIB_NONCLOCK_INFO, ulCapsAndSettings), Caps);
}

/* Richland-like: boot 300 MHz at VID index 1, minimum 200 MHz, VIDs
 * 0x48/0x40/0x38/0x30 for indices 0-3, NB DPM on, HTC limits left 0 so
 * the Linux defaults (203, 5) apply. States: boot (1 level), battery
 * (2 levels, one above 64k * 10 kHz) and performance (4 valid levels and
 * one index past the clock array, which Linux skips). */
static void BuildBios(void)
{
    ULONG Position = PPT_BASE + STATES;
    memset(Bios, 0, sizeof(Bios));
    Put16(MASTER + 4 + GetIndexIntoMasterTable(DATA, IntegratedSystemInfo) * 2, IGP_BASE);
    Put16(MASTER + 4 + GetIndexIntoMasterTable(DATA, PowerPlayInfo) * 2, PPT_BASE);

    Put16(IGP_BASE, sizeof(ATOM_INTEGRATED_SYSTEM_INFO_V1_7));
    Put8(IGP_BASE + 2, 1);
    Put8(IGP_BASE + 3, 7);
    Put32(IGP(ulBootUpEngineClock), 30000);
    Put32(IGP(ulDentistVCOFreq), 360000);
    Put32(IGP(ulBootUpUMAClock), 80000);
    Put32(IGP(ulMinEngineClock), 20000);
    Put16(IGP(usBootUpNBVoltage), 1);
    Put8(IGP(ucUMAChannelNumber), 2);
    Put8(IGP(ucNBDPMEnable), 1);
    Sclk(0, 20000, 0, 0x48);
    Sclk(1, 30000, 1, 0x40);
    Sclk(2, 40000, 2, 0x38);
    Sclk(3, 49700, 3, 0x30);

    Put16(PPT_BASE, 0x40);
    Put8(PPT_BASE + 2, 6);
    Put8(PPT_BASE + 3, 1);
    Put16(PPT(usStateArrayOffset), STATES);
    Put16(PPT(usClockInfoArrayOffset), CLOCKS);
    Put16(PPT(usNonClockInfoArrayOffset), NONCLOCKS);
    Put8(Position++, 3);
    Put8(Position++, 1); Put8(Position++, 0); Put8(Position++, 1);
    Put8(Position++, 2); Put8(Position++, 1); Put8(Position++, 0); Put8(Position++, 4);
    Put8(Position++, 5); Put8(Position++, 2);
    Put8(Position++, 0); Put8(Position++, 1); Put8(Position++, 9); Put8(Position++, 2); Put8(Position++, 3);
    Put8(PPT_BASE + CLOCKS, 5);
    Put8(PPT_BASE + CLOCKS + 1, CLOCK_SIZE);
    Clock(0, 15000, 0);
    Clock(1, 30000, 1);
    Clock(2, 40000, 2);
    Clock(3, 49700, 3);
    Clock(4, 70000, 3);
    Put8(PPT_BASE + NONCLOCKS, 3);
    Put8(PPT_BASE + NONCLOCKS + 1, sizeof(ATOM_PPLIB_NONCLOCK_INFO));
    NonClock(0, ATOM_PPLIB_CLASSIFICATION_BOOT, 0);
    NonClock(1, ATOM_PPLIB_CLASSIFICATION_UI_BATTERY, 0);
    NonClock(2, ATOM_PPLIB_CLASSIFICATION_UI_PERFORMANCE, ATOM_PPLIB_SINGLE_DISPLAY_ONLY);
}

/* Hardware model **********************************************************/

#define MAX_SMC 128
#define MAX_TRACE 1024
typedef struct { char Kind; ULONG Offset, Value; } EVENT; /* 'M' MMIO, 'S' SMC, 'G' SMU message */

static ULONG Mmio[0x1000 / 4];
static ULONG SmcAddr[MAX_SMC], SmcValue[MAX_SMC], SmcCount;
static EVENT Trace[MAX_TRACE];
static ULONG Events, DpmOn, Divisions;
/* Fault injection */
static ULONG DenyMutex, NoDynamicPm, FailMessage, FailResponse, FailDivider, DividerCalls;

static ULONG *SmcSlot(ULONG Addr)
{
    ULONG i;
    for (i = 0; i < SmcCount; i++)
        if (SmcAddr[i] == Addr)
            return &SmcValue[i];
    if (SmcCount == MAX_SMC)
        return NULL;
    SmcAddr[SmcCount] = Addr;
    SmcValue[SmcCount] = 0;
    return &SmcValue[SmcCount++];
}

static void Record(char Kind, ULONG Offset, ULONG Value)
{
    if (Events < MAX_TRACE)
        Trace[Events++] = (EVENT){Kind, Offset, Value};
}

static void SmcSet(ULONG Addr, ULONG Value) { *SmcSlot(Addr) = Value; }
static ULONG SmcGet(ULONG Addr) { return *SmcSlot(Addr); }

static ULONG ModelRead(void *Context, ULONG Offset)
{
    (void)Context;
    switch (Offset)
    {
    case 0x204: return SmcGet(Mmio[0x200 / 4]);
    case 0x220: return DenyMutex ? 0 : Mmio[0x220 / 4];
    case 0x678: return Mmio[0x678 / 4] | (DpmOn && !NoDynamicPm ? (1u << 21) : 0);
    default: return Mmio[Offset / 4];
    }
}

static void ModelWrite(void *Context, ULONG Offset, ULONG Value)
{
    (void)Context;
    if (Offset == 0x204)
    {
        Record('S', Mmio[0x200 / 4], Value);
        SmcSet(Mmio[0x200 / 4], Value);
        return;
    }
    if (Offset == 0x22c)
    {
        Record('G', Offset, Value);
        Mmio[0x230 / 4] = Value == FailMessage ? FailResponse : 1;
        if (Value == 0x102 && Mmio[0x230 / 4] == 1)
            DpmOn = SmcGet(0xe0003040) != 0;
        return;
    }
    if (Offset != 0x200)
        Record('M', Offset, Value);
    if (Offset == 0x678)
        Value &= ~(1u << 21); /* DYNAMIC_PM_EN is status */
    Mmio[Offset / 4] = Value;
}

static void ModelDelay(void *Context, ULONG Us)
{
    (void)Context;
    (void)Us;
}

/* Stands in for ComputeMemoryEnginePLL: DID = VCO * 4 / sclk rounded up,
 * VCO 3.6 GHz. */
static int ModelDivider(void *Context, ULONG Sclk10k, ULONG *Post)
{
    (void)Context;
    ++Divisions;
    if (FailDivider && ++DividerCalls == FailDivider)
        return 0;
    *Post = (1440000 + Sclk10k - 1) / Sclk10k;
    return 1;
}

static const ARUBA_DPM_IO Io = {NULL, ModelRead, ModelWrite, ModelDelay, ModelDivider};

static ULONG InitialMmio[0x1000 / 4];
static ULONG InitialSmcAddr[MAX_SMC], InitialSmcValue[MAX_SMC], InitialSmcCount;

/* The X550DP values where measured (GENERAL_PWRMGT, SCLK_PWRMGT_CNTL,
 * TARGET_AND_CURRENT_PROFILE_INDEX, SMU_SCLK_DPM_CNTL 0), patterns in the
 * state table so the read-modify-writes show what they keep. */
static void ResetModel(void)
{
    ULONG i;
    memset(Mmio, 0, sizeof(Mmio));
    SmcCount = Events = DpmOn = Divisions = 0;
    DenyMutex = NoDynamicPm = FailMessage = FailResponse = FailDivider = DividerCalls = 0;
    Mmio[0x670 / 4] = 0x0000fe04;
    Mmio[0x678 / 4] = 0x020f3832;
    Mmio[0x6e8 / 4] = 0x00012345;
    Mmio[0x770 / 4] = 0x00000201;
    for (i = 0; i < 8; i++)
    {
        SmcSet(0x1f000 + i * 0x20, 0xffffffff);
        SmcSet(0x1f004 + i * 0x20, 0xffffffff);
        SmcSet(0x1f00c + i * 0x20, 0xabcd1234);
        SmcSet(0x1f010 + i * 0x20, 0x12345699);
        SmcSet(0x1f014 + i * 0x20, 0x11ff2233);
    }
    SmcSet(0x1f100, 0x0000ab00);
    SmcSet(0x1f108, 0x0000ff00);
    SmcSet(0x1f10c, 0);
    SmcSet(0x1f464, 0x00010000);
    SmcSet(0x1f468, 1000); /* PM_TP */
    SmcSet(0x1f5f8, 0x0000ff00);
    SmcSet(0xe0003040, 0x5a5a5a5a);
    memcpy(InitialMmio, Mmio, sizeof(Mmio));
    memcpy(InitialSmcAddr, SmcAddr, sizeof(SmcAddr));
    memcpy(InitialSmcValue, SmcValue, sizeof(SmcValue));
    InitialSmcCount = SmcCount;
}

/* Everything as before, except the SMC index and message mailbox. */
static int Unchanged(void)
{
    ULONG i;
    for (i = 0; i < 0x1000 / 4; i++)
        if (i != 0x200 / 4 && i != 0x22c / 4 && i != 0x230 / 4 && Mmio[i] != InitialMmio[i])
        {
            printf("  MMIO 0x%x = 0x%08x, was 0x%08x\n", i * 4, Mmio[i], InitialMmio[i]);
            return 0;
        }
    for (i = 0; i < InitialSmcCount; i++)
        if (SmcGet(InitialSmcAddr[i]) != InitialSmcValue[i])
        {
            printf("  SMC 0x%x = 0x%08x, was 0x%08x\n", InitialSmcAddr[i],
                   SmcGet(InitialSmcAddr[i]), InitialSmcValue[i]);
            return 0;
        }
    return !DpmOn;
}

static ULONG Count(char Kind, ULONG Offset, ULONG Value)
{
    ULONG i, n = 0;
    for (i = 0; i < Events; i++)
        if (Trace[i].Kind == Kind && Trace[i].Offset == Offset && Trace[i].Value == Value)
            ++n;
    return n;
}

static int Parse(ARUBA_DPM *D)
{
    memset(D, 0, sizeof(*D));
    D->Xclk = 10000;
    D->Timeout = 50;
    return RadeonArubaDpmParse(D, Bios, sizeof(Bios), MASTER);
}

/* Tests ******************************************************************/

static void Parsing(void)
{
    static const ULONG Want[4][3] = {{20000, 0, 0}, {30000, 1, 1}, {40000, 2, 1}, {49700, 3, 1}};
    ARUBA_DPM D;
    ULONG i;

    BuildBios();
    CHECK(Parse(&D));
    CHECK(D.BootSclk == 30000 && D.MinSclk == 20000 && D.BootVoltageIndex == 1);
    CHECK(D.HtcTmpLmt == 203 && D.HtcHystLmt == 5 && D.NbDpm == 1 && D.UmaChannels == 2);
    CHECK(D.SclkEntries == 4 && D.SclkFrequency[3] == 49700 && D.SclkVid2[2] == 2);
    CHECK(D.VidEntries == 4 && D.Vid7[0] == 0x48 && D.Vid7[3] == 0x30);
    CHECK(RadeonArubaDpmVid7(&D, 1) == 0x40 && RadeonArubaDpmVid7(&D, 7) == 0x30);
    CHECK(D.States == 3 && D.Picked == 2);
    CHECK(D.Boot.Levels == 1 && D.Boot.Level[0].Sclk == 30000 && D.Boot.Level[0].VddcIndex == 1 &&
          D.Boot.Level[0].AllowGnbSlow == 1 && D.Boot.Level[0].DsDivider == 0);
    /* trinity_apply_state_adjust_rules: 150 MHz raised to the 200 MHz
     * minimum, the skipped index, display watermark off on level 0 and
     * below 300 MHz, VCE watermark off at 200 MHz, NB P-states 1/0/2/1. */
    CHECK(D.Target.Levels == 4);
    for (i = 0; i < 4 && i < D.Target.Levels; i++)
    {
        CHECK(D.Target.Level[i].Sclk == Want[i][0]);
        CHECK(D.Target.Level[i].VddcIndex == Want[i][1]);
        CHECK(D.Target.Level[i].DisplayWm == Want[i][2]);
        CHECK(D.Target.Level[i].VceWm == 0 && D.Target.Level[i].AllowGnbSlow == 1 &&
              D.Target.Level[i].ForceNbpState == 0 && D.Target.Level[i].DsDivider == 0 &&
              D.Target.Level[i].SsDivider == 0);
    }
    CHECK(D.Target.Dpm0PgNbPsLo == 1 && D.Target.Dpm0PgNbPsHi == 0 &&
          D.Target.DpmXNbPsLo == 2 && D.Target.DpmXNbPsHi == 1);

    /* The battery state's second level carries ucEngineClockHigh. With
     * no performance state Linux keeps the boot state. */
    NonClock(2, ATOM_PPLIB_CLASSIFICATION_UI_BALANCED, 0);
    NonClock(1, ATOM_PPLIB_CLASSIFICATION_UI_PERFORMANCE, 0);
    CHECK(Parse(&D) && D.Picked == 1 && D.Target.Levels == 2 && D.Target.Level[1].Sclk == 70000 &&
          D.Target.Level[0].Sclk == 20000 && D.Target.Level[1].DisplayWm == 1);
    NonClock(1, ATOM_PPLIB_CLASSIFICATION_UI_BATTERY, 0);
    CHECK(Parse(&D) && D.Picked == -1 && D.Boot.Levels == 1);

    /* Refusals */
    BuildBios();
    Put8(IGP_BASE + 3, 6);
    CHECK(!Parse(&D) && D.Failure);
    BuildBios();
    Put16(MASTER + 4 + GetIndexIntoMasterTable(DATA, IntegratedSystemInfo) * 2, 0);
    CHECK(!Parse(&D) && D.Failure);
    BuildBios();
    Put16(MASTER + 4 + GetIndexIntoMasterTable(DATA, PowerPlayInfo) * 2, 0);
    CHECK(!Parse(&D) && D.Failure);
    BuildBios();
    CHECK(!RadeonArubaDpmParse(&D, Bios, IGP_BASE + 100, MASTER) && D.Failure);
    BuildBios();
    Put16(PPT(usStateArrayOffset), 0xf000);
    CHECK(!Parse(&D) && D.Failure);
    BuildBios();
    Put8(PPT_BASE + STATES + 2, 7); /* boot state's non-clock index */
    CHECK(!Parse(&D) && D.Failure);
    BuildBios();
    Put8(PPT_BASE + CLOCKS + 1, 2); /* clock entries too small */
    CHECK(!Parse(&D) && D.Failure);
    BuildBios();
    for (i = 0; i < 4; i++)
        Sclk(i, 0, 0, 0);
    CHECK(!Parse(&D) && D.Failure);
    BuildBios();
    Put8(IGP(ucHtcTmpLmt), 4); /* not above the hysteresis */
    CHECK(!Parse(&D) && D.Failure);
    BuildBios();
    Put32(IGP(ulMinEngineClock), 60000); /* above every SCLK */
    CHECK(!Parse(&D) && D.Failure);
}

/* The expected writes of trinity_dpm_setup_asic and trinity_dpm_enable,
 * by hand: SST p = 8 * 10000 / 100 = 800, u = 0; boot level 300 MHz with
 * DID ceil(1440000 / 30000) = 0x30 and 0x60 for half the clock, VID index
 * 1 -> 0x40, AT 30; TTT HT (203 + 49) * 8, LT (203 + 49 - 5) * 8;
 * PM_I_CNTL_1 ni = ceil(40000 / PM_TP 1000) = 40. */
static const EVENT EnableTrace[] = {
    {'M', 0x220, 1}, {'M', 0x6e8, 0x320}, {'M', 0x220, 0},
    {'M', 0x220, 1},
    {'S', 0x1f000, 0xffff30ff}, {'S', 0x1f014, 0x11602233},
    {'S', 0x1f000, 0xff4030ff}, {'S', 0x1f000, 0x004030ff},
    {'S', 0x1f004, 0xffff00ff}, {'S', 0x1f004, 0xffff0000},
    {'S', 0x1f00c, 0xabcd1201}, {'S', 0x1f00c, 0xabcd0001},
    {'S', 0x1f004, 0xff000000}, {'S', 0x1f004, 0x00000000},
    {'S', 0x1f010, 0x1234561e},
    {'S', 0x1f000, 0x00403001},
    {'S', 0x1f020, 0xffffff00}, {'S', 0x1f040, 0xffffff00}, {'S', 0x1f060, 0xffffff00},
    {'S', 0x1f080, 0xffffff00}, {'S', 0x1f0a0, 0xffffff00}, {'S', 0x1f0c0, 0xffffff00},
    {'S', 0x1f0e0, 0xffffff00},
    {'M', 0x690, 0x00c00033}, {'M', 0x678, 0x020f3802},
    {'S', 0x1f10c, 0x07e007b8}, {'S', 0x1f108, 0x0000ff01},
    {'S', 0x1f464, 0x00010028},
    {'S', 0x1f100, 0x0100ab01}, {'M', 0x670, 0x0000fe05}, {'M', 0x770, 0x00000001},
    {'S', 0xe0003040, 1}, {'G', 0x22c, 0x102},
    {'G', 0x22c, 0x121}, {'M', 0x220, 0},
};

/* trinity_dpm_set_power_state and the AUTO level, MMIO and messages only */
static const EVENT SetTrace[] = {
    {'M', 0x220, 1}, {'G', 0x22c, 0x104}, {'G', 0x22c, 0x104}, {'G', 0x22c, 0x41},
    {'M', 0x220, 0},
    {'G', 0x22c, 0x112}, {'G', 0x22c, 0x112}, {'G', 0x22c, 0x112}, {'G', 0x22c, 0x112},
};

static void Enable(void)
{
    /* Levels 0-3 of the performance state: CNTL_0, PG_CNTL, VID */
    static const ULONG Cntl0[4] = {0x00484801, 0x00403001, 0x00382401, 0x00301d01};
    static const ULONG PgCntl[4] = {0x11902233, 0x11602233, 0x11482233, 0x113a2233};
    static const ULONG Cntl1[4] = {0, 0x00010000, 0x00010000, 0x00010000};
    ARUBA_DPM D;
    ULONG i, j, k, n = sizeof(EnableTrace) / sizeof(EnableTrace[0]), First = 0, Second = 0;
    int Same = 1;

    BuildBios();
    ResetModel();
    CHECK(Parse(&D));
    CHECK(RadeonArubaDpmStart(&D, &Io));
    CHECK(D.Enabled && !D.Failure && DpmOn);
    CHECK(Events >= n);
    for (i = 0; i < n && i < Events; i++)
        if (Trace[i].Kind != EnableTrace[i].Kind || Trace[i].Offset != EnableTrace[i].Offset ||
            Trace[i].Value != EnableTrace[i].Value)
        {
            printf("  event %u: %c 0x%x = 0x%08x, want %c 0x%x = 0x%08x\n", i, Trace[i].Kind,
                   Trace[i].Offset, Trace[i].Value, EnableTrace[i].Kind, EnableTrace[i].Offset,
                   EnableTrace[i].Value);
            Same = 0;
            break;
        }
    CHECK(Same);
    /* The rest: only the mutex and messages of SetTrace, in that order,
     * and the state table programmed between the two ForceStates. */
    for (j = 0, k = i; k < Events; k++)
    {
        if (Trace[k].Kind == 'S')
            continue;
        if (j < sizeof(SetTrace) / sizeof(SetTrace[0]))
            CHECK(Trace[k].Kind == SetTrace[j].Kind && Trace[k].Offset == SetTrace[j].Offset &&
                  Trace[k].Value == SetTrace[j].Value);
        if (j == 1)
            First = k;
        if (j == 2)
            Second = k;
        ++j;
    }
    CHECK(j == sizeof(SetTrace) / sizeof(SetTrace[0]));
    for (k = i; k < Events; k++)
        if (Trace[k].Kind == 'S' && Trace[k].Offset >= 0x1f000 && Trace[k].Offset < 0x1f100 &&
            !(k < First && Trace[k].Offset == 0x1f000))
            CHECK(k > First && k < Second);
    for (i = 0; i < 4; i++)
    {
        CHECK(SmcGet(0x1f000 + i * 0x20) == Cntl0[i]);
        CHECK(SmcGet(0x1f014 + i * 0x20) == PgCntl[i]);
        CHECK(SmcGet(0x1f004 + i * 0x20) == Cntl1[i]);
        CHECK(SmcGet(0x1f00c + i * 0x20) == 0xabcd0001);
        CHECK(SmcGet(0x1f010 + i * 0x20) == 0x1234561e);
    }
    for (i = 4; i < 8; i++)
        CHECK(SmcGet(0x1f000 + i * 0x20) == 0xffffff00 && SmcGet(0x1f004 + i * 0x20) == 0xffffffff);
    CHECK(SmcGet(0x1f5f8) == 0x0000ff61);
    CHECK(SmcGet(0x1f100) == 0x0100ab01 && SmcGet(0xe0003040) == 0);
    CHECK(Mmio[0x220 / 4] == 0 && Mmio[0x670 / 4] == 0xfe05);
    CHECK(D.Current.Levels == 4 && D.Divider[0] == 0x48 && D.Divider[3] == 0x1d &&
          D.Vid[0] == 0x48 && D.Vid[3] == 0x30);
    CHECK(Divisions == 10); /* boot level and four levels, sclk and sclk / 2 */
    CHECK(Count('G', 0x22c, 0x102) == 1);

    /* Without a performance state: on, at the boot level only. */
    NonClock(2, ATOM_PPLIB_CLASSIFICATION_UI_BALANCED, 0);
    ResetModel();
    CHECK(Parse(&D) && RadeonArubaDpmStart(&D, &Io) && D.Current.Levels == 1);
    CHECK(Count('G', 0x22c, 0x104) == 0 && Count('G', 0x22c, 0x112) == 0 && DpmOn);
    CHECK(SmcGet(0x1f000) == 0x00403001 && SmcGet(0x1f020) == 0xffffff00);

    /* An SMU without BAPM answers "unknown message": still on. */
    BuildBios();
    ResetModel();
    FailMessage = 0x121;
    FailResponse = 0xfe;
    CHECK(Parse(&D) && RadeonArubaDpmStart(&D, &Io) && D.Enabled);
}

/* Each failure must leave every register as it was. */
static void Failures(void)
{
    static const struct { ULONG Message, Response; } Refusals[] = {
        {0x102, 0xff}, {0x102, 0x00}, {0x121, 0xff}, {0x104, 0xff}, {0x41, 0xfe}, {0x112, 0xff},
    };
    ARUBA_DPM D;
    ULONG i;

    BuildBios();
    ResetModel();
    DenyMutex = 1;
    CHECK(Parse(&D) && !RadeonArubaDpmStart(&D, &Io) && D.Failure && !D.Enabled);
    CHECK(Events == 2 && Trace[0].Value == 1 && Trace[1].Value == 0 && Unchanged());

    ResetModel();
    SmcSet(0x1f100, 1);
    memcpy(InitialSmcValue, SmcValue, sizeof(SmcValue));
    CHECK(Parse(&D) && !RadeonArubaDpmStart(&D, &Io) && D.Failure);
    CHECK(Count('S', 0x1f000, 0xffff30ff) == 0 && Unchanged());

    for (i = 0; i < sizeof(Refusals) / sizeof(Refusals[0]); i++)
    {
        ResetModel();
        FailMessage = Refusals[i].Message;
        FailResponse = Refusals[i].Response;
        CHECK(Parse(&D) && !RadeonArubaDpmStart(&D, &Io) && D.Failure && !D.Enabled);
        CHECK(Unchanged());
        CHECK(D.Response == Refusals[i].Response);
    }

    ResetModel();
    NoDynamicPm = 1;
    CHECK(Parse(&D) && !RadeonArubaDpmStart(&D, &Io) && D.Failure && Unchanged());

    ResetModel();
    SmcSet(0x1f468, 0);
    memcpy(InitialSmcValue, SmcValue, sizeof(SmcValue));
    CHECK(Parse(&D) && !RadeonArubaDpmStart(&D, &Io) && D.Failure && Unchanged());

    for (i = 1; i <= 10; i += 3) /* boot level, then levels of the new state */
    {
        ResetModel();
        FailDivider = i;
        CHECK(Parse(&D) && !RadeonArubaDpmStart(&D, &Io) && D.Failure && Unchanged());
    }

    memset(&D, 0, sizeof(D));
    ResetModel();
    CHECK(!RadeonArubaDpmStart(&D, &Io) && Events == 0);
}

int main(void)
{
    Parsing();
    Enable();
    Failures();
    printf("aruba_dpm: %u passed, %u failed\n", Passed, Failed);
    return Failed != 0;
}
