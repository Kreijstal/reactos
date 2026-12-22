/*
 * PROJECT:     ReactOS Intel HD Graphics (Broadwell) miniport
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Video BIOS Table, EDID, and clock arithmetic
 * COPYRIGHT:   Copyright (c) 2006-2024 Intel Corporation (Linux drivers/gpu/drm/i915:
 *              intel_bios.c, intel_vbt_defs.h, intel_dpll_mgr.c)
 *              Copyright 2026 Kreijstal
 */

#include "intel.h"

static ULONG Get16(const UCHAR *p) { return p[0] | p[1] << 8; }
static ULONG Get32(const UCHAR *p) { return Get16(p) | Get16(p + 2) << 16; }

/* The block with an ID, and its size */
static const UCHAR *
FindBlock(const UCHAR *Bdb, ULONG BdbSize, UCHAR Id, PULONG Size)
{
    ULONG Offset = Get16(Bdb + 18), Length;

    while (Offset + 3 <= BdbSize)
    {
        Length = Get16(Bdb + Offset + 1);
        /* The MIPI sequence block has a larger size field from version 3 */
        if (Bdb[Offset] == 53 && Offset + 8 <= BdbSize && Bdb[Offset + 3] >= 3)
            Length = Get32(Bdb + Offset + 4);
        if (Length > BdbSize - Offset - 3)
            return NULL;
        if (Bdb[Offset] == Id)
        {
            *Size = Length;
            return Bdb + Offset + 3;
        }
        Offset += 3 + Length;
    }
    return NULL;
}

BOOLEAN
IntelParseDtd(INTEL_TIMING *Timing, const UCHAR *Dtd)
{
    ULONG HBlank, VBlank, HOffset, HWidth, VOffset, VWidth;

    Timing->Clock = Get16(Dtd) * 10;
    Timing->HDisplay = Dtd[2] | (Dtd[4] & 0xf0) << 4;
    HBlank = Dtd[3] | (Dtd[4] & 0xf) << 8;
    Timing->VDisplay = Dtd[5] | (Dtd[7] & 0xf0) << 4;
    VBlank = Dtd[6] | (Dtd[7] & 0xf) << 8;
    HOffset = Dtd[8] | (Dtd[11] & 0xc0) << 2;
    HWidth = Dtd[9] | (Dtd[11] & 0x30) << 4;
    VOffset = Dtd[10] >> 4 | (Dtd[11] & 0xc) << 2;
    VWidth = (Dtd[10] & 0xf) | (Dtd[11] & 3) << 4;

    Timing->HSyncStart = (USHORT)(Timing->HDisplay + HOffset);
    Timing->HSyncEnd = (USHORT)(Timing->HSyncStart + HWidth);
    Timing->HTotal = (USHORT)(Timing->HDisplay + HBlank);
    Timing->VSyncStart = (USHORT)(Timing->VDisplay + VOffset);
    Timing->VSyncEnd = (USHORT)(Timing->VSyncStart + VWidth);
    Timing->VTotal = (USHORT)(Timing->VDisplay + VBlank);
    /* Digital separate sync */
    Timing->PositiveHSync = (Dtd[17] & 0x18) == 0x18 && (Dtd[17] & 2);
    Timing->PositiveVSync = (Dtd[17] & 0x18) == 0x18 && (Dtd[17] & 4);

    /* No interlaced modes; some panels have a sync that ends past the total */
    if (!Timing->Clock || (Dtd[17] & 0x80) || Timing->HDisplay < 320 || Timing->VDisplay < 200 ||
        !HBlank || !VBlank || !HWidth || !VWidth)
        return FALSE;
    if (Timing->HSyncEnd > Timing->HTotal)
        Timing->HTotal = Timing->HSyncEnd + 1;
    if (Timing->VSyncEnd > Timing->VTotal)
        Timing->VTotal = Timing->VSyncEnd + 1;
    return TRUE;
}

static VOID
ParseChildDevices(INTEL_VBT *Vbt, const UCHAR *Defs, ULONG Size)
{
    ULONG ChildSize, Offset;

    if (Size < 5)
        return;
    ChildSize = Defs[4];
    if (ChildSize < 33)
        return;
    for (Offset = 5; Offset + ChildSize <= Size; Offset += ChildSize)
    {
        const UCHAR *Child = Defs + Offset;
        ULONG Type = Get16(Child + 2), Port;
        INTEL_VBT_PORT *Info;
        BOOLEAN IsDp = (Type & 0x0004) != 0, IsTmds = (Type & 0x0010) != 0;
        BOOLEAN IsInternal = (Type & 0x1000) != 0, IsNotHdmi = (Type & 0x0800) != 0;

        if (!Type)
            continue;
        /* DVO port: HDMI A-D are 0-3, DP B C D A are 7 8 9 10 */
        switch (Child[16])
        {
            case 0: case 10: Port = 0; break;
            case 1: case 7: Port = 1; break;
            case 2: case 8: Port = 2; break;
            case 3: case 9: Port = 3; break;
            default: continue;
        }
        Info = &Vbt->Ports[Port];
        if (Info->Type != OutputNone)
            continue;
        if (IsDp && IsInternal)
            Info->Type = OutputEdp;
        else if (IsDp)
            Info->Type = OutputDp;
        else if (IsTmds)
            Info->Type = OutputHdmi;
        else
            continue;
        if (Info->Type == OutputEdp && Port != 0)
        {
            /* The eDP transcoder only reaches DDI A */
            Info->Type = OutputNone;
            continue;
        }
        Info->IsHdmiToo = IsDp && IsTmds && !IsInternal && !IsNotHdmi;
        Info->DdcPin = Child[19] >= 4 && Child[19] <= 6 ? Child[19] : 0;
        switch (Child[25])
        {
            case 0x10: Info->AuxPort = 1; break;
            case 0x20: Info->AuxPort = 2; break;
            case 0x30: Info->AuxPort = 3; break;
            case 0x40: Info->AuxPort = 0; break;
            default: Info->AuxPort = (UCHAR)Port;
        }
        Info->HdmiLevel = 7;
        if (Vbt->Version >= 158 && (Child[7] & 0x1f) < 10)
            Info->HdmiLevel = Child[7] & 0x1f;
        Info->LaneReversal = Vbt->Version >= 184 && (Child[23] & 2);
    }
}

static VOID
ParseEdp(INTEL_VBT *Vbt, const UCHAR *Edp, ULONG Size)
{
    ULONG Panel = Vbt->PanelType;
    const UCHAR *Seq = Edp + 10 * Panel;

    if (Size < 164)
        return;
    Vbt->T1T3 = (USHORT)Get16(Seq);
    Vbt->T8 = (USHORT)Get16(Seq + 2);
    Vbt->T9 = (USHORT)Get16(Seq + 4);
    Vbt->T10 = (USHORT)Get16(Seq + 6);
    Vbt->T11T12 = (USHORT)Get16(Seq + 8);
    Vbt->PanelIs18Bpp = ((Get32(Edp + 160) >> (2 * Panel)) & 3) == 0;
    /* After 16 fast link entries, the MSA delay, S3D and T3 words */
    if (Vbt->Version >= 173 && Size >= 164 + 32 + 4 + 4 + 8)
    {
        const UCHAR *Vswing = Edp + 164 + 32 + 4 + 4;

        Vbt->LowVswing = ((Vswing[Panel / 2] >> (4 * (Panel & 1))) & 0xf) == 0;
    }
}

BOOLEAN
IntelParseVbt(INTEL_VBT *Vbt, const UCHAR *Data, ULONG Length)
{
    const UCHAR *Bdb, *Block, *Pointers;
    ULONG BdbOffset, BdbSize, Size, VbtSize, Offset;

    RtlZeroMemory(Vbt, sizeof(*Vbt));
    if (Length < 48 || Data[0] != '$' || Data[1] != 'V' || Data[2] != 'B' || Data[3] != 'T')
        return FALSE;
    VbtSize = Get16(Data + 24);
    BdbOffset = Get32(Data + 28);
    if (VbtSize > Length)
        VbtSize = Length;
    if (BdbOffset > VbtSize || VbtSize - BdbOffset < 22)
        return FALSE;
    Bdb = Data + BdbOffset;
    if (RtlCompareMemory(Bdb, "BIOS_DATA_BLOCK ", 16) != 16)
        return FALSE;
    BdbSize = Get16(Bdb + 20);
    if (BdbSize > VbtSize - BdbOffset)
        BdbSize = VbtSize - BdbOffset;
    if (Get16(Bdb + 18) > BdbSize)
        return FALSE;
    Vbt->Version = (USHORT)Get16(Bdb + 16);

    if ((Block = FindBlock(Bdb, BdbSize, 2, &Size)))
        ParseChildDevices(Vbt, Block, Size);

    /* 0xff: the panel type is to be found by EDID, which we use anyway */
    Block = FindBlock(Bdb, BdbSize, 40, &Size);
    Vbt->PanelType = Block && Size >= 1 && Block[0] < 16 ? Block[0] : 0;

    if ((Block = FindBlock(Bdb, BdbSize, 27, &Size)))
        ParseEdp(Vbt, Block, Size);

    Pointers = FindBlock(Bdb, BdbSize, 41, &Size);
    if (Pointers && Size >= 1 + 9 * 16 && Pointers[0] == 3)
    {
        const UCHAR *Entry = Pointers + 1 + 9 * Vbt->PanelType;

        /* Offsets count from the start of the BDB */
        Offset = Get16(Entry + 3);
        if (Entry[5] == 18 && Offset + 18 <= BdbSize)
            Vbt->HasPanelTiming = IntelParseDtd(&Vbt->PanelTiming, Bdb + Offset);
    }

    Block = FindBlock(Bdb, BdbSize, 43, &Size);
    if (Block && Size >= 1 + 6 * 16 && Block[0] == 6)
    {
        const UCHAR *Entry = Block + 1 + 6 * Vbt->PanelType;

        Vbt->HasBacklight = (Entry[0] & 3) == 2;
        Vbt->BacklightActiveLow = (Entry[0] & 4) != 0;
        Vbt->BacklightHz = (USHORT)Get16(Entry + 1);
        Vbt->BacklightMin = Entry[3];
    }
    Vbt->Valid = TRUE;
    return TRUE;
}

BOOLEAN
IntelEdidValid(const UCHAR *Edid)
{
    static const UCHAR Header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    UCHAR Sum = 0;
    ULONG i;

    for (i = 0; i < 128; ++i)
        Sum += Edid[i];
    return Sum == 0 && RtlCompareMemory(Edid, Header, 8) == 8;
}

/* The preferred timing if the port can drive it, else the largest that it can */
BOOLEAN
IntelEdidTiming(const UCHAR *Edid, ULONG MaxClock, INTEL_TIMING *Timing)
{
    INTEL_TIMING Best, Try;
    BOOLEAN Found = FALSE;
    ULONG i;

    for (i = 54; i + 18 <= 126; i += 18)
    {
        if (!IntelParseDtd(&Try, Edid + i) || Try.Clock > MaxClock)
            continue;
        if (!Found || (ULONG)Try.HDisplay * Try.VDisplay > (ULONG)Best.HDisplay * Best.VDisplay)
            Best = Try;
        Found = TRUE;
        if (i == 54)
            break;
    }
    /* The CEA extension's detailed timings */
    if (!Found && Edid[126] && Edid[128] == 2 && Edid[130] >= 4 && Edid[130] < 110)
    {
        for (i = 128 + Edid[130]; i + 18 <= 255; i += 18)
        {
            if (!IntelParseDtd(&Try, Edid + i) || Try.Clock > MaxClock)
                continue;
            if (!Found || (ULONG)Try.HDisplay * Try.VDisplay > (ULONG)Best.HDisplay * Best.VDisplay)
                Best = Try;
            Found = TRUE;
        }
    }
    if (Found)
        *Timing = Best;
    return Found;
}

/* An HDMI sink has the HDMI vendor specific block (OUI 00-0C-03) */
BOOLEAN
IntelEdidIsHdmi(const UCHAR *Edid)
{
    const UCHAR *Cea = Edid + 128;
    ULONG i, End;

    if (!Edid[126] || Cea[0] != 2 || Cea[1] < 3)
        return FALSE;
    End = Cea[2] > 127 ? 127 : Cea[2];
    for (i = 4; i < End; i += 1 + (Cea[i] & 0x1f))
    {
        if (Cea[i] >> 5 == 3 && (Cea[i] & 0x1f) >= 5 && i + 3 < End &&
            Cea[i + 1] == 0x03 && Cea[i + 2] == 0x0c && Cea[i + 3] == 0x00)
            return TRUE;
    }
    return FALSE;
}

/* The accuracy, in ppm, that a TMDS clock gets (hsw_wrpll_get_budget_for_freq) */
static ULONG
WrpllBudget(ULONG Clock)
{
    static const struct { ULONG Budget; ULONG Clocks[30]; } Table[] =
    {
        {0, {25175, 25200, 27000, 27027, 37762, 37800, 40500, 40541, 54000, 54054, 59341, 59400,
             72000, 74176, 74250, 81000, 81081, 89012, 89100, 108000, 108108, 111264, 111375,
             148352, 148500, 162000, 162162, 222525, 222750, 296703}},
        {0, {297000}},
        {1500, {233500, 245250, 247750, 253250, 298000}},
        {2000, {169128, 169500, 179500, 202000}},
        {4000, {256250, 262500, 270000, 272500, 273750, 280750, 281250, 286000, 291750}},
        {5000, {267250, 268500}},
    };
    ULONG i, j;

    for (i = 0; i < RTL_NUMBER_OF(Table); ++i)
        for (j = 0; j < 30 && Table[i].Clocks[j]; ++j)
            if (Table[i].Clocks[j] == Clock)
                return Table[i].Budget;
    return 1000;
}

static ULONGLONG
AbsDiff(ULONGLONG a, ULONGLONG b)
{
    return a > b ? a - b : b - a;
}

/*
 * Finds the divisors of a WRPLL that runs from the LCPLL (2700 MHz) for a TMDS
 * clock in kHz: 5 * Clock = 2700 MHz * N / (R * P), N and R in halves.
 */
BOOLEAN
IntelCalcWrpll(ULONG Clock, INTEL_WRPLL *Pll)
{
    const ULONGLONG Lc2k = 2700ULL * 2000;
    ULONGLONG Freq2k = (ULONGLONG)Clock * 10, Budget = WrpllBudget(Clock);
    ULONGLONG a, b, c, d, Diff, BestDiff;
    ULONG R2, N2, P, BestP = 0, BestR = 0, BestN = 0;
    BOOLEAN Take;

    if (Clock < 25000 || Clock > 300000)
        return FALSE;
    /* Reference 48 to 400 MHz, VCO 2400 to 4800 MHz */
    for (R2 = 2700 * 2 / 400 + 1; R2 <= 2700 * 2 / 48; ++R2)
        for (N2 = 2400 * R2 / 2700 + 1; N2 <= 4800 * R2 / 2700; ++N2)
            for (P = 2; P <= 64; P += 2)
            {
                if (P > 62)
                    continue;           /* the field has six bits */
                if (!BestP)
                {
                    BestP = P;
                    BestR = R2;
                    BestN = N2;
                    continue;
                }
                a = Freq2k * Budget * P * R2;
                b = Freq2k * Budget * BestP * BestR;
                Diff = AbsDiff(Freq2k * P * R2, Lc2k * N2);
                BestDiff = AbsDiff(Freq2k * BestP * BestR, Lc2k * BestN);
                c = 1000000 * Diff;
                d = 1000000 * BestDiff;
                if (a < c && b < d)
                    Take = (ULONGLONG)BestP * BestR * Diff < (ULONGLONG)P * R2 * BestDiff;
                else if (a >= c && b < d)
                    Take = TRUE;
                else if (a >= c && b >= d)
                    Take = N2 * BestR * BestR > BestN * R2 * R2;
                else
                    Take = FALSE;
                if (Take)
                {
                    BestP = P;
                    BestR = R2;
                    BestN = N2;
                }
            }
    Pll->P = BestP;
    Pll->N = BestN;
    Pll->R = BestR;
    return TRUE;
}

/* M/N with N a power of two and both in 24 bits */
VOID
IntelLinkMN(ULONGLONG M, ULONGLONG N, PULONG OutM, PULONG OutN)
{
    ULONGLONG Power = 1;

    while (Power < N && Power < 0x800000)
        Power <<= 1;
    M = M * Power / N;
    while (M > 0xffffff || Power > 0xffffff)
    {
        M >>= 1;
        Power >>= 1;
    }
    *OutM = (ULONG)M;
    *OutN = (ULONG)Power;
}
