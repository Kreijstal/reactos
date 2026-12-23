/* SPDX-License-Identifier: MIT
 * Context images and ring commands; see idrm_lrc.h.
 * From Linux's i915, Copyright (c) 2014-2024 Intel Corporation: gt/intel_lrc.c,
 * gt/gen8_engine_cs.c, gt/intel_workarounds.c.
 */
#include "idrm_lrc.h"

#define BIT(n) (1u << (n))
#define MASKED_ENABLE(b) ((b) << 16 | (b))
#define MASKED_DISABLE(b) ((b) << 16)

#define MI(Opcode, Length) ((Opcode) << 23 | (Length))
#define MI_USER_INTERRUPT MI(0x02u, 0)
#define MI_ARB_CHECK MI(0x05u, 0)
#define MI_ARB_ON_OFF MI(0x08u, 0)
#define MI_BATCH_BUFFER_END MI(0x0au, 0)
#define MI_SEMAPHORE_WAIT_TOKEN MI(0x1cu, 3)
#define MI_LOAD_REGISTER_IMM(n) MI(0x22u, 2 * (n) - 1)
#define MI_STORE_REGISTER_MEM MI(0x24u, 2)
#define MI_FLUSH_DW MI(0x26u, 2)
#define MI_LOAD_REGISTER_MEM MI(0x29u, 2)
#define MI_LOAD_REGISTER_REG MI(0x2au, 1)
#define MI_BATCH_BUFFER_START_PPGTT (MI(0x31u, 1) | BIT(8))
#define MI_LRI_POSTED BIT(12)
#define MI_REMAP BIT(17)
#define MI_SOURCE_CS BIT(18)            /* registers relative to the engine */
#define MI_CS BIT(19)
#define MI_GLOBAL_GTT BIT(22)

#define FLUSH_USE_GTT BIT(2)            /* in the address */
#define FLUSH_STORE BIT(14)
#define FLUSH_CCS BIT(16)
#define FLUSH_TLB BIT(18)
#define FLUSH_STORE_INDEX BIT(21)

#define PIPE_CONTROL 0x7a000004u
#define PC0_HDC_FLUSH BIT(9)
#define PC_DEPTH_FLUSH BIT(0)
#define PC_STATE_INVALIDATE BIT(2)
#define PC_CONST_INVALIDATE BIT(3)
#define PC_VF_INVALIDATE BIT(4)
#define PC_DC_FLUSH BIT(5)
#define PC_FLUSH_ENABLE BIT(7)
#define PC_TEXTURE_INVALIDATE BIT(10)
#define PC_INSTRUCTION_INVALIDATE BIT(11)
#define PC_TARGET_FLUSH BIT(12)
#define PC_DEPTH_STALL BIT(13)
#define PC_WRITE BIT(14)
#define PC_TLB_INVALIDATE BIT(18)
#define PC_CS_STALL BIT(20)
#define PC_STORE_INDEX BIT(21)
#define PC_GLOBAL_GTT BIT(24)
#define PC_L3_FLUSH BIT(27)
#define PC_TILE_FLUSH BIT(28)
#define PC_COMMAND_INVALIDATE BIT(29)

#define SCRATCH_INDEX (0x34u * 4)       /* in the first page of the state */
#define L3SQCREG4 0xb118u
#define TIMESTAMP 0x23u                 /* value in the second page */

/* Registers of a context, as offsets from the engine's base */
#define NOP(x) (0x80 | (x))
#define LRI(count, flags) ((flags) << 6 | (count))
#define POSTED 1
#define REG(x) ((x) >> 2)
#define REG16(x) (((x) >> 9) | 0x80), (((x) >> 2) & 0x7f)
#define END 0

static const IDRM_U8 Gen8Copy[] =
{
    NOP(1),
    LRI(11, 0), REG16(0x244), REG(0x034), REG(0x030), REG(0x038), REG(0x03c), REG(0x168), REG(0x140),
    REG(0x110), REG(0x11c), REG(0x114), REG(0x118),
    NOP(9),
    LRI(9, 0), REG16(0x3a8), REG16(0x28c), REG16(0x288), REG16(0x284), REG16(0x280), REG16(0x27c),
    REG16(0x278), REG16(0x274), REG16(0x270),
    NOP(13),
    LRI(2, 0), REG16(0x200), REG(0x028),
    END
};

static const IDRM_U8 Gen12Copy[] =
{
    NOP(1),
    LRI(13, POSTED), REG16(0x244), REG(0x034), REG(0x030), REG(0x038), REG(0x03c), REG(0x168), REG(0x140),
    REG(0x110), REG(0x1c0), REG(0x1c4), REG(0x1c8), REG(0x180), REG16(0x2b4),
    NOP(5),
    LRI(9, POSTED), REG16(0x3a8), REG16(0x28c), REG16(0x288), REG16(0x284), REG16(0x280), REG16(0x27c),
    REG16(0x278), REG16(0x274), REG16(0x270),
    END
};

static const IDRM_U8 Gen8Render[] =
{
    NOP(1),
    LRI(14, POSTED), REG16(0x244), REG(0x034), REG(0x030), REG(0x038), REG(0x03c), REG(0x168), REG(0x140),
    REG(0x110), REG(0x11c), REG(0x114), REG(0x118), REG(0x1c0), REG(0x1c4), REG(0x1c8),
    NOP(3),
    LRI(9, POSTED), REG16(0x3a8), REG16(0x28c), REG16(0x288), REG16(0x284), REG16(0x280), REG16(0x27c),
    REG16(0x278), REG16(0x274), REG16(0x270),
    NOP(13),
    LRI(1, 0), REG(0x0c8),
    END
};

static const IDRM_U8 Gen12Render[] =
{
    NOP(1),
    LRI(13, POSTED), REG16(0x244), REG(0x034), REG(0x030), REG(0x038), REG(0x03c), REG(0x168), REG(0x140),
    REG(0x110), REG(0x1c0), REG(0x1c4), REG(0x1c8), REG(0x180), REG16(0x2b4),
    NOP(5),
    LRI(9, POSTED), REG16(0x3a8), REG16(0x28c), REG16(0x288), REG16(0x284), REG16(0x280), REG16(0x27c),
    REG16(0x278), REG16(0x274), REG16(0x270),
    LRI(3, POSTED), REG(0x1b0), REG16(0x5a8), REG16(0x5ac),
    NOP(6),
    LRI(1, 0), REG(0x0c8),
    NOP(3 + 9 + 1),
    LRI(51, POSTED), REG16(0x588), REG16(0x588), REG16(0x588), REG16(0x588), REG16(0x588), REG16(0x588),
    REG(0x028), REG(0x09c), REG(0x0c0), REG(0x178), REG(0x17c), REG16(0x358), REG(0x170), REG(0x150),
    REG(0x154), REG(0x158), REG16(0x41c), REG16(0x600), REG16(0x604), REG16(0x608), REG16(0x60c),
    REG16(0x610), REG16(0x614), REG16(0x618), REG16(0x61c), REG16(0x620), REG16(0x624), REG16(0x628),
    REG16(0x62c), REG16(0x630), REG16(0x634), REG16(0x638), REG16(0x63c), REG16(0x640), REG16(0x644),
    REG16(0x648), REG16(0x64c), REG16(0x650), REG16(0x654), REG16(0x658), REG16(0x65c), REG16(0x660),
    REG16(0x664), REG16(0x668), REG16(0x66c), REG16(0x670), REG16(0x674), REG16(0x678), REG16(0x67c),
    REG(0x068), REG(0x084),
    NOP(1),
    END
};

#undef NOP
#undef LRI
#undef REG
#undef REG16

static IDRM_U32
Base(const IDRM_LRC_ENGINE *E)
{
    return E->Copy ? IDRM_COPY_BASE : IDRM_RENDER_BASE;
}

/* Generation 12 has a page for the batch that runs while a context is loaded */
static IDRM_U32
SavedPages(const IDRM_LRC_ENGINE *E)
{
    return E->Copy ? 2 : E->Generation == 8 ? 20 : 14;
}

IDRM_U32
IdrmLrcPages(const IDRM_LRC_ENGINE *E)
{
    return SavedPages(E) + (E->Generation == 12);
}

static void
SetOffsets(const IDRM_LRC_ENGINE *E, IDRM_U32 *Regs, int First)
{
    const IDRM_U8 *Data = E->Generation == 8 ? (E->Copy ? Gen8Copy : Gen8Render) :
                                               (E->Copy ? Gen12Copy : Gen12Render);

    while (*Data)
    {
        IDRM_U32 Count, Offset;

        if (*Data & 0x80)
        {
            Regs += *Data++ & 0x7f;
            continue;
        }
        Count = *Data & 0x3f;
        *Regs++ = MI_LOAD_REGISTER_IMM(Count) | (*Data++ >> 6 ? MI_LRI_POSTED : 0) |
                  (E->Generation == 12 ? MI_CS : 0);
        for (; Count; --Count, Regs += 2)
        {
            Offset = 0;
            do
                Offset = Offset << 7 | (*Data & 0x7f);
            while (*Data++ & 0x80);
            Regs[0] = Base(E) + (Offset << 2);
        }
    }
    if (First)
        *Regs = MI_BATCH_BUFFER_END | (E->Generation == 12);
}

static IDRM_U32 *
PipeControl(IDRM_U32 *Out, IDRM_U32 Flags0, IDRM_U32 Flags1, IDRM_U32 Address, IDRM_U32 Value)
{
    Out[0] = PIPE_CONTROL | Flags0;
    Out[1] = Flags1;
    Out[2] = Address;
    Out[3] = 0;
    Out[4] = Value;
    Out[5] = 0;
    return Out + 6;
}

static IDRM_U32 *
FlushDw(IDRM_U32 *Out, IDRM_U32 Flags, IDRM_U32 Address, IDRM_U32 Value)
{
    Out[0] = MI_FLUSH_DW | FLUSH_STORE | Flags;
    Out[1] = Address;
    Out[2] = 0;
    Out[3] = Value;
    return Out + 4;
}

/* Forgets the cached table of compression data, and waits for that */
static IDRM_U32 *
InvalidateAux(const IDRM_LRC_ENGINE *E, IDRM_U32 *Out)
{
    const IDRM_U32 Register = E->Copy ? 0x4248 : 0x4208;

    *Out++ = MI_LOAD_REGISTER_IMM(1) | MI_REMAP;
    *Out++ = Register;
    *Out++ = 1;
    /* Until the register is 0 */
    *Out++ = MI_SEMAPHORE_WAIT_TOKEN | 1 << 16 | 1 << 15 | 4 << 12;
    *Out++ = 0;
    *Out++ = Register;
    *Out++ = 0;
    *Out++ = 0;
    return Out;
}

static IDRM_U32 *
LoadScratch(IDRM_U32 *Out, IDRM_U32 StateGgtt, IDRM_U32 Index)
{
    *Out++ = MI_LOAD_REGISTER_MEM | MI_GLOBAL_GTT | MI_CS;
    *Out++ = 0x600;                     /* general purpose register 0 */
    *Out++ = StateGgtt + 4096 + Index * 4;
    *Out++ = 0;
    return Out;
}

static IDRM_U32 *
CopyScratch(IDRM_U32 *Out, IDRM_U32 Register)
{
    *Out++ = MI_LOAD_REGISTER_REG | MI_SOURCE_CS | MI_CS;
    *Out++ = 0x600;
    *Out++ = Register;
    return Out;
}

/* The engine loads some registers wrongly; this does it again */
static IDRM_U32
Indirect12(const IDRM_LRC_ENGINE *E, IDRM_U32 *Batch, IDRM_U32 StateGgtt)
{
    IDRM_U32 *Out = LoadScratch(Batch, StateGgtt, TIMESTAMP);

    Out = CopyScratch(Out, 0x3a8);
    Out = CopyScratch(Out, 0x3a8);
    if (!E->Copy)
    {
        Out = LoadScratch(Out, StateGgtt, 0xb7);
        Out = CopyScratch(Out, 0x84);
    }
    Out = LoadScratch(Out, StateGgtt, 0x75);
    Out = InvalidateAux(E, Out);
    if (!E->Copy)
    {
        *Out++ = MI_LOAD_REGISTER_IMM(1);
        *Out++ = 0x20d8;                /* CS_DEBUG_MODE2: drop cached state */
        *Out++ = MASKED_ENABLE(BIT(6));
    }
    while ((Out - Batch) & 15)
        *Out++ = 0;
    return (IDRM_U32)(Out - Batch) * 4;
}

IDRM_U32
IdrmLrcIndirect8(const IDRM_LRC_ENGINE *E, IDRM_U32 *Batch)
{
    IDRM_U32 *Out = Batch;

    *Out++ = MI_ARB_ON_OFF;
    *Out++ = MI_STORE_REGISTER_MEM | MI_GLOBAL_GTT;
    *Out++ = L3SQCREG4;
    *Out++ = E->Scratch;
    *Out++ = 0;
    *Out++ = MI_LOAD_REGISTER_IMM(1);
    *Out++ = L3SQCREG4;
    *Out++ = 0x40400000 | 1 << 21;      /* flush coherent lines */
    Out = PipeControl(Out, 0, PC_CS_STALL | PC_DC_FLUSH, 0, 0);
    *Out++ = MI_LOAD_REGISTER_MEM | MI_GLOBAL_GTT;
    *Out++ = L3SQCREG4;
    *Out++ = E->Scratch;
    *Out++ = 0;
    /* Clears the shared local memory */
    Out = PipeControl(Out, 0, PC_L3_FLUSH | PC_STORE_INDEX | PC_CS_STALL | PC_WRITE, SCRATCH_INDEX, 0);
    *Out++ = MI_ARB_ON_OFF | 1;
    while ((Out - Batch) & 15)
        *Out++ = 0;
    return (IDRM_U32)(Out - Batch) * 4;
}

void
IdrmLrcBuild(const IDRM_LRC_ENGINE *E, IDRM_U32 *State, IDRM_U32 StateGgtt, IDRM_U32 RingGgtt,
             IDRM_U32 RingBytes, IDRM_U64 Root, int First, IDRM_U32 Indirect, IDRM_U32 IndirectBytes)
{
    const IDRM_U32 BatchOffset = SavedPages(E) * IDRM_LRC_PAGE;
    IDRM_U32 *Regs = State + IDRM_LRC_PAGE, i;

    for (i = 0; i < IDRM_LRC_PAGE; ++i)
    {
        State[i] = 0;
        if (First)
            Regs[i] = 0;
        if (E->Generation == 12)
            State[BatchOffset + i] = 0;
    }
    SetOffsets(E, Regs, First);

    /* CONTEXT_CONTROL: no synchronous switches */
    Regs[3] = MASKED_ENABLE(BIT(3)) | MASKED_DISABLE(BIT(0)) | (First ? BIT(0) : 0);
    if (E->Generation == 8)
        Regs[3] |= MASKED_DISABLE(BIT(2) | BIT(1));
    Regs[TIMESTAMP] = 0;
    Regs[IDRM_LRC_HEAD] = 0;
    Regs[IDRM_LRC_TAIL] = 0;
    Regs[9] = RingGgtt;
    Regs[11] = (RingBytes - 4096) | 1;
    Regs[0x31] = (IDRM_U32)(Root >> 32);
    Regs[0x33] = (IDRM_U32)Root;
    if (E->Generation == 12)
    {
        Regs[0x71] = 0;                 /* BB_OFFSET */
        Regs[0x61] = (Regs[0x61] & ~BIT(8)) | BIT(8) << 16; /* MI_MODE: not stopped */
        IndirectBytes = Indirect12(E, State + BatchOffset, StateGgtt);
        Regs[0x15] = (StateGgtt + BatchOffset * 4) | IndirectBytes / 64;
        Regs[0x17] = 0xd << 6;
    }
    else if (!E->Copy)
    {
        Regs[0xc5] = 0;
        Regs[0x59] = (Regs[0x59] & ~BIT(8)) | BIT(8) << 16;
        Regs[0x43] = 0;                 /* the power state of the slices: all on */
        if (IndirectBytes)
        {
            Regs[0x1b] = Indirect | IndirectBytes / 64;
            Regs[0x1d] = 0x17 << 6;
        }
    }
}

IDRM_U32
IdrmLrcContextWa(const IDRM_LRC_ENGINE *E, IDRM_U32 *Out)
{
    static const IDRM_U32 Render8[][2] =
    {
        {0x20c0, MASKED_ENABLE(BIT(7))},            /* INSTPM: in order */
        {0x209c, MASKED_ENABLE(BIT(14))},           /* MI_MODE: async flip performance */
        {0x7000, MASKED_DISABLE(BIT(2))},           /* CACHE_MODE_0: HiZ raw stall */
        {0x7004, MASKED_ENABLE(BIT(6))},            /* CACHE_MODE_1: 4x4 STC */
        {0x7008, (BIT(9) | BIT(7)) << 16 | BIT(9)}, /* GT_MODE: 16x4 hashing */
        {0x7300, 0},                                /* HDC_CHICKEN0, below */
        {0xe184, MASKED_ENABLE(BIT(1))},            /* sampler power bypass */
        {0xe4f0, MASKED_ENABLE(BIT(8) | BIT(5))},   /* ROW_CHICKEN */
        {0xe4f4, MASKED_ENABLE(BIT(0))},            /* ROW_CHICKEN2: DOP clock gating */
    };
    static const IDRM_U32 Render12[][2] =
    {
        {0x2580, (BIT(2) | BIT(1)) << 16 | BIT(1)}, /* preempt between thread groups */
        {0x6604, 224u << 24 | 4u << 16},            /* FF_MODE2: timers */
        {0x7018, MASKED_ENABLE(BIT(13))},           /* HIZ_CHICKEN */
        {0x7300, MASKED_ENABLE(BIT(6))},            /* COMMON_SLICE_CHICKEN4 */
        {0x7304, MASKED_ENABLE(BIT(9))},            /* COMMON_SLICE_CHICKEN3 */
    };
    static const IDRM_U32 Copy12[][2] =
    {
        {0x22204, 0x606},                           /* BLIT_CCTL: uncached, entry 3 */
    };
    const IDRM_U32 (*List)[2] = E->Copy ? Copy12 : E->Generation == 8 ? Render8 : Render12;
    IDRM_U32 Count = E->Copy ? 1 : E->Generation == 8 ? 9 : 5, i;

    if (E->Copy && E->Generation == 8)
        return 0;
    *Out++ = MI_LOAD_REGISTER_IMM(Count);
    for (i = 0; i < Count; ++i)
    {
        *Out++ = List[i][0];
        *Out++ = List[i][1] ? List[i][1] :
                 MASKED_ENABLE(BIT(11) | BIT(5) | BIT(4) | (E->Gt3 ? BIT(14) : 0));
    }
    *Out = 0;
    return 2 + 2 * Count;
}

IDRM_U32
IdrmLrcRequest(const IDRM_LRC_ENGINE *E, IDRM_U32 *Out, IDRM_U64 Batch, IDRM_U32 Sequence, IDRM_U32 *Tail)
{
    const IDRM_U32 Invalidate = PC_CS_STALL | PC_TLB_INVALIDATE | PC_INSTRUCTION_INVALIDATE |
                                PC_TEXTURE_INVALIDATE | PC_VF_INVALIDATE | PC_CONST_INVALIDATE |
                                PC_STATE_INVALIDATE | PC_WRITE | PC_STORE_INDEX;
    IDRM_U32 *Start = Out;

    /* What the last request left, and what changed in memory */
    if (E->Generation == 8)
    {
        Out = E->Copy ? FlushDw(Out, FLUSH_STORE_INDEX | FLUSH_TLB, SCRATCH_INDEX, 0) :
                        PipeControl(Out, 0, Invalidate, SCRATCH_INDEX, 0);
    }
    else
    {
        if (!E->Copy)
            Out = PipeControl(Out, PC0_HDC_FLUSH, PC_TILE_FLUSH | PC_TARGET_FLUSH | PC_DEPTH_FLUSH |
                              PC_DEPTH_STALL | PC_DC_FLUSH | PC_FLUSH_ENABLE | PC_STORE_INDEX | PC_WRITE |
                              PC_CS_STALL, SCRATCH_INDEX, 0);
        /* The parser must not read ahead with old translations */
        *Out++ = MI_ARB_CHECK | 1 << 8 | 1;
        Out = E->Copy ? FlushDw(Out, FLUSH_STORE_INDEX | FLUSH_TLB | FLUSH_CCS, SCRATCH_INDEX, 0) :
                        PipeControl(Out, 0, Invalidate | PC_COMMAND_INVALIDATE, SCRATCH_INDEX, 0);
        Out = InvalidateAux(E, Out);
        *Out++ = MI_ARB_CHECK | 1 << 8;
    }

    if (Batch)
    {
        /* Generation 8 cannot be interrupted within a batch */
        *Out++ = MI_ARB_ON_OFF | (E->Generation == 12);
        *Out++ = MI_BATCH_BUFFER_START_PPGTT;
        *Out++ = (IDRM_U32)Batch;
        *Out++ = (IDRM_U32)(Batch >> 32);
        if (E->Generation == 12)
        {
            *Out++ = MI_ARB_ON_OFF;
            *Out++ = 0;
        }
    }

    if (E->Copy)
    {
        /* The write of a flush does not wait for that flush itself */
        if (E->Generation == 12)
        {
            Out = FlushDw(Out, 0, 0, 0);
            Out[-4] &= ~FLUSH_STORE;
        }
        Out = FlushDw(Out, 0, E->Fence | FLUSH_USE_GTT, Sequence);
    }
    else
    {
        Out = PipeControl(Out, E->Generation == 8 ? 0 : PC0_HDC_FLUSH,
                          PC_CS_STALL | PC_TLB_INVALIDATE | PC_TARGET_FLUSH | PC_DEPTH_FLUSH | PC_DC_FLUSH |
                          (E->Generation == 8 ? 0 : PC_TILE_FLUSH | PC_FLUSH_ENABLE | PC_L3_FLUSH | PC_DEPTH_STALL),
                          0, 0);
        Out = PipeControl(Out, 0, PC_FLUSH_ENABLE | PC_CS_STALL | PC_GLOBAL_GTT | PC_WRITE, E->Fence, Sequence);
    }
    *Out++ = MI_USER_INTERRUPT;
    *Out++ = MI_ARB_ON_OFF | 1;
    *Tail = (IDRM_U32)(Out - Start);
    *Out++ = MI_ARB_CHECK;
    *Out++ = 0;
    return (IDRM_U32)(Out - Start);
}

IDRM_U32
IdrmLrcDescriptor(const IDRM_LRC_ENGINE *E, IDRM_U32 StateGgtt)
{
    /* Valid, 48-bit addresses, privileged; coherent with the shared cache */
    return StateGgtt | 1 << 8 | (E->Generation == 8 ? 1 << 5 : 0) | 3 << 3 | 1;
}
