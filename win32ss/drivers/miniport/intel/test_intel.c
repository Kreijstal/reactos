/*
 * PROJECT:     ReactOS Intel HD Graphics (Broadwell) miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host tests of the VBT and EDID parsers and the clock arithmetic
 * COPYRIGHT:   Copyright 2026 Kreijstal
 *
 * cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_intel.c -o "$TMPDIR/intel" && "$TMPDIR/intel"
 */
#define INTEL_HOST_TEST
#include "intel_vbt.c"
#include <stdlib.h>

static int Failures;
#define CHECK(c) do { if (!(c)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #c); ++Failures; } } while (0)

/* 1366x768, 76.30 MHz, 1592 x 798 */
static const UCHAR PanelDtd[18] =
    {0xce, 0x1d, 0x56, 0xe2, 0x50, 0x00, 0x1e, 0x30, 0x30, 0x20, 0x36, 0x00, 0x35, 0xad, 0x10, 0, 0, 0x18};
/* CEA 1920x1080p60, both syncs positive */
static const UCHAR HdDtd[18] =
    {0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c, 0x45, 0x00, 0, 0, 0, 0, 0, 0x1e};

static void TestDtd(void)
{
    INTEL_TIMING T;
    UCHAR Bad[18];

    CHECK(IntelParseDtd(&T, PanelDtd));
    CHECK(T.Clock == 76300 && T.HDisplay == 1366 && T.HSyncStart == 1414 && T.HSyncEnd == 1446 && T.HTotal == 1592);
    CHECK(T.VDisplay == 768 && T.VSyncStart == 771 && T.VSyncEnd == 777 && T.VTotal == 798);
    CHECK(!T.PositiveHSync && !T.PositiveVSync);
    CHECK(IntelParseDtd(&T, HdDtd));
    CHECK(T.Clock == 148500 && T.HTotal == 2200 && T.VTotal == 1125 && T.HSyncStart == 2008 && T.VSyncEnd == 1089);
    CHECK(T.PositiveHSync && T.PositiveVSync);
    memcpy(Bad, HdDtd, 18);
    Bad[17] |= 0x80;
    CHECK(!IntelParseDtd(&T, Bad));             /* interlaced */
    memset(Bad, 0, 18);
    CHECK(!IntelParseDtd(&T, Bad));             /* a display descriptor */
}

static void Checksum(UCHAR *Block)
{
    UCHAR Sum = 0;
    int i;

    for (i = 0; i < 127; ++i)
        Sum += Block[i];
    Block[127] = -Sum;
}

static void TestEdid(void)
{
    UCHAR Edid[256] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    INTEL_TIMING T;

    memcpy(Edid + 54, HdDtd, 18);
    memcpy(Edid + 72, PanelDtd, 18);
    Checksum(Edid);
    CHECK(IntelEdidValid(Edid));
    CHECK(IntelEdidTiming(Edid, 300000, &T) && T.HDisplay == 1920);
    CHECK(IntelEdidTiming(Edid, 100000, &T) && T.HDisplay == 1366);     /* preferred is too fast */
    CHECK(!IntelEdidTiming(Edid, 50000, &T));
    CHECK(!IntelEdidIsHdmi(Edid));

    /* An extension with audio, then the HDMI vendor block */
    Edid[126] = 1;
    memcpy(Edid + 128, "\x02\x03\x0e\x00\x23\x09\x07\x07\x65\x03\x0c\x00\x10\x00", 14);
    memcpy(Edid + 142, PanelDtd, 18);
    Checksum(Edid + 128);
    CHECK(IntelEdidIsHdmi(Edid));
    Edid[137] = 0x04;
    CHECK(!IntelEdidIsHdmi(Edid));
    memset(Edid + 54, 0, 36);
    CHECK(IntelEdidTiming(Edid, 100000, &T) && T.HDisplay == 1366);     /* from the extension */
    Edid[20] ^= 1;
    CHECK(!IntelEdidValid(Edid));
}

/* All common pixel clocks: within the budget, and inside the PLL's limits */
static void TestWrpll(void)
{
    static const ULONG Clocks[] = {25175, 25200, 27000, 31500, 40000, 65000, 74176, 74250, 85500, 106500, 108000,
                                   119000, 146250, 148352, 148500, 154000, 162000, 193250, 241500, 267250, 297000};
    INTEL_WRPLL Pll;
    ULONG i, Clock;

    for (i = 0; i < RTL_NUMBER_OF(Clocks); ++i)
    {
        double Out, Vco, Ref, Ppm;

        CHECK(IntelCalcWrpll(Clocks[i], &Pll));
        Out = 540000.0 * Pll.N / (Pll.P * Pll.R);
        Vco = 2700.0 * Pll.N / Pll.R;
        Ref = 2700.0 * 2 / Pll.R;
        Ppm = (Out - Clocks[i]) / Clocks[i] * 1e6;
        if (Ppm < 0)
            Ppm = -Ppm;
        if (Ppm > WrpllBudget(Clocks[i]) + 500)
            printf("%u kHz: %.1f ppm off (n %u p %u r %u)\n", Clocks[i], Ppm, Pll.N, Pll.P, Pll.R);
        CHECK(Ppm <= WrpllBudget(Clocks[i]) + 500);
        CHECK(Vco >= 2400 && Vco <= 4800 && Ref >= 48 && Ref <= 400);
        CHECK(Pll.P <= 62 && !(Pll.P & 1) && Pll.N <= 255 && Pll.R <= 255);
    }
    /* What Linux 6.12 programs for 1080p60 */
    CHECK(IntelCalcWrpll(148500, &Pll) && 540000ull * Pll.N == 148500ull * Pll.P * Pll.R);
    for (Clock = 25000; Clock <= 300000; Clock += 7777)
        CHECK(IntelCalcWrpll(Clock, &Pll) && Pll.P && Pll.P <= 62);
    CHECK(!IntelCalcWrpll(24000, &Pll) && !IntelCalcWrpll(340000, &Pll));
}

static void TestLinkMN(void)
{
    ULONG M, N;

    IntelLinkMN(76300, 270000, &M, &N);
    CHECK(N == 0x80000 && M == 76300ull * 0x80000 / 270000);
    IntelLinkMN(76300ull * 18, 270000ull * 8, &M, &N);
    CHECK(N == 0x400000 || N == 0x800000);
    CHECK(M <= 0xffffff && N <= 0xffffff);
    /* More than the link can carry still has to fit the field */
    IntelLinkMN(540000ull * 30, 162000ull * 8, &M, &N);
    CHECK(M <= 0xffffff && N);
}

static ULONG PutBlock(UCHAR *Bdb, ULONG Offset, UCHAR Id, const UCHAR *Data, ULONG Size)
{
    Bdb[Offset] = Id;
    Bdb[Offset + 1] = (UCHAR)Size;
    Bdb[Offset + 2] = (UCHAR)(Size >> 8);
    memcpy(Bdb + Offset + 3, Data, Size);
    return Offset + 3 + Size;
}

static ULONG BuildVbt(UCHAR *Vbt)
{
    static const UCHAR Children[4][5] =     /* type low, type high, DVO port, DDC pin, AUX */
    {
        {0x06, 0x18, 10, 0, 0x40}, {0xd2, 0x60, 1, 5, 0}, {0xc6, 0x68, 8, 4, 0x20}, {0xd6, 0x60, 9, 6, 0x30},
    };
    UCHAR *Bdb = Vbt + 48, Data[1300];
    ULONG Offset = 22, i, Base;

    memset(Vbt, 0, 6144);
    memcpy(Vbt, "$VBT BROADWELL      ", 20);
    Vbt[22] = Vbt[28] = 48;
    memcpy(Bdb, "BIOS_DATA_BLOCK ", 16);
    Bdb[16] = 187;
    Bdb[18] = 22;

    memset(Data, 0, sizeof(Data));
    Data[4] = 33;
    for (i = 0; i < 4; ++i)
    {
        UCHAR *Child = Data + 5 + 33 * i;

        Child[2] = Children[i][0];
        Child[3] = Children[i][1];
        Child[7] = 3;
        Child[16] = Children[i][2];
        Child[19] = Children[i][3];
        Child[25] = Children[i][4];
    }
    Offset = PutBlock(Bdb, Offset, 2, Data, 5 + 4 * 33);
    memset(Data, 0, sizeof(Data));
    for (i = 0; i < 16; ++i)
    {
        Data[10 * i] = (UCHAR)(100 + i);
        Data[10 * i + 8] = 200;
    }
    Data[160] = 1 << 4;                         /* panel 2: 24 bpp */
    memset(Data + 204, 0x11, 8);
    Data[205] = 0x10;                           /* panel 2: low swing */
    Offset = PutBlock(Bdb, Offset, 27, Data, 212);
    memset(Data, 0, 24);
    Data[0] = 2;
    Offset = PutBlock(Bdb, Offset, 40, Data, 24);
    Base = Offset + 3 + 148 + 3;
    memset(Data, 0, sizeof(Data));
    Data[0] = 3;
    for (i = 0; i < 16; ++i)
    {
        ULONG At = Base + 74 * i + 46;

        Data[1 + 9 * i + 3] = (UCHAR)At;
        Data[1 + 9 * i + 4] = (UCHAR)(At >> 8);
        Data[1 + 9 * i + 5] = 18;
    }
    Offset = PutBlock(Bdb, Offset, 41, Data, 148);
    memset(Data, 0, sizeof(Data));
    memcpy(Data + 74 * 2 + 46, PanelDtd, 18);
    Offset = PutBlock(Bdb, Offset, 42, Data, 74 * 16);
    memset(Data, 0, sizeof(Data));
    Data[0] = 6;
    memcpy(Data + 1 + 12, "\x06\xc8\x00\x0c", 4);
    Offset = PutBlock(Bdb, Offset, 43, Data, 113);
    Bdb[20] = (UCHAR)Offset;
    Bdb[21] = (UCHAR)(Offset >> 8);
    Vbt[24] = (UCHAR)(Offset + 48);
    Vbt[25] = (UCHAR)((Offset + 48) >> 8);
    return Offset + 48;
}

static void TestVbt(void)
{
    static UCHAR Data[6144];
    INTEL_VBT Vbt;
    ULONG Size = BuildVbt(Data), i;
    unsigned Round;

    CHECK(IntelParseVbt(&Vbt, Data, sizeof(Data)) && Vbt.Valid && Vbt.Version == 187 && Vbt.PanelType == 2);
    CHECK(Vbt.Ports[0].Type == OutputEdp && Vbt.Ports[0].AuxPort == 0 && !Vbt.Ports[0].IsHdmiToo);
    CHECK(Vbt.Ports[1].Type == OutputHdmi && Vbt.Ports[1].DdcPin == 5 && Vbt.Ports[1].HdmiLevel == 3);
    CHECK(Vbt.Ports[2].Type == OutputDp && Vbt.Ports[2].AuxPort == 2 && !Vbt.Ports[2].IsHdmiToo);
    CHECK(Vbt.Ports[3].Type == OutputDp && Vbt.Ports[3].IsHdmiToo && Vbt.Ports[3].DdcPin == 6);
    CHECK(Vbt.T1T3 == 102 && Vbt.T11T12 == 200 && !Vbt.PanelIs18Bpp && Vbt.LowVswing);
    CHECK(Vbt.HasPanelTiming && Vbt.PanelTiming.HDisplay == 1366 && Vbt.PanelTiming.Clock == 76300);
    CHECK(Vbt.HasBacklight && Vbt.BacklightActiveLow && Vbt.BacklightHz == 200 && Vbt.BacklightMin == 12);

    /* Cut short or damaged, it must not read outside; the sanitizers watch */
    for (i = 0; i < Size; i += 7)
    {
        UCHAR *Exact = malloc(i ? i : 1);

        memcpy(Exact, Data, i);
        IntelParseVbt(&Vbt, Exact, i);
        free(Exact);
    }
    srand(1);
    for (Round = 0; Round < 20000; ++Round)
    {
        UCHAR *Exact = malloc(Size);

        memcpy(Exact, Data, Size);
        for (i = 0; i < 4; ++i)
            Exact[20 + rand() % (Size - 20)] = (UCHAR)rand();
        IntelParseVbt(&Vbt, Exact, Size);
        free(Exact);
    }
    Data[0] = 'x';
    CHECK(!IntelParseVbt(&Vbt, Data, Size));
}

int main(void)
{
    TestDtd();
    TestEdid();
    TestWrpll();
    TestLinkMN();
    TestVbt();
    printf(Failures ? "%d failures\n" : "all passed\n", Failures);
    return Failures != 0;
}
