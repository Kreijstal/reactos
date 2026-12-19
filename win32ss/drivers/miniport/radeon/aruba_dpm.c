/* SPDX-License-Identifier: GPL-2.0-or-later
 * Dynamic engine clock (SCLK DPM) for ARUBA, the Trinity/Richland APU GPU.
 * The SMU moves the engine clock between the levels of one power state on
 * its own once they are programmed. Clock and power gating (they need the
 * RLC), UVD/VCE clocks, thermal interrupts and BAPM tuning are left out;
 * BAPM is switched off as Linux does by default.
 *
 * Ported from Linux drivers/gpu/drm/radeon/trinity_dpm.c, trinity_smc.c,
 * sumo_dpm.c, sumo_smc.c and r600_dpm.c (r600_calculate_u_and_p), with
 * register definitions from trinityd.h and sumod.h, GPL-2.0 compatible:
 */
/*
 * Copyright 2012 Advanced Micro Devices, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 *
 * Authors: Alex Deucher
 */
#ifndef RADEON_HOST_TEST
#include "radeon.h"
#endif
#include "pptable.h"
#include "aruba_dpm.h"

/* MMIO (trinityd.h, sumod.h) */
#define TN_SMC_IND_INDEX_0 0x200u
#define TN_SMC_IND_DATA_0 0x204u
#define SMC_INT_REQ 0x220u
#define SMC_MESSAGE_0 0x22cu
#define SMC_RESP_0 0x230u
#define GENERAL_PWRMGT 0x670u
#define GLOBAL_PWRMGT_EN (1u << 0)
#define SCLK_PWRMGT_CNTL 0x678u
#define RESET_BUSY_CNT (1u << 4)
#define RESET_SCLK_CNT (1u << 5)
#define DYNAMIC_PM_EN (1u << 21)
#define TARGET_AND_CURRENT_PROFILE_INDEX 0x684u
#define TARGET_STATE_MASK (0xfu << 0)
#define CURRENT_STATE_MASK (0xfu << 4)
#define CG_FTV 0x690u
#define CG_SSP 0x6e8u
#define CG_CG_VOLTAGE_CNTL 0x770u
#define CG_VOLTAGE_EN (1u << 9)

/* SMC space */
#define SMU_SCLK_DPM_STATE_0_CNTL_0 0x1f000u
#define STATE_VALID_MASK (0xffu << 0)
#define CLK_DIVIDER_MASK (0xffu << 8)
#define VID_MASK (0xffu << 16)
#define LVRT_MASK (0xffu << 24)
#define SMU_SCLK_DPM_STATE_0_CNTL_1 0x1f004u
#define DS_DIV_MASK (0xffu << 0)
#define DS_SH_DIV_MASK (0xffu << 8)
#define DISPLAY_WM_MASK (0xffu << 16)
#define VCE_WM_MASK (0xffu << 24)
#define SMU_SCLK_DPM_STATE_0_CNTL_3 0x1f00cu
#define GNB_SLOW_MASK (0xffu << 0)
#define FORCE_NBPS1_MASK (0xffu << 8)
#define SMU_SCLK_DPM_STATE_0_AT 0x1f010u
#define AT_MASK (0xffu << 0)
#define SMU_SCLK_DPM_STATE_0_PG_CNTL 0x1f014u
#define PD_SCLK_DIVIDER_MASK (0xffu << 16)
#define TRINITY_SIZEOF_DPM_STATE_TABLE 0x20u
#define SMU_SCLK_DPM_CNTL 0x1f100u
#define SCLK_DPM_EN_MASK (0xffu << 0)
#define SCLK_DPM_BOOT_STATE_MASK (0xffu << 16)
#define VOLTAGE_CHG_EN_MASK (0xffu << 24)
#define SMU_SCLK_DPM_TT_CNTL 0x1f108u
#define SCLK_TT_EN_MASK (0xffu << 0)
#define SMU_SCLK_DPM_TTT 0x1f10cu
#define LT_MASK (0xffffu << 0)
#define HT_MASK (0xffffu << 16)
#define PM_I_CNTL_1 0x1f464u
#define SCLK_DPM_MASK (0xffu << 0)
#define PM_TP 0x1f468u
#define NB_PSTATE_CONFIG 0x1f5f8u
#define NB_PSTATE_MASK 0xffu /* Dpm0PgNbPsLo/Hi, DpmXNbPsLo/Hi: 2 bits each */
#define SMU_SCRATCH0 0xe0003040u

/* ppsmc.h */
#define PPSMC_MSG_NoForcedLevel 0x41u
#define PPSMC_MSG_DPM_Config 0x102u
#define PPSMC_MSG_DPM_ForceState 0x104u
#define PPSMC_MSG_DPM_N_LevelsDisabled 0x112u
#define PPSMC_MSG_DisableBAPM 0x121u
#define PPSMC_Result_OK 0x01u
#define PPSMC_Result_Unknown 0xfeu

#define TRINITY_AT_DFLT 30
#define SUMO_VRC_TRINITY 0x00C00033u /* trinity_dpm_enable's sumo_program_vc */
#define SUMO_SST_DFLT 8

#define DPM_MMIO 0
#define DPM_SMC 1

static int
DpmReject(ARUBA_DPM *D, const char *Why)
{
    D->Failure = Why;
    return 0;
}

/* VBIOS reads, bounded by the image */

static int
DpmFits(ULONG Length, ULONG Offset, ULONG Size)
{
    return Offset <= Length && Size <= Length - Offset;
}

static ULONG
DpmU8(const unsigned char *B, ULONG Offset)
{
    return B[Offset];
}

static ULONG
DpmU16(const unsigned char *B, ULONG Offset)
{
    return B[Offset] | ((ULONG)B[Offset + 1] << 8);
}

static ULONG
DpmU32(const unsigned char *B, ULONG Offset)
{
    return DpmU16(B, Offset) | (DpmU16(B, Offset + 2) << 16);
}

/* atom_parse_data_header */
static int
DpmDataTable(const unsigned char *Bios, ULONG Length, ULONG Master, ULONG Index,
             ULONG *Offset, ULONG *Frev, ULONG *Crev)
{
    ULONG Entry = Master + 4 + Index * 2;
    if (!Bios || !DpmFits(Length, Entry, 2))
        return 0;
    *Offset = DpmU16(Bios, Entry);
    if (!*Offset || !DpmFits(Length, *Offset, sizeof(ATOM_COMMON_TABLE_HEADER)))
        return 0;
    *Frev = DpmU8(Bios, *Offset + 2);
    *Crev = DpmU8(Bios, *Offset + 3);
    return 1;
}

ULONG
RadeonArubaDpmVid7(const ARUBA_DPM *D, ULONG Vid2)
{
    ULONG i;
    for (i = 0; i < D->VidEntries; i++)
        if (D->Vid2[i] == Vid2)
            return D->Vid7[i];
    return D->VidEntries ? D->Vid7[D->VidEntries - 1] : 0;
}

/* trinity_parse_sys_info_table, including
 * sumo_construct_sclk_voltage_mapping_table and
 * sumo_construct_vid_mapping_table. The UVD clock table is not used. */
#define IGP(Field) (Base + FIELD_OFFSET(ATOM_INTEGRATED_SYSTEM_INFO_V1_7, Field))
static int
DpmSysInfo(ARUBA_DPM *D, const unsigned char *Bios, ULONG Length, ULONG Master)
{
    ULONG Base, Frev, Crev, i, j, Sclk, Index, Previous = 0, n = 0;
    ULONG Avail;

    if (!DpmDataTable(Bios, Length, Master, GetIndexIntoMasterTable(DATA, IntegratedSystemInfo),
                      &Base, &Frev, &Crev))
        return DpmReject(D, "no IntegratedSystemInfo table");
    if (Crev != 7)
        return DpmReject(D, "IntegratedSystemInfo is not v1.7");
    if (!DpmFits(Length, Base, FIELD_OFFSET(ATOM_INTEGRATED_SYSTEM_INFO_V1_7, sExtDispConnInfo)))
        return DpmReject(D, "IntegratedSystemInfo truncated");

    D->BootSclk = DpmU32(Bios, IGP(ulBootUpEngineClock));
    D->MinSclk = DpmU32(Bios, IGP(ulMinEngineClock));
    D->BootUmaClk = DpmU32(Bios, IGP(ulBootUpUMAClock));
    D->DentistVco = DpmU32(Bios, IGP(ulDentistVCOFreq));
    D->BootVoltageIndex = (USHORT)DpmU16(Bios, IGP(usBootUpNBVoltage));
    D->HtcTmpLmt = (UCHAR)DpmU8(Bios, IGP(ucHtcTmpLmt));
    if (!D->HtcTmpLmt)
        D->HtcTmpLmt = 203;
    D->HtcHystLmt = (UCHAR)DpmU8(Bios, IGP(ucHtcHystLmt));
    if (!D->HtcHystLmt)
        D->HtcHystLmt = 5;
    if (D->HtcTmpLmt <= D->HtcHystLmt)
        return DpmReject(D, "HTC limit not above its hysteresis");
    D->NbDpm = DpmU8(Bios, IGP(ucNBDPMEnable)); /* enable_nbps_policy */
    D->UmaChannels = (UCHAR)DpmU8(Bios, IGP(ucUMAChannelNumber));

    Avail = IGP(sAvail_SCLK);
    for (i = 0; i < ARUBA_DPM_LEVELS; i++)
    {
        Sclk = DpmU32(Bios, Avail + i * sizeof(ATOM_AVAILABLE_SCLK_LIST));
        if (Sclk > Previous)
        {
            D->SclkFrequency[n] = Sclk;
            D->SclkVid2[n] = (USHORT)DpmU16(Bios, Avail + i * sizeof(ATOM_AVAILABLE_SCLK_LIST) +
                                            FIELD_OFFSET(ATOM_AVAILABLE_SCLK_LIST, usVoltageIndex));
            Previous = Sclk;
            n++;
        }
    }
    D->SclkEntries = n;

    for (i = 0; i < ARUBA_DPM_VOLTAGES; i++)
        D->Vid2[i] = D->Vid7[i] = 0;
    for (i = 0; i < ARUBA_DPM_LEVELS; i++)
    {
        ULONG Entry = Avail + i * sizeof(ATOM_AVAILABLE_SCLK_LIST);
        if (!DpmU32(Bios, Entry))
            continue;
        Index = DpmU16(Bios, Entry + FIELD_OFFSET(ATOM_AVAILABLE_SCLK_LIST, usVoltageIndex));
        if (Index >= ARUBA_DPM_VOLTAGES)
            continue;
        D->Vid7[Index] = (USHORT)DpmU16(Bios, Entry + FIELD_OFFSET(ATOM_AVAILABLE_SCLK_LIST, usVoltageID));
        D->Vid2[Index] = (USHORT)Index;
    }
    for (i = 0; i < ARUBA_DPM_VOLTAGES; i++)
    {
        if (!D->Vid7[i])
        {
            for (j = i + 1; j < ARUBA_DPM_VOLTAGES; j++)
            {
                if (D->Vid7[j])
                {
                    D->Vid2[i] = D->Vid2[j];
                    D->Vid7[i] = D->Vid7[j];
                    D->Vid7[j] = 0;
                    break;
                }
            }
            if (j == ARUBA_DPM_VOLTAGES)
                break;
        }
    }
    D->VidEntries = i;

    if (!D->BootSclk || !D->SclkEntries || !D->VidEntries)
        return DpmReject(D, "IntegratedSystemInfo has no boot clock or SCLK/VID table");
    return 1;
}
#undef IGP

/* trinity_get_valid_engine_clock */
static ULONG
DpmValidSclk(const ARUBA_DPM *D, ULONG Lower)
{
    ULONG i;
    for (i = 0; i < D->SclkEntries; i++)
        if (D->SclkFrequency[i] >= Lower)
            return D->SclkFrequency[i];
    return 0;
}

/* trinity_calculate_display_wm */
static UCHAR
DpmDisplayWm(const ARUBA_DPM_STATE *S, ULONG Index)
{
    if (S->Levels <= 1 || Index == 0)
        return 0;
    if (S->Levels == 2)
        return 1;
    return S->Level[Index].Sclk < 30000 ? 0 : 1;
}

/* trinity_calculate_vce_wm */
static UCHAR
DpmVceWm(ULONG Sclk)
{
    return Sclk < 20000 ? 1 : 0;
}

/* Deep-sleep divider of a level, the sumo_get_sleep_divider_id_from_clock
 * that trinity_apply_state_adjust_rules calls. That function reads
 * enable_sclk_ds through sumo_get_pi(), which on Trinity points at a
 * struct trinity_power_info: on x86-64 the byte it tests is the top byte
 * of current_ps.dclk_low_divider, always 0, so Linux programs no deep
 * sleep divider. Do the same. */
static UCHAR
DpmSleepDivider(ULONG Sclk)
{
    (void)Sclk;
    return 0;
}

/* trinity_patch_thermal_state */
static void
DpmPatchThermal(ARUBA_DPM *D, ARUBA_DPM_STATE *S, const ARUBA_DPM_STATE *Current)
{
    S->Level[0].VddcIndex = Current->Level[0].VddcIndex;
    if (S->Level[0].Sclk > Current->Level[0].Sclk)
        S->Level[0].Sclk = Current->Level[0].Sclk;
    S->Level[0].DsDivider = DpmSleepDivider(S->Level[0].Sclk);
    S->Level[0].SsDivider = S->Level[0].DsDivider;
    S->Level[0].AllowGnbSlow = 1;
    S->Level[0].ForceNbpState = 0;
    S->Level[0].DisplayWm = 0;
    S->Level[0].VceWm = DpmVceWm(S->Level[0].Sclk);
    (void)D;
}

/* trinity_apply_state_adjust_rules with no VCE or UVD and one display */
static int
DpmAdjust(ARUBA_DPM *D, ARUBA_DPM_STATE *S, const ARUBA_DPM_STATE *Current)
{
    ULONG i;
    int ForceHigh;

    if (S->Class & ATOM_PPLIB_CLASSIFICATION_THERMAL)
    {
        DpmPatchThermal(D, S, Current);
        return 1;
    }
    for (i = 0; i < S->Levels; i++)
    {
        if (S->Level[i].Sclk < D->MinSclk)
            S->Level[i].Sclk = DpmValidSclk(D, D->MinSclk);
        if (!S->Level[i].Sclk)
            return DpmReject(D, "engine clock out of range");
        S->Level[i].DsDivider = DpmSleepDivider(S->Level[i].Sclk);
        S->Level[i].SsDivider = S->Level[i].DsDivider;
        S->Level[i].AllowGnbSlow = 1;
        S->Level[i].ForceNbpState = 0;
        S->Level[i].DisplayWm = DpmDisplayWm(S, i);
        S->Level[i].VceWm = DpmVceWm(S->Level[0].Sclk);
    }
    if (D->NbDpm)
    {
        S->Dpm0PgNbPsLo = 0x1;
        S->Dpm0PgNbPsHi = 0x0;
        S->DpmXNbPsLo = 0x2;
        S->DpmXNbPsHi = 0x1;
        if ((S->Class & (ATOM_PPLIB_CLASSIFICATION_HDSTATE | ATOM_PPLIB_CLASSIFICATION_SDSTATE)) ||
            (S->Class & ATOM_PPLIB_CLASSIFICATION_UI_MASK) == ATOM_PPLIB_CLASSIFICATION_UI_BATTERY)
        {
            ForceHigh = (S->Class & ATOM_PPLIB_CLASSIFICATION_HDSTATE) ||
                        ((S->Class & ATOM_PPLIB_CLASSIFICATION_SDSTATE) && D->UmaChannels == 1);
            S->Dpm0PgNbPsLo = ForceHigh ? 0x2 : 0x3;
            S->Dpm0PgNbPsHi = 0x1;
            S->DpmXNbPsLo = ForceHigh ? 0x2 : 0x3;
            S->DpmXNbPsHi = 0x2;
            S->Level[S->Levels - 1].AllowGnbSlow = 0;
        }
    }
    return 1;
}

/* trinity_parse_power_table, keeping only the state Linux sets: with
 * the default BALANCED user state radeon_dpm_pick_power_state looks for
 * UI_PERFORMANCE and has no fallback for it. */
#define PPT(Field) (Base + FIELD_OFFSET(ATOM_PPLIB_POWERPLAYTABLE, Field))
static int
DpmPowerTable(ARUBA_DPM *D, const unsigned char *Bios, ULONG Length, ULONG Master)
{
    ULONG Base, Frev, Crev, States, Clocks, NonClocks, Count, i, j, k;
    ULONG ClockCount, ClockSize, NonClockCount, Position, Levels, NonClock, Info, Index;
    ARUBA_DPM_STATE S;

    D->Picked = -1;
    if (!DpmDataTable(Bios, Length, Master, GetIndexIntoMasterTable(DATA, PowerPlayInfo),
                      &Base, &Frev, &Crev))
        return DpmReject(D, "no PowerPlayInfo table");
    if (!DpmFits(Length, Base, FIELD_OFFSET(ATOM_PPLIB_POWERPLAYTABLE, usBackbiasTime)))
        return DpmReject(D, "PowerPlayInfo truncated");
    States = Base + DpmU16(Bios, PPT(usStateArrayOffset));
    Clocks = Base + DpmU16(Bios, PPT(usClockInfoArrayOffset));
    NonClocks = Base + DpmU16(Bios, PPT(usNonClockInfoArrayOffset));
    if (!DpmFits(Length, States, 1) || !DpmFits(Length, Clocks, 2) || !DpmFits(Length, NonClocks, 2))
        return DpmReject(D, "PowerPlayInfo arrays outside the image");
    Count = DpmU8(Bios, States);
    ClockCount = DpmU8(Bios, Clocks);
    ClockSize = DpmU8(Bios, Clocks + 1);
    NonClockCount = DpmU8(Bios, NonClocks);
    if (ClockSize < FIELD_OFFSET(ATOM_PPLIB_SUMO_CLOCK_INFO, tdpLimit) ||
        !DpmFits(Length, Clocks + 2, ClockCount * ClockSize) ||
        !DpmFits(Length, NonClocks + 2, NonClockCount * sizeof(ATOM_PPLIB_NONCLOCK_INFO)))
        return DpmReject(D, "PowerPlayInfo clock arrays truncated");

    Position = States + 1;
    for (i = 0; i < Count; i++)
    {
        if (!DpmFits(Length, Position, 2))
            return DpmReject(D, "PowerPlayInfo state array truncated");
        Levels = DpmU8(Bios, Position);
        NonClock = DpmU8(Bios, Position + 1);
        if (!DpmFits(Length, Position + 2, Levels) || NonClock >= NonClockCount)
            return DpmReject(D, "PowerPlayInfo state out of range");
        RtlZeroMemory(&S, sizeof(S));
        for (j = k = 0; j < Levels; j++)
        {
            Index = DpmU8(Bios, Position + 2 + j);
            if (Index >= ClockCount)
                continue;
            if (k >= ARUBA_DPM_LEVELS)
                break;
            /* trinity_parse_pplib_clock_info: ATOM_PPLIB_SUMO_CLOCK_INFO */
            Info = Clocks + 2 + Index * ClockSize;
            S.Level[k].Sclk = DpmU16(Bios, Info + FIELD_OFFSET(ATOM_PPLIB_SUMO_CLOCK_INFO, usEngineClockLow)) |
                              (DpmU8(Bios, Info + FIELD_OFFSET(ATOM_PPLIB_SUMO_CLOCK_INFO, ucEngineClockHigh)) << 16);
            S.Level[k].VddcIndex = (UCHAR)DpmU8(Bios, Info + FIELD_OFFSET(ATOM_PPLIB_SUMO_CLOCK_INFO, vddcIndex));
            S.Level[k].DsDivider = S.Level[k].SsDivider = 5; /* enable_sclk_ds */
            S.Levels = ++k;
        }
        /* trinity_parse_pplib_non_clock_info */
        Info = NonClocks + 2 + NonClock * sizeof(ATOM_PPLIB_NONCLOCK_INFO);
        S.Caps = DpmU32(Bios, Info + FIELD_OFFSET(ATOM_PPLIB_NONCLOCK_INFO, ulCapsAndSettings));
        S.Class = DpmU16(Bios, Info + FIELD_OFFSET(ATOM_PPLIB_NONCLOCK_INFO, usClassification));
        S.Class2 = DpmU16(Bios, Info + FIELD_OFFSET(ATOM_PPLIB_NONCLOCK_INFO, usClassification2));
        if (D->Picked < 0 && S.Levels &&
            (S.Class & ATOM_PPLIB_CLASSIFICATION_UI_MASK) == ATOM_PPLIB_CLASSIFICATION_UI_PERFORMANCE)
        {
            D->Picked = (LONG)i;
            D->Target = S;
        }
        Position += 2 + Levels;
    }
    D->States = Count;
    if (D->Picked >= 0 && !DpmAdjust(D, &D->Target, &D->Boot))
        return 0;
    return 1;
}
#undef PPT

int
RadeonArubaDpmParse(ARUBA_DPM *D, const unsigned char *Bios, ULONG Length, ULONG Master)
{
    ARUBA_DPM_LEVEL *B = &D->BootLevel;

    D->Failure = NULL;
    D->Enabled = 0;
    if (!DpmSysInfo(D, Bios, Length, Master))
        return 0;
    /* trinity_construct_boot_state */
    B->Sclk = D->BootSclk;
    B->VddcIndex = (UCHAR)D->BootVoltageIndex;
    B->DsDivider = B->SsDivider = 0;
    B->AllowGnbSlow = 1;
    B->ForceNbpState = 0;
    B->DisplayWm = B->VceWm = 0;
    RtlZeroMemory(&D->Boot, sizeof(D->Boot));
    D->Boot.Levels = 1;
    D->Boot.Level[0] = *B;
    D->Boot.Class = ATOM_PPLIB_CLASSIFICATION_BOOT;
    D->Current = D->Boot;
    if (!DpmPowerTable(D, Bios, Length, Master))
        return 0;
    if (!D->Timeout)
        D->Timeout = ARUBA_DPM_TIMEOUT;
    return 1;
}

/* Register access */

static ULONG
DpmRead(const ARUBA_DPM_IO *Io, ULONG Offset)
{
    return Io->Read(Io->Context, Offset);
}

static void
DpmWrite(const ARUBA_DPM_IO *Io, ULONG Offset, ULONG Value)
{
    Io->Write(Io->Context, Offset, Value);
}

/* WREG32_P */
static void
DpmMask(const ARUBA_DPM_IO *Io, ULONG Offset, ULONG Value, ULONG Keep)
{
    ULONG Old = DpmRead(Io, Offset);
    DpmWrite(Io, Offset, (Old & Keep) | (Value & ~Keep));
}

/* tn_smc_rreg / tn_smc_wreg */
static ULONG
SmcRead(const ARUBA_DPM_IO *Io, ULONG Offset)
{
    DpmWrite(Io, TN_SMC_IND_INDEX_0, Offset);
    return DpmRead(Io, TN_SMC_IND_DATA_0);
}

static void
SmcWrite(const ARUBA_DPM_IO *Io, ULONG Offset, ULONG Value)
{
    DpmWrite(Io, TN_SMC_IND_INDEX_0, Offset);
    DpmWrite(Io, TN_SMC_IND_DATA_0, Value);
}

static void
SmcField(const ARUBA_DPM_IO *Io, ULONG Offset, ULONG Mask, ULONG Shift, ULONG Value)
{
    ULONG Old = SmcRead(Io, Offset);
    SmcWrite(Io, Offset, (Old & ~Mask) | ((Value << Shift) & Mask));
}

/* Polls Offset until (value & Mask) == Want, 1 us apart. */
static int
DpmPoll(ARUBA_DPM *D, const ARUBA_DPM_IO *Io, ULONG Offset, ULONG Mask, ULONG Want)
{
    ULONG i;
    for (i = 0; i < D->Timeout; i++)
    {
        if ((DpmRead(Io, Offset) & Mask) == Want)
            return 1;
        Io->Delay(Io->Context, 1);
    }
    return (DpmRead(Io, Offset) & Mask) == Want;
}

/* trinity_smc.c */

/* trinity_notify_message_to_smu. Linux accepts a timeout as success;
 * here only PPSMC_Result_OK is. */
static int
SmuMessage(ARUBA_DPM *D, const ARUBA_DPM_IO *Io, ULONG Id)
{
    ULONG i;
    DpmWrite(Io, SMC_MESSAGE_0, Id);
    for (i = 0; i < D->Timeout; i++)
    {
        if (DpmRead(Io, SMC_RESP_0) != 0)
            break;
        Io->Delay(Io->Context, 1);
    }
    D->Response = DpmRead(Io, SMC_RESP_0);
    return D->Response == PPSMC_Result_OK;
}

static int
SmuAcquire(ARUBA_DPM *D, const ARUBA_DPM_IO *Io)
{
    DpmWrite(Io, SMC_INT_REQ, 1);
    return DpmPoll(D, Io, SMC_INT_REQ, 0xffff, 1);
}

static void
SmuRelease(const ARUBA_DPM_IO *Io)
{
    DpmWrite(Io, SMC_INT_REQ, 0);
}

/* trinity_dpm_config */
static int
SmuDpmConfig(ARUBA_DPM *D, const ARUBA_DPM_IO *Io, int Enable)
{
    SmcWrite(Io, SMU_SCRATCH0, Enable ? 1 : 0);
    return SmuMessage(D, Io, PPSMC_MSG_DPM_Config);
}

/* trinity_dpm_force_state */
static int
SmuForceState(ARUBA_DPM *D, const ARUBA_DPM_IO *Io, ULONG n)
{
    SmcWrite(Io, SMU_SCRATCH0, n);
    return SmuMessage(D, Io, PPSMC_MSG_DPM_ForceState);
}

/* trinity_dpm_n_levels_disabled */
static int
SmuLevelsDisabled(ARUBA_DPM *D, const ARUBA_DPM_IO *Io, ULONG n)
{
    SmcWrite(Io, SMU_SCRATCH0, n);
    return SmuMessage(D, Io, PPSMC_MSG_DPM_N_LevelsDisabled);
}

/* Saving and restoring what the enable touches */

static void
DpmSave(ARUBA_DPM *D, const ARUBA_DPM_IO *Io, int Smc, ULONG Offset)
{
    ULONG n = D->SavedCount;
    if (n >= ARUBA_DPM_SAVED)
        return;
    D->SavedOffset[n] = Offset;
    D->SavedSmc[n] = (UCHAR)Smc;
    D->SavedValue[n] = Smc ? SmcRead(Io, Offset) : DpmRead(Io, Offset);
    D->SavedCount = n + 1;
}

static void
DpmSaveAll(ARUBA_DPM *D, const ARUBA_DPM_IO *Io)
{
    static const ULONG Slot[5] = {SMU_SCLK_DPM_STATE_0_CNTL_0, SMU_SCLK_DPM_STATE_0_CNTL_1,
                                  SMU_SCLK_DPM_STATE_0_CNTL_3, SMU_SCLK_DPM_STATE_0_AT,
                                  SMU_SCLK_DPM_STATE_0_PG_CNTL};
    static const ULONG Smc[6] = {SMU_SCLK_DPM_CNTL, SMU_SCLK_DPM_TT_CNTL, SMU_SCLK_DPM_TTT,
                                 PM_I_CNTL_1, NB_PSTATE_CONFIG, SMU_SCRATCH0};
    static const ULONG Mmio[5] = {CG_SSP, CG_FTV, SCLK_PWRMGT_CNTL, GENERAL_PWRMGT, CG_CG_VOLTAGE_CNTL};
    ULONG i, j;

    D->SavedCount = 0;
    for (i = 0; i < ARUBA_DPM_HW_LEVELS; i++)
        for (j = 0; j < 5; j++)
            DpmSave(D, Io, DPM_SMC, Slot[j] + i * TRINITY_SIZEOF_DPM_STATE_TABLE);
    for (i = 0; i < 6; i++)
        DpmSave(D, Io, DPM_SMC, Smc[i]);
    for (i = 0; i < 5; i++)
        DpmSave(D, Io, DPM_MMIO, Mmio[i]);
}

/* trinity_dpm_disable without BAPM and gating (never enabled here), then
 * every saved register as it was. */
static int
DpmUndo(ARUBA_DPM *D, const ARUBA_DPM_IO *Io, const char *Why)
{
    ULONG i, Response = D->Response;

    SmuAcquire(D, Io);
    if (D->Started)
    {
        DpmWrite(Io, CG_FTV, 0); /* sumo_clear_vc */
        DpmPoll(D, Io, TARGET_AND_CURRENT_PROFILE_INDEX, CURRENT_STATE_MASK, 0);
        /* trinity_stop_dpm */
        DpmMask(Io, CG_CG_VOLTAGE_CNTL, CG_VOLTAGE_EN, ~CG_VOLTAGE_EN);
        SmcWrite(Io, SMU_SCLK_DPM_CNTL,
                 SmcRead(Io, SMU_SCLK_DPM_CNTL) & ~(SCLK_DPM_EN_MASK | VOLTAGE_CHG_EN_MASK));
        SmuDpmConfig(D, Io, 0);
        /* trinity_reset_am */
        DpmMask(Io, SCLK_PWRMGT_CNTL, RESET_SCLK_CNT | RESET_BUSY_CNT,
                ~(RESET_SCLK_CNT | RESET_BUSY_CNT));
        D->Started = 0;
    }
    for (i = D->SavedCount; i-- > 0;)
    {
        if (D->SavedSmc[i])
            SmcWrite(Io, D->SavedOffset[i], D->SavedValue[i]);
        else
            DpmWrite(Io, D->SavedOffset[i], D->SavedValue[i]);
    }
    SmuRelease(Io);
    D->Enabled = 0;
    D->Current = D->Boot;
    D->Response = Response;
    return DpmReject(D, Why);
}

/* trinity_dpm.c */

/* r600_calculate_u_and_p */
static void
DpmUandP(ULONG i, ULONG Rc, ULONG Pb, ULONG *p, ULONG *u)
{
    ULONG Bc = 0, Ic = (i * Rc) / 100, Tmp = Ic >> Pb;
    while (Tmp)
    {
        Bc++;
        Tmp >>= 1;
    }
    *u = (Bc + 1) / 2;
    *p = Ic / (1u << (2 * *u));
}

/* trinity_program_power_level */
static int
DpmProgramLevel(ARUBA_DPM *D, const ARUBA_DPM_IO *Io, const ARUBA_DPM_LEVEL *L, ULONG Index)
{
    ULONG Ix = Index * TRINITY_SIZEOF_DPM_STATE_TABLE, Div, PdDiv, Vid;

    if (Index >= ARUBA_DPM_LEVELS)
        return 1;
    /* trinity_set_divider_value */
    if (!Io->EngineDivider(Io->Context, L->Sclk, &Div) || Div > 0xff)
        return 0;
    SmcField(Io, SMU_SCLK_DPM_STATE_0_CNTL_0 + Ix, CLK_DIVIDER_MASK, 8, Div);
    if (!Io->EngineDivider(Io->Context, L->Sclk / 2, &PdDiv) || PdDiv > 0xff)
        return 0;
    SmcField(Io, SMU_SCLK_DPM_STATE_0_PG_CNTL + Ix, PD_SCLK_DIVIDER_MASK, 16, PdDiv);
    /* trinity_set_vid */
    Vid = RadeonArubaDpmVid7(D, L->VddcIndex);
    SmcField(Io, SMU_SCLK_DPM_STATE_0_CNTL_0 + Ix, VID_MASK, 16, Vid);
    SmcField(Io, SMU_SCLK_DPM_STATE_0_CNTL_0 + Ix, LVRT_MASK, 24, 0);
    SmcField(Io, SMU_SCLK_DPM_STATE_0_CNTL_1 + Ix, DS_SH_DIV_MASK, 8, L->SsDivider);
    SmcField(Io, SMU_SCLK_DPM_STATE_0_CNTL_1 + Ix, DS_DIV_MASK, 0, L->DsDivider);
    SmcField(Io, SMU_SCLK_DPM_STATE_0_CNTL_3 + Ix, GNB_SLOW_MASK, 0, L->AllowGnbSlow);
    SmcField(Io, SMU_SCLK_DPM_STATE_0_CNTL_3 + Ix, FORCE_NBPS1_MASK, 8, L->ForceNbpState);
    SmcField(Io, SMU_SCLK_DPM_STATE_0_CNTL_1 + Ix, DISPLAY_WM_MASK, 16, L->DisplayWm);
    SmcField(Io, SMU_SCLK_DPM_STATE_0_CNTL_1 + Ix, VCE_WM_MASK, 24, L->VceWm);
    SmcField(Io, SMU_SCLK_DPM_STATE_0_AT + Ix, AT_MASK, 0, TRINITY_AT_DFLT);
    D->Divider[Index] = Div;
    D->Vid[Index] = Vid;
    return 1;
}

/* trinity_power_level_enable_disable */
static void
DpmLevelValid(const ARUBA_DPM_IO *Io, ULONG Index, int Enable)
{
    SmcField(Io, SMU_SCLK_DPM_STATE_0_CNTL_0 + Index * TRINITY_SIZEOF_DPM_STATE_TABLE,
             STATE_VALID_MASK, 0, Enable ? 1 : 0);
}

/* trinity_dpm_enable, with automatic thermal throttling */
static int
DpmEnable(ARUBA_DPM *D, const ARUBA_DPM_IO *Io)
{
    ULONG i, p, u, Tp, Ni, Value, T;

    if (!SmuAcquire(D, Io))
        return DpmUndo(D, Io, "SMU mutex not granted");
    if (SmcRead(Io, SMU_SCLK_DPM_CNTL) & 1)
        return DpmUndo(D, Io, "SCLK DPM already enabled");
    /* trinity_program_bootup_state */
    if (!DpmProgramLevel(D, Io, &D->Boot.Level[0], 0))
        return DpmUndo(D, Io, "ComputeMemoryEnginePLL failed");
    DpmLevelValid(Io, 0, 1);
    for (i = 1; i < ARUBA_DPM_HW_LEVELS; i++)
        DpmLevelValid(Io, i, 0);
    D->Current = D->Boot;
    DpmWrite(Io, CG_FTV, SUMO_VRC_TRINITY); /* sumo_program_vc */
    DpmMask(Io, SCLK_PWRMGT_CNTL, 0, ~(RESET_SCLK_CNT | RESET_BUSY_CNT)); /* trinity_start_am */
    /* trinity_program_ttt and trinity_enable_att */
    T = D->HtcTmpLmt;
    Value = SmcRead(Io, SMU_SCLK_DPM_TTT) & ~(HT_MASK | LT_MASK);
    Value |= (((T + 49) * 8) << 16) | ((T + 49 - D->HtcHystLmt) * 8);
    SmcWrite(Io, SMU_SCLK_DPM_TTT, Value);
    SmcField(Io, SMU_SCLK_DPM_TT_CNTL, SCLK_TT_EN_MASK, 0, 1);
    /* trinity_program_sclk_dpm */
    DpmUandP(400, D->Xclk, 16, &p, &u);
    Tp = SmcRead(Io, PM_TP);
    if (!Tp)
        return DpmUndo(D, Io, "PM_TP reads 0");
    Ni = (p + Tp - 1) / Tp;
    if (Ni > 0xff)
        return DpmUndo(D, Io, "SCLK DPM interval out of range");
    SmcField(Io, PM_I_CNTL_1, SCLK_DPM_MASK, 0, Ni);
    /* trinity_start_dpm */
    Value = SmcRead(Io, SMU_SCLK_DPM_CNTL) &
            ~(SCLK_DPM_EN_MASK | SCLK_DPM_BOOT_STATE_MASK | VOLTAGE_CHG_EN_MASK);
    SmcWrite(Io, SMU_SCLK_DPM_CNTL, Value | 1u | (0u << 16) | (1u << 24));
    D->Started = 1;
    DpmMask(Io, GENERAL_PWRMGT, GLOBAL_PWRMGT_EN, ~GLOBAL_PWRMGT_EN);
    DpmMask(Io, CG_CG_VOLTAGE_CNTL, 0, ~CG_VOLTAGE_EN);
    if (!SmuDpmConfig(D, Io, 1))
        return DpmUndo(D, Io, "SMU refused DPM_Config");
    /* trinity_wait_for_dpm_enabled */
    if (!DpmPoll(D, Io, SCLK_PWRMGT_CNTL, DYNAMIC_PM_EN, DYNAMIC_PM_EN))
        return DpmUndo(D, Io, "DYNAMIC_PM_EN never set");
    if (!DpmPoll(D, Io, TARGET_AND_CURRENT_PROFILE_INDEX, TARGET_STATE_MASK, 0) ||
        !DpmPoll(D, Io, TARGET_AND_CURRENT_PROFILE_INDEX, CURRENT_STATE_MASK, 0))
        return DpmUndo(D, Io, "SMU did not settle on level 0");
    /* trinity_dpm_bapm_enable(false). An SMU without BAPM (unknown
     * message) has nothing to switch off. */
    if (!SmuMessage(D, Io, PPSMC_MSG_DisableBAPM) && D->Response != PPSMC_Result_Unknown)
        return DpmUndo(D, Io, "SMU refused DisableBAPM");
    SmuRelease(Io);
    return 1;
}

/* trinity_dpm_set_power_state without BAPM, UVD and VCE */
static int
DpmSetState(ARUBA_DPM *D, const ARUBA_DPM_IO *Io, const ARUBA_DPM_STATE *New)
{
    ULONG i, Old = D->Current.Levels;

    if (!SmuAcquire(D, Io))
        return DpmUndo(D, Io, "SMU mutex not granted");
    DpmLevelValid(Io, 0, 1); /* trinity_enable_power_level_0 */
    if (!SmuForceState(D, Io, 0))
        return DpmUndo(D, Io, "SMU refused DPM_ForceState");
    if (!DpmPoll(D, Io, TARGET_AND_CURRENT_PROFILE_INDEX, CURRENT_STATE_MASK, 0))
        return DpmUndo(D, Io, "SMU did not reach level 0");
    if (D->NbDpm) /* trinity_setup_nbp_sim */
        SmcField(Io, NB_PSTATE_CONFIG, NB_PSTATE_MASK, 0,
                 New->Dpm0PgNbPsLo | (New->Dpm0PgNbPsHi << 2) |
                 (New->DpmXNbPsLo << 4) | (New->DpmXNbPsHi << 6));
    /* trinity_program_power_levels_0_to_n */
    for (i = 0; i < New->Levels; i++)
    {
        if (!DpmProgramLevel(D, Io, &New->Level[i], i))
            return DpmUndo(D, Io, "ComputeMemoryEnginePLL failed");
        DpmLevelValid(Io, i, 1);
    }
    for (i = New->Levels; i < Old; i++)
        DpmLevelValid(Io, i, 0);
    D->Current = *New;
    if (!SmuForceState(D, Io, 0))
        return DpmUndo(D, Io, "SMU refused DPM_ForceState");
    if (!SmuMessage(D, Io, PPSMC_MSG_NoForcedLevel)) /* trinity_unforce_levels */
        return DpmUndo(D, Io, "SMU refused NoForcedLevel");
    SmuRelease(Io);
    return 1;
}

int
RadeonArubaDpmStart(ARUBA_DPM *D, const ARUBA_DPM_IO *Io)
{
    ULONG p, u, i;

    D->Enabled = D->Started = 0;
    D->SavedCount = 0;
    D->Response = 0;
    if (!D->Boot.Levels || !D->VidEntries)
        return DpmReject(D, "power tables not parsed");
    if (!D->Xclk)
        return DpmReject(D, "no reference clock");
    for (i = 0; i < ARUBA_DPM_LEVELS; i++)
        D->Divider[i] = D->Vid[i] = 0;
    D->Current = D->Boot;

    /* trinity_dpm_setup_asic: sumo_program_sstp; sumo_take_smu_control
     * is a no-op and the minimum SCLK divider fuse is unused */
    if (!SmuAcquire(D, Io))
    {
        SmuRelease(Io);
        return DpmReject(D, "SMU mutex not granted");
    }
    if (SmcRead(Io, SMU_SCLK_DPM_CNTL) & 1)
    {
        SmuRelease(Io);
        return DpmReject(D, "SCLK DPM already enabled");
    }
    DpmSaveAll(D, Io);
    DpmUandP(SUMO_SST_DFLT, D->Xclk, 16, &p, &u);
    DpmWrite(Io, CG_SSP, (u << 16) | p);
    SmuRelease(Io);

    if (!DpmEnable(D, Io))
        return 0;
    if (D->Picked >= 0 && !DpmSetState(D, Io, &D->Target))
        return 0;
    /* trinity_dpm_force_performance_level(AUTO), which
     * radeon_dpm_change_power_state_locked calls after the switch */
    if (D->Current.Levels > 1)
    {
        for (i = 0; i < D->Current.Levels; i++)
            if (!SmuLevelsDisabled(D, Io, 0))
                return DpmUndo(D, Io, "SMU refused DPM_N_LevelsDisabled");
    }
    D->Enabled = 1;
    D->Failure = NULL;
    return 1;
}
