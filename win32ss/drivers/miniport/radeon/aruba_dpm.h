/* SPDX-License-Identifier: GPL-2.0-or-later
 * SCLK DPM for ARUBA (Trinity/Richland APUs), ported from Linux radeon
 * trinity_dpm.c, trinity_smc.c and sumo_dpm.c. See aruba_dpm.c.
 */
#pragma once

#define ARUBA_DPM_LEVELS 5      /* SUMO_MAX_HARDWARE_POWERLEVELS */
#define ARUBA_DPM_VOLTAGES 4    /* SUMO_MAX_NUMBER_VOLTAGES */
#define ARUBA_DPM_HW_LEVELS 8   /* state table slots the boot state clears */
#define ARUBA_DPM_TIMEOUT 100000u /* RADEON_MAX_USEC_TIMEOUT */
/* Registers saved before the first write and put back on failure:
 * 8 slots x 5 state table words, 6 SMC and 5 MMIO controls. */
#define ARUBA_DPM_SAVED (ARUBA_DPM_HW_LEVELS * 5 + 11)

/* struct trinity_pl; Sclk in 10 kHz units, VddcIndex a 2-bit VID index */
typedef struct
{
    ULONG Sclk;
    UCHAR VddcIndex, DsDivider, SsDivider, AllowGnbSlow, ForceNbpState, DisplayWm, VceWm;
} ARUBA_DPM_LEVEL;

/* struct trinity_ps, plus the radeon_ps classification */
typedef struct
{
    ULONG Levels;
    ARUBA_DPM_LEVEL Level[ARUBA_DPM_LEVELS];
    ULONG Class, Class2, Caps;
    UCHAR Dpm0PgNbPsLo, Dpm0PgNbPsHi, DpmXNbPsLo, DpmXNbPsHi;
} ARUBA_DPM_STATE;

/* Hardware access. Read and Write take MMIO byte offsets; SMC space goes
 * through TN_SMC_IND_INDEX_0/DATA_0 on top of them. EngineDivider runs
 * ATOM ComputeMemoryEnginePLL (format 4, fusion) for an engine clock in
 * 10 kHz units and returns its post divider; nonzero on success. */
typedef struct
{
    void *Context;
    ULONG (*Read)(void *Context, ULONG Offset);
    void (*Write)(void *Context, ULONG Offset, ULONG Value);
    void (*Delay)(void *Context, ULONG Microseconds);
    int (*EngineDivider)(void *Context, ULONG Sclk, ULONG *PostDivider);
} ARUBA_DPM_IO;

typedef struct
{
    /* IntegratedSystemInfo v1.7 (struct trinity_sys_info) */
    ULONG BootSclk, MinSclk, BootUmaClk, DentistVco, NbDpm;
    USHORT BootVoltageIndex;
    UCHAR HtcTmpLmt, HtcHystLmt, UmaChannels;
    ULONG SclkEntries;                       /* sclk_voltage_mapping_table */
    ULONG SclkFrequency[ARUBA_DPM_LEVELS];
    USHORT SclkVid2[ARUBA_DPM_LEVELS];
    ULONG VidEntries;                        /* vid_mapping_table */
    USHORT Vid2[ARUBA_DPM_VOLTAGES], Vid7[ARUBA_DPM_VOLTAGES];

    /* PowerPlayInfo */
    ULONG States;
    LONG Picked;            /* PPLib index of the state set, -1 for none */
    ARUBA_DPM_LEVEL BootLevel;
    ARUBA_DPM_STATE Boot;   /* trinity_construct_boot_state */
    ARUBA_DPM_STATE Target; /* the performance state after the adjust rules */

    ULONG Xclk;             /* reference clock, 10 kHz (r600_get_xclk) */
    ULONG Timeout;          /* polls of 1 us, ARUBA_DPM_TIMEOUT by default */

    /* What was programmed: per level of Current, CLK_DIVIDER and VID */
    ARUBA_DPM_STATE Current;
    ULONG Divider[ARUBA_DPM_LEVELS], Vid[ARUBA_DPM_LEVELS];
    int Enabled;            /* SCLK DPM running on Current */
    int Started;            /* SCLK_DPM_EN was written: undo needs a stop */
    const char *Failure;    /* static text; NULL on success */
    ULONG Response;         /* last SMC_RESP_0 */

    ULONG SavedCount;
    ULONG SavedOffset[ARUBA_DPM_SAVED], SavedValue[ARUBA_DPM_SAVED];
    UCHAR SavedSmc[ARUBA_DPM_SAVED];
} ARUBA_DPM;

/* trinity_parse_sys_info_table and trinity_parse_power_table on a VBIOS
 * image. Master is the ATOM master data table offset. Picks the power
 * state Linux sets by default (the first UI_PERFORMANCE state) and
 * applies trinity_apply_state_adjust_rules to it. No hardware access.
 * Nonzero on success; otherwise D->Failure says why. */
int RadeonArubaDpmParse(ARUBA_DPM *D, const unsigned char *Bios, ULONG Length, ULONG Master);

/* trinity_dpm_setup_asic, trinity_dpm_enable and trinity_dpm_set_power_state
 * to D->Target, then the AUTO performance level. On any failure the
 * registers it changed are put back and it returns 0. */
int RadeonArubaDpmStart(ARUBA_DPM *D, const ARUBA_DPM_IO *Io);

/* sumo_convert_vid2_to_vid7 */
ULONG RadeonArubaDpmVid7(const ARUBA_DPM *D, ULONG Vid2);
