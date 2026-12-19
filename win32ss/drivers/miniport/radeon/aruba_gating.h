/* SPDX-License-Identifier: GPL-2.0-or-later
 * GFX clock and power gating for ARUBA (Trinity/Richland APUs), ported from
 * Linux radeon evergreen.c, ni.c, trinity_dpm.c and sumo_dpm.c. See
 * aruba_gating.c. Needs aruba_gfx.h (ARUBA_FIRMWARE_DIRECTORY).
 */
#pragma once

/* ARUBA_RLC_UCODE_SIZE: ARUBA_rlc.bin is 6,144 bytes of big-endian dwords */
#define ARUBA_RLC_UCODE_DWORDS 1536u
#define ARUBA_GATING_SAVED 24u
#define ARUBA_GATING_TIMEOUT 100000u /* RADEON_MAX_USEC_TIMEOUT */
#define ARUBA_GATING_ROUNDS 3u       /* ring tests after the enable */
#define ARUBA_GATING_IDLE 10000u     /* us of idle before each */

/* Stages, each followed by its ring tests */
#define ARUBA_GATING_STAGE_RLC 1
#define ARUBA_GATING_STAGE_CG 2
#define ARUBA_GATING_STAGE_PG 3

/* VRAM the RLC reads (sumo_rlc_init): the save/restore list, which it also
 * saves into, and the clear state. Each starts on a page, so it is 256-byte
 * aligned for the >> 8 base registers. */
typedef struct
{
    ULONG SaveRestore[1024];
    ULONG ClearState[2048];
} ARUBA_RLC_MEMORY;

/* Hardware access, as ARUBA_DPM_IO. RingTest puts one fence on CP0 and
 * waits for it; nonzero if it signaled. */
typedef struct
{
    void *Context;
    ULONG (*Read)(void *Context, ULONG Offset);
    void (*Write)(void *Context, ULONG Offset, ULONG Value);
    void (*Delay)(void *Context, ULONG Microseconds);
    int (*EngineDivider)(void *Context, ULONG Sclk, ULONG *PostDivider);
    int (*RingTest)(void *Context);
} ARUBA_GATING_IO;

typedef struct
{
    /* Set by the caller */
    ULONG Ucode[ARUBA_RLC_UCODE_DWORDS];
    int Microcode;          /* Ucode holds ARUBA_rlc.bin */
    int Reported;           /* the firmware line was printed; Start stays quiet */
    int WantCg, WantPg;     /* Parameters\DisableGfxCg, DisableGfxPg unset */
    int DpmOn;              /* aruba_dpm.c has SCLK DPM running */
    int RingUp;             /* CP0 kept running after the probe */
    volatile ARUBA_RLC_MEMORY *Memory;
    ULONGLONG MemoryVa;     /* GPU address of Memory */
    ULONG DeviceId;         /* PCI device ID: SIMDs per SE (cayman_gpu_init) */
    ULONG Xclk;             /* reference clock, 10 kHz (r600_get_xclk) */
    ULONG Timeout;          /* SMU mutex polls of 1 us; 0 for the default */
    ULONG Rounds, Idle;     /* ring tests per stage, us idle before each */

    /* Result */
    int RlcRunning, CgOn, PgOn;
    int RingDead;           /* CP0 failed and the undo did not bring it back */
    ULONG RingPassed;       /* ring tests passed after an idle, all stages */
    const char *Failure;    /* static text; NULL if every wanted stage passed */
    int Stage;              /* last ARUBA_GATING_STAGE_* whose ring tests passed */
    int FailedStage;        /* the stage that failed, 0 if none */

    ULONG SavedCount;
    ULONG SavedOffset[ARUBA_GATING_SAVED], SavedValue[ARUBA_GATING_SAVED];
    UCHAR SavedSmc[ARUBA_GATING_SAVED], SavedStage[ARUBA_GATING_SAVED];
} ARUBA_GATING;

/* Reads ARUBA_rlc.bin from Directory into G->Ucode (r600_init_microcode
 * size rule). On failure prints the one result line and sets Reported. */
int RadeonArubaGatingLoad(ARUBA_GATING *G, ARUBA_FIRMWARE_DIRECTORY Directory);

/* In stages, each followed by Rounds ring tests after an idle: the RLC
 * (sumo_rlc_init, evergreen_rlc_resume, ring 0 context interrupts), then
 * trinity_dpm_late_enable's clock gating, then its power gating. A failed
 * CG or PG stage is switched off and its registers put back, keeping the
 * earlier stages; a failed RLC stage, or a ring that stays dead, undoes
 * everything and stops the RLC. Prints one result line unless Load
 * already did. Nonzero if CG or PG is on. */
int RadeonArubaGatingStart(ARUBA_GATING *G, const ARUBA_GATING_IO *Io);
