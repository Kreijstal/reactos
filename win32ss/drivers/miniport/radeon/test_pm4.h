/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host model of the Cayman command processor graphics ring (CP0).
 * Independent of the emitter. Packet formats come from Linux radeon nid.h
 * and r600d.h, ni.c (cayman_ring_ib_execute, cayman_fence_ring_emit) and
 * r600.c (r600_ring_test, r600_ib_test). Opcodes the model does not know
 * stop the ring like a CP that wedges on them, unless a hook accepts them.
 */
#define PM4_GRBM_STATUS 0x8010u
#define PM4_GUI_ACTIVE (1u << 31)
#define PM4_SCRATCH_REG0 0x8500u
#define PM4_ME_CNTL 0x86d8u
#define PM4_ME_HALTS ((1u << 28) | (1u << 26)) /* CP_ME_HALT | CP_PFP_HALT */
#define PM4_RB0_RPTR 0x8700u
#define PM4_RB0_BASE 0xc100u
#define PM4_RB0_CNTL 0xc104u
#define PM4_RB0_RPTR_ADDR 0xc10cu
#define PM4_RB0_RPTR_ADDR_HI 0xc110u
#define PM4_RB0_WPTR 0xc114u
#define PM4_RB_NO_UPDATE (1u << 27)
#define PM4_RB_RPTR_WR_ENA (1u << 31)
#define PM4_CONFIG_START 0x8000u
#define PM4_CONFIG_END 0xac00u
#define PM4_CONTEXT_START 0x28000u
#define PM4_CONTEXT_END 0x29000u
#define PM4_PACKET2 0x80000000u
#define PM4_HDR(Op, Count) (0xc0000000u | (((Count) - 1u) << 16) | ((Op) << 8))

enum
{
    PM4_DROP = -1, /* from a hook: consume the packet without its effect */
    PM4_OK, PM4_TYPE, PM4_TRUNCATED, PM4_HEADER, PM4_LENGTH, PM4_RANGE,
    PM4_ADDRESS, PM4_NESTED, PM4_FORMAT, PM4_OPCODE
};

typedef struct PM4_CP PM4_CP;
/* Return PM4_OK to accept an opcode the model only frames, or a fault. A
 * hook also sees the generic opcodes first and may reject them, or drop
 * them. PM4_OPCODE leaves a generic opcode to the model. */
typedef int PM4_HOOK(PM4_CP *Cp, ULONG Op, const ULONG *P, ULONG N, int Ib);

struct PM4_CP
{
    ULONG *Regs;            /* MMIO file, byte offset / 4. SET_CONFIG_REG lands here. */
    ULONG *Mem;             /* GPU-visible window, the only memory the CP may touch */
    ULONGLONG Base;
    ULONG Bytes;
    PM4_HOOK *Hook;
    ULONG Context[(PM4_CONTEXT_END - PM4_CONTEXT_START) / 4];
    ULONG Fault, FaultAt;   /* first fault; the ring stays wedged on it */
    ULONG Mode;             /* last MODE_CONTROL */
    unsigned Packets, Ibs, Eops, MemWrites, Syncs, Draws;
};

static ULONG *
Pm4Map(PM4_CP *Cp, ULONGLONG Va, ULONGLONG Bytes)
{
    if (Va < Cp->Base || Bytes > Cp->Bytes || Va - Cp->Base > Cp->Bytes - Bytes)
        return NULL;
    return Cp->Mem + (Va - Cp->Base) / 4;
}

static int Pm4Run(PM4_CP *Cp, const ULONG *W, ULONG Count, int Ib, ULONG *Done);

static int
Pm4Packet(PM4_CP *Cp, ULONG Op, const ULONG *P, ULONG N, int Ib)
{
    ULONG i, *Dst;
    ULONGLONG Va;
    int Status = Cp->Hook ? Cp->Hook(Cp, Op, P, N, Ib) : PM4_OPCODE;
    if (Status == PM4_DROP)
        return PM4_OK; /* fault injection: a lost packet */
    switch (Op)
    {
    case 0x10: /* NOP */
        return Status == PM4_OPCODE ? PM4_OK : Status;
    case 0x18: /* MODE_CONTROL */
        if (N != 1)
            return PM4_LENGTH;
        Cp->Mode = P[0];
        return Status == PM4_OPCODE ? PM4_OK : Status;
    case 0x32: /* INDIRECT_BUFFER: addr[31:2], swap[1:0]; addr[39:32]; size | vmid << 24 */
    {
        ULONG Len = P[2] & 0xfffff, Ran;
        const ULONG *Body;
        if (N != 3)
            return PM4_LENGTH;
        if (Ib)
            return PM4_NESTED;
        if ((P[0] & 3) || (P[1] & ~0xffu) || (P[2] & ~0x0f0fffffu) || (P[2] >> 24) || !Len)
            return PM4_FORMAT;
        if (Status != PM4_OPCODE && Status != PM4_OK)
            return Status;
        Va = P[0] | ((ULONGLONG)P[1] << 32);
        Body = Pm4Map(Cp, Va, 4ull * Len);
        if (!Body)
            return PM4_ADDRESS;
        ++Cp->Ibs;
        return Pm4Run(Cp, Body, Len, 1, &Ran);
    }
    case 0x3d: /* MEM_WRITE: 64-bit data at a qword-aligned address */
        if (N != 4)
            return PM4_LENGTH;
        Va = P[0] | ((ULONGLONG)(P[1] & 0xff) << 32);
        if ((P[1] & ~0xffu) || (Va & 7))
            return PM4_FORMAT;
        if (Status != PM4_OPCODE && Status != PM4_OK)
            return Status;
        if (!(Dst = Pm4Map(Cp, Va, 8)))
            return PM4_ADDRESS;
        Dst[0] = P[2];
        Dst[1] = P[3];
        ++Cp->MemWrites;
        return PM4_OK;
    case 0x43: /* SURFACE_SYNC: CP_COHER_CNTL, size, base, poll interval */
        if (N != 4)
            return PM4_LENGTH;
        ++Cp->Syncs;
        return Status == PM4_OPCODE ? PM4_OK : Status;
    case 0x44: /* ME_INITIALIZE, ring only */
        if (N != 6)
            return PM4_LENGTH;
        if (Ib)
            return PM4_NESTED;
        return Status == PM4_OPCODE ? PM4_OK : Status;
    case 0x46: /* EVENT_WRITE without an address */
        if (N != 1)
            return Status;
        return Status == PM4_OPCODE ? PM4_OK : Status;
    case 0x47: /* EVENT_WRITE_EOP: event | index << 8; lo; hi | INT_SEL << 24 | DATA_SEL << 29; data */
    {
        ULONG Data = P[2] >> 29;
        if (N != 5)
            return PM4_LENGTH;
        Va = P[1] | ((ULONGLONG)(P[2] & 0xff) << 32);
        /* No interrupt handler is modeled, so INT_SEL must stay zero. */
        if ((P[0] & ~0xf3fu) || (P[2] & 0x1fffff00u) || (Va & 3) || Data < 1 || Data > 2 ||
            (Data == 2 && (Va & 7)))
            return PM4_FORMAT;
        if (Status != PM4_OPCODE && Status != PM4_OK)
            return Status;
        if (!(Dst = Pm4Map(Cp, Va, 4ull * Data)))
            return PM4_ADDRESS;
        Dst[0] = P[3];
        if (Data == 2)
            Dst[1] = P[4];
        ++Cp->Eops;
        return PM4_OK;
    }
    case 0x68: /* SET_CONFIG_REG */
    case 0x69: /* SET_CONTEXT_REG */
    {
        ULONG Start = Op == 0x68 ? PM4_CONFIG_START : PM4_CONTEXT_START;
        ULONG End = Op == 0x68 ? PM4_CONFIG_END : PM4_CONTEXT_END;
        ULONG Reg = Start + 4 * (P[0] & 0xffff);
        /* An empty set is legal: Mesa emits SPI_PS_INPUT_CNTL_0 with no
         * values when the pixel shader has no inputs (see the fixture). */
        if ((P[0] >> 16) || Reg + 4 * (N - 1) > End)
            return PM4_RANGE;
        if (Status != PM4_OPCODE && Status != PM4_OK)
            return Status;
        for (i = 1; i < N; ++i, Reg += 4)
        {
            if (Op == 0x68)
                Cp->Regs[Reg / 4] = P[i];
            else
                Cp->Context[(Reg - PM4_CONTEXT_START) / 4] = P[i];
        }
        return PM4_OK;
    }
    default:
        return Status;
    }
}

/* Execute Count dwords. Done receives the dwords before the faulting packet. */
static int
Pm4Run(PM4_CP *Cp, const ULONG *W, ULONG Count, int Ib, ULONG *Done)
{
    ULONG At = 0;
    int Status = PM4_OK;
    while (At < Count)
    {
        ULONG Header = W[At], N;
        if (Header == PM4_PACKET2)
        {
            ++At;
            continue;
        }
        if ((Header >> 30) != 3)
        {
            Status = PM4_TYPE;
            break;
        }
        /* Bit 0 is PREDICATE and bit 1 SHADER_TYPE (compute). Neither is used. */
        if (Header & 0xffu)
        {
            Status = PM4_HEADER;
            break;
        }
        N = ((Header >> 16) & 0x3fff) + 1;
        if (N > Count - At - 1)
        {
            Status = PM4_TRUNCATED;
            break;
        }
        ++Cp->Packets;
        Status = Pm4Packet(Cp, (Header >> 8) & 0xff, W + At + 1, N, Ib);
        if (Status)
            break;
        At += 1 + N;
    }
    *Done = At;
    return Status;
}

/* Consume the ring from RPTR to WPTR, as the CP would once unhalted. A fault
 * leaves RPTR at the faulting packet and GRBM_STATUS busy, like a wedged CP. */
static int
Pm4Ring(PM4_CP *Cp)
{
    ULONG *Rg = Cp->Regs, Size, Rptr, Wptr, Count, i, Done = 0;
    ULONG Words[1u << 14];
    const ULONG *Ring;
    int Status;
    if (Cp->Fault || (Rg[PM4_ME_CNTL / 4] & PM4_ME_HALTS))
        return Cp->Fault;
    if ((Rg[PM4_RB0_CNTL / 4] & 0x3f) > 12)
        return Cp->Fault = PM4_FORMAT;
    Size = 2u << (Rg[PM4_RB0_CNTL / 4] & 0x3f); /* RB_BUFSZ: log2 of qwords */
    Rptr = Rg[PM4_RB0_RPTR / 4];
    Wptr = Rg[PM4_RB0_WPTR / 4];
    if (Rptr == Wptr)
        return PM4_OK;
    Ring = Pm4Map(Cp, (ULONGLONG)Rg[PM4_RB0_BASE / 4] << 8, 4ull * Size);
    if (!Ring || Rptr >= Size || Wptr >= Size)
    {
        Cp->FaultAt = Rptr;
        return Cp->Fault = PM4_ADDRESS;
    }
    Count = (Wptr - Rptr) & (Size - 1);
    for (i = 0; i < Count; ++i)
        Words[i] = Ring[(Rptr + i) & (Size - 1)];
    Status = Pm4Run(Cp, Words, Count, 0, &Done);
    Rptr = (Rptr + Done) & (Size - 1);
    Rg[PM4_RB0_RPTR / 4] = Rptr;
    if (!(Rg[PM4_RB0_CNTL / 4] & PM4_RB_NO_UPDATE))
    {
        ULONG *Shadow = Pm4Map(Cp, Rg[PM4_RB0_RPTR_ADDR / 4] |
                                   ((ULONGLONG)(Rg[PM4_RB0_RPTR_ADDR_HI / 4] & 0xff) << 32), 4);
        if (!Shadow || (Rg[PM4_RB0_RPTR_ADDR / 4] & 3))
            Status = Status ? Status : PM4_ADDRESS;
        else
            *Shadow = Rptr;
    }
    if (Status)
    {
        Cp->Fault = Status;
        Cp->FaultAt = Rptr;
        Rg[PM4_GRBM_STATUS / 4] |= PM4_GUI_ACTIVE;
    }
    return Status;
}

/* Standalone checks of the model itself, before any emitter relies on it. */
static ULONG Pm4Regs[0x10000 / 4], Pm4Vram[0x4000 / 4];
#define PM4_VA 0x1234500000ull /* above 4 GiB */
#define PM4_IB (PM4_VA + 0x1000)
#define PM4_FENCE (PM4_VA + 0x2000)

static void
Pm4Reset(PM4_CP *Cp)
{
    memset(Cp, 0, sizeof(*Cp));
    memset(Pm4Regs, 0, sizeof(Pm4Regs));
    memset(Pm4Vram, 0, sizeof(Pm4Vram));
    Cp->Regs = Pm4Regs;
    Cp->Mem = Pm4Vram;
    Cp->Base = PM4_VA;
    Cp->Bytes = sizeof(Pm4Vram);
    Pm4Regs[PM4_RB0_BASE / 4] = (ULONG)(PM4_VA >> 8);
    Pm4Regs[PM4_RB0_CNTL / 4] = 9 | PM4_RB_NO_UPDATE; /* 1024 dwords */
    Pm4Regs[PM4_SCRATCH_REG0 / 4] = Pm4Regs[PM4_SCRATCH_REG0 / 4 + 1] = 0xcafedead;
}

/* The r600_ring_test / r600_ib_test / cayman_fence_ring_emit sequence. */
static ULONG
Pm4LinuxIbTest(ULONG *Ring, ULONG At)
{
    static const ULONG Ib[] = {
        PM4_HDR(0x68, 2), (PM4_SCRATCH_REG0 + 4 - PM4_CONFIG_START) / 4, 0xdeadbeef
    };
    const ULONG Sync = (1u << 31) | (1u << 20) | (1u << 23) | (1u << 27);
    const ULONG Words[] = {
        PM4_HDR(0x68, 2), (PM4_SCRATCH_REG0 - PM4_CONFIG_START) / 4, 0xdeadbeef,
        PM4_HDR(0x18, 1), 1,
        PM4_HDR(0x32, 3), (ULONG)PM4_IB, (ULONG)(PM4_IB >> 32), 3,
        PM4_HDR(0x43, 4), Sync, ~0u, 0, 10,
        PM4_HDR(0x43, 4), Sync, ~0u, 0, 10,
        PM4_HDR(0x47, 5), 0x514, (ULONG)PM4_FENCE, (ULONG)(PM4_FENCE >> 32) | (1u << 29),
        0x51, 0
    };
    ULONG i;
    memcpy(Pm4Vram + (PM4_IB - PM4_VA) / 4, Ib, sizeof(Ib));
    for (i = 0; i < sizeof(Words) / sizeof(Words[0]); ++i)
        Ring[(At + i) & 1023] = Words[i];
    return (At + i) & 1023;
}

/* The ring stopped at Rptr and the CP reports busy. */
static int
Pm4Wedged(ULONG Rptr)
{
    return Pm4Regs[PM4_RB0_RPTR / 4] == Rptr && (Pm4Regs[PM4_GRBM_STATUS / 4] & PM4_GUI_ACTIVE);
}

static int
Pm4DropIbWrites(PM4_CP *Cp, ULONG Op, const ULONG *P, ULONG N, int Ib)
{
    (void)Cp;
    (void)P;
    (void)N;
    return Ib && Op == 0x68 ? PM4_DROP : PM4_OPCODE;
}

static unsigned Pm4FixtureDraws[2], Pm4FixtureRelocs;
static int
Pm4FixtureHook(PM4_CP *Cp, ULONG Op, const ULONG *P, ULONG N, int Ib)
{
    (void)Ib;
    switch (Op)
    {
    case 0x10:
        /* Relocation mode: NOP(index * 4) after each packet with an address */
        if (N == 1 && P[0] % 4 == 0 && P[0] / 4 < 8)
            ++Pm4FixtureRelocs;
        return PM4_OK;
    case 0x2d: /* DRAW_INDEX_AUTO: count, VGT_DRAW_INITIATOR (auto index) */
        if (N != 2 || P[1] != 2 || Cp->Draws >= 2)
            return PM4_FORMAT;
        Pm4FixtureDraws[Cp->Draws++] = Cp->Regs[0x8958 / 4]; /* VGT_PRIMITIVE_TYPE */
        return P[0] == 3 ? PM4_OK : PM4_FORMAT;
    case 0x46: /* EVENT_WRITE */
        return N == 1 ? PM4_OK : PM4_LENGTH;
    case 0x28: case 0x2f: case 0x6c: case 0x6d: case 0x6f: /* framed only */
        return PM4_OK;
    default:
        return PM4_OPCODE;
    }
}

#include "mesa/aruba_clear_triangle.h"

static void
Pm4Tests(void)
{
    PM4_CP Cp;
    ULONG *Ring = Pm4Vram, End, i, Done;
    static const struct
    {
        ULONG Patch, Value;
        int Fault;
    } Bad[] = {
        {6, (ULONG)PM4_VA + 0x4000, PM4_ADDRESS},      /* IB past the window */
        {6, (ULONG)PM4_IB + 2, PM4_FORMAT},            /* byte-swap bits set */
        {8, 3 | (1u << 24), PM4_FORMAT},               /* VMID 1 */
        {8, 0, PM4_FORMAT},                            /* empty IB */
        {8, 0x1000, PM4_ADDRESS},                      /* IB longer than the window */
        {21, (ULONG)PM4_FENCE + 2, PM4_FORMAT},        /* unaligned fence */
        {22, (ULONG)(PM4_FENCE >> 32) | (1u << 29) | (2u << 24), PM4_FORMAT}, /* INT_SEL 2 */
        {22, 0x10 | (1u << 29), PM4_ADDRESS},          /* fence outside the window */
        {1, (PM4_CONFIG_END - PM4_CONFIG_START) / 4, PM4_RANGE},
        {0, 0x00000000u, PM4_TYPE},                    /* type-0 register write */
        {0, PM4_HDR(0x68, 2) | 1, PM4_HEADER},         /* predicated */
        {5, PM4_HDR(0x77, 3), PM4_OPCODE},             /* unknown opcode */
        {5, PM4_HDR(0x32, 2), PM4_LENGTH},
    };

    /* Halted: nothing runs. Then the Linux ring + IB test and EOP fence. */
    Pm4Reset(&Cp);
    End = Pm4LinuxIbTest(Ring, 0);
    Pm4Regs[PM4_RB0_WPTR / 4] = End;
    Pm4Regs[PM4_ME_CNTL / 4] = PM4_ME_HALTS;
    assert(!Pm4Ring(&Cp) && !Cp.Packets && !Pm4Regs[PM4_RB0_RPTR / 4]);
    Pm4Regs[PM4_ME_CNTL / 4] = 0;
    assert(!Pm4Ring(&Cp) && Pm4Regs[PM4_RB0_RPTR / 4] == End && Cp.Ibs == 1 && Cp.Eops == 1);
    assert(Pm4Regs[PM4_SCRATCH_REG0 / 4] == 0xdeadbeef && Pm4Regs[PM4_SCRATCH_REG0 / 4 + 1] == 0xdeadbeef);
    assert(Pm4Vram[(PM4_FENCE - PM4_VA) / 4] == 0x51 && Cp.Mode == 1 && Cp.Syncs == 2);
    assert(!(Pm4Regs[PM4_GRBM_STATUS / 4] & PM4_GUI_ACTIVE));

    /* A lost packet inside the IB: the ring still completes and fences. */
    Pm4Reset(&Cp);
    Cp.Hook = Pm4DropIbWrites;
    End = Pm4LinuxIbTest(Ring, 0);
    Pm4Regs[PM4_RB0_WPTR / 4] = End;
    assert(!Pm4Ring(&Cp) && Pm4Regs[PM4_RB0_RPTR / 4] == End && Cp.Eops == 1);
    assert(Pm4Regs[PM4_SCRATCH_REG0 / 4] == 0xdeadbeef && Pm4Regs[PM4_SCRATCH_REG0 / 4 + 1] == 0xcafedead);

    /* Wraparound, PACKET2 padding, the RPTR shadow and a 64-bit MEM_WRITE. */
    Pm4Reset(&Cp);
    Pm4Regs[PM4_RB0_CNTL / 4] = 9;
    Pm4Regs[PM4_RB0_RPTR_ADDR / 4] = (ULONG)PM4_VA + 0x3000;
    Pm4Regs[PM4_RB0_RPTR_ADDR_HI / 4] = (ULONG)(PM4_VA >> 32);
    Pm4Regs[PM4_RB0_RPTR / 4] = 1020;
    Ring[1020] = PM4_PACKET2;
    Ring[1021] = PM4_HDR(0x3d, 4);
    Ring[1022] = (ULONG)PM4_FENCE + 8;
    Ring[1023] = (ULONG)(PM4_FENCE >> 32);
    Ring[0] = 0x11111111;
    Ring[1] = 0x22222222;
    End = Pm4LinuxIbTest(Ring, 2);
    Pm4Regs[PM4_RB0_WPTR / 4] = End;
    assert(!Pm4Ring(&Cp) && Pm4Regs[PM4_RB0_RPTR / 4] == End && Cp.MemWrites == 1);
    assert(Pm4Vram[(PM4_FENCE - PM4_VA) / 4 + 2] == 0x11111111 &&
           Pm4Vram[(PM4_FENCE - PM4_VA) / 4 + 3] == 0x22222222);
    assert(Pm4Vram[0x3000 / 4] == End && Pm4Vram[(PM4_FENCE - PM4_VA) / 4] == 0x51);
    Ring[1022] += 4; /* MEM_WRITE needs qword alignment */
    Pm4Regs[PM4_RB0_RPTR / 4] = 1020;
    assert(Pm4Ring(&Cp) == PM4_FORMAT && Pm4Wedged(1021));

    /* Each malformed packet wedges the ring at that packet, with no side effect. */
    for (i = 0; i < sizeof(Bad) / sizeof(Bad[0]); ++i)
    {
        ULONG Start = Bad[i].Patch >= 19 ? 19 : Bad[i].Patch >= 5 ? 5 : 0;
        Pm4Reset(&Cp);
        End = Pm4LinuxIbTest(Ring, 0);
        Ring[Bad[i].Patch] = Bad[i].Value;
        Pm4Regs[PM4_RB0_WPTR / 4] = End;
        assert(Pm4Ring(&Cp) == Bad[i].Fault && Cp.Fault == (ULONG)Bad[i].Fault);
        assert(Pm4Wedged(Start) && !Cp.Eops);
        assert(Pm4Regs[PM4_SCRATCH_REG0 / 4 + 1] == 0xcafedead || Start == 19);
        assert(Pm4Ring(&Cp) == Bad[i].Fault && Pm4Regs[PM4_RB0_RPTR / 4] == Start);
    }
    /* A nested IB, and a packet that runs past WPTR. */
    Pm4Reset(&Cp);
    End = Pm4LinuxIbTest(Ring, 0);
    Ring[8] = 4;
    memcpy(Pm4Vram + (PM4_IB - PM4_VA) / 4, Ring + 5, 4 * sizeof(ULONG));
    Pm4Regs[PM4_RB0_WPTR / 4] = End;
    assert(Pm4Ring(&Cp) == PM4_NESTED && Pm4Wedged(5));
    Pm4Reset(&Cp);
    End = Pm4LinuxIbTest(Ring, 0);
    Pm4Regs[PM4_RB0_WPTR / 4] = End - 1;
    assert(Pm4Ring(&Cp) == PM4_TRUNCATED && Pm4Wedged(19) && !Cp.Eops);

    /* The Mesa capture must frame exactly under this decoder: 210 type-3
     * packets and two PACKET2 pads (the 8-dword fetch alignment), two draws,
     * the RECTLIST clear then the TRILIST triangle, and one relocation NOP
     * per address the kernel would patch. */
    Pm4Reset(&Cp);
    Cp.Hook = Pm4FixtureHook;
    Pm4FixtureRelocs = 0;
    assert(!Pm4Run(&Cp, ArubaMesaIb, sizeof(ArubaMesaIb) / 4, 1, &Done));
    assert(Done == sizeof(ArubaMesaIb) / 4 && Cp.Packets == 210 && Cp.Draws == 2);
    assert(Pm4FixtureDraws[0] == 0x11 && Pm4FixtureDraws[1] == 4 && Pm4FixtureRelocs == 16);
    assert(Cp.Context[(0x28c70 - PM4_CONTEXT_START) / 4] == 0x01280468); /* CB_COLOR0_INFO */
    assert(!Cp.Ibs && !Cp.Eops && Cp.Syncs == 2);
    puts("PASS PM4 model: ring, IB, scratch, EOP, MEM_WRITE, wrap, 16 wedges and the Mesa ARUBA clear + triangle");
}
