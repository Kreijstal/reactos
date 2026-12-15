/* SPDX-License-Identifier: GPL-2.0-or-later
 * Included by test_aruba.c when building against the real generated firmware.
 * Decode the VRAM layout, PM4 and fence independently of the emitter. This
 * checks the inputs and models rasterization, not execution of VLIW4 code.
 */
#define C_ASSERT(X) _Static_assert((X), #X)
#define GfxRead(P) (*(P))
#define GfxWrite(P,V) ModelWrite(P,V)
#define GfxBarrier() DmaBarrier()
#define GfxDelay(Us) ModelDelay(Us)
#define GfxLog(...) ((void)0)
static void ModelWrite(volatile ULONG *, ULONG);
static void ModelDelay(ULONG);
#include "aruba_gfx.c"

static ARUBA_GFX_MEMORY Gpu;
static ARUBA_GFX Test;
static unsigned CpWrites, Submitted, FlushedCp, Drew, ResetCp, Time, Pfp, Me;
static ULONG PfpHash, MeHash, Clock[2];
static int Fault;
enum
{
    Good, IgnoreHalt, IgnoreBase, IgnoreAddress, IgnoreReset, EarlyTakeover, LostWord,
    StaleFence, StallInit, StallDraw,
    NoEop, BadRead, BackgroundOnly, Rectangle, CorruptPixel, Guard, Takeover, Busy
};

#define GPU_START (FB_BASE + RING_OFFSET - 0x18000)
static ULONG Hash(const volatile ULONG *Word, unsigned Size)
{
    ULONG h = 2166136261u;
    while (Size--)
        h = (h ^ *Word++) * 16777619u;
    return h;
}

static void ModelWrite(volatile ULONG *P, ULONG Value)
{
    ULONG r = (ULONG)(P - Regs) * 4;
    ++CpWrites;
    assert((r >= 0x8000 && r < 0xc200) || r == 0x3f90 || r == 0x3f94 ||
           r == 0x3fc4 || r == 0x5480 || r == 0x8f8 || r == 0x8fc);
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
        assert(PfpHash == 0x58e77b92 && MeHash == 0xf2ee0286);
        if (Fault == IgnoreReset)
            return;
        R(0xc1fc) = 0;
        R(0x85bc) = R(0x85c8) = R(0x8704) = 1234;
        ++ResetCp;
    }
    if (r == 0xc100 && Fault == IgnoreBase)
        return;
    if (r == 0xc100 && Value && Fault == EarlyTakeover)
        Value = 0x71717;
    if (r == 0xc110 && Fault == IgnoreAddress)
        return;
    if (r == 0x5480)
    {
        assert(Value == 1 && !Submitted && !FlushedCp);
        if (Fault == LostWord)
            Gpu.Ring[0][120] ^= 0x1000;
        if (Fault == StaleFence)
            Gpu.Writeback[256] = 0x41525542;
        ++FlushedCp;
    }
    if (r == 0xc114 && Value)
    {
        assert(ResetCp == 1 && FlushedCp && Submitted < 2);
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
        if (!Submitted)
            assert(Value == 16 && R(0x86d8) == 0x14000000);
        else
            assert(Value > 16 && R(0x8700) == 16 && !R(0x86d8));
        ++Submitted;
    }
    if (r == 0xc190 || r == 0xc1a4)
        assert(!Value);
    *P = Value;
}

/* Decode screen-space XY and use edge functions at pixel centers. */
static void Rasterize(void)
{
    float v[12];
    unsigned x, y;
    assert(Hash(Gpu.Vs, 16) == 0xeb305cea && Hash(Gpu.Ps, 20) == 0x86f3aea1);
    memcpy(v, Gpu.Vertices, sizeof(v));
    assert(v[0] == 8 && v[1] == 8 && v[4] == 8 && v[5] == 56 && v[8] == 56 && v[9] == 8);
    for (y = 0; y < 64; ++y)
        for (x = 0; x < 64; ++x)
        {
            unsigned i, j;
            assert(Gpu.Color[64 * y + x] == 0x5a193c72 && Gpu.Texture[64 * y + x] == 0xff00ff00);
            for (i = 0; i < 12; i += 4)
            {
                j = (i + 4) % 12;
                if ((v[j] - v[i]) * (y + 0.5f - v[i + 1]) >
                    (v[j + 1] - v[i + 1]) * (x + 0.5f - v[i]))
                    break;
            }
            if ((i == 12 && Fault != BackgroundOnly) || Fault == Rectangle)
                Gpu.Color[64 * y + x] = Gpu.Texture[64 * y + x];
        }
    if (Fault == CorruptPixel)
        Gpu.Color[20 * 64 + 20] ^= 1;
    if (Fault == Guard)
        Gpu.After[0] = 0;
    ++Drew;
}

static void Execute(void)
{
    unsigned At = 16, End = R(0xc114), Mask = 0, Sync = 0, Done = 0;
    const ULONG *rb = Gpu.Ring[0];
    const ULONG page = GPU_START >> 8;
    assert(rb[16] == 0xc0004a00 && rb[17] == 0x20000000);
    assert(Hash(rb + 18, 245) == 0xc8322f36);
    assert(rb[263] == 0xc0004a00 && rb[264] == 0x30000000);
    while (At < End)
    {
        ULONG header = rb[At++], op = (header >> 8) & 255;
        const ULONG *p = rb + At;
        unsigned n = 1 + ((header >> 16) & 0x3fff);
        if (header == 0x80000000)
            continue;
        assert(!Done && (header >> 30) == 3 && !(header & 255) && At + n <= End);
        switch (op)
        {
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
                assert(n == 16 && p[1] == page + 0x130 && p[2] == 7 && p[3] == 63);
                assert(p[5] == 0x1000168 && p[7] == 0x003f003f);
                Mask |= 4;
            }
            if (p[0] == 12 || p[0] == 0x90 || p[0] == 0x81)
            {
                assert(n == 3 && p[2] == 0x400040);
                Mask |= p[0] == 12 ? 8 : p[0] == 0x90 ? 16 : 32;
            }
            break;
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
            break;
        case 0x68:
            assert(n == 2);
            if (p[0] == 0x256)
            {
                assert(p[1] == 4);
                Mask |= 256;
            }
            else
                assert(p[0] == 0x17a && !p[1]);
            break;
        case 0x43:
            assert(n == 4 && p[3] == 10);
            if (p[0] == 0x8000000 && p[1] == 2 && p[2] == page + 0xd0)
                Sync |= 1;
            if (p[0] == 0x800000 && p[1] == 64 && p[2] == page + 0xe0)
                Sync |= 2;
            if (p[0] == 0x1800000 && p[1] == 1 && p[2] == page + 0xd2)
                Sync |= 4;
            if (p[0] == 0x2000040 && p[1] == 64 && p[2] == page + 0x130 && Drew)
                Sync |= 8;
            break;
        case 0x2d:
            assert(n == 2 && p[0] == 3 && p[1] == 2 && Mask == 511 && Sync == 7 && !Drew);
            Rasterize();
            break;
        case 0x47:
            assert(n == 5 && p[0] == 0x514 && p[1] == (ULONG)(GPU_START + 0xc400));
            assert(p[2] == 0x20000012 && p[3] == 0x41525542 && !p[4] && Sync == 15);
            assert(Drew == 1 && !Gpu.Writeback[256]);
            if (Fault != NoEop)
                Gpu.Writeback[256] = p[3];
            ++Done;
            break;
        case 0x4a: case 0x12: case 0x6f: case 0x28: case 0x6e:
        case 0x18: case 0x2a: case 0x2f:
            break;
        default:
            assert(!"unexpected PM4 opcode");
        }
        At += n;
    }
    assert(Done == 1);
}

static void ModelDelay(ULONG Us)
{
    Time += Us;
    assert(Time < 50000);
    if (Us != 1 || R(0x86d8) || R(0x8700) == R(0xc114))
        return;
    if (Submitted == 1 && Fault != StallInit)
    {
        assert(Gpu.Ring[0][0] == 0xc0054400 && Gpu.Ring[0][3] == 7 &&
               Gpu.Ring[0][4] == 0x10000);
        R(0x8700) = 16;
    }
    if (Submitted == 2 && !Drew && Fault != StallDraw)
    {
        Execute();
        if (Fault != BadRead)
            R(0x8700) = R(0xc114);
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
    memset(&Test, 0, sizeof(Test));
    memset(&Gpu, 0x55, sizeof(Gpu));
    Test.Memory = &Gpu;
    Test.Offset = RING_OFFSET - sizeof(Gpu);
    assert(sizeof(Gpu) == 0x18000);
    Pfp = Me = Time = Submitted = CpWrites = FlushedCp = ResetCp = Drew = 0;
    Clock[0] = 0x00380000;
    Clock[1] = 0x0e000000;
    PfpHash = MeHash = 2166136261u;
    R(0x86d8) = Fault == IgnoreHalt ? 0 : 0x14000000;
    R(0x98fc) = 0x1234;
}

static void GraphicsTests(void)
{
    static const ULONG Conflicts[] = {0x3f00, 0x8010, 0x8020, 0x8540, 0xc124, 0xe44,
                                      0xc100, 0xc180, 0xc194, 0xc190, 0x8700,
                                      0x98f4, 0x8950, 0x1410};
    unsigned i;
    Fault = Good;
    for (i = 0; i < sizeof(Conflicts) / sizeof(Conflicts[0]); ++i)
    {
        Fresh();
        R(Conflicts[i]) = ~0u;
        assert(!RadeonArubaGraphicsTest(&Test, &Engine) && !CpWrites);
        if (Conflicts[i] != 0x1410) /* VM changes are caught by DMA0 validation. */
            assert(Test.Result.ConflictRegister == Conflicts[i] && Test.Result.ConflictValue == ~0u);
    }
    Fresh();
    Test.Offset -= 4096;
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && !CpWrites);
    Fresh();
    Test.Offset++;
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && !CpWrites);
    Fresh();
    Engine.Queue.Height = 0xffffffff;
    assert(!RadeonArubaGraphicsTest(&Test, &Engine) && !CpWrites);
    for (Fault = Good; Fault <= Busy; ++Fault)
    {
        unsigned Count;
        Fresh();
        assert(RadeonArubaGraphicsTest(&Test, &Engine) == (Fault == Good));
        assert((Test.Result.Stage == ArubaPassed) == (Fault == Good));
        Count = CpWrites;
        assert(!RadeonArubaGraphicsTest(&Test, &Engine) && CpWrites == Count);
        if (Fault == Good)
        {
            GFX_CONTEXT C = { .Mem = &Gpu, .Result = &Test.Result };
            unsigned x;
            assert(Test.Result.Pixels == 1176 && !Test.Result.Errors);
            /* The other fill convention omits precisely the 48 samples
             * on the diagonal. Even there a third color is invalid. */
            for (x = 8; x < 56; ++x)
                Gpu.Color[64 * (63 - x) + x] = 0x5a193c72;
            assert(GfxVerify(&C) && Test.Result.Pixels == 1128);
            Gpu.Color[64 * 32 + 31] = 0;
            assert(!GfxVerify(&C) && Test.Result.Errors == 1);
        }
        if (Fault == Takeover || Fault == EarlyTakeover)
            assert(R(0xc100) == 0x71717);
        else if (Fault == StallInit || Fault == StallDraw || Fault == BadRead || Fault == Busy)
            assert(Test.Result.Stage == ArubaCleanup && R(0x86d8) == 0x14000000 &&
                   R(0xc100) == GPU_START >> 8 && R(0xc114));
        else if (Fault != IgnoreHalt)
            assert(!R(0xc100) && !R(0xc180) && !R(0xc194) &&
                   R(0x98fc) == 0x1234 && R(0x86d8) == 0x14000000 &&
                   !R(0xc1fc) && !R(0x85bc) && !R(0x85c8) && !R(0x8704) &&
                   Clock[0] == 0x380000 && Clock[1] == 0xe000000);
        if (Fault >= IgnoreHalt && Fault <= StaleFence)
            assert(!Submitted);
        assert(RadeonArubaReady(&Engine) && RadeonArubaStop(&Engine));
    }
    puts("Aruba CP0 model: PM4, firmware, triangle, fence, ownership and fault paths passed");
}
