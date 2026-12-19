/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host test for aruba_gating.c: the RLC microcode load, the save/restore
 * and clear-state blocks, the clock and power gating writes and the ring
 * tests, through a model of the MMIO and SMC spaces and of the RLC. The
 * write order is checked against values worked out by hand from Linux
 * evergreen.c, trinity_dpm.c and sumo_dpm.c.
 *
 * The model powers the GFX block down once power gating is armed and it
 * has been idle, saving the registers the save/restore block lists into
 * the save slots of that block and clobbering them; with only clock gating
 * armed it stops the clocks. A ring test wakes it only through the CP's
 * context busy/empty signal (CP_INT_CNTL of ring 0, which Linux always
 * sets) to a running RLC, which restores the slots and replays the clear
 * state from the addresses in its header. A ring test passes only if
 * every register came back. The stages and their undo are checked one by
 * one.
 *
 *   cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      test_aruba_gating.c -o "$TMPDIR/gating" && "$TMPDIR/gating"
 *
 * -DARUBA_GATING_STUB builds it against a stub that never gates; that
 * build must fail.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef uint16_t USHORT;
typedef uint8_t UCHAR;
typedef uint32_t u32;
#define FIELD_OFFSET(T, F) ((ULONG)offsetof(T, F))
#define RADEON_HOST_TEST
typedef const char *ARUBA_FIRMWARE_DIRECTORY;
#define ARUBA_FIRMWARE_FORMAT "%s"

static unsigned LogCount;
static char LastLog[512];
static void GatingLog(const char *Format, ...) __attribute__((format(printf, 1, 2)));
static void GatingLog(const char *Format, ...)
{
    va_list Args;
    va_start(Args, Format);
    vsnprintf(LastLog, sizeof(LastLog), Format, Args);
    va_end(Args);
    ++LogCount;
}

/* RadeonArubaReadFile, as aruba_gfx.h declares it, over FileBytes */
static int FileFound;
static ULONG FileSize;
static unsigned char FileBytes[8192];
static char FileName[64];
int RadeonArubaReadFile(ARUBA_FIRMWARE_DIRECTORY Directory, const char *Name, void *Buffer,
                        ULONG Capacity, ULONG *Size)
{
    (void)Directory;
    snprintf(FileName, sizeof(FileName), "%s", Name);
    *Size = 0;
    if (FileFound <= 0)
        return FileFound;
    *Size = FileSize;
    memcpy(Buffer, FileBytes, FileSize < Capacity ? FileSize : Capacity);
    return 1;
}

#ifdef ARUBA_GATING_STUB
#include "aruba_gating.h"
#include "clearstate_cayman.h"
int RadeonArubaGatingLoad(ARUBA_GATING *G, ARUBA_FIRMWARE_DIRECTORY Directory)
{
    (void)Directory;
    G->Microcode = 0;
    return 0;
}
int RadeonArubaGatingStart(ARUBA_GATING *G, const ARUBA_GATING_IO *Io)
{
    (void)Io;
    G->Failure = "stub";
    GatingLog("radeonfb: stub\n");
    return 0;
}
#else
#include "aruba_gating.c"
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

/* Model ******************************************************************/

#define MMIO_BYTES 0x10000u
#define MAX_SMC 32
#define MAX_TRACE 8192
#define VA 0x0f00123000ull /* GPU address of the RLC memory */
typedef struct { char Kind; ULONG Offset, Value; } EVENT; /* 'M' MMIO, 'S' SMC, 'R' ring test */

static ULONG Mmio[MMIO_BYTES / 4];
static ULONG SmcAddr[MAX_SMC], SmcValue[MAX_SMC], SmcCount;
static EVENT Trace[MAX_TRACE];
static ULONG Events, Reads;
static ARUBA_RLC_MEMORY Memory;
static ULONG RlcRam[ARUBA_RLC_UCODE_DWORDS], RlcAddr;
static ULONG Ucode[ARUBA_RLC_UCODE_DWORDS]; /* what the RLC must hold */
/* GFX power: what went down, what came back */
static int Powered, ClockOff;
static ULONG IdleUs, PowerDowns, PowerUps, BadWakes, ClockOffs;
static ULONG CpInt[4], InitialCpInt[4]; /* CP_INT_CNTL per SRBM_GFX_CNTL ring */
static ULONG TruthReg[256], TruthValue[256], TruthCount;
static ULONG CsExtents, CsDwords, CsBad;
/* Fault injection */
static ULONG DenyMutex, RlcStuck, FailDivider, FailRingAt, FailRingFrom, RingCalls;

static ULONG *SmcSlot(ULONG Addr)
{
    ULONG i;
    for (i = 0; i < SmcCount; i++)
        if (SmcAddr[i] == Addr)
            return &SmcValue[i];
    if (SmcCount == MAX_SMC)
    {
        printf("SMC model full\n");
        return &SmcValue[0];
    }
    SmcAddr[SmcCount] = Addr;
    SmcValue[SmcCount] = 0;
    return &SmcValue[SmcCount++];
}
static void SmcSet(ULONG Addr, ULONG Value) { *SmcSlot(Addr) = Value; }
static ULONG SmcGet(ULONG Addr) { return *SmcSlot(Addr); }

static void Record(char Kind, ULONG Offset, ULONG Value)
{
    if (Events < MAX_TRACE)
        Trace[Events++] = (EVENT){Kind, Offset, Value};
}

/* The block the RLC finds at a >> 8 base register, or NULL */
static volatile ULONG *Block(ULONG Base, ULONG Field, ULONG Dwords)
{
    ULONGLONG At = (ULONGLONG)Base << 8;
    if (At != VA + Field)
        return NULL;
    (void)Dwords;
    return Field ? Memory.ClearState : Memory.SaveRestore;
}

static int PgArmed(void)
{
    return (Mmio[0x3f00 / 4] & 0x181) == 0x181 && (Mmio[0x678 / 4] & 4) &&
           (SmcGet(0x1f38c) & 0xff) && (Mmio[0x6e0 / 4] & 0xffff);
}

/* The RLC saves each listed register into its slot, then the block loses
 * them. */
static void PowerDown(void)
{
    volatile ULONG *Sr = Block(Mmio[0x3f10 / 4], 0, 1024);
    ULONG k, r;
    TruthCount = 0;
    if (Sr)
        for (k = 0; k + 2 < 1024 && Sr[k] != 0; k += 3)
            for (r = 0; r < 2; r++)
            {
                ULONG Reg = ((Sr[k] >> (16 * r)) & 0xffff) << 2;
                if (!Reg || Reg >= MMIO_BYTES || TruthCount == 256)
                    continue;
                Sr[k + 1 + r] = Mmio[Reg / 4];
                TruthReg[TruthCount] = Reg;
                TruthValue[TruthCount++] = Mmio[Reg / 4];
            }
    for (k = 0; k < TruthCount; k++)
        Mmio[TruthReg[k] / 4] = 0xdead0000u | k;
    Powered = 0;
    ++PowerDowns;
}

/* The RLC hears that the CP has work only through ring 0's context
 * busy/empty interrupt enables. */
static int WakeSignal(void)
{
    return (Mmio[0x3f00 / 4] & 1) && (CpInt[0] & (3u << 19)) == (3u << 19);
}

/* Only a running RLC with the right microcode brings the block back: it
 * restores the save slots, then replays the clear state. */
static int PowerUp(void)
{
    volatile ULONG *Sr = Block(Mmio[0x3f10 / 4], 0, 1024);
    volatile ULONG *Cs = Block(Mmio[0x3f20 / 4], FIELD_OFFSET(ARUBA_RLC_MEMORY, ClearState), 2048);
    ULONG k, r, i;
    if (!(Mmio[0x3f00 / 4] & 1) || memcmp(RlcRam, Ucode, sizeof(Ucode)) || !Sr || !Cs)
        return 0;
    for (k = 0; k + 2 < 1024 && Sr[k] != 0; k += 3)
        for (r = 0; r < 2; r++)
        {
            ULONG Reg = ((Sr[k] >> (16 * r)) & 0xffff) << 2;
            if (Reg && Reg < MMIO_BYTES)
                Mmio[Reg / 4] = Sr[k + 1 + r];
        }
    CsExtents = CsDwords = 0;
    for (k = 1; k + 2 < 2048 && Cs[k] != 1; k += 3)
    {
        ULONGLONG At = ((ULONGLONG)Cs[0] << 32) | Cs[k];
        ULONG Reg = Cs[k + 1], n = (Cs[k + 2] & 0xffffff) / 4, Index = 0, Found = 0;
        const struct cs_section_def *S = cayman_cs_data;
        /* The extent of the Linux table that starts at this register */
        for (i = 0; S[i].section; i++)
            for (r = 0; S[i].section[r].extent; r++)
                if (S[i].section[r].reg_index * 4 == Reg && S[i].section[r].reg_count == n)
                    Found = 1, Index = i * 16 + r;
        if ((Cs[k + 2] >> 24) != 0x08 || !Found ||
            At < VA + FIELD_OFFSET(ARUBA_RLC_MEMORY, ClearState) ||
            At + 4ull * n > VA + sizeof(Memory))
        {
            ++CsBad;
            break;
        }
        for (i = 0; i < n; i++)
            if (Cs[(At - VA - FIELD_OFFSET(ARUBA_RLC_MEMORY, ClearState)) / 4 + i] !=
                S[Index / 16].section[Index % 16].extent[i])
            {
                ++CsBad;
                break;
            }
        ++CsExtents;
        CsDwords += n;
    }
    for (k = 0; k < TruthCount; k++)
        if (Mmio[TruthReg[k] / 4] != TruthValue[k])
        {
            ++BadWakes;
            break;
        }
    Powered = 1;
    IdleUs = 0;
    ++PowerUps;
    return k == TruthCount && !CsBad;
}

static ULONG ModelRead(void *Context, ULONG Offset)
{
    (void)Context;
    ++Reads;
    switch (Offset)
    {
    case 0x204: return SmcGet(Mmio[0x200 / 4]);
    case 0x220: return DenyMutex ? 0 : Mmio[0x220 / 4];
    case 0x3f00: return RlcStuck ? 0 : Mmio[0x3f00 / 4];
    case 0xc124: return CpInt[Mmio[0xe44 / 4] & 3];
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
    if (Offset != 0x200)
        Record('M', Offset, Value);
    if (Offset == 0x3f2c)
        RlcAddr = Value;
    if (Offset == 0x3f30 && RlcAddr < ARUBA_RLC_UCODE_DWORDS)
        RlcRam[RlcAddr] = Value;
    if (Offset == 0xc124)
    {
        CpInt[Mmio[0xe44 / 4] & 3] = Value;
        return;
    }
    Mmio[Offset / 4] = Value;
    /* Clearing DYN_PWR_DOWN_EN powers the block up, clearing
     * DYN_GFX_CLK_OFF_EN or forcing the clocks starts them */
    if (Offset == 0x678 && !(Value & 4) && !Powered)
        PowerUp();
    if (Offset == 0x678 && (!(Value & 0x80) || (Value & 0x100)))
        ClockOff = 0;
}

static void ModelDelay(void *Context, ULONG Us)
{
    (void)Context;
    IdleUs += Us;
    if (Powered && PgArmed() && IdleUs >= 500)
        PowerDown();
    else if (Powered && !ClockOff && (Mmio[0x678 / 4] & 0x80) && IdleUs >= 500)
    {
        ClockOff = 1;
        ++ClockOffs;
    }
}

/* ComputeMemoryEnginePLL stand-in, as test_aruba_dpm.c: VCO 3.6 GHz */
static int ModelDivider(void *Context, ULONG Sclk10k, ULONG *Post)
{
    (void)Context;
    if (FailDivider)
        return 0;
    *Post = (1440000 + Sclk10k - 1) / Sclk10k;
    return 1;
}

static int ModelRing(void *Context)
{
    int Ok = 1;
    (void)Context;
    ++RingCalls;
    if (RingCalls == FailRingAt || (FailRingFrom && RingCalls >= FailRingFrom))
        Ok = 0;
    else if ((!Powered || ClockOff) && !WakeSignal())
        Ok = 0;
    else if (!Powered)
        Ok = PowerUp();
    if (Ok)
        ClockOff = 0;
    if (Ok)
        IdleUs = 0;
    Record('R', 0, (ULONG)Ok);
    return Ok;
}

static const ARUBA_GATING_IO Io = {NULL, ModelRead, ModelWrite, ModelDelay, ModelDivider, ModelRing};

static ULONG InitialMmio[MMIO_BYTES / 4];
static ULONG InitialSmcAddr[MAX_SMC], InitialSmcValue[MAX_SMC], InitialSmcCount;

static void Snapshot(void)
{
    memcpy(InitialMmio, Mmio, sizeof(Mmio));
    memcpy(InitialSmcAddr, SmcAddr, sizeof(SmcAddr));
    memcpy(InitialSmcValue, SmcValue, sizeof(SmcValue));
    InitialSmcCount = SmcCount;
    memcpy(InitialCpInt, CpInt, sizeof(CpInt));
}

/* The X550DP values where measured (SCLK_PWRMGT_CNTL with DPM on, RLC_CNTL,
 * CG_PG_CTRL), patterns elsewhere so the read-modify-writes show what
 * they keep. */
static void ResetModel(void)
{
    ULONG i;
    memset(Mmio, 0, sizeof(Mmio));
    memset(&Memory, 0x5a, sizeof(Memory));
    memset(RlcRam, 0, sizeof(RlcRam));
    SmcCount = Events = Reads = RlcAddr = 0;
    Powered = 1;
    ClockOff = 0;
    IdleUs = PowerDowns = PowerUps = BadWakes = TruthCount = ClockOffs = 0;
    memset(CpInt, 0, sizeof(CpInt));
    CpInt[1] = 0x00000011; /* rings 1 and 2 must be left alone */
    CpInt[2] = 0x00000022;
    CsExtents = CsDwords = CsBad = 0;
    DenyMutex = RlcStuck = FailDivider = FailRingAt = FailRingFrom = RingCalls = 0;
    LogCount = 0;
    LastLog[0] = 0;
    for (i = 0x8000; i < 0xb000; i += 4)
        Mmio[i / 4] = 0x10000000u | i;
    for (i = 0x3f04; i < 0x4000; i += 4)
        Mmio[i / 4] = 0x20000000u | i;
    Mmio[0x3f00 / 4] = 0;
    Mmio[0x678 / 4] = 0x022f3802;
    Mmio[0x6d8 / 4] = 0xabcd1234;
    Mmio[0x68c / 4] = 0x5555aaaa;
    Mmio[0x6e0 / 4] = 0;
    Mmio[0x8950 / 4] = 0x00000001; /* no SIMD disabled */
    Mmio[0x98f8 / 4] = 0x12010001;
    Mmio[0xe44 / 4] = 0;            /* SRBM_GFX_CNTL: ring 0, as the probe leaves it */
    Mmio[0x3e00 / 4] = 0x00000010;  /* IH ring and interrupts off */
    Mmio[0x3e18 / 4] = 0x00101000;
    SmcSet(0x1f38c, 0x00ff12ff);
    SmcSet(0xe000101c, 0);
    SmcSet(0xe0003024, 0x40);
    Snapshot();
}

/* Everything as before, except the SMC index, the HDP flush trigger and
 * the RLC microcode data port, and the block powered and clocked. */
static int Unchanged(void)
{
    ULONG i;
    for (i = 0; i < MMIO_BYTES / 4; i++)
        if (i != 0x200 / 4 && i != 0x5480 / 4 && i != 0x3f30 / 4 && Mmio[i] != InitialMmio[i])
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
    for (i = 0; i < 4; i++)
        if (CpInt[i] != InitialCpInt[i])
        {
            printf("  CP_INT_CNTL ring %u = 0x%08x, was 0x%08x\n", i, CpInt[i], InitialCpInt[i]);
            return 0;
        }
    return Powered && !ClockOff;
}

static ULONG Count(char Kind, ULONG Offset)
{
    ULONG i, n = 0;
    for (i = 0; i < Events; i++)
        if (Trace[i].Kind == Kind && Trace[i].Offset == Offset)
            ++n;
    return n;
}

static ULONG Word(ULONG i)
{
    return 0x80000000u ^ (i * 0x9e3779b9u);
}

static void Firmware(ULONG Size)
{
    ULONG i;
    FileFound = 1;
    FileSize = Size;
    for (i = 0; i < sizeof(FileBytes) / 4; i++)
    {
        FileBytes[4 * i] = (unsigned char)(Word(i) >> 24);
        FileBytes[4 * i + 1] = (unsigned char)(Word(i) >> 16);
        FileBytes[4 * i + 2] = (unsigned char)(Word(i) >> 8);
        FileBytes[4 * i + 3] = (unsigned char)Word(i);
    }
    for (i = 0; i < ARUBA_RLC_UCODE_DWORDS; i++)
        Ucode[i] = Word(i);
}

/* A ready ARUBA_GATING for the ASUS: 990D, 100 MHz reference */
static void Setup(ARUBA_GATING *G)
{
    memset(G, 0, sizeof(*G));
    Firmware(6144);
    G->WantCg = G->WantPg = 1;
    G->DpmOn = G->RingUp = 1;
    G->Memory = &Memory;
    G->MemoryVa = VA;
    G->DeviceId = 0x990D;
    G->Xclk = 10000;
    G->Timeout = 50;
    CHECK(RadeonArubaGatingLoad(G, "/fw") && G->Microcode && !G->Reported && LogCount == 0);
    LogCount = 0;
}

/* Tests ******************************************************************/

static ULONG Expected[2 * ARUBA_RLC_UCODE_DWORDS + 64][3], ExpectedCount;
static void Expect(char Kind, ULONG Offset, ULONG Value)
{
    Expected[ExpectedCount][0] = (ULONG)Kind;
    Expected[ExpectedCount][1] = Offset;
    Expected[ExpectedCount++][2] = Value;
}

static int SameTrace(void)
{
    ULONG i;
    for (i = 0; i < ExpectedCount && i < Events; i++)
        if ((ULONG)Trace[i].Kind != Expected[i][0] || Trace[i].Offset != Expected[i][1] ||
            Trace[i].Value != Expected[i][2])
        {
            printf("  event %u: %c 0x%x = 0x%08x, want %c 0x%x = 0x%08x\n", i, Trace[i].Kind,
                   Trace[i].Offset, Trace[i].Value, (char)Expected[i][0], Expected[i][1],
                   Expected[i][2]);
            return 0;
        }
    if (Events != ExpectedCount)
        printf("  %u events, want %u\n", Events, ExpectedCount);
    return Events == ExpectedCount;
}

/* Linux, worked out by hand for xclk 10000 (100 MHz) and VA 0x0f00123000:
 * evergreen_rlc_resume: 990D has 4 SIMDs per SE, all present, so the load
 * balancer is set; bases VA >> 8 and (VA + 0x1000) >> 8; RLC_CNTL
 * RLC_ENABLE | GFX_POWER_GATING_ENABLE | GFX_POWER_GATING_SRC = 0x181.
 * r600_irq_init -> evergreen_disable_interrupt_state: ring 0 (RINGID 0 in
 * SRBM_GFX_CNTL) CP_INT_CNTL = CNTX_BUSY_INT_ENABLE | CNTX_EMPTY_INT_ENABLE
 * = 0x00180000.
 * sumo_program_git: u_and_p(19, 10000, 16) -> p 1900 = 0x76c.
 * sumo_program_grsd: u_and_p(1, 10000, 14) -> p 100, u 0:
 *   PHC(64) | SDC(100) = 0x40 | 0xc800.
 * trinity_gfx_clockgating_enable: SCLK_PWRMGT_CNTL | DYN_GFX_CLK_OFF_EN.
 * trinity_gfx_powergating_initialize: 250 MHz post divider 58 = 0x3a,
 *   SSSD(1) | PDS_DIV(0x3a) = 0x13a; u_and_p(500, 10000, 16) -> p 50000
 *   = 0xc350, u 0: CG_PG_CTRL 0xc350, CG_GIPOT 0xc350 in the high half.
 * trinity_gfx_powergating_enable: efuse 0, so only | DYN_PWR_DOWN_EN.
 * Each stage is followed by three idles and ring tests. */
static void Enable(void)
{
    ARUBA_GATING G;
    ULONG i;

    ResetModel();
    Setup(&G);
    CHECK(G.Ucode[0] == Word(0) && G.Ucode[1535] == Word(1535) && !strcmp(FileName, "ARUBA_rlc.bin"));
    CHECK(RadeonArubaGatingStart(&G, &Io));
    CHECK(!G.Failure && G.RlcRunning && G.CgOn && G.PgOn && !G.RingDead && G.RingPassed == 9);
    CHECK(G.Stage == ARUBA_GATING_STAGE_PG && G.FailedStage == 0 && G.SavedCount == 22);

    ExpectedCount = 0;
    Expect('R', 0, 1);
    Expect('M', 0xe44, 0);
    Expect('M', 0x5480, 1);
    Expect('M', 0x3f00, 0);
    Expect('M', 0x3f0c, 0);
    Expect('M', 0x3fe8, 0x00030003);
    Expect('M', 0x3fec, 0x00601004);
    Expect('M', 0x3fe4, 0xffffffff);
    Expect('M', 0x3f18, 0);
    Expect('M', 0x3f14, 0x2000);
    Expect('M', 0x3f10, 0x0f001230);
    Expect('M', 0x3f20, 0x0f001240);
    Expect('M', 0x3f44, 0);
    Expect('M', 0x3f48, 0);
    for (i = 0; i < ARUBA_RLC_UCODE_DWORDS; i++)
    {
        Expect('M', 0x3f2c, i);
        Expect('M', 0x3f30, Word(i));
    }
    Expect('M', 0x3f2c, 0);
    Expect('M', 0x3f00, 0x181);
    Expect('M', 0xc124, 0x00180000);
    for (i = 0; i < 3; i++)
        Expect('R', 0, 1);
    Expect('M', 0x220, 1);
    Expect('M', 0x6d8, 0xabcd076c);
    Expect('M', 0x68c, 0x0000c840);
    Expect('M', 0x678, 0x022f3882);
    Expect('M', 0x220, 0);
    for (i = 0; i < 3; i++)
        Expect('R', 0, 1);
    Expect('M', 0x220, 1);
    Expect('S', 0x1f38c, 0x00ff013a);
    Expect('M', 0x6e0, 0x0000c350);
    Expect('M', 0x6d8, 0xc350076c);
    Expect('M', 0x678, 0x022f3886);
    Expect('M', 0x220, 0);
    for (i = 0; i < 3; i++)
        Expect('R', 0, 1);
    CHECK(SameTrace());

    /* The CG idles stopped the clocks, the PG idles gated the block, and
     * each ring test brought it back whole, with the 9 clear-state extents
     * (1,004 registers) of clearstate_cayman.h */
    CHECK(ClockOffs == 3 && PowerDowns == 3 && PowerUps == 3 && BadWakes == 0 && CsBad == 0);
    CHECK(TruthCount == 122 && CsExtents == 9 && CsDwords == 1004);
    CHECK(!memcmp(RlcRam, Ucode, sizeof(Ucode)));
    CHECK(CpInt[0] == 0x00180000 && CpInt[1] == 0x11 && CpInt[2] == 0x22 && Mmio[0xe44 / 4] == 0);
    /* sumo_rlc_init blocks */
    CHECK(Memory.SaveRestore[0] == 0x263c263f && Memory.SaveRestore[3] == 0x260e260d);
    CHECK(Memory.SaveRestore[180] == 0x200b260c && Memory.SaveRestore[183] == 0);
    CHECK(Memory.ClearState[0] == 0x0f && Memory.ClearState[1] == 0x00124074);
    CHECK(Memory.ClearState[2] == 0x28000 && Memory.ClearState[3] == 0x080007a0);
    CHECK(Memory.ClearState[4] == 0x00124074 + 488 * 4 && Memory.ClearState[5] == 0xa1f5 * 4);
    CHECK(Memory.ClearState[28] == 1 && Memory.ClearState[29] == cayman_cs_data[0].section[0].extent[0]);
    CHECK(Mmio[0x3f00 / 4] == 0x181 && Mmio[0x678 / 4] == 0x022f3886 && Mmio[0x220 / 4] == 0);
    CHECK(SmcGet(0xe0003024) == 0x40 && Mmio[0x3f2c / 4] == 0);
    CHECK(LogCount == 1);
    CHECK(!strcmp(LastLog, "radeonfb: Aruba GFX gating on (all stages passed), RLC on CG on PG on, "
                           "stage 3 failed 0, 9 ring tests passed, RLC_CNTL 00000181 "
                           "SCLK_PWRMGT_CNTL 022f3886 CG_PG_CTRL 0000c350 CG_GIT c350076c\n"));

    /* Clock gating alone: no power gating writes, the block never gated */
    ResetModel();
    Setup(&G);
    G.WantPg = 0;
    CHECK(RadeonArubaGatingStart(&G, &Io) && G.CgOn && !G.PgOn && G.RingPassed == 6);
    CHECK(G.Stage == ARUBA_GATING_STAGE_CG && !G.FailedStage && !G.Failure);
    CHECK(Count('S', 0x1f38c) == 0 && Count('M', 0x6e0) == 0 && Count('M', 0x6d8) == 1);
    CHECK(Mmio[0x678 / 4] == 0x022f3882 && Mmio[0x3f00 / 4] == 0x181 && PowerDowns == 0 && ClockOffs == 3);
    CHECK(LogCount == 1 && strstr(LastLog, "gating on (all stages passed), RLC on CG on PG off"));

    /* Power gating alone */
    ResetModel();
    Setup(&G);
    G.WantCg = 0;
    CHECK(RadeonArubaGatingStart(&G, &Io) && !G.CgOn && G.PgOn && PowerDowns == 3 && G.RingPassed == 6);
    CHECK(Count('M', 0x68c) == 0 && Count('M', 0x6d8) == 1 && Mmio[0x6d8 / 4] == 0xc3501234);
    CHECK(Mmio[0x678 / 4] == 0x022f3806 && G.Stage == ARUBA_GATING_STAGE_PG);

    /* A 200 MHz reference: CG_PG_CTRL gets SU 1 (u_and_p(500, 20000, 16):
     * i_c 100000 >> 16 = 1, so u 1 and p 100000 / 4 = 0x61a8); sumo_program_git
     * p 3800 = 0xed8; sumo_program_grsd p 200. At an absurd 20 GHz only
     * sumo_program_grsd's SU turns 1: p 5000 | SU(1) << 23, unmasked as in Linux. */
    ResetModel();
    Setup(&G);
    G.Xclk = 20000;
    CHECK(RadeonArubaGatingStart(&G, &Io));
    CHECK(Mmio[0x6e0 / 4] == 0x000161a8 && Mmio[0x6d8 / 4] == 0x61a80ed8 && Mmio[0x68c / 4] == 0x00019040);
    ResetModel();
    Setup(&G);
    G.Xclk = 2000000;
    G.WantPg = 0;
    CHECK(RadeonArubaGatingStart(&G, &Io) && Mmio[0x68c / 4] == (64u | (5000u << 9) | (1u << 23)));

    /* A fused-off render backend: SMU_SCRATCH_A bit 0, before DYN_PWR_DOWN_EN */
    ResetModel();
    SmcSet(0xe000101c, 1u << 16);
    Snapshot();
    Setup(&G);
    CHECK(RadeonArubaGatingStart(&G, &Io) && SmcGet(0xe0003024) == 0x41);
    for (i = 0; i < Events && !(Trace[i].Kind == 'S' && Trace[i].Offset == 0xe0003024); i++)
        ;
    CHECK(i + 1 < Events && Trace[i + 1].Kind == 'M' && Trace[i + 1].Offset == 0x678 &&
          Trace[i + 1].Value == 0x022f3886);

    /* A disabled SIMD: no load balancer */
    ResetModel();
    Mmio[0x8950 / 4] = 0x00040001;
    Snapshot();
    Setup(&G);
    CHECK(RadeonArubaGatingStart(&G, &Io) && Count('M', 0x3fe8) == 0 && Count('M', 0x3f14) == 0);
    /* 0x9900 has 6 */
    ResetModel();
    Setup(&G);
    G.DeviceId = 0x9900;
    CHECK(RadeonArubaGatingStart(&G, &Io) && Count('M', 0x3fe8) == 1);
}

/* Three SCLK_PWRMGT_CNTL writes in a row somewhere in the trace */
static int Sclk678(ULONG A, ULONG B, ULONG C)
{
    ULONG i;
    for (i = 0; i + 2 < Events; i++)
        if (Trace[i].Offset == 0x678 && Trace[i].Value == A && Trace[i + 1].Offset == 0x678 &&
            Trace[i + 1].Value == B && Trace[i + 2].Offset == 0x678 && Trace[i + 2].Value == C)
            return 1;
    return 0;
}

/* With the RLC running and nothing gated: the registers as they were but
 * for the RLC stage's, which hold what the RLC stage wrote. */
static int RlcOnly(void)
{
    return Mmio[0x3f00 / 4] == 0x181 && CpInt[0] == 0x00180000 && Mmio[0x678 / 4] == 0x022f3802 &&
           Mmio[0x6d8 / 4] == 0xabcd1234 && Mmio[0x68c / 4] == 0x5555aaaa && Mmio[0x6e0 / 4] == 0 &&
           SmcGet(0x1f38c) == 0x00ff12ff && SmcGet(0xe0003024) == 0x40 && Powered && !ClockOff;
}

/* Each failure leaves every register it undid as it was and prints one line. */
static void Failures(void)
{
    static const ULONG Bad[] = {0, 6143, 6145, 12288};
    ARUBA_GATING G;
    ULONG i;

    /* Refused before any write */
    struct { int Cg, Pg, Dpm, Ring, Micro, Mem; ULONGLONG Va; const char *Why; } Early[] = {
        {0, 0, 1, 1, 1, 1, VA, "Parameters\\DisableGfxCg and DisableGfxPg set"},
        {1, 1, 0, 1, 1, 1, VA, "SCLK DPM not running"},
        {1, 1, 1, 0, 1, 1, VA, "CP0 ring not running"},
        {1, 1, 1, 1, 0, 1, VA, "no RLC microcode"},
        {1, 1, 1, 1, 1, 0, VA, "no RLC VRAM"},
        {1, 1, 1, 1, 1, 1, VA + 0x80, "no RLC VRAM"},
        {1, 1, 1, 1, 1, 1, 1ull << 40, "no RLC VRAM"},
    };
    for (i = 0; i < sizeof(Early) / sizeof(Early[0]); i++)
    {
        ResetModel();
        Setup(&G);
        G.WantCg = Early[i].Cg;
        G.WantPg = Early[i].Pg;
        G.DpmOn = Early[i].Dpm;
        G.RingUp = Early[i].Ring;
        G.Microcode = Early[i].Micro;
        G.Memory = Early[i].Mem ? &Memory : NULL;
        G.MemoryVa = Early[i].Va;
        CHECK(!RadeonArubaGatingStart(&G, &Io) && G.Failure && !strcmp(G.Failure, Early[i].Why));
        CHECK(Events == 0 && Unchanged() && LogCount == 1 && strstr(LastLog, "gating off ("));
        CHECK(G.Stage == 0 && G.FailedStage == 0);
    }
    /* What the registers say */
    {
        static const struct { ULONG Offset, Value; const char *Why; } Found[] = {
            {0x3f00, 1, "RLC already running"},
            {0x678, 0x022f3882, "gating already on"},
            {0x678, 0x022f3806, "gating already on"},
            {0x678, 0x020f3802, "SCLK DPM not running"},
            {0x3e00, 0x00000011, "IH enabled"},
            {0x3e18, 0x00101001, "IH enabled"},
        };
        for (i = 0; i < sizeof(Found) / sizeof(Found[0]); i++)
        {
            ResetModel();
            Mmio[Found[i].Offset / 4] = Found[i].Value;
            Snapshot();
            Setup(&G);
            CHECK(!RadeonArubaGatingStart(&G, &Io) && !strcmp(G.Failure, Found[i].Why));
            CHECK(Events == 0 && Unchanged() && LogCount == 1);
        }
    }
    ResetModel();
    Setup(&G);
    FailRingAt = 1;
    CHECK(!RadeonArubaGatingStart(&G, &Io) && Events == 1 && Unchanged() && LogCount == 1);
    CHECK(!strcmp(G.Failure, "CP0 ring did not answer before gating"));

    /* The RLC stage fails: everything undone */
    ResetModel();
    Setup(&G);
    RlcStuck = 1;
    CHECK(!RadeonArubaGatingStart(&G, &Io) && !strcmp(G.Failure, "RLC did not start"));
    CHECK(Unchanged() && LogCount == 1 && G.Stage == 0 && G.FailedStage == ARUBA_GATING_STAGE_RLC);
    for (i = 2; i <= 4; i++)
    {
        ResetModel();
        Setup(&G);
        FailRingAt = i;
        CHECK(!RadeonArubaGatingStart(&G, &Io) &&
              !strcmp(G.Failure, "CP0 ring did not answer with the RLC running"));
        CHECK(Unchanged() && !G.RingDead && !G.RlcRunning && LogCount == 1);
        CHECK(G.Stage == 0 && G.FailedStage == ARUBA_GATING_STAGE_RLC && G.SavedCount == 0);
    }

    /* The CG stage fails: CG undone, the RLC kept, PG not tried */
    for (i = 5; i <= 7; i++)
    {
        ResetModel();
        Setup(&G);
        FailRingAt = i;
        CHECK(!RadeonArubaGatingStart(&G, &Io) &&
              !strcmp(G.Failure, "CP0 ring did not answer after an idle with CG on"));
        CHECK(RlcOnly() && G.RlcRunning && !G.CgOn && !G.PgOn && !G.RingDead && LogCount == 1);
        CHECK(G.Stage == ARUBA_GATING_STAGE_RLC && G.FailedStage == ARUBA_GATING_STAGE_CG);
        CHECK(G.SavedCount == 14 && G.RingPassed == i - 2 && Count('S', 0x1f38c) == 0);
        CHECK(Sclk678(0x022f3802, 0x022f3902, 0x022f3802)); /* trinity_gfx_clockgating_enable(false) */
        CHECK(Events && Trace[Events - 1].Kind == 'R' && Trace[Events - 1].Value == 1);
        CHECK(strstr(LastLog, "gating off (CP0 ring did not answer after an idle with CG on), RLC on "
                              "CG off PG off, stage 1 failed 2") != NULL);
    }
    ResetModel();
    Setup(&G);
    DenyMutex = 1;
    CHECK(!RadeonArubaGatingStart(&G, &Io) && !strcmp(G.Failure, "SMU mutex not granted"));
    CHECK(RlcOnly() && G.FailedStage == ARUBA_GATING_STAGE_CG && LogCount == 1);
    CHECK(Mmio[0x220 / 4] == 0);

    /* The PG stage fails: PG undone, CG and the RLC kept */
    for (i = 8; i <= 10; i++)
    {
        ResetModel();
        Setup(&G);
        FailRingAt = i;
        CHECK(RadeonArubaGatingStart(&G, &Io) &&
              !strcmp(G.Failure, "CP0 ring did not answer after an idle with PG on"));
        CHECK(G.RlcRunning && G.CgOn && !G.PgOn && !G.RingDead && LogCount == 1);
        CHECK(G.Stage == ARUBA_GATING_STAGE_CG && G.FailedStage == ARUBA_GATING_STAGE_PG);
        CHECK(Mmio[0x678 / 4] == 0x022f3882 && Mmio[0x6d8 / 4] == 0xabcd076c && Mmio[0x6e0 / 4] == 0);
        CHECK(SmcGet(0x1f38c) == 0x00ff12ff && SmcGet(0xe0003024) == 0x40 && Powered);
        CHECK(G.SavedCount == 17);
        CHECK(strstr(LastLog, "gating on (CP0 ring did not answer after an idle with PG on), RLC on "
                              "CG on PG off, stage 2 failed 3") != NULL);
    }
    ResetModel();
    Setup(&G);
    FailDivider = 1;
    CHECK(RadeonArubaGatingStart(&G, &Io) && !strcmp(G.Failure, "ComputeMemoryEnginePLL failed"));
    CHECK(G.CgOn && !G.PgOn && G.FailedStage == ARUBA_GATING_STAGE_PG && SmcGet(0x1f38c) == 0x00ff12ff);
    CHECK(Mmio[0x678 / 4] == 0x022f3882 && Mmio[0x220 / 4] == 0 && LogCount == 1);
    /* PG alone fails: back to the RLC alone */
    ResetModel();
    Setup(&G);
    G.WantCg = 0;
    FailRingAt = 5;
    CHECK(!RadeonArubaGatingStart(&G, &Io) && RlcOnly() && G.FailedStage == ARUBA_GATING_STAGE_PG);

    /* The stage undo does not bring CP0 back: everything goes */
    ResetModel();
    Setup(&G);
    FailRingAt = 8;
    FailRingFrom = 9;
    CHECK(!RadeonArubaGatingStart(&G, &Io) && G.RingDead && Unchanged() && LogCount == 1);
    CHECK(!G.RlcRunning && !G.CgOn && G.Stage == ARUBA_GATING_STAGE_CG &&
          G.FailedStage == ARUBA_GATING_STAGE_PG && G.SavedCount == 0);
    CHECK(strstr(LastLog, ", CP0 dead after the undo,") != NULL);
    /* A ring that stays dead from the RLC stage on */
    ResetModel();
    Setup(&G);
    FailRingFrom = 2;
    CHECK(!RadeonArubaGatingStart(&G, &Io) && G.RingDead && Unchanged() && LogCount == 1);

    /* Firmware: missing, unreadable, the wrong size. One line at Load;
     * Start then touches nothing and says nothing. */
    for (i = 0; i < 2 + sizeof(Bad) / sizeof(Bad[0]); i++)
    {
        ResetModel();
        memset(&G, 0, sizeof(G));
        Firmware(i < 2 ? 0 : Bad[i - 2]);
        if (i < 2)
            FileFound = i == 0 ? 0 : -1;
        G.WantCg = G.WantPg = G.DpmOn = G.RingUp = 1;
        G.Memory = &Memory;
        G.MemoryVa = VA;
        G.Xclk = 10000;
        CHECK(!RadeonArubaGatingLoad(&G, "/fw") && !G.Microcode && G.Reported && LogCount == 1);
        CHECK(strstr(LastLog, i == 0 ? "ARUBA_rlc.bin not found in /fw" : "unreadable or") != NULL);
        CHECK(!RadeonArubaGatingStart(&G, &Io) && LogCount == 1 && Events == 0 && Reads == 0);
    }
    CHECK(strstr(LastLog, "12288 bytes, expected 6144") != NULL);
}

/* Where KD finds the result fields (amd64 and this host agree on the
 * layout: 4-byte ULONG and int, 8-byte pointers and ULONGLONG) */
static void Layout(void)
{
    printf("ARUBA_GATING: size 0x%zx, RlcRunning +0x%zx CgOn +0x%zx PgOn +0x%zx RingDead +0x%zx "
           "RingPassed +0x%zx Failure +0x%zx Stage +0x%zx FailedStage +0x%zx SavedCount +0x%zx\n",
           sizeof(ARUBA_GATING), offsetof(ARUBA_GATING, RlcRunning), offsetof(ARUBA_GATING, CgOn),
           offsetof(ARUBA_GATING, PgOn), offsetof(ARUBA_GATING, RingDead),
           offsetof(ARUBA_GATING, RingPassed), offsetof(ARUBA_GATING, Failure),
           offsetof(ARUBA_GATING, Stage), offsetof(ARUBA_GATING, FailedStage),
           offsetof(ARUBA_GATING, SavedCount));
}

int main(void)
{
    Layout();
    Enable();
    Failures();
    printf("aruba_gating: %u passed, %u failed\n", Passed, Failed);
    return Failed != 0;
}
