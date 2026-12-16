/* SPDX-License-Identifier: GPL-2.0-or-later
 * Included by test_aruba.c. The CP microcode is loaded at run time, as the
 * miniport does, from a scratch directory this test fills from the host's
 * linux-firmware (zstd or plain); nothing is built in or committed.
 * Decode the VRAM layout, PM4 and fence independently of the emitter. The
 * ring runs on the CP model in test_pm4.h; the hook below checks what the
 * probe must emit. This models rasterization, not execution of VLIW4 code.
 */
#define C_ASSERT(X) _Static_assert((X), #X)
#define GfxRead(P) (*(P))
#define GfxWrite(P,V) ModelWrite(P,V)
#define GfxBarrier() ModelBarrier()
#define GfxDelay(Us) ModelDelay(Us)
#define GfxLog(...) ModelLog(__VA_ARGS__)
static void ModelWrite(volatile ULONG *, ULONG);
static void ModelDelay(ULONG);
static void ModelBarrier(void);
static void ModelLog(const char *Format, ...);
#include "aruba_gfx.c"

static ARUBA_GFX_MEMORY Gpu;
static ARUBA_GFX Test;
static PM4_CP Cp;
static unsigned CpWrites, Submitted, FlushedCp, Drew, ResetCp, Time, Pfp, Me, Frozen;
static ULONG PfpHash, MeHash, Clock[2], Mask, Sync, IbSeen, IbSyncs, StateSeen;
static ULONG WantPfpHash, WantMeHash;
static ARUBA_GFX Loaded;
static char Log[4096];
static int Fault;
enum
{
    Good, IgnoreHalt, IgnoreBase, IgnoreAddress, IgnoreReset, EarlyTakeover, LostWord,
    LostIbWord, StaleFence, StallInit, StallIb, IbSkipped, RingScratchLost, IbFenceLost,
    StallDraw, NoEop, BadRead, BackgroundOnly, Rectangle, CorruptPixel, Guard, Takeover, Busy,
    StaleRings,
    /* Readback diagnostics, run outside the main fault loop */
    HdpStale, Stripes, Stray, TiledOrder, LateWrite, LinearShuffle,
    LateHalt /* someone halts the CP while the readback waits */
};

#define GPU_START (FB_BASE + RING_OFFSET - 0x1d000)
#define IB_VA (GPU_START + 0xdc00)
#define IB_FENCE_VA (GPU_START + 0xc500)
#define IB_END 48u /* ME_INITIALIZE pads to 16 dwords, the IB stage to 32 more */
#define SCRATCH0 0x8500
#define SCRATCH1 0x8504
/* Ring registers as the ASUS showed them on boot 34: CP halted, GRBM idle,
 * RLC off, yet every RB base nonzero (RB0 base fedcbaef). Base, control,
 * read and write pointer and the read pointer address, low and high. */
static const ULONG RingRegs[3][6] = {
    {0xc100, 0xc104, 0x8700, 0xc114, 0xc10c, 0xc110},
    {0xc180, 0xc184, 0x86fc, 0xc190, 0xc188, 0xc18c},
    {0xc194, 0xc198, 0x86f8, 0xc1a4, 0xc19c, 0xc1a0}
};
static int StalePreload;
/* Tiled pixels the host path has not seen yet, until the readback flush */
static ULONG Hidden[64 * 64];
static int LatePending;
static ULONG DropRestore;
static ULONG Stale(unsigned Ring, unsigned Field)
{
    static const ULONG Value[6] = {0xfedcbaef, 0x08120b11, 0x00000bad, 0x00000e57, 0xdead1230, 0x5a};
    return Value[Field] ^ Ring * 0x10;
}
static int StaleWrite(ULONG r, ULONG Value)
{
    unsigned i, j;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 6; ++j)
            if (RingRegs[i][j] == r)
                return (Fault == StaleRings || StalePreload) && Value == Stale(i, j) &&
                       R(0x86d8) == 0x14000000;
    return 0;
}
/* Another agent touching one ring register while GfxBuild fills VRAM. */
static ULONG ChangeDuringBuild;
static void ModelBarrier(void)
{
    DmaBarrier();
    if (ChangeDuringBuild && !CpWrites)
    {
        R(ChangeDuringBuild) ^= 0x100;
        ChangeDuringBuild = 0;
    }
}

static ULONG Hash(const volatile ULONG *Word, unsigned Size)
{
    ULONG h = 2166136261u;
    while (Size--)
        h = (h ^ *Word++) * 16777619u;
    return h;
}

/* Keep the format strings only: the driver formats ULONG with %lu for the
 * Windows LLP64 ABI, which is not the host's. */
static void ModelLog(const char *Format, ...)
{
    size_t Used = strlen(Log);
    snprintf(Log + Used, sizeof(Log) - Used, "%s", Format);
}

static void ModelWrite(volatile ULONG *P, ULONG Value)
{
    ULONG r = (ULONG)(P - Regs) * 4;
    int Restoring;
    ++CpWrites;
    assert((r >= 0x8000 && r < 0xc200) || r == 0x3f90 || r == 0x3f94 ||
           r == 0x3fc4 || r == 0x5480 || r == 0x8f8 || r == 0x8fc || r == 0x2f4c);
    if (r == 0x86d8 && Value && Fault == IgnoreHalt)
        return;
    if (r == 0x8f8)
    {
        assert(Value < 2);
        R(0x8fc) = Clock[Value];
    }
    if (r == 0x8fc)
        Clock[R(0x8f8)] = Value;
    if (r == 0xc154 || r == 0xc160)
    {
        assert(R(0x86d8) == 0x14000000 && !ResetCp && !Submitted);
        if (r == 0xc154)
        {
            assert(!Me && Pfp++ < 2176);
            PfpHash = (PfpHash ^ Value) * 16777619u;
        }
        else
        {
            assert(Pfp == 2176 && Me++ < 2176);
            MeHash = (MeHash ^ Value) * 16777619u;
        }
    }
    if (r == 0x8020 && Value)
    {
        assert(Value == 0x4721 && Pfp == 2176 && Me == 2176);
        assert(PfpHash == WantPfpHash && MeHash == WantMeHash);
        if (Fault == IgnoreReset)
            return;
        R(0xc1fc) = 0;
        R(0x85bc) = R(0x85c8) = R(0x8704) = 1234;
        ++ResetCp;
    }
    if (r == 0xc100 && Fault == IgnoreBase)
        return;
    /* A read pointer only takes a write while RB_RPTR_WR_ENA is set. */
    if (r == 0x8700 || r == 0x86fc || r == 0x86f8)
        assert(R(r == 0x8700 ? 0xc104 : r == 0x86fc ? 0xc184 : 0xc198) & (1u << 31));
    if (r == 0xc100 && Value && Fault == EarlyTakeover)
        Value = 0x71717;
    if (r == 0xc110 && Fault == IgnoreAddress)
        return;
    if (r == 0x5480 && Submitted)
    {
        /* The readback flush, once, after both draws and the fence. The
         * miniport set HDP_FLUSH_INVALIDATE_CACHE and nobody cleared it. */
        unsigned i;
        assert(Value == 1 && Submitted == 3 && Drew == 2 && FlushedCp == 1 && (R(0x2f4c) & 1));
        assert(Gpu.Writeback[256] == 0x41525542);
        for (i = 0; i < 64 * 64; ++i)
            if (Hidden[i])
                Gpu.Tiled[i] = Hidden[i];
        ++FlushedCp;
        LatePending = Fault == LateWrite;
    }
    else if (r == 0x5480)
    {
        assert(Value == 1 && !Submitted && !FlushedCp);
        if (Fault == LostWord)
            Gpu.Ring[0][120] ^= 0x1000;
        if (Fault == LostIbWord)
            Gpu.Ib[2] ^= 1;
        if (Fault == StaleFence)
            Gpu.Writeback[256] = 0x41525542;
        ++FlushedCp;
    }
    /* Cleanup puts back what preflight found, with the CP halted. */
    Restoring = StaleWrite(r, Value);
    if (Restoring)
    {
        assert(Pfp == 2176 && Me == 2176);
        if (r == DropRestore)
            return;
    }
    if (r == 0xc114 && Value && !Restoring)
    {
        assert(ResetCp == 1 && FlushedCp && Submitted < 3);
        assert(R(0xc1fc) == 1u << 27 && !R(0x85bc) && !R(0x85c8) && !R(0x8704));
        assert(Value < 4096 && !(Value & 15));
        assert(R(0xc100) == GPU_START >> 8 && R(0xc104) == 0x90b);
        assert(R(0xc180) == (GPU_START + 0x4000) >> 8 && R(0xc184) == 0x90b);
        assert(R(0xc194) == (GPU_START + 0x8000) >> 8 && R(0xc198) == 0x90b);
        assert(R(0xc10c) == (ULONG)(GPU_START + 0xc000) && R(0xc110) == 0x12);
        assert(R(0xc188) == (ULONG)(GPU_START + 0xc100) && R(0xc18c) == 0x12);
        assert(R(0xc19c) == (ULONG)(GPU_START + 0xc200) && R(0xc1a0) == 0x12);
        assert(R(0x98f8) == 0x12010001 && R(0x98fc) == 0x10);
        assert(!R(0xc124) && !R(0x8540));
        /* r600_ring_test and r600_ib_test preset their scratch registers. */
        assert(Submitted == 2 || (R(SCRATCH0) == 0xcafedead && R(SCRATCH1) == 0xcafedead));
        if (Submitted == 0)
            assert(Value == 16 && R(0x86d8) == 0x14000000);
        else if (Submitted == 1)
            assert(Value == IB_END && R(0x8700) == 16 && !R(0x86d8) && !Gpu.Writeback[320]);
        else
            assert(Value > IB_END && R(0x8700) == IB_END && !R(0x86d8) && IbSeen == 3);
        ++Submitted;
    }
    if ((r == 0xc190 || r == 0xc1a4) && !Restoring)
        assert(!Value);
    *P = Value;
    /* Writing any RB base internally resets all three rings (ni.c). */
    if (r == 0xc100 || r == 0xc180 || r == 0xc194)
        R(0x8700) = R(0x86fc) = R(0x86f8) = R(0xc114) = R(0xc190) = R(0xc1a4) = 0;
}

/* ARRAY_1D_TILED_THIN1 at 32 bpp and a 64 pixel pitch: 256-byte 8 x 8 micro
 * tiles in row order, pixels within a tile in AMD's displayable order
 * x0 x1 y0 x2 y1 y2 (or depth order x0 y0 x1 y1 x2 y2 for TiledOrder). */
static unsigned TiledOffset(unsigned x, unsigned y)
{
    static const unsigned Display[6][2] = {{0, 0}, {0, 1}, {1, 0}, {0, 2}, {1, 1}, {1, 2}};
    static const unsigned Depth[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}, {0, 2}, {1, 2}};
    const unsigned (*Order)[2] = Fault == TiledOrder ? Depth : Display;
    unsigned b, Pixel = 0;
    for (b = 0; b < 6; ++b)
        Pixel |= (((Order[b][0] ? y : x) >> Order[b][1]) & 1) << b;
    return ((y / 8) * 8 + x / 8) * 64 + Pixel;
}

/* Decode screen-space XY and use edge functions at pixel centers. The
 * target and its array mode come from the CB0 context the CP holds. */
static void Rasterize(void)
{
    const ULONG Page = (ULONG)(GPU_START >> 8);
    ULONG Base = Cp.Context[0x318], Info = Cp.Context[0x31c], Attrib = Cp.Context[0x31d];
    int Tiled = Base == Page + 0x180;
    /* Aruba needs NON_DISP_TILING_ORDER on a linear aligned CB. LinearShuffle
     * is the hardware ignoring it. */
    int Shuffle = !Tiled && (!(Attrib & 0x10) || Fault == LinearShuffle);
    ULONG *Target = Tiled ? Gpu.Tiled : Gpu.Color;
    float v[12];
    unsigned x, y;
    assert(Base == (Drew ? Page + 0x180 : Page + 0x130));
    assert(Info == (Tiled ? 0x1000268u : 0x1000168u) && !(Attrib & ~0x10u) && !(Tiled && Attrib));
    assert(Hash(Gpu.Vs, 16) == 0xeb305cea && Hash(Gpu.Ps, 20) == 0x86f3aea1);
    memcpy(v, Gpu.Vertices, sizeof(v));
    assert(v[0] == 8 && v[1] == 8 && v[4] == 8 && v[5] == 56 && v[8] == 56 && v[9] == 8);
    for (x = 0; x < 64 * 64; ++x)
        assert(Target[x] == 0x5a193c72 && Gpu.Texture[x] == 0xff00ff00);
    for (y = 0; y < 64; ++y)
        for (x = 0; x < 64; ++x)
        {
            unsigned i, j, At = Tiled ? TiledOffset(x, y) : 64 * y + x;
            for (i = 0; i < 12; i += 4)
            {
                j = (i + 4) % 12;
                if ((v[j] - v[i]) * (y + 0.5f - v[i + 1]) >
                    (v[j + 1] - v[i + 1]) * (x + 0.5f - v[i]))
                    break;
            }
            if (!((i == 12 && Fault != BackgroundOnly) || Fault == Rectangle))
                continue;
            if (!Tiled && (x & 4) && Fault == Stripes)
                continue;
            /* Boot 36, linear aligned without NON_DISP: of each 32-byte
             * group, bytes 0-7 land in place, 8-15 at 24-31, and 16-31
             * leave no trace. */
            if (Shuffle)
            {
                if (x & 4)
                    continue;
                At = 64 * y + (x & ~7u) + (x & 2 ? 6 : 0) + (x & 1);
            }
            if (Tiled && (x & 4) && Fault == HdpStale)
                Hidden[At] = Gpu.Texture[64 * y + x];
            else
                Target[At] = Gpu.Texture[64 * y + x];
        }
    if (Tiled && Fault == CorruptPixel)
        Gpu.Tiled[TiledOffset(20, 20)] ^= 1;
    if (Tiled && Fault == Stray)
        Gpu.Tiled[TiledOffset(2, 60)] = 0x12345678;
    if (Tiled && Fault == Guard)
        Gpu.Beyond[0] = 0;
    ++Drew;
}

/* What the probe may emit, checked packet by packet as the CP model runs it. */
static int GfxHook(PM4_CP *Model, ULONG Op, const ULONG *p, ULONG n, int Ib)
{
    const ULONG page = GPU_START >> 8;
    const ULONG IbSync = 0x88900000; /* ENGINE_ME | FULL_CACHE | TC | SH */
    (void)Model;
    if (Ib)
    {
        /* r600_ib_test: the IB holds one scratch write, nothing else. */
        assert(Op == 0x68 && n == 2 && p[0] == (SCRATCH1 - 0x8000) / 4 && p[1] == 0xdeadbeef);
        IbSeen |= 2;
        return PM4_OPCODE;
    }
    switch (Op)
    {
    case 0x44:
        assert(n == 6 && p[0] == 1 && p[2] == 7 && p[3] == 0x10000 && Submitted == 1);
        return PM4_OK;
    case 0x18:
        assert(n == 1 && p[0] == 1);
        return PM4_OPCODE;
    case 0x32:
        assert(p[0] == (ULONG)IB_VA && p[1] == (ULONG)(IB_VA >> 32) && p[2] == 3);
        assert(IbSeen == 1 && Model->Mode == 1 && Submitted == 2);
        return Fault == IbSkipped ? PM4_DROP : PM4_OPCODE;
    case 0x4a:
        assert(n == 1);
        if (p[0] == 0x20000000)
        {
            assert(!StateSeen && Hash(p + 1, 245) == 0xc8322f36);
            assert(p[246] == 0xc0004a00 && p[247] == 0x30000000);
            StateSeen = 1;
        }
        else
            assert(p[0] == 0x30000000 && StateSeen == 1);
        return PM4_OK;
    case 0x69:
        assert(n > 1 && p[0] < 0x400);
        if (p[0] == 0x217)
        {
            assert(n == 4 && p[1] == page + 0xd0 && p[2] == 2);
            Mask |= 1;
        }
        if (p[0] == 0x210)
        {
            assert(n == 5 && p[1] == page + 0xd1 && p[2] == 1 && p[4] == 2);
            Mask |= 2;
        }
        if (p[0] == 0x318)
        {
            /* Linear aligned, then 1D tiled once the first is flushed. */
            assert(n == 16 && p[2] == 7 && p[3] == 63 && p[7] == 0x003f003f);
            if (!Drew)
            {
                /* ATTRIB is checked where it matters, in Rasterize. */
                assert(p[1] == page + 0x130 && p[5] == 0x1000168);
                Mask |= 4;
            }
            else
            {
                assert(Drew == 1 && Sync == 15 && p[1] == page + 0x180 && p[5] == 0x1000268 && !p[6]);
                Mask |= 512;
            }
        }
        if (p[0] == 12 || p[0] == 0x90 || p[0] == 0x81)
        {
            assert(n == 3 && p[2] == 0x400040);
            Mask |= p[0] == 12 ? 8 : p[0] == 0x90 ? 16 : 32;
        }
        return PM4_OPCODE;
    case 0x6d:
        assert(n == 9);
        if (!p[0])
        {
            assert(p[1] == 0xfc01c1 && p[2] == 0x1000003f);
            assert(p[3] == page + 0xe0 && p[4] == p[3] && p[5] == 0x6880000);
            assert(p[8] == 0x8000001a);
            Mask |= 64;
        }
        else
        {
            assert(p[0] == 0x580 && p[1] == (ULONG)(GPU_START + 0xd200));
            assert(p[2] == 47 && p[3] == 0x1012 && p[4] == 0x3440 && p[8] == 0xc0000000);
            Mask |= 128;
        }
        return PM4_OK;
    case 0x68:
        assert(n == 2);
        if (p[0] == (SCRATCH0 - 0x8000) / 4)
        {
            /* r600_ring_test: straight from the ring, before the IB */
            assert(p[1] == 0xdeadbeef && !IbSeen && Submitted == 2);
            IbSeen |= 1;
            return Fault == RingScratchLost ? PM4_DROP : PM4_OPCODE;
        }
        if (p[0] == 0x256)
        {
            assert(p[1] == 4);
            Mask |= 256;
        }
        else
            assert(p[0] == 0x17a && !p[1]);
        return PM4_OPCODE;
    case 0x43:
        assert(n == 4 && p[3] == 10);
        if (p[0] == IbSync)
        {
            assert(p[1] == ~0u && !p[2] && Submitted == 2);
            ++IbSyncs;
        }
        if (p[0] == 0x8000000 && p[1] == 2 && p[2] == page + 0xd0)
            Sync |= 1;
        if (p[0] == 0x800000 && p[1] == 64 && p[2] == page + 0xe0)
            Sync |= 2;
        if (p[0] == 0x1800000 && p[1] == 1 && p[2] == page + 0xd2)
            Sync |= 4;
        if (p[0] == 0x2000040 && p[1] == 64 && p[2] == page + 0x130 && Drew == 1)
            Sync |= 8;
        if (p[0] == 0x2000040 && p[1] == 64 && p[2] == page + 0x180 && Drew == 2)
            Sync |= 16;
        return PM4_OPCODE;
    case 0x2d:
        assert(n == 2 && p[0] == 3 && p[1] == 2);
        assert(Drew ? Drew == 1 && Mask == 1023 && Sync == 15 : Mask == 511 && Sync == 7);
        Rasterize();
        return PM4_OK;
    case 0x47:
        assert(n == 5 && p[0] == 0x514 && p[2] == 0x20000012 && !p[4]);
        if (p[3] == 0x41524942)
        {
            /* cayman_fence_ring_emit after cayman_ring_ib_execute */
            assert(p[1] == (ULONG)IB_FENCE_VA && IbSyncs == 2 && !Gpu.Writeback[320]);
            assert(IbSeen == (Fault == IbSkipped ? 1u : 3u) && !Drew && Submitted == 2);
            return Fault == IbFenceLost ? PM4_DROP : PM4_OPCODE;
        }
        assert(p[1] == (ULONG)(GPU_START + 0xc400) && p[3] == 0x41525542 && Sync == 31);
        assert(Drew == 2 && !Gpu.Writeback[256] && Submitted == 3);
        return Fault == NoEop ? PM4_DROP : PM4_OPCODE;
    case 0x12: case 0x6f: case 0x28: case 0x6e: case 0x2a: case 0x2f:
        return PM4_OK;
    default:
        assert(!"unexpected PM4 opcode");
        return PM4_OPCODE;
    }
}

static void ModelDelay(ULONG Us)
{
    Time += Us;
    assert(Time < 80000);
    if (Fault == LateHalt && Us == 1000)
        R(0x86d8) = 0x14000000;
    if (LatePending && Us == 1000)
    {
        Gpu.Tiled[0] = 0xff00ff00;
        LatePending = 0;
    }
    if (Us != 1 || Frozen || R(0x86d8))
        return;
    if ((Submitted == 1 && Fault == StallInit) || (Submitted == 2 && Fault == StallIb) ||
        (Submitted == 3 && Fault == StallDraw))
        return;
    assert(!Pm4Ring(&Cp));
    if (Submitted == 3 && Drew)
    {
        Frozen = 1;
        if (Fault == BadRead)
            R(0x8700) = IB_END;
        if (Fault == Takeover)
            R(0xc100) = 0x71717;
        if (Fault == Busy)
            R(0x8010) = 0x80000000;
    }
}

static void Fresh(void)
{
    Prepare();
    assert(Start());
    Test = Loaded;
    memset(&Test.Result, 0, sizeof(Test.Result));
    memset(&Gpu, 0x55, sizeof(Gpu));
    memset(Hidden, 0, sizeof(Hidden));
    LatePending = 0;
    memset(&Cp, 0, sizeof(Cp));
    Cp.Regs = Regs;
    Cp.Mem = (ULONG *)&Gpu;
    Cp.Base = GPU_START;
    Cp.Bytes = sizeof(Gpu);
    Cp.Hook = GfxHook;
    Test.Memory = &Gpu;
    Test.Offset = RING_OFFSET - sizeof(Gpu);
    assert(sizeof(Gpu) == 0x1d000);
    Pfp = Me = Time = Submitted = CpWrites = FlushedCp = ResetCp = Drew = Frozen = 0;
    Mask = Sync = IbSeen = IbSyncs = StateSeen = 0;
    Log[0] = 0;
    Clock[0] = 0x00380000;
    Clock[1] = 0x0e000000;
    PfpHash = MeHash = 2166136261u;
    R(0x86d8) = Fault == IgnoreHalt ? 0 : 0x14000000;
    R(0x98fc) = 0x1234;
    R(0x2f4c) = 0x40;
    R(SCRATCH0) = 0x5c5c0000;
    R(SCRATCH1) = 0x5c5c0001;
    if (Fault == StaleRings || StalePreload)
    {
        unsigned i, j;
        for (i = 0; i < 3; ++i)
            for (j = 0; j < 6; ++j)
                R(RingRegs[i][j]) = Stale(i, j);
    }
}

/* The miniport's file access, on the host file system. */
static unsigned FileReads;
int RadeonArubaReadFile(const char *Directory, const char *Name, void *Buffer,
                        ULONG Capacity, ULONG *Size)
{
    char Path[512];
    FILE *File;
    long Length;
    int Ok;
    ++FileReads;
    *Size = 0;
    snprintf(Path, sizeof(Path), "%s/%s", Directory, Name);
    File = fopen(Path, "rb");
    if (!File)
        return 0;
    Ok = !fseek(File, 0, SEEK_END) && (Length = ftell(File)) >= 0 && !fseek(File, 0, SEEK_SET);
    if (Ok)
    {
        size_t Want = (ULONG)Length < Capacity ? (size_t)Length : Capacity;
        *Size = (ULONG)Length;
        Ok = fread(Buffer, 1, Want, File) == Want;
    }
    fclose(File);
    return Ok ? 1 : -1;
}

static unsigned char FwBytes[2][8704];
static char FwDir[512];

static unsigned Count(const char *Text, const char *Needle)
{
    unsigned n = 0;
    for (; (Text = strstr(Text, Needle)); ++Text)
        ++n;
    return n;
}

/* Decompress the host's linux-firmware into memory. Without it, use a
 * synthetic image: the loader and the CP model only see the size and words. */
static int HostFirmware(int Engine)
{
    static const char *const Commands[] = {
        "zstd -dcq /usr/lib/firmware/radeon/ARUBA_%s.bin.zst 2>/dev/null",
        "cat /usr/lib/firmware/radeon/ARUBA_%s.bin 2>/dev/null"};
    char Command[128];
    unsigned i;
    for (i = 0; i < 2; ++i)
    {
        FILE *Pipe;
        size_t Got;
        int Extra;
        snprintf(Command, sizeof(Command), Commands[i], Engine ? "me" : "pfp");
        Pipe = popen(Command, "r");
        if (!Pipe)
            continue;
        Got = fread(FwBytes[Engine], 1, sizeof(FwBytes[Engine]), Pipe);
        Extra = fgetc(Pipe);
        if (pclose(Pipe) == 0 && Got == sizeof(FwBytes[Engine]) && Extra == EOF)
            return 1;
    }
    for (i = 0; i < sizeof(FwBytes[Engine]); ++i)
        FwBytes[Engine][i] = (unsigned char)(i * 37 + Engine * 101 + (i >> 8));
    return 0;
}

static void WriteImage(const char *Name, const unsigned char *Bytes, size_t Size)
{
    char Path[600];
    FILE *File;
    snprintf(Path, sizeof(Path), "%s/%s", FwDir, Name);
    File = fopen(Path, "wb");
    assert(File && fwrite(Bytes, 1, Size, File) == Size && !fclose(File));
}

static void RemoveImage(const char *Name)
{
    char Path[600];
    snprintf(Path, sizeof(Path), "%s/%s", FwDir, Name);
    remove(Path);
}

static ULONG ImageHash(const unsigned char *b)
{
    ULONG h = 2166136261u, i;
    for (i = 0; i < 8704; i += 4)
        h = (h ^ ((ULONG)b[i] << 24 | (ULONG)b[i + 1] << 16 | (ULONG)b[i + 2] << 8 | b[i + 3])) * 16777619u;
    return h;
}

/* Prepare with the given probe value; expect Ok and exactly one log line
 * containing Line (or none if Line is NULL). The CP is never touched. */
static void Prepare1(ULONG Probe, const char *Dir, int Ok, const char *Line, unsigned Reads)
{
    static ARUBA_GFX G;
    unsigned Writes = CpWrites;
    memset(&G, 0xee, sizeof(G));
    memset(&G.Result, 0, sizeof(G.Result));
    Log[0] = 0;
    FileReads = 0;
    assert(RadeonArubaGraphicsPrepare(&G, Probe, Dir) == Ok);
    assert(G.Enabled == !!Probe && G.Microcode == Ok && FileReads == Reads);
    assert(Count(Log, "radeonfb: ") == (Line ? 1u : 0u));
    if (Line)
        assert(strstr(Log, Line));
    if (!Ok)
    {
        /* The probe stops before any register access and stays one-shot. */
        assert(!RadeonArubaGraphicsTest(&G, &Engine) && CpWrites == Writes);
        assert(G.Result.Stage == (Probe ? ArubaNoMicrocode : ArubaDisabled));
        assert(!RadeonArubaGraphicsTest(&G, &Engine));
    }
}

static void FirmwareTests(void)
{
    static unsigned char Odd[8705];
    const char *Tmp = getenv("TMPDIR");
    char Missing[600];
    int Real = HostFirmware(0) & HostFirmware(1);
    ULONG i;

    snprintf(FwDir, sizeof(FwDir), "%s/aruba-fw-XXXXXX", Tmp && *Tmp ? Tmp : "/tmp");
    assert(mkdtemp(FwDir));
    snprintf(Missing, sizeof(Missing), "%s/absent", FwDir);
    WantPfpHash = ImageHash(FwBytes[0]);
    WantMeHash = ImageHash(FwBytes[1]);
    if (Real)
        assert(WantPfpHash == 0x58e77b92 && WantMeHash == 0xf2ee0286);
    else
        puts("linux-firmware ARUBA images unavailable: synthetic microcode");

    /* GfxProbe=0 reads nothing, even with valid images present. */
    WriteImage("ARUBA_pfp.bin", FwBytes[0], 8704);
    WriteImage("ARUBA_me.bin", FwBytes[1], 8704);
    Prepare1(0, FwDir, 0, "GfxProbe", 0);
    /* Absent directory, absent PFP, absent ME: one line each, no CP access. */
    Prepare1(1, Missing, 0, "radeonfb: Aruba CP firmware not found in %s, GFX ring disabled\n", 1);
    RemoveImage("ARUBA_me.bin");
    Prepare1(1, FwDir, 0, "radeonfb: Aruba CP firmware not found in %s, GFX ring disabled\n", 2);
    RemoveImage("ARUBA_pfp.bin");
    WriteImage("ARUBA_me.bin", FwBytes[1], 8704);
    Prepare1(1, FwDir, 0, "radeonfb: Aruba CP firmware not found in %s, GFX ring disabled\n", 1);
    /* Linux accepts exactly 2176 dwords. Short, long and empty are refused. */
    memcpy(Odd, FwBytes[0], 8704);
    WriteImage("ARUBA_pfp.bin", Odd, 8703);
    Prepare1(1, FwDir, 0, "expected %lu, GFX ring disabled", 1);
    WriteImage("ARUBA_pfp.bin", Odd, 8705);
    Prepare1(1, FwDir, 0, "expected %lu, GFX ring disabled", 1);
    WriteImage("ARUBA_pfp.bin", Odd, 0);
    Prepare1(1, FwDir, 0, "expected %lu, GFX ring disabled", 1);
    WriteImage("ARUBA_pfp.bin", FwBytes[0], 8704);
    WriteImage("ARUBA_me.bin", FwBytes[1], 4352);
    Prepare1(1, FwDir, 0, "expected %lu, GFX ring disabled", 2);
    /* Valid images load silently as native words. */
    WriteImage("ARUBA_me.bin", FwBytes[1], 8704);
    Prepare1(1, FwDir, 1, NULL, 2);
    Prepare1(7, FwDir, 1, NULL, 2);
    Log[0] = 0;
    assert(RadeonArubaGraphicsPrepare(&Loaded, 1, FwDir) && Loaded.Microcode && !Log[0]);
    for (i = 0; i < ARUBA_UCODE_DWORDS; ++i)
        assert(Loaded.Pfp[i] == ((ULONG)FwBytes[0][4 * i] << 24 | (ULONG)FwBytes[0][4 * i + 1] << 16 |
                                 (ULONG)FwBytes[0][4 * i + 2] << 8 | FwBytes[0][4 * i + 3]) &&
               Loaded.Me[i] == ((ULONG)FwBytes[1][4 * i] << 24 | (ULONG)FwBytes[1][4 * i + 1] << 16 |
                                (ULONG)FwBytes[1][4 * i + 2] << 8 | FwBytes[1][4 * i + 3]));
    RemoveImage("ARUBA_pfp.bin");
    RemoveImage("ARUBA_me.bin");
    assert(!rmdir(FwDir));
    printf("Aruba CP firmware: GfxProbe off, absent, partial and wrong-size images refused; %s images loaded\n",
           Real ? "linux-firmware" : "synthetic");
}

/* A good draw, both targets, as the readback reports it. */
static void CleanReport(const ARUBA_TEST_RESULT *T)
{
    static const ULONG Config[ARUBA_CONFIG_COUNT] = ARUBA_CONFIG_REGISTERS;
    unsigned i, y, Ink = 0;
    for (i = 0; i < 2; ++i)
    {
        const ARUBA_SURFACE_REPORT *S = i ? &T->Tiled : &T->Linear;
        assert(S->Pixels == 1176 && !S->Errors && !S->TileErrors && !S->Other && !S->Value[0]);
        assert(S->Box == 0x37370808 && !S->Count[0] && !S->Where[0]);
        assert(S->Phase[0] + S->Phase[1] + S->Phase[2] + S->Phase[3] == 1176);
        assert(S->Phase[1] && S->Phase[2] && S->Phase[3]);
        for (y = 0; y < 64; ++y)
        {
            Ink += __builtin_popcount(S->Ink[y][0]) + __builtin_popcount(S->Ink[y][1]);
            assert(!S->Odd[y][0] && !S->Odd[y][1]);
        }
        assert(S->Ink[8][0] == 0xffffff00 && S->Ink[8][1] == 0x00ffffff && !S->Ink[7][0]);
    }
    assert(Ink == 2 * 1176);
    assert(T->Early == 1176 && T->Late == 1176 && !T->Guard && !T->Texture);
    assert(T->Raw[0] == 0x5a193c72 && T->Raw[1] == 0xff00ff00 && T->Raw[4] == 0xff00ff00);
    assert(T->Raw[6] == 0x5a193c72 && T->Raw[7] == 0xff00ff00);
    /* Read while the probe's configuration is still installed. */
    assert(Config[2] == 0x98fc && T->Config[2] == 0x10 && T->Config[3] == 0x12010001 &&
           T->Config[7] == 0x41);
}

/* Keep hands ring 0 over only after a PASS, running and untouched; any
 * failure still ends in the ordinary cleanup with the CP halted. */
static void KeepTests(void)
{
    static const int Faults[] = {Good, StaleRings, StallDraw, Busy, Takeover, NoEop, IbSkipped};
    unsigned i, Count;
    for (i = 0; i < sizeof(Faults) / sizeof(Faults[0]); ++i)
    {
        int Pass = Faults[i] == Good || Faults[i] == StaleRings;
        Fault = Faults[i];
        Fresh();
        Test.Keep = 1;
        assert(RadeonArubaGraphicsTest(&Test, &Engine) == Pass);
        assert(Test.Cp.Running == Pass && (Test.Result.Stage == ArubaPassed) == Pass);
        Count = CpWrites;
        assert(!RadeonArubaGraphicsTest(&Test, &Engine) && CpWrites == Count);
        if (!Pass)
        {
            assert((Fault == Takeover || R(0x86d8) == 0x14000000) && !Test.Cp.Regs && !Test.Cp.Size);
            continue;
        }
        CleanReport(&Test.Result);
        /* Running, the probe's rings and configuration in place, drained. */
        assert(!R(0x86d8) && R(0xc100) == GPU_START >> 8 && R(0xc104) == 0x90b &&
               R(0x98f8) == 0x12010001 && R(0x98fc) == 0x10 && (R(0x2f4c) & 1));
        assert(Test.Cp.Regs == Regs && Test.Cp.Ring == Gpu.Ring[0] && Test.Cp.Size == 4096 &&
               Test.Cp.RingVa == GPU_START && Test.Cp.Wptr == R(0x8700) &&
               Test.Cp.Wptr == R(0xc114) && Test.Cp.Wptr > IB_END && !(Test.Cp.Wptr & 15));
        assert(Test.Cp.Fence == &Gpu.Writeback[384] && !Gpu.Writeback[384] &&
               Test.Cp.FenceVa == GPU_START + 0xc000 + 4 * 384);
        /* Disjoint from the probe's own fences, rptr and scratch lines. */
        assert(Gpu.Writeback[256] == 0x41525542 && Gpu.Writeback[320] == 0x41524942);
        assert(!Test.Cp.Ib && !Test.Cp.IbVa && !Test.Cp.Slots && !Test.Cp.SlotDwords);
        assert(strstr(Log, "ring 0 kept running") && !strstr(Log, "cleanup"));
        assert(RadeonArubaReady(&Engine) && RadeonArubaStop(&Engine));
    }
    /* The ring is re-checked at the handover: a CP halted behind the
     * probe's back is not handed over, and cleanup still restores. */
    Fault = LateHalt;
    Fresh();
    Test.Keep = 1;
    assert(RadeonArubaGraphicsTest(&Test, &Engine) && Test.Result.Stage == ArubaPassed);
    assert(!Test.Cp.Running && !Test.Cp.Regs && !R(0xc100) && R(0x98fc) == 0x1234);
    assert(RadeonArubaStop(&Engine));
    Fault = Good;
    puts("Aruba CP0 kept running after a PASS only; failures still halt and restore");
}

/* Each readback symptom shows up in the field meant for it. */
static void ReadbackTests(void)
{
    const ARUBA_TEST_RESULT *T = &Test.Result;
    unsigned x, y, Lost = 0, Moved = 0, Ink;
    for (y = 8; y < 56; ++y)
        for (x = 8; x + y <= 63; ++x)
            Lost += !!(x & 4);
    /* Stale host reads of the tiled target: wrong before the flush only. */
    Fault = HdpStale;
    Fresh();
    assert(RadeonArubaGraphicsTest(&Test, &Engine) && T->Stage == ArubaPassed);
    assert(T->Early == 1176 - Lost && T->Pixels == 1176);
    /* Every second 4-pixel column lost in the linear target fails the
     * probe; the tiled target is untouched. */
    Fault = Stripes;
    Fresh();
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && T->Stage == ArubaReadback);
    assert(T->Linear.Pixels == 1176 - Lost && !T->Linear.Phase[1] && !T->Linear.Phase[3]);
    assert(T->Linear.Errors == Lost - 24 && T->Linear.Where[0] == (12 | 8 << 8) &&
           T->Linear.What[0] == 0x5a193c72 && T->Linear.Ink[8][0] == 0x0f0f0f00 && !T->Linear.Other);
    assert(T->Pixels == 1176 && !T->Errors && T->Tiled.Pixels == 1176);
    /* The boot 36 signature: ink at x % 8 in {0,1,6,7} wherever x % 8 in
     * {0,1} resp. {2,3} was covered, so ink leaks past the right edge. */
    Fault = LinearShuffle;
    Fresh();
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && T->Stage == ArubaReadback);
    for (y = 0; y < 64; ++y)
        for (x = 0; x < 64; ++x)
        {
            unsigned p = x & 7, Want, Have = (T->Linear.Ink[y][x / 32] >> (x % 32)) & 1;
            unsigned Base = x & ~7u, Edge = 63 - y; /* covered: 8 <= x <= Edge, 8 <= y < 56 */
#define COVERED(X) (y >= 8 && y < 56 && (X) >= 8 && (X) <= Edge)
            Want = (p < 2 && COVERED(x)) || (p >= 6 && COVERED(Base + p - 4));
#undef COVERED
            assert(Have == Want);
            Moved += Have && x + y > 63;
        }
    for (y = 0, Ink = 0; y < 64; ++y)
        Ink += __builtin_popcount(T->Linear.Ink[y][0]) + __builtin_popcount(T->Linear.Ink[y][1]);
    assert(Ink == T->Linear.Pixels && Moved && T->Linear.Phase[0] && T->Linear.Phase[1] &&
           !T->Linear.Other && T->Linear.Errors);
    assert(T->Linear.Where[0] == (10 | 8 << 8));
    assert(T->Pixels == 1176 && !T->Errors && !T->Tiled.TileErrors && !T->Guard && !T->Texture);
    /* One foreign value outside the triangle, in the judged target. */
    Fault = Stray;
    Fresh();
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && T->Stage == ArubaReadback);
    assert(T->Pixels == 1176 && T->Errors == 1 && T->Tiled.Other == 1 && T->Tiled.TileErrors == 1);
    assert(T->Tiled.Value[0] == 0x12345678 && T->Tiled.Count[0] == 1 && !T->Tiled.Count[1]);
    assert(T->Tiled.Where[0] == (2 | 60 << 8) && T->Tiled.What[0] == 0x12345678);
    assert(T->Tiled.Odd[60][0] == 4 && T->Tiled.Box == 0x37370808 && !T->Linear.Errors);
    /* Another order within each micro tile: right tiles, wrong pixels. */
    Fault = TiledOrder;
    Fresh();
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && T->Stage == ArubaReadback);
    assert(T->Tiled.Pixels == 1176 && T->Tiled.Errors && !T->Tiled.TileErrors);
    /* A write that lands after the report. */
    Fault = LateWrite;
    Fresh();
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && T->Stage == ArubaReadback);
    assert(T->Pixels == 1176 && !T->Errors && T->Late == 1177);
    Fault = Good;
}

static void GraphicsTests(void)
{
    /* Ring base and pointers are not ownership while the CP is halted and
     * idle; RB_RPTR_WR_ENA is: someone is resetting that ring right now. */
    static const ULONG Conflicts[] = {0x3f00, 0x8010, 0x8020, 0x8540, 0xc124, 0xe44,
                                      0xc104, 0xc184, 0xc198, 0x86d8,
                                      0x98f4, 0x8950, 0x1410};
    unsigned i, j;
    Fault = Good;
    for (i = 0; i < sizeof(Conflicts) / sizeof(Conflicts[0]); ++i)
    {
        Fresh();
        R(Conflicts[i]) = ~0u;
        assert(!RadeonArubaGraphicsTest(&Test, &Engine) && !CpWrites);
        if (Conflicts[i] != 0x1410) /* VM changes are caught by DMA0 validation. */
            assert(Test.Result.ConflictRegister == Conflicts[i] && Test.Result.ConflictValue == ~0u);
    }
    /* Preflight snapshots every ring register before GfxBuild and requires
     * it unchanged after. A change in between rejects before any write. */
    Fault = StaleRings;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 6; ++j)
        {
            Fresh();
            ChangeDuringBuild = RingRegs[i][j];
            assert(!RadeonArubaGraphicsTest(&Test, &Engine) && !CpWrites && !ChangeDuringBuild);
            assert(Test.Result.Stage == ArubaPreflight && Test.Result.ConflictRegister == RingRegs[i][j] &&
                   Test.Result.ConflictValue == (Stale(i, j) ^ 0x100));
            assert(strstr(Log, "preflight rejected, no graphics registers written"));
        }
    Fault = Good;
    Fresh();
    Test.Offset -= 4096;
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && !CpWrites);
    Fresh();
    Test.Offset++;
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && !CpWrites);
    Fresh();
    Engine.Queue.Height = 0xffffffff;
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && !CpWrites);
    for (Fault = Good; Fault <= StaleRings; ++Fault)
    {
        unsigned Count;
        int IbFailed = Fault == StallIb || Fault == IbSkipped || Fault == RingScratchLost ||
                       Fault == IbFenceLost;
        int Pass = Fault == Good || Fault == StaleRings;
        Fresh();
        assert(RadeonArubaGraphicsTest(&Test, &Engine) == Pass);
        assert((Test.Result.Stage == ArubaPassed) == Pass);
        Count = CpWrites;
        assert(!RadeonArubaGraphicsTest(&Test, &Engine) && CpWrites == Count);
        /* One boot answers the IB question: exactly one verdict line once
         * ME_INITIALIZE has run, and no draw unless it passed. */
        if (Submitted >= 2)
            assert(!!strstr(Log, "radeonfb: Aruba GFX IB passed\n") == !IbFailed &&
                   !!strstr(Log, "radeonfb: Aruba GFX IB failed") == IbFailed);
        else
            assert(!strstr(Log, "Aruba GFX IB"));
        if (IbFailed)
            assert(Submitted == 2 && !Drew &&
                   Test.Result.IbFence == (Fault == IbFenceLost || Fault == StallIb ? 0 : 0x41524942u));
        if (Fault == IbSkipped)
            assert(Test.Result.RingScratch == 0xdeadbeef && Test.Result.IbScratch == 0xcafedead);
        if (Fault == RingScratchLost)
            assert(Test.Result.RingScratch == 0xcafedead && Test.Result.IbScratch == 0xdeadbeef);
        if (Fault == IbSkipped || Fault == RingScratchLost || Fault == IbFenceLost)
            assert(Test.Result.Stage == ArubaIndirect);
        if (Pass)
        {
            GFX_CONTEXT C = { .Mem = &Gpu, .Result = &Test.Result };
            unsigned x;
            const ARUBA_TEST_RESULT *T = &Test.Result;
            assert(T->Pixels == 1176 && !T->Errors && Cp.Eops == 2 && Cp.Ibs == 1);
            assert(T->RingScratch == 0xdeadbeef && T->IbScratch == 0xdeadbeef &&
                   T->IbFence == 0x41524942);
            CleanReport(T);
            /* The other fill convention omits precisely the 48 samples
             * on the diagonal. Even there a third color is invalid. */
            for (x = 8; x < 56; ++x)
                Gpu.Tiled[TiledOffset(x, 63 - x)] = 0x5a193c72;
            assert(GfxVerify(&C) && Test.Result.Pixels == 1128 && Test.Result.Tiled.Box == 0x36360808);
            Gpu.Tiled[TiledOffset(31, 32)] = 0;
            assert(!GfxVerify(&C) && Test.Result.Errors == 1 && Test.Result.Tiled.Other == 1 &&
                   Test.Result.Tiled.Where[0] == (31 | 32 << 8) && !Test.Result.Tiled.What[0] &&
                   Test.Result.Tiled.Odd[32][0] == 1u << 31 && Test.Result.Tiled.TileErrors == 1);
            /* Two pixels swapped within one micro tile: the tile count
             * still matches, the pixel check does not. */
            Gpu.Tiled[TiledOffset(31, 32)] = 0x5a193c72;
            x = Gpu.Tiled[35 * 64];
            Gpu.Tiled[35 * 64] = Gpu.Tiled[35 * 64 + 63];
            Gpu.Tiled[35 * 64 + 63] = x;
            assert(!GfxVerify(&C) && Test.Result.Tiled.Errors == 2 && !Test.Result.Tiled.TileErrors);
            /* The linear target is judged too. */
            Gpu.Tiled[35 * 64 + 63] = Gpu.Tiled[35 * 64];
            Gpu.Tiled[35 * 64] = x;
            assert(GfxVerify(&C));
            for (x = 0; x < 64 * 64; ++x)
                Gpu.Color[x] = 0x5a193c72;
            assert(!GfxVerify(&C) && Test.Result.Linear.Errors == 1128 && !Test.Result.Linear.Pixels &&
                   !Test.Result.Errors);
        }
        if (Fault == Takeover || Fault == EarlyTakeover)
            assert(R(0xc100) == 0x71717);
        else if (Fault == StallInit || Fault == StallIb || Fault == StallDraw ||
                 Fault == BadRead || Fault == Busy)
            assert(Test.Result.Stage == ArubaCleanup && R(0x86d8) == 0x14000000 &&
                   R(0xc100) == GPU_START >> 8 && R(0xc114));
        else if (Fault == StaleRings)
        {
            /* Cleanup leaves the ring registers exactly as found. */
            for (i = 0; i < 3; ++i)
                for (j = 0; j < 6; ++j)
                    assert(R(RingRegs[i][j]) == Stale(i, j));
            assert(Test.Result.Occupied == 7 && R(0x98fc) == 0x1234 && R(0x86d8) == 0x14000000 &&
                   R(SCRATCH0) == 0x5c5c0000 && R(SCRATCH1) == 0x5c5c0001);
        }
        else if (Fault != IgnoreHalt)
            assert(!R(0xc100) && !R(0xc180) && !R(0xc194) &&
                   !R(0x8700) && !R(0x86fc) && !R(0x86f8) && !R(0xc114) && !R(0xc190) && !R(0xc1a4) &&
                   R(0x98fc) == 0x1234 && R(0x2f4c) == 0x40 && R(0x86d8) == 0x14000000 &&
                   !R(0xc1fc) && !R(0x85bc) && !R(0x85c8) && !R(0x8704) &&
                   R(SCRATCH0) == 0x5c5c0000 && R(SCRATCH1) == 0x5c5c0001 &&
                   Clock[0] == 0x380000 && Clock[1] == 0xe000000);
        if (Fault >= IgnoreHalt && Fault <= StaleFence)
            assert(!Submitted);
        assert(RadeonArubaReady(&Engine) && RadeonArubaStop(&Engine));
    }
    /* Early failures with stale rings: the drain check applies only to a
     * ring the probe installed, so cleanup still completes and restores. */
    StalePreload = 1;
    for (Fault = IgnoreBase; Fault <= StaleFence; ++Fault)
    {
        if (Fault == EarlyTakeover)
            continue;
        Fresh();
        assert(!RadeonArubaGraphicsTest(&Test, &Engine) && Test.Result.Stage != ArubaCleanup && !Submitted);
        for (i = 0; i < 3; ++i)
            for (j = 0; j < 6; ++j)
                assert(R(RingRegs[i][j]) == Stale(i, j));
        assert(R(0x86d8) == 0x14000000 && R(0x98fc) == 0x1234 && RadeonArubaStop(&Engine));
    }
    /* A restored value that does not stick leaves cleanup uncertain and
     * names the register, but the triangle verdict is still reported. */
    Fault = Good;
    DropRestore = 0xc180;
    Fresh();
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && Test.Result.Stage == ArubaCleanup);
    assert(Test.Result.Pixels == 1176 && !Test.Result.Errors && Test.Result.ConflictRegister == 0xc180 &&
           Test.Result.ConflictValue == (ULONG)((GPU_START + 0x4000) >> 8));
    assert(RadeonArubaStop(&Engine));
    DropRestore = 0;
    StalePreload = 0;
    ReadbackTests();
    KeepTests();
    puts("Aruba CP0 model: PM4, firmware, ring and IB scratch, IB fence, triangle, ownership and fault paths passed");
}
