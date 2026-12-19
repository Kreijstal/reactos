/* SPDX-License-Identifier: GPL-2.0-or-later
 * GFX clock and power gating for ARUBA, the Trinity/Richland APU GPU.
 * The RLC runs from ARUBA_rlc.bin with the save/restore list and clear
 * state Linux gives it, so the SMU can power the GFX block down when idle
 * and the RLC restores it when work comes. Dynamic GFX clock gating stops
 * idle GFX clocks. Medium-grain clock gating and dynamic MGPG stay off,
 * the Linux defaults for Trinity, so CG_CGTT_LOCAL_0/1, CGTS_SM_CTRL_REG,
 * SMU_S_PG_CNTL and PM_I_CNTL_1 are not written.
 *
 * The enable goes in stages, RLC, CG, PG, each followed by ring tests, so
 * a stage that stops CP0 is switched off alone.
 *
 * Ported from Linux drivers/gpu/drm/radeon/evergreen.c (sumo_rlc_init,
 * evergreen_rlc_resume, evergreen_rlc_start, the ring 0 context
 * interrupt enables of evergreen_disable_interrupt_state), r600.c
 * (r600_rlc_stop, the order of r600_irq_init), ni.c
 * (cayman_cp_int_cntl_setup, tn_rlc_save_restore_register_list, the ARUBA
 * SIMD counts of cayman_gpu_init), trinity_dpm.c (trinity_enable_clock_power_gating,
 * trinity_disable_clock_power_gating and the functions they call),
 * sumo_dpm.c (sumo_gfx_clockgating_initialize), trinity_smc.c (the SMU
 * mutex) and r600_dpm.c (r600_calculate_u_and_p), with register
 * definitions from evergreend.h, nid.h, trinityd.h and sumod.h, GPL-2.0
 * compatible. The clear state is Linux clearstate_cayman.h.
 */
/*
 * Copyright 2010-2012 Advanced Micro Devices, Inc.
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
#define GatingLog DbgPrint
#endif
#include "aruba_gating.h"
#include "clearstate_cayman.h"

#define GATE_COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* MMIO */
#define TN_SMC_IND_INDEX_0 0x200u
#define TN_SMC_IND_DATA_0 0x204u
#define SMC_INT_REQ 0x220u
#define CG_GCOOR 0x68cu            /* sumod.h */
#define SCLK_PWRMGT_CNTL 0x678u
#define DYN_PWR_DOWN_EN (1u << 2)
#define DYN_GFX_CLK_OFF_EN (1u << 7)
#define GFX_CLK_FORCE_ON (1u << 8)
#define DYNAMIC_PM_EN (1u << 21)
#define CG_GIT 0x6d8u              /* sumod.h CG_GIT and trinityd.h CG_GIPOTS */
#define CG_GICST_MASK 0xffffu
#define CG_GIPOT_MASK 0xffff0000u
#define CG_PG_CTRL 0x6e0u
#define CC_GC_SHADER_PIPE_CONFIG 0x8950u
#define GB_ADDR_CONFIG 0x98f8u
#define HDP_MEM_COHERENCY_FLUSH_CNTL 0x5480u
#define RLC_CNTL 0x3f00u
#define RLC_ENABLE (1u << 0)
#define GFX_POWER_GATING_ENABLE (1u << 7)
#define GFX_POWER_GATING_SRC (1u << 8)
#define RLC_HB_CNTL 0x3f0cu
#define TN_RLC_SAVE_AND_RESTORE_BASE 0x3f10u
#define TN_RLC_LB_CNTR_MAX 0x3f14u
#define TN_RLC_LB_CNTR_INIT 0x3f18u
#define TN_RLC_CLEAR_STATE_RESTORE_BASE 0x3f20u
#define RLC_UCODE_ADDR 0x3f2cu
#define RLC_UCODE_DATA 0x3f30u
#define RLC_MC_CNTL 0x3f44u
#define RLC_UCODE_CNTL 0x3f48u
#define TN_RLC_LB_INIT_SIMD_MASK 0x3fe4u
#define TN_RLC_LB_ALWAYS_ACTIVE_SIMD_MASK 0x3fe8u
#define TN_RLC_LB_PARAMS 0x3fecu
#define SRBM_GFX_CNTL 0x0e44u      /* RINGID in bits 1:0 */
#define RINGID_MASK 3u
#define CP_INT_CNTL 0xc124u        /* of the ring SRBM_GFX_CNTL selects */
#define CNTX_BUSY_INT_ENABLE (1u << 19)
#define CNTX_EMPTY_INT_ENABLE (1u << 20)
#define IH_RB_CNTL 0x3e00u
#define IH_RB_ENABLE (1u << 0)
#define IH_CNTL 0x3e18u
#define ENABLE_INTR (1u << 0)

/* SMC space */
#define GFX_POWER_GATING_CNTL 0x1f38cu
#define PDS_DIV_MASK 0xffu
#define SSSD_MASK (0xffu << 8)
#define CC_SMU_TST_EFUSE1_MISC 0xe000101cu
#define RB_BACKEND_DISABLE_MASK (3u << 16)
#define SMU_SCRATCH_A 0xe0003024u

#define SUMO_GICST_DFLT 19
#define RLC_SAVE_RESTORE_LIST_END_MARKER 0x00000000u
#define RLC_CLEAR_STATE_END_MARKER 0x00000001u
#define GATE_MMIO 0
#define GATE_SMC 1

/* ni.c tn_rlc_save_restore_register_list */
static const ULONG TnRlcList[] = {
    0x98fc, 0x98f0, 0x9834, 0x9838, 0x9870, 0x9874, 0x8a14, 0x8b24, 0x8bcc, 0x8b10,
    0x8c30, 0x8d00, 0x8d04, 0x8c00, 0x8c04, 0x8c10, 0x8c14, 0x8d8c, 0x8cf0, 0x8e38,
    0x9508, 0x9688, 0x9608, 0x960c, 0x9610, 0x9614, 0x88c4, 0x8978, 0x88d4, 0x900c,
    0x9100, 0x913c, 0x90e8, 0x9354, 0xa008, 0x98f8, 0x9148, 0x914c, 0x3f94, 0x98f4,
    0x9b7c, 0x3f8c, 0x8950, 0x8954, 0x8a18, 0x8b28, 0x9144, 0x3f90, 0x915c, 0x9160,
    0x9178, 0x917c, 0x9180, 0x918c, 0x9190, 0x9194, 0x9198, 0x919c, 0x91a8, 0x91ac,
    0x91b0, 0x91b4, 0x91b8, 0x91c4, 0x91c8, 0x91cc, 0x91d0, 0x91d4, 0x91e0, 0x91e4,
    0x91ec, 0x91f0, 0x91f4, 0x9200, 0x9204, 0x929c, 0x8030, 0x9150, 0x9a60, 0x920c,
    0x9210, 0x9228, 0x922c, 0x9244, 0x9248, 0x91e8, 0x9294, 0x9208, 0x9224, 0x9240,
    0x9220, 0x923c, 0x9258, 0x9744, 0xa200, 0xa204, 0xa208, 0xa20c, 0x8d58, 0x9030,
    0x9034, 0x9038, 0x903c, 0x9040, 0x9654, 0x897c, 0xa210, 0xa214, 0x9868, 0xa02c,
    0x9664, 0x9698, 0x949c, 0x8e10, 0x8e18, 0x8c50, 0x8c58, 0x8c60, 0x8c68, 0x89b4,
    0x9830, 0x802c,
};
/* sumo_rlc_init writes up to dword (n * 3) / 2 of the save/restore block */
typedef char GateListFits[(GATE_COUNT(TnRlcList) * 3 / 2 + 1 <=
                           GATE_COUNT(((ARUBA_RLC_MEMORY *)0)->SaveRestore)) ? 1 : -1];

/* cayman_gpu_init, CHIP_ARUBA: max_simds_per_se by PCI device */
static ULONG
GateMaxSimds(ULONG Device)
{
    static const USHORT Six[] = {0x9900, 0x9901, 0x9905, 0x9906, 0x9907, 0x9908, 0x9909, 0x990B,
                                 0x990C, 0x990F, 0x9910, 0x9917, 0x9999, 0x999C};
    static const USHORT Four[] = {0x9903, 0x9904, 0x990A, 0x990D, 0x990E, 0x9913, 0x9918, 0x999D};
    static const USHORT Three[] = {0x9919, 0x9990, 0x9991, 0x9994, 0x9995, 0x9996, 0x999A, 0x99A0};
    ULONG i;
    for (i = 0; i < GATE_COUNT(Six); i++)
        if (Device == Six[i])
            return 6;
    for (i = 0; i < GATE_COUNT(Four); i++)
        if (Device == Four[i])
            return 4;
    for (i = 0; i < GATE_COUNT(Three); i++)
        if (Device == Three[i])
            return 3;
    return 2;
}

/* Register access */

static ULONG
GateRead(const ARUBA_GATING_IO *Io, ULONG Offset)
{
    return Io->Read(Io->Context, Offset);
}

static void
GateWrite(const ARUBA_GATING_IO *Io, ULONG Offset, ULONG Value)
{
    Io->Write(Io->Context, Offset, Value);
}

/* WREG32_P */
static void
GateMask(const ARUBA_GATING_IO *Io, ULONG Offset, ULONG Value, ULONG Keep)
{
    ULONG Old = GateRead(Io, Offset);
    GateWrite(Io, Offset, (Old & Keep) | (Value & ~Keep));
}

static ULONG
SmcRead(const ARUBA_GATING_IO *Io, ULONG Offset)
{
    GateWrite(Io, TN_SMC_IND_INDEX_0, Offset);
    return GateRead(Io, TN_SMC_IND_DATA_0);
}

static void
SmcWrite(const ARUBA_GATING_IO *Io, ULONG Offset, ULONG Value)
{
    GateWrite(Io, TN_SMC_IND_INDEX_0, Offset);
    GateWrite(Io, TN_SMC_IND_DATA_0, Value);
}

/* trinity_acquire_mutex, which goes on after a timeout; here it fails */
static int
SmuAcquire(const ARUBA_GATING *G, const ARUBA_GATING_IO *Io)
{
    ULONG i, Timeout = G->Timeout ? G->Timeout : ARUBA_GATING_TIMEOUT;
    GateWrite(Io, SMC_INT_REQ, 1);
    for (i = 0; i < Timeout; i++)
    {
        if ((GateRead(Io, SMC_INT_REQ) & 0xffff) == 1)
            return 1;
        Io->Delay(Io->Context, 1);
    }
    return (GateRead(Io, SMC_INT_REQ) & 0xffff) == 1;
}

static void
SmuRelease(const ARUBA_GATING_IO *Io)
{
    GateWrite(Io, SMC_INT_REQ, 0);
}

/* r600_calculate_u_and_p */
static void
GateUandP(ULONG i, ULONG Rc, ULONG Pb, ULONG *p, ULONG *u)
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

/* sumo_rlc_init. Check compares instead of writing, to read the blocks
 * back through the BAR. Nonzero if they fit (and match). */

static int
GateSaveRestore(volatile ULONG *Dst, int Check)
{
    ULONG i, j, Data, Dws = GATE_COUNT(TnRlcList);
    if (!Check)
        for (i = 0; i < GATE_COUNT(((ARUBA_RLC_MEMORY *)0)->SaveRestore); i++)
            Dst[i] = 0;
    /* ON/LN/TN format: dw0 (reg2 << 16) | reg1 in dwords, dw1 and dw2 the
     * save space of reg1 and reg2 */
    for (i = 0; i < Dws; i++)
    {
        Data = TnRlcList[i] >> 2;
        i++;
        if (i < Dws)
            Data |= (TnRlcList[i] >> 2) << 16;
        j = ((i - 1) * 3) / 2;
        if (Check ? Dst[j] != Data : (Dst[j] = Data, 0))
            return 0;
    }
    j = (i * 3) / 2;
    if (Check)
        return Dst[j] == RLC_SAVE_RESTORE_LIST_END_MARKER;
    Dst[j] = RLC_SAVE_RESTORE_LIST_END_MARKER;
    return 1;
}

static int
GateClearState(volatile ULONG *Dst, ULONGLONG Va, int Check)
{
    const struct cs_section_def *Cs = cayman_cs_data;
    ULONG i, j, k, Data, Dws = 0, Lists = 0, Header = 0, Block;
    ULONG Capacity = GATE_COUNT(((ARUBA_RLC_MEMORY *)0)->ClearState);
    ULONGLONG Mc;

    for (i = 0; Cs[i].section != NULL; i++)
        for (j = 0; Cs[i].section[j].extent != NULL; j++)
        {
            Lists++;
            Dws += Cs[i].section[j].reg_count;
        }
    Block = 3 * Lists + 2;
    if (Dws + Block > Capacity)
        return 0;
    if (!Check)
        for (i = 0; i < Capacity; i++)
            Dst[i] = 0;
#define GATE_PUT(Index, Value) \
    do { Data = (Value); \
         if (Check ? Dst[Index] != Data : (Dst[Index] = Data, 0)) return 0; } while (0)
    Mc = Va + Block * 4;
    GATE_PUT(Header, (ULONG)(Mc >> 32));
    Header++;
    for (i = 0; Cs[i].section != NULL; i++)
        for (j = 0; Cs[i].section[j].extent != NULL; j++)
        {
            ULONG Regs = Cs[i].section[j].reg_count;
            GATE_PUT(Header, (ULONG)Mc);
            Header++;
            GATE_PUT(Header, Cs[i].section[j].reg_index * 4);
            Header++;
            GATE_PUT(Header, 0x08000000u | (Regs * 4));
            Header++;
            for (k = 0; k < Regs; k++)
                GATE_PUT(Block + k, Cs[i].section[j].extent[k]);
            Mc += Regs * 4;
            Block += Regs;
        }
    GATE_PUT(Header, RLC_CLEAR_STATE_END_MARKER);
#undef GATE_PUT
    return 1;
}

/* Saving and restoring what each stage touches. Entries are appended per
 * stage, so undoing the last stage pops the tail. */

static void
GateSave(ARUBA_GATING *G, const ARUBA_GATING_IO *Io, int Stage, int Smc, ULONG Offset)
{
    ULONG n = G->SavedCount;
    if (n >= ARUBA_GATING_SAVED)
        return;
    G->SavedOffset[n] = Offset;
    G->SavedSmc[n] = (UCHAR)Smc;
    G->SavedStage[n] = (UCHAR)Stage;
    G->SavedValue[n] = Smc ? SmcRead(Io, Offset) : GateRead(Io, Offset);
    G->SavedCount = n + 1;
}

/* Puts back the entries of Stage, or of every stage for 0. Of
 * SCLK_PWRMGT_CNTL, which the SMU and DPM own, only the gating bits of
 * that stage go back. */
static void
GateRestore(ARUBA_GATING *G, const ARUBA_GATING_IO *Io, int Stage)
{
    ULONG i, Bits;
    while (G->SavedCount && (!Stage || G->SavedStage[G->SavedCount - 1] == Stage))
    {
        i = --G->SavedCount;
        Bits = G->SavedStage[i] == ARUBA_GATING_STAGE_PG ? DYN_PWR_DOWN_EN
                                                          : DYN_GFX_CLK_OFF_EN | GFX_CLK_FORCE_ON;
        if (G->SavedSmc[i])
            SmcWrite(Io, G->SavedOffset[i], G->SavedValue[i]);
        else if (G->SavedOffset[i] == SCLK_PWRMGT_CNTL)
            GateMask(Io, SCLK_PWRMGT_CNTL, G->SavedValue[i], ~Bits);
        else
            GateWrite(Io, G->SavedOffset[i], G->SavedValue[i]);
    }
}

/* The result line */
static int
GateReport(ARUBA_GATING *G, const ARUBA_GATING_IO *Io, const char *Why)
{
    int On = G->CgOn || G->PgOn;
    G->Failure = Why;
    GatingLog("radeonfb: Aruba GFX gating %s (%s), RLC %s CG %s PG %s, stage %d failed %d, "
              "%lu ring tests passed%s, RLC_CNTL %08lx SCLK_PWRMGT_CNTL %08lx CG_PG_CTRL %08lx "
              "CG_GIT %08lx\n",
              On ? "on" : "off", Why ? Why : "all stages passed", G->RlcRunning ? "on" : "off",
              G->CgOn ? "on" : "off", G->PgOn ? "on" : "off", G->Stage, G->FailedStage,
              (unsigned long)G->RingPassed, G->RingDead ? ", CP0 dead after the undo" : "",
              (unsigned long)GateRead(Io, RLC_CNTL), (unsigned long)GateRead(Io, SCLK_PWRMGT_CNTL),
              (unsigned long)GateRead(Io, CG_PG_CTRL), (unsigned long)GateRead(Io, CG_GIT));
    return On;
}

/* trinity_gfx_powergating_enable(false) */
static void
GatePgOff(ARUBA_GATING *G, const ARUBA_GATING_IO *Io)
{
    if (!G->PgOn)
        return;
    GateMask(Io, SCLK_PWRMGT_CNTL, 0, ~DYN_PWR_DOWN_EN);
    (void)GateRead(Io, GB_ADDR_CONFIG);
    G->PgOn = 0;
}

/* trinity_gfx_clockgating_enable(false) */
static void
GateCgOff(ARUBA_GATING *G, const ARUBA_GATING_IO *Io)
{
    if (!G->CgOn)
        return;
    GateMask(Io, SCLK_PWRMGT_CNTL, 0, ~DYN_GFX_CLK_OFF_EN);
    GateMask(Io, SCLK_PWRMGT_CNTL, GFX_CLK_FORCE_ON, ~GFX_CLK_FORCE_ON);
    GateMask(Io, SCLK_PWRMGT_CNTL, 0, ~GFX_CLK_FORCE_ON);
    (void)GateRead(Io, GB_ADDR_CONFIG);
    G->CgOn = 0;
}

/* trinity_disable_clock_power_gating and r600_rlc_stop, then every saved
 * register as it was, then one ring test. */
static int
GateUndo(ARUBA_GATING *G, const ARUBA_GATING_IO *Io, int Failed, const char *Why)
{
    if (!G->FailedStage)
        G->FailedStage = Failed;
    SmuAcquire(G, Io);
    GatePgOff(G, Io);
    GateCgOff(G, Io);
    if (G->RlcRunning)
    {
        GateWrite(Io, RLC_CNTL, 0);
        G->RlcRunning = 0;
    }
    GateRestore(G, Io, 0);
    SmuRelease(Io);
    G->RingDead = !Io->RingTest(Io->Context);
    return GateReport(G, Io, Why);
}

/* A CG or PG stage failed: switch off that one and keep the earlier
 * stages, unless CP0 still does not answer; then everything goes. */
static int
GateUndoStage(ARUBA_GATING *G, const ARUBA_GATING_IO *Io, int Stage, const char *Why)
{
    G->FailedStage = Stage;
    SmuAcquire(G, Io);
    if (Stage == ARUBA_GATING_STAGE_PG)
        GatePgOff(G, Io);
    else
        GateCgOff(G, Io);
    GateRestore(G, Io, Stage);
    SmuRelease(Io);
    if (!Io->RingTest(Io->Context))
        return GateUndo(G, Io, Stage, Why);
    return GateReport(G, Io, Why);
}

/* Rounds of: idle long enough for the SMU to gate the block, then a
 * fence on CP0, which only signals once the block runs again. */
static int
GateRounds(ARUBA_GATING *G, const ARUBA_GATING_IO *Io)
{
    ULONG i, Rounds = G->Rounds ? G->Rounds : ARUBA_GATING_ROUNDS;
    for (i = 0; i < Rounds; i++)
    {
        Io->Delay(Io->Context, G->Idle ? G->Idle : ARUBA_GATING_IDLE);
        if (!Io->RingTest(Io->Context))
            return 0;
        G->RingPassed++;
    }
    return 1;
}

/* evergreen_rlc_resume for CHIP_ARUBA */
static int
GateRlcResume(ARUBA_GATING *G, const ARUBA_GATING_IO *Io)
{
    ULONG i, Simds = GateMaxSimds(G->DeviceId), Active;
    ULONGLONG Cs = G->MemoryVa + FIELD_OFFSET(ARUBA_RLC_MEMORY, ClearState);

    GateWrite(Io, RLC_CNTL, 0); /* r600_rlc_stop */
    GateWrite(Io, RLC_HB_CNTL, 0);
    /* The load balancer, if every SIMD of the SE is there */
    Active = (GateRead(Io, CC_GC_SHADER_PIPE_CONFIG) & 0xffff0000u) >> 16;
    Active |= 0xffffffffu << Simds;
    for (Active = ~Active, i = 0; Active; Active &= Active - 1)
        i++;
    if (i == Simds)
    {
        GateWrite(Io, TN_RLC_LB_ALWAYS_ACTIVE_SIMD_MASK, 3u | (3u << 16)); /* one SE */
        GateWrite(Io, TN_RLC_LB_PARAMS, 0x00601004);
        GateWrite(Io, TN_RLC_LB_INIT_SIMD_MASK, 0xffffffff);
        GateWrite(Io, TN_RLC_LB_CNTR_INIT, 0x00000000);
        GateWrite(Io, TN_RLC_LB_CNTR_MAX, 0x00002000);
    }
    GateWrite(Io, TN_RLC_SAVE_AND_RESTORE_BASE, (ULONG)(G->MemoryVa >> 8));
    GateWrite(Io, TN_RLC_CLEAR_STATE_RESTORE_BASE, (ULONG)(Cs >> 8));
    GateWrite(Io, RLC_MC_CNTL, 0);
    GateWrite(Io, RLC_UCODE_CNTL, 0);
    for (i = 0; i < ARUBA_RLC_UCODE_DWORDS; i++)
    {
        GateWrite(Io, RLC_UCODE_ADDR, i);
        GateWrite(Io, RLC_UCODE_DATA, G->Ucode[i]);
    }
    GateWrite(Io, RLC_UCODE_ADDR, 0);
    /* evergreen_rlc_start for an IGP */
    GateWrite(Io, RLC_CNTL, RLC_ENABLE | GFX_POWER_GATING_ENABLE | GFX_POWER_GATING_SRC);
    G->RlcRunning = 1;
    if (!(GateRead(Io, RLC_CNTL) & RLC_ENABLE))
        return 0;
    /* r600_irq_init then forces the "all disabled" interrupt state, which
     * on Cayman and later still has CNTX_BUSY_INT_ENABLE and
     * CNTX_EMPTY_INT_ENABLE on ring 0 (evergreen_disable_interrupt_state,
     * and evergreen_irq_set sets them too). With the IH off nothing is
     * delivered; the CP's context busy/empty signal is what lets the RLC
     * wake a gated block. SRBM_GFX_CNTL already selects ring 0. */
    GateWrite(Io, CP_INT_CNTL, CNTX_BUSY_INT_ENABLE | CNTX_EMPTY_INT_ENABLE);
    return 1;
}

/* The RLC stage: what evergreen_rlc_resume and the interrupt setup of
 * r600_irq_init touch. */
static void
GateSaveRlc(ARUBA_GATING *G, const ARUBA_GATING_IO *Io)
{
    static const ULONG Mmio[] = {RLC_CNTL, RLC_HB_CNTL, TN_RLC_SAVE_AND_RESTORE_BASE,
                                 TN_RLC_LB_CNTR_MAX, TN_RLC_LB_CNTR_INIT,
                                 TN_RLC_CLEAR_STATE_RESTORE_BASE, RLC_UCODE_ADDR, RLC_MC_CNTL,
                                 RLC_UCODE_CNTL, TN_RLC_LB_INIT_SIMD_MASK,
                                 TN_RLC_LB_ALWAYS_ACTIVE_SIMD_MASK, TN_RLC_LB_PARAMS};
    ULONG i, Srbm;
    G->SavedCount = 0;
    GateSave(G, Io, ARUBA_GATING_STAGE_RLC, GATE_MMIO, SRBM_GFX_CNTL);
    Srbm = G->SavedValue[0];
    GateWrite(Io, SRBM_GFX_CNTL, Srbm & ~RINGID_MASK); /* RINGID(0), cayman_cp_int_cntl_setup */
    GateSave(G, Io, ARUBA_GATING_STAGE_RLC, GATE_MMIO, CP_INT_CNTL);
    for (i = 0; i < GATE_COUNT(Mmio); i++)
        GateSave(G, Io, ARUBA_GATING_STAGE_RLC, GATE_MMIO, Mmio[i]);
}

/* trinity_enable_clock_power_gating, its gfx CG part, under the SMU mutex
 * as trinity_dpm_late_enable takes it */
static const char *
GateCg(ARUBA_GATING *G, const ARUBA_GATING_IO *Io)
{
    ULONG p, u;

    if (!SmuAcquire(G, Io))
        return "SMU mutex not granted";
    GateSave(G, Io, ARUBA_GATING_STAGE_CG, GATE_MMIO, CG_GIT);
    GateSave(G, Io, ARUBA_GATING_STAGE_CG, GATE_MMIO, CG_GCOOR);
    GateSave(G, Io, ARUBA_GATING_STAGE_CG, GATE_MMIO, SCLK_PWRMGT_CNTL);
    /* sumo_gfx_clockgating_initialize: sumo_program_git, sumo_program_grsd */
    GateUandP(SUMO_GICST_DFLT, G->Xclk, 16, &p, &u);
    GateMask(Io, CG_GIT, p, ~CG_GICST_MASK);
    GateUandP(1, G->Xclk, 14, &p, &u);
    GateWrite(Io, CG_GCOOR, (256u * 25 / 100) | (p << 9) | (u << 23)); /* PHC, SDC, SU */
    /* trinity_gfx_clockgating_enable */
    GateMask(Io, SCLK_PWRMGT_CNTL, DYN_GFX_CLK_OFF_EN, ~DYN_GFX_CLK_OFF_EN);
    G->CgOn = 1;
    SmuRelease(Io);
    return NULL;
}

/* Its gfx PG part */
static const char *
GatePg(ARUBA_GATING *G, const ARUBA_GATING_IO *Io)
{
    ULONG p, u, Div, Value;

    if (!SmuAcquire(G, Io))
        return "SMU mutex not granted";
    GateSave(G, Io, ARUBA_GATING_STAGE_PG, GATE_SMC, GFX_POWER_GATING_CNTL);
    GateSave(G, Io, ARUBA_GATING_STAGE_PG, GATE_SMC, SMU_SCRATCH_A);
    GateSave(G, Io, ARUBA_GATING_STAGE_PG, GATE_MMIO, CG_PG_CTRL);
    GateSave(G, Io, ARUBA_GATING_STAGE_PG, GATE_MMIO, CG_GIT);
    GateSave(G, Io, ARUBA_GATING_STAGE_PG, GATE_MMIO, SCLK_PWRMGT_CNTL);
    /* trinity_gfx_powergating_initialize. Linux skips the rest of it if
     * the 250 MHz divider fails; here the stage fails. override_dynamic_mgpg
     * is false, so HW_REV does not matter. */
    if (!Io->EngineDivider(Io->Context, 25000, &Div) || Div > 0xff)
    {
        SmuRelease(Io);
        return "ComputeMemoryEnginePLL failed";
    }
    Value = SmcRead(Io, GFX_POWER_GATING_CNTL) & ~(SSSD_MASK | PDS_DIV_MASK);
    SmcWrite(Io, GFX_POWER_GATING_CNTL, Value | (1u << 8) | Div); /* SSSD(1), PDS_DIV */
    GateUandP(500, G->Xclk, 16, &p, &u);
    GateWrite(Io, CG_PG_CTRL, (p & 0xffff) | (u << 16)); /* SP, SU */
    GateMask(Io, CG_GIT, p << 16, ~CG_GIPOT_MASK);       /* CG_GIPOTS */
    /* trinity_gfx_powergating_enable */
    if (SmcRead(Io, CC_SMU_TST_EFUSE1_MISC) & RB_BACKEND_DISABLE_MASK)
        SmcWrite(Io, SMU_SCRATCH_A, SmcRead(Io, SMU_SCRATCH_A) | 0x01);
    GateMask(Io, SCLK_PWRMGT_CNTL, DYN_PWR_DOWN_EN, ~DYN_PWR_DOWN_EN);
    G->PgOn = 1;
    SmuRelease(Io);
    return NULL;
}

int
RadeonArubaGatingLoad(ARUBA_GATING *G, ARUBA_FIRMWARE_DIRECTORY Directory)
{
    const unsigned char *Bytes = (const unsigned char *)G->Ucode;
    ULONG i, Size = 0;
    int Found;

    G->Microcode = 0;
    Found = RadeonArubaReadFile(Directory, "ARUBA_rlc.bin", G->Ucode, sizeof(G->Ucode), &Size);
    if (!Found)
    {
        GatingLog("radeonfb: Aruba GFX gating off (ARUBA_rlc.bin not found in " ARUBA_FIRMWARE_FORMAT
                  "), clocks stay ungated\n", Directory);
        G->Reported = 1;
        return 0;
    }
    if (Found < 0 || Size != sizeof(G->Ucode))
    {
        GatingLog("radeonfb: Aruba GFX gating off (ARUBA_rlc.bin in " ARUBA_FIRMWARE_FORMAT
                  " unreadable or %lu bytes, expected %lu), clocks stay ungated\n",
                  Directory, (unsigned long)Size, (unsigned long)sizeof(G->Ucode));
        G->Reported = 1;
        return 0;
    }
    /* Big-endian dwords, no header (be32_to_cpup in evergreen_rlc_resume) */
    for (i = 0; i < ARUBA_RLC_UCODE_DWORDS; ++i, Bytes += 4)
        G->Ucode[i] = ((ULONG)Bytes[0] << 24) | ((ULONG)Bytes[1] << 16) |
                      ((ULONG)Bytes[2] << 8) | Bytes[3];
    G->Microcode = 1;
    return 1;
}

int
RadeonArubaGatingStart(ARUBA_GATING *G, const ARUBA_GATING_IO *Io)
{
    ULONG Sclk;
    const char *Why;

    G->RlcRunning = G->CgOn = G->PgOn = G->RingDead = 0;
    G->RingPassed = G->SavedCount = 0;
    G->Stage = G->FailedStage = 0;
    G->Failure = NULL;
    if (G->Reported)
        return 0;
    if (!G->WantCg && !G->WantPg)
        return GateReport(G, Io, "Parameters\\DisableGfxCg and DisableGfxPg set");
    if (!G->DpmOn)
        return GateReport(G, Io, "SCLK DPM not running");
    if (!G->RingUp)
        return GateReport(G, Io, "CP0 ring not running");
    if (!G->Microcode)
        return GateReport(G, Io, "no RLC microcode");
    if (!G->Memory || (G->MemoryVa & 0xff) || G->MemoryVa >= (1ull << 40) - sizeof(ARUBA_RLC_MEMORY))
        return GateReport(G, Io, "no RLC VRAM");
    if (!G->Xclk)
        return GateReport(G, Io, "no reference clock");
    if (GateRead(Io, RLC_CNTL) != 0)
        return GateReport(G, Io, "RLC already running");
    /* r600_irq_init disables the IH before the RLC; the miniport has no
     * interrupt handler, so the context interrupts must go nowhere */
    if ((GateRead(Io, IH_RB_CNTL) & IH_RB_ENABLE) || (GateRead(Io, IH_CNTL) & ENABLE_INTR))
        return GateReport(G, Io, "IH enabled");
    Sclk = GateRead(Io, SCLK_PWRMGT_CNTL);
    if (!(Sclk & DYNAMIC_PM_EN))
        return GateReport(G, Io, "SCLK DPM not running");
    if (Sclk & (DYN_PWR_DOWN_EN | DYN_GFX_CLK_OFF_EN))
        return GateReport(G, Io, "gating already on");
    if (!Io->RingTest(Io->Context))
        return GateReport(G, Io, "CP0 ring did not answer before gating");

    /* sumo_rlc_init, read back through the BAR */
    if (!GateSaveRestore(G->Memory->SaveRestore, 0) ||
        !GateClearState(G->Memory->ClearState, G->MemoryVa + FIELD_OFFSET(ARUBA_RLC_MEMORY, ClearState), 0) ||
        !GateSaveRestore(G->Memory->SaveRestore, 1) ||
        !GateClearState(G->Memory->ClearState, G->MemoryVa + FIELD_OFFSET(ARUBA_RLC_MEMORY, ClearState), 1))
        return GateReport(G, Io, "RLC buffers did not read back");

    /* Stage 1: the RLC. If CP0 stops answering here, everything goes. */
    GateSaveRlc(G, Io);
    /* The blocks went through the BAR: flush HDP before the RLC reads them,
     * as aruba_cp.c does for the ring. */
    GateWrite(Io, HDP_MEM_COHERENCY_FLUSH_CNTL, 1);
    (void)GateRead(Io, HDP_MEM_COHERENCY_FLUSH_CNTL);
    if (!GateRlcResume(G, Io))
        return GateUndo(G, Io, ARUBA_GATING_STAGE_RLC, "RLC did not start");
    if (!GateRounds(G, Io))
        return GateUndo(G, Io, ARUBA_GATING_STAGE_RLC, "CP0 ring did not answer with the RLC running");
    G->Stage = ARUBA_GATING_STAGE_RLC;

    /* Stage 2: clock gating. Stage 3: power gating. A failure switches off
     * that stage only. Linux initializes both before enabling either; the
     * initializations only set timers. */
    if (G->WantCg)
    {
        Why = GateCg(G, Io);
        if (!Why && !GateRounds(G, Io))
            Why = "CP0 ring did not answer after an idle with CG on";
        if (Why)
            return GateUndoStage(G, Io, ARUBA_GATING_STAGE_CG, Why);
        G->Stage = ARUBA_GATING_STAGE_CG;
    }
    if (G->WantPg)
    {
        Why = GatePg(G, Io);
        if (!Why && !GateRounds(G, Io))
            Why = "CP0 ring did not answer after an idle with PG on";
        if (Why)
            return GateUndoStage(G, Io, ARUBA_GATING_STAGE_PG, Why);
        G->Stage = ARUBA_GATING_STAGE_PG;
    }
    return GateReport(G, Io, NULL);
}
