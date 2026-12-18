/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host-only MMIO model. Keep the hardware offsets and units independent of
 * the implementation. No display, device access or privileges required.
 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef int32_t LONG;
typedef int64_t LONGLONG;
#define FIELD_OFFSET(T,F) offsetof(T,F)
#define RADEON_HOST_TEST
#define DmaRead(P) (*(P))
#define DmaWrite(P,V) WriteRegister(P,V)
#define DmaBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
static void WriteRegister(volatile ULONG *P, ULONG Value);
static void DmaDelay(void);
#include "dma.c"
#include "aruba.c"

#define FB_BASE 0x1230000000ULL
#define MB (1u << 20)
#define CAP (32 * MB)
#define RING_OFFSET (CAP - 0x5000)
#define DISPLAY_BYTES (RING_OFFSET - 0x4000)
#define PITCH 5632u
#define R(Off) Regs[(Off) / 4]

static ARUBA_DMA Engine;
static RADEON_DMA_MEMORY Private;
static ULONG Regs[0x40000 / 4], Initial[0x40000 / 4];
static ULONG Screen[768][1408];
/* Buffers in the KMS heap, past the 32 MiB window. */
#define HEAP_GPU (FB_BASE + 48 * MB)
static ULONG Heap[2 << 20];
static unsigned char Bios[256];
static ULONG Writes, Probes, Copies, Moves, Presented, Ignore, Failure, Flushed, Settling, Ran, Latched;
enum { NORMAL, STALL, BAD_PROBE, NO_FENCE, LATE_RPTR, REFUSE_ENABLE, BAD_COPY, STALL_BLIT, SLOW_DISABLE };

static void WriteRegister(volatile ULONG *P, ULONG Value)
{
    ULONG Offset = (ULONG)(P - Regs) * 4;
    ++Writes;
    if (Offset == 0x5480)
    {
        assert(Value == 1 && (R(0xd000) & 1) && !Flushed);
        Flushed = 1;
        return;
    }
    assert(Offset == 0xd000 || Offset == 0xd004 || Offset == 0xd008 ||
           Offset == 0xd00c || Offset == 0xd024 || Offset == 0xd02c ||
           Offset == 0xd044 || Offset == 0xd048);
    if (Offset == Ignore)
        return;
    if (R(0xd000) & 1)
        assert(Offset == 0xd000 || Offset == 0xd00c);
    if (Offset == 0xd000 && (Value & 1))
    {
        assert(Value == 25 && R(0xd004) == (FB_BASE + RING_OFFSET) >> 8);
        assert(!R(0xd008) && !R(0xd00c) && R(0xd024) == 0x80000000u);
        assert(!(R(0xd02c) & 0x1000001f) && !R(0xd044) && !R(0xd048));
        if (Failure == REFUSE_ENABLE)
            return;
    }
    if (Offset == 0xd000 && !(Value & 1) && (R(0xd000) & 1) && Failure == SLOW_DISABLE)
    {
        /* The X550DP's engine shows busy for a moment after the ring is
         * disabled, empty or not (bug 1817). */
        Settling = 3;
        R(0xd034) = 0;
        R(0x0ec4) = 0x20;
    }
    if (Offset == 0xd02c && (Value & 0x10000000) && Ran)
    {
        /* Context-empty interrupts on for an engine that has run a ring:
         * the interrupt nobody acknowledges keeps DMA_STATUS busy until a
         * soft reset (bug 1817, the X550DP after every mode change). */
        Latched = 1;
        R(0xd034) = 0;
    }
    *P = Value;
    if (Offset == 0xd00c && (R(0xd000) & 1))
    {
        assert(Flushed);
        Flushed = 0;
        assert(!(Value & 31) && Value < 16384);
        assert(!Private.Fence);
        R(0xd034) = 0;
        R(0x0ec4) = 0x20;
    }
}

static ULONG Take(void)
{
    ULONG Index = R(0xd008);
    assert(Index < 16384 && !(Index & 3) && Index != R(0xd00c));
    R(0xd008) = (Index + 4) % 16384;
    return Private.Ring[Index / 4];
}

static ULONGLONG Address(void)
{
    ULONG Low = Take();
    return Low | ((ULONGLONG)Take() << 32);
}

/* GPU address -> host word. Only the screen and the private pages exist. */
static ULONG *Word(ULONGLONG Address)
{
    ULONGLONG Ring = FB_BASE + RING_OFFSET;
    assert(!(Address & 3));
    if (Address >= Ring && Address < Ring + sizeof(Private))
        return (ULONG *)&Private + (Address - Ring) / 4;
    if (Address >= HEAP_GPU && Address < HEAP_GPU + sizeof(Heap))
        return Heap + (Address - HEAP_GPU) / 4;
    assert(Address >= FB_BASE && Address < FB_BASE + sizeof(Screen));
    return &Screen[0][0] + (Address - FB_BASE) / 4;
}

static int OnScreen(ULONGLONG Address)
{
    return Address >= FB_BASE && Address < FB_BASE + sizeof(Screen);
}

/* Execute published packets in order, as the engine does. A COPY whose
 * ranges overlap has no defined result on hardware, so it fails here. */
static void DmaDelay(void)
{
    ULONG Header, Count, I;
    ULONGLONG Destination, Source;
    if (Settling && !--Settling && !Latched)
    {
        R(0xd034) = 1;
        R(0x0ec4) = 0;
    }
    /* No fetching from a disabled ring. */
    if (Failure == STALL || R(0xd008) == R(0xd00c) || !(R(0xd000) & 1))
        return;
    assert(R(0xd000) == 25 && R(0xd004) == (FB_BASE + RING_OFFSET) >> 8);
    Ran = 1;
    while (R(0xd008) != R(0xd00c))
    {
        Header = Take();
        Count = Header & 0xfffff;
        switch (Header >> 20)
        {
        case 0x200:
            Destination = Address();
            assert(Count);
            if (Destination == FB_BASE + RING_OFFSET + 16388)
            {
                assert(Count == 1 && Private.Probe == ~0x7adac0deu);
                Private.Probe = Take() ^ (Failure == BAD_PROBE);
                ++Probes;
                break;
            }
            if (OnScreen(Destination))
            {
                ULONG X = (Destination - FB_BASE) % PITCH / 4;
                assert(Probes && Count <= 1000 && X + Count <= R(0x6834));
                ++Copies;
            }
            for (I = 0; I < Count; ++I)
                *Word(Destination + I * 4) = Take();
            break;
        case 0x300:
        {
            ULONG DstLow = Take(), SrcLow = Take(), DstHigh = Take(), SrcHigh = Take();
            assert(Count && DstHigh <= 0xff && SrcHigh <= 0xff);
            Destination = DstLow | (ULONGLONG)DstHigh << 32;
            Source = SrcLow | (ULONGLONG)SrcHigh << 32;
            assert(Destination + Count * 4 <= Source || Source + Count * 4 <= Destination);
            if (Failure == STALL_BLIT && OnScreen(Destination))
            {
                /* Hang mid-ring: consume nothing more, write no fence. */
                R(0xd008) = (R(0xd008) + 16384 - 20) % 16384;
                return;
            }
            if (OnScreen(Destination) && !OnScreen(Source))
            {
                /* A present: from a heap buffer into the visible width. */
                assert(Source >= HEAP_GPU && Source + Count * 4 <= HEAP_GPU + sizeof(Heap));
                assert((Destination - FB_BASE) % PITCH / 4 + Count <= R(0x6834));
                ++Presented;
            }
            else if (OnScreen(Destination))
            {
                ULONG X = (Destination - FB_BASE) % PITCH / 4;
                assert(OnScreen(Source) && X + Count <= R(0x6834) &&
                       (Source - FB_BASE) % PITCH / 4 + Count <= R(0x6834));
                ++Moves;
            }
            for (I = 0; I < Count; ++I)
                *Word(Destination + I * 4) = *Word(Source + I * 4) ^ (Failure == BAD_COPY);
            break;
        }
        case 0x600:
            Destination = Address();
            assert(Destination == FB_BASE + RING_OFFSET + 16384);
            I = Take();
            assert(I);
            if (Failure != NO_FENCE)
                Private.Fence = I;
            if (Failure == LATE_RPTR && R(0xd008) != R(0xd00c))
                return;
            break;
        default:
            assert(Header == 0xf0000000);
        }
    }
    R(0xd034) = !Latched;
    R(0x0ec4) = 0;
}

static void Reset(void)
{
    memset(&Engine, 0, sizeof(Engine));
    memset(&Private, 0, sizeof(Private));
    memset(Regs, 0, sizeof(Regs));
    memset(Bios, 0, sizeof(Bios));
    Failure = Ignore = Writes = Probes = Copies = Moves = Presented = Flushed = Settling = Ran = Latched = 0;
    R(0x2024) = 0x124f1230;
    R(0x5428) = 512;
    R(0x2c04) = FB_BASE >> 8;
    R(0xd034) = 1;
    R(0xd000) = 0x1200;
    R(0xd008) = R(0xd00c) = 64;
    R(0xd004) = 0x123456;
    R(0xd024) = 1;
    R(0xd02c) = 0x1000041f;
    R(0xd044) = 3;
    R(0xd048) = 8;
    R(0x6e70) = 0x10001;
    R(0x6800) = 1;
    R(0x6804) = 0x100002;
    R(0x6810) = R(0x6814) = (ULONG)FB_BASE;
    R(0x681c) = R(0x6820) = FB_BASE >> 32;
    R(0x6818) = 1408;
    R(0x6834) = 1366;
    R(0x6838) = 768;
    memcpy(Initial, Regs, sizeof(Regs));
    Bios[16] = 32; /* master table, index 2 */
    Bios[24] = 64;
    Bios[64] = 12;
    Bios[66] = 1;
    Bios[67] = 5;
    Bios[70] = 7; /* start at 448 MiB */
    Bios[72] = 32;
    Bios[74] = 20;
}

/* The firmware's DMA0 registers are back, its interrupt enables off: no
 * handler for them exists (Linux cayman_dma_resume clears them too). */
static int Restored(void)
{
    ULONG Want = Initial[0xd02c / 4] & ~0x1000001fu, Ok;
    Initial[0xd02c / 4] = Want;
    Ok = !memcmp(Regs, Initial, sizeof(Regs));
    Initial[0xd02c / 4] = 0x1000041f;
    return Ok;
}

static int Plan(void)
{
    return RadeonArubaPlan(&Engine, Regs, sizeof(Regs), 256 * MB, CAP,
                           sizeof(Screen) + 16384, Bios, sizeof(Bios), 16, 2);
}

static void Prepare(void)
{
    Reset();
    assert(Plan() && Engine.Offset == RING_OFFSET && !Writes);
    /* 448 MiB firmware start less 20 KiB of driver scratch below it */
    assert(Engine.Usable == 448 * MB - 20 * 1024);
    Engine.Memory = &Private;
}

static int Start(void)
{
    return RadeonArubaStart(&Engine, 1366, 768, PITCH, DISPLAY_BYTES);
}

static void Rejections(void)
{
    assert(RadeonArubaBoard(CHIP_ARUBA, 0x1002, 0x990d, 0x1043, 0x21ad));
    assert(!RadeonArubaBoard(CHIP_HAINAN, 0x1002, 0x6660, 0x1043, 0x21ad));
    assert(!RadeonArubaBoard(CHIP_ARUBA, 0x1002, 0x990d, 0x1043, 0x21ae));
    assert(!RadeonArubaBoard(CHIP_ARUBA, 0x1002, 0x9902, 0x1043, 0x21ad));
#define REJECT(Change) do { Reset(); Change; assert(!Plan() && !Writes && !Engine.Offset && !Engine.Usable); } while (0)
    REJECT(R(0x2024) = 0x122f1230);
    REJECT(R(0x2c04)++);
    REJECT(R(0x5428) = 16);
    REJECT(R(0x5428) = 1024);
    REJECT(R(0x1410) = 1);
    REJECT(R(0xd000) |= 1);
    REJECT(R(0xd800) = 1);
    REJECT(R(0xd034) = 0);
    REJECT(R(0x0ec4) = 0x20);
    REJECT(R(0xd00c) += 4);
    REJECT(Bios[24] = 250);
    REJECT(Bios[16] = 6);
    REJECT(Bios[67] = 6);
    REJECT(Bios[70] = 0; Bios[69] = 128); /* driver scratch overlaps */
    REJECT(Bios[67] = 2; Bios[71] = 1);   /* byte offset */
#undef REJECT
    /* An unset start puts firmware and scratch at the top of 512 MiB. */
    Reset();
    Bios[70] = 0;
    assert(Plan() && Engine.Usable == 512 * MB - 32 * 1024 - 20 * 1024);
    Reset();
    assert(!RadeonArubaPlan(&Engine, Regs, 0x10000, CAP, CAP, 1, Bios, sizeof(Bios), 16, 2));
    assert(!RadeonArubaPlan(&Engine, Regs, sizeof(Regs), CAP - 1, CAP, 1, Bios, sizeof(Bios), 16, 2));
    assert(!RadeonArubaPlan(&Engine, Regs, sizeof(Regs), CAP, CAP, CAP, Bios, sizeof(Bios), 16, 2));
    assert(!RadeonArubaPlan(&Engine, Regs, sizeof(Regs), CAP, CAP, 1, Bios, 12, 16, 2));
    assert(!Writes);
#define REFUSE(Change) do { Prepare(); Change; assert(!Start() && !Writes && !Engine.Queue.Memory); } while (0)
    REFUSE(R(0xd000) |= 1);
    REFUSE(R(0x6818)--);
    REFUSE(R(0x6810) += 256);
    REFUSE(R(0x6804) = 2);
    REFUSE(R(0x6e70 + 0xc00) = 1);
    REFUSE(R(0x6834) = 1360);
    assert(!strcmp(Engine.Failure, "CRTC0 scanout validation failed"));
    REFUSE(R(0x1410) = 1);
    REFUSE(R(0x2024) = 0x125f1240);
#undef REFUSE
    puts("PASS identity, VRAM and firmware bounds, ownership and scanout refusals");
}

static void Faults(void)
{
    ULONG Count;
    Prepare();
    Ignore = 0xd004;
    assert(!Start() && Engine.Blocked && !Probes && !Engine.Queue.Memory);
    assert(Restored());
    Prepare();
    Failure = REFUSE_ENABLE;
    assert(!Start() && Engine.Blocked && !Probes && !Engine.Queue.Memory);
    assert(Restored());
    Prepare();
    Failure = BAD_PROBE;
    assert(!Start() && Engine.Blocked && !Copies && Probes == 1);
    assert(Restored());
    Prepare();
    Failure = NO_FENCE;
    assert(!Start() && Engine.Blocked && !Copies && Probes == 1);
    assert(!strcmp(Engine.Failure, "private WRITE or FENCE failed"));
    assert(Restored());
    Prepare();
    Failure = STALL;
    assert(!Start() && Engine.Blocked && !Engine.Uncertain && !Probes);
    assert(!(R(0xd000) & 1) && !Engine.Queue.Memory);
    Count = Writes;
    assert(!Start() && RadeonArubaStop(&Engine) && Count == Writes);
    Prepare();
    assert(Start());
    assert(RadeonArubaStop(&Engine));
    R(0x6834) = 1360;
    assert(RadeonArubaStart(&Engine, 1360, 768, PITCH, DISPLAY_BYTES));
    assert(Probes == 2 && Engine.Queue.Width == 1360 && RadeonArubaReady(&Engine));
    /* Context 0 is the miniport's GART once radeon_drm.c says so, and
     * only then; losing it is as bad as gaining one. */
    Engine.Gart = 1;
    R(0x1410) = 0x11;
    assert(RadeonArubaReady(&Engine));
    R(0x1410) = 0;
    assert(!RadeonArubaReady(&Engine) && Engine.Blocked && !Engine.Queue.Memory);
    Engine.Gart = 0;
    Engine.Blocked = 0;
    assert(RadeonArubaStart(&Engine, 1360, 768, PITCH, DISPLAY_BYTES) && RadeonArubaReady(&Engine));
    R(0x1410) = 1;
    assert(!RadeonArubaReady(&Engine) && Engine.Blocked && !Engine.Queue.Memory);
    R(0x1410) = 0;
    R(0x6834) = 1366;
    assert(Restored());
    /* A mode change: the engine settles after the ring is disabled, the
     * registers go back and DMA0 starts again on the new mode. */
    Prepare();
    assert(Start());
    Failure = SLOW_DISABLE;
    assert(RadeonArubaStop(&Engine) && !Engine.Uncertain && !Engine.Blocked && !Settling);
    assert(Restored());
    assert(Start() && RadeonArubaStop(&Engine) && !Engine.Uncertain);
    assert(Restored());
    /* Handing back must not leave the engine busy for the next owner:
     * framebuf stops and starts DMA0 twice per mode change. */
    Failure = NORMAL;
    assert(Start() && RadeonArubaStop(&Engine) && Start() && !Latched);
    assert(RadeonArubaStop(&Engine) && Restored() && !Latched);
    Prepare();
    assert(Start());
    R(0xd004) = 0x777777;
    Count = Writes;
    assert(!RadeonArubaReady(&Engine) && Engine.Uncertain && Count == Writes);
    puts("PASS rejected MMIO writes, probe corruption, missing fence, hang, slow disable and ownership loss");
}

/* Feed the real display hook to the real encoder via a minimal GDI shim. */
#define _FRAMEBUF_PCH_
#define APIENTRY
#define TRUE 1
#define FALSE 0
#define BMF_32BPP 6
#define BMF_USERMEM 8
#define BMF_NOTSYSMEM 32
#define BMF_UMPDMEM 128
#define STYPE_BITMAP 0
#define XO_TRIVIAL 1
#define DC_TRIVIAL 0
#define DC_RECT 1
#define DC_COMPLEX 3
#define CT_RECTANGLES 0
#define CD_RIGHTDOWN 0
#define CD_LEFTWARDS 1
#define CD_UPWARDS 2
#define CD_ANY 4
#define max(X,Y) ((X) > (Y) ? (X) : (Y))
#define CTL_CODE(Type,Func,Method,Access) (Func)
#define EngAllocMem(Flags,Size,Tag) malloc(Size)
#define EngFreeMem free
#define RtlCopyMemory memcpy
#define min(X,Y) ((X) < (Y) ? (X) : (Y))
typedef int BOOL;
typedef struct { ULONG iSolidColor; } BRUSHOBJ;
typedef ULONG ROP4;
typedef unsigned char *PUCHAR;
typedef FB_RECT RECTL;
typedef struct { int32_t x, y; } POINTL;
/* A complex clip hands out its rectangles sorted for the requested direction. */
typedef struct { ULONG iDComplexity; RECTL rclBounds; ULONG Count, Next, Direction; RECTL Rects[200]; } CLIPOBJ;
typedef struct { ULONG flXlate; } XLATEOBJ;
typedef struct _SURFOBJ SURFOBJ;
#define FB_MAX_WINDOWS 16
#define FB_MAX_STALE 16
typedef struct _WNDOBJ WNDOBJ;
typedef struct
{
    ULONG hDriver, hSurfEng, HasUpload, CompletedUploads, BlitCaps, ShadowLive, FlushedRects;
    ULONG GpuBatches, GpuFailures;
    ULONG ScreenWidth, ScreenHeight, ScreenDelta;
    void *ScreenPtr;
    SURFOBJ *psoShadow;
    WNDOBJ *Windows[FB_MAX_WINDOWS];
    ULONGLONG WindowHandles[FB_MAX_WINDOWS];
    RECTL Stale[FB_MAX_STALE];
    ULONG StaleCount, Presents, StaleSyncs;
    BOOL WindowSprites[FB_MAX_WINDOWS];
} PDEV, *PPDEV;
#define _InterlockedIncrement(P) __atomic_add_fetch((P), 1, __ATOMIC_SEQ_CST)
struct _SURFOBJ
{
    PPDEV dhpdev;
    ULONG iType, iBitmapFormat, hdev, hsurf, fjBitmap, cjBits;
    int32_t lDelta;
    struct { int32_t cx, cy; } sizlBitmap;
    void *pvBits, *pvScan0;
};
typedef ULONG MIX, DWORD;
typedef struct { int Unused; } COLORADJUSTMENT, BLENDOBJ, TRIVERTEX;
typedef void *PVOID;
typedef void VOID;

/* A small 32 bpp GDI engine: SRCCOPY, PATCOPY and BLACKNESS, any clip,
 * reading every source pixel before writing any. Surfaces without bits
 * (the upload tests) only count the call. */
static ULONG Software, FailUpload;
/* win32k's Eng functions re-enter a hooked surface's driver, so the shadow
 * layer must only hand them the unhooked shadow. */
static SURFOBJ *HookedPrimary;
static ULONG *Pixel(SURFOBJ *S, LONG X, LONG Y)
{
    return (ULONG *)((unsigned char *)S->pvScan0 + Y * S->lDelta) + X;
}

static int Covered(const RECTL *R, LONG X, LONG Y)
{
    return X >= R->left && X < R->right && Y >= R->top && Y < R->bottom;
}

static int InClip(const CLIPOBJ *Clip, LONG X, LONG Y)
{
    ULONG I;
    if (!Clip || Clip->iDComplexity == DC_TRIVIAL)
        return 1;
    if (Clip->iDComplexity == DC_RECT)
        return Covered(&Clip->rclBounds, X, Y);
    for (I = 0; I < Clip->Count; ++I)
        if (Covered(&Clip->Rects[I], X, Y))
            return 1;
    return 0;
}

static BOOL EngBitBlt(SURFOBJ *Dst, SURFOBJ *Src, SURFOBJ *Mask, CLIPOBJ *Clip, XLATEOBJ *Xlate,
                      RECTL *Rect, POINTL *Origin, POINTL *MaskPoint, BRUSHOBJ *Brush,
                      POINTL *BrushPoint, ROP4 Rop)
{
    LONG W = Rect->right - Rect->left, H = Rect->bottom - Rect->top, X, Y;
    ULONG *Tmp;
    (void)Mask; (void)Xlate;
    assert(!MaskPoint && !BrushPoint);
    assert(!HookedPrimary || (Dst != HookedPrimary && Src != HookedPrimary));
    ++Software;
    if (!Dst->pvScan0)
        return TRUE;
    assert(Rop == 0xcccc || Rop == 0x0000 || Rop == 0xf0f0);
    Tmp = malloc((size_t)W * H * 4);
    assert(Tmp);
    for (Y = 0; Y < H; ++Y)
        for (X = 0; X < W; ++X)
            Tmp[Y * W + X] =
                Rop == 0xcccc ? *Pixel(Src, Origin->x + X, Origin->y + Y) :
                Rop == 0x0000 ? 0 :
                Brush->iSolidColor != 0xffffffff ? Brush->iSolidColor :
                (ULONG)((X ^ Y) & 1) * 0x777777u;
    for (Y = 0; Y < H; ++Y)
        for (X = 0; X < W; ++X)
            if (InClip(Clip, Rect->left + X, Rect->top + Y))
                *Pixel(Dst, Rect->left + X, Rect->top + Y) = Tmp[Y * W + X];
    free(Tmp);
    return TRUE;
}

static BOOL EngCopyBits(SURFOBJ *Dst, SURFOBJ *Src, CLIPOBJ *Clip, XLATEOBJ *Xlate,
                        RECTL *Rect, POINTL *Origin)
{
    return EngBitBlt(Dst, Src, NULL, Clip, Xlate, Rect, Origin, NULL, NULL, NULL, 0xcccc);
}

/* Horizontal and vertical lines, end point excluded. */
static BOOL EngLineTo(SURFOBJ *S, CLIPOBJ *Clip, BRUSHOBJ *Brush, LONG X1, LONG Y1,
                      LONG X2, LONG Y2, RECTL *Bounds, MIX Mix)
{
    (void)Bounds; (void)Mix;
    assert(X1 == X2 || Y1 == Y2);
    assert(!HookedPrimary || S != HookedPrimary);
    while (X1 != X2 || Y1 != Y2)
    {
        if (InClip(Clip, X1, Y1))
            *Pixel(S, X1, Y1) = Brush->iSolidColor;
        X1 += X2 > X1 ? 1 : X2 < X1 ? -1 : 0;
        Y1 += Y2 > Y1 ? 1 : Y2 < Y1 ? -1 : 0;
    }
    return TRUE;
}
/* Not exercised: the shadow only forwards these and flushes their bounds. */
static ULONG Unexpected;
static BOOL UnexpectedCall(int Unused, ...)
{
    (void)Unused;
    ++Unexpected;
    return FALSE;
}
#define UNEXPECTED(...) UnexpectedCall(0, __VA_ARGS__)
#define EngStretchBltROP(...) UNEXPECTED(__VA_ARGS__)
#define EngAlphaBlend(...) UNEXPECTED(__VA_ARGS__)
#define EngGradientFill(...) UNEXPECTED(__VA_ARGS__)
#define EngTransparentBlt(...) UNEXPECTED(__VA_ARGS__)

static int Before(const RECTL *A, const RECTL *B, ULONG Direction)
{
    int Up = Direction & CD_UPWARDS, Left = Direction & CD_LEFTWARDS;
    if (A->top != B->top)
        return Up ? A->top > B->top : A->top < B->top;
    return Left ? A->left > B->left : A->left < B->left;
}

static ULONG CLIPOBJ_cEnumStart(CLIPOBJ *Clip, BOOL All, ULONG Type, ULONG Direction, ULONG Limit)
{
    ULONG I, J;
    assert(!All && Type == CT_RECTANGLES && !Limit && Clip->iDComplexity == DC_COMPLEX);
    Clip->Next = 0;
    Clip->Direction = Direction;
    if (Direction != CD_ANY)
        for (I = 1; I < Clip->Count; ++I)
            for (J = I; J && Before(&Clip->Rects[J], &Clip->Rects[J - 1], Direction); --J)
            {
                RECTL T = Clip->Rects[J];
                Clip->Rects[J] = Clip->Rects[J - 1];
                Clip->Rects[J - 1] = T;
            }
    return Clip->Count;
}

static BOOL CLIPOBJ_bEnum(CLIPOBJ *Clip, ULONG Size, ULONG *Buffer)
{
    ULONG Max = (Size - sizeof(ULONG)) / sizeof(RECTL), N = 0;
    RECTL *Out = (RECTL *)(Buffer + 1);
    while (N < Max && Clip->Next < Clip->Count)
        Out[N++] = Clip->Rects[Clip->Next++];
    *Buffer = N;
    return Clip->Next < Clip->Count;
}

#include "drm/rdrm_proto.h"
static ULONG DrmIoctl(void *U, ULONG Size, void *Out, ULONG Length, ULONG *Returned);
static ULONG Ioctls, FailBlitAfter;
static ULONG EngDeviceIoControl(ULONG Handle, ULONG Code, void *U, ULONG Size,
                                void *Out, ULONG Length, ULONG *Returned)
{
    ULONG *Limit = Out;
    assert(Handle == 42);
    ++Ioctls;
    if (Code == IOCTL_RADEON_DRM)
        return DrmIoctl(U, Size, Limit, Length, Returned);
    if (Code == IOCTL_FB_BLIT)
    {
        assert(!Limit && !Length);
        if (FailBlitAfter && !--FailBlitAfter)
            return 1;
        if (!RadeonArubaReady(&Engine))
            return 1;
        if (RadeonDmaBlit(&Engine.Queue, U, Size))
            return 0;
        if (Engine.Queue.Fault)
            RadeonArubaStop(&Engine);
        return 1;
    }
    if (Code == IOCTL_FB_QUERY_UPLOAD)
    {
        assert(Length == 4 && Limit);
        if (Engine.Uncertain)
            return 1;
        *Limit = RadeonArubaReady(&Engine) ? FB_MAX_PIXELS : 0;
        *Returned = 4;
        return 0;
    }
    assert(Code == IOCTL_FB_UPLOAD && !Limit && !Length);
    if (FailUpload || !RadeonArubaReady(&Engine))
        return 1;
    if (RadeonDmaUpload(&Engine.Queue, U, Size))
        return 0;
    assert(Engine.Queue.Fault);
    RadeonArubaStop(&Engine);
    return 1;
}
/* win32k's window objects, for present.c: a client rectangle and its
 * visible part as a clip. */
#define CALLBACK
#define WOC_DELETE 0x20
#define WO_RGN_CLIENT 0x2
#define WO_SPRITE_NOTIFY 0x80
#define WOC_SPRITE_OVERLAP 0x80
#define WOC_SPRITE_NO_OVERLAP 0x100
#define ULONG_PTR uintptr_t
typedef void *HWND;
typedef ULONG FLONG;
typedef void (*WNDOBJCHANGEPROC)(WNDOBJ *, FLONG);
struct _WNDOBJ
{
    CLIPOBJ coClient;
    PVOID pvConsumer;
    RECTL rclClient;
    SURFOBJ *psoOwner;
    HWND Hwnd;
    WNDOBJCHANGEPROC Change;
    ULONG Deleted;
};
static WNDOBJ *CreatedWindow;
static ULONG FailCreate;
static WNDOBJ *EngCreateWnd(SURFOBJ *Surface, HWND Hwnd, WNDOBJCHANGEPROC Change, FLONG Flags, int Format)
{
    WNDOBJ *W;
    assert(Flags == (WO_RGN_CLIENT | WO_SPRITE_NOTIFY) && !Format && Surface->hsurf == 2);
    if (FailCreate)
        return (WNDOBJ *)-1;
    W = calloc(1, sizeof(*W));
    assert(W);
    W->psoOwner = Surface;
    W->Hwnd = Hwnd;
    W->Change = Change;
    W->coClient.iDComplexity = DC_TRIVIAL;
    CreatedWindow = W;
    return W;
}
/* Drivers call it from escapes only; never from WOC_DELETE. */
static inline void EngDeleteWnd(WNDOBJ *W) { W->Deleted = 1; }
/* GDI deletes a WNDOBJ (its window goes, or the display mode changes):
 * WOC_DELETE to the driver, which must not delete it itself, then GDI
 * frees it. */
static void GdiDeleteWnd(WNDOBJ *W)
{
    W->Change(W, WOC_DELETE);
    assert(!W->Deleted);
    if (CreatedWindow == W)
        CreatedWindow = NULL;
    free(W);
}
static void WNDOBJ_vSetConsumer(WNDOBJ *W, PVOID Consumer) { W->pvConsumer = Consumer; }
static ULONG WNDOBJ_cEnumStart(WNDOBJ *W, ULONG Type, ULONG Direction, ULONG Limit)
{
    return CLIPOBJ_cEnumStart(&W->coClient, FALSE, Type, Direction, Limit);
}
static BOOL WNDOBJ_bEnum(WNDOBJ *W, ULONG Size, ULONG *Buffer)
{
    return CLIPOBJ_bEnum(&W->coClient, Size, Buffer);
}
/* IOCTL_RADEON_DRM as rdrm.c and RadeonDrmPresent answer PRESENT; buffer
 * handle 5 is HEAP_GPU. Busy answers EBUSY that many times first. */
static ULONG DrmBusy, DrmRequests, DrmRectsSeen;
#include "../../displays/framebuf/shadow.c"
#include "../../displays/framebuf/upload.c"
#include "../../displays/framebuf/present.c"

static ULONG DrmIoctl(void *U, ULONG Size, void *Out, ULONG Length, ULONG *Returned)
{
    RDRM_HEADER *H = U;
    RDRM_PRESENT *P = (RDRM_PRESENT *)(H + 1);
    RDRM_RECT *R = (RDRM_RECT *)(P + 1);
    FB_RECT Rects[RDRM_MAX_PRESENT_RECTS];
    ULONG I;
    assert(Out == U && Length >= Size && Size >= sizeof(*H) + sizeof(*P));
    assert(H->Protocol == RDRM_PROTOCOL && H->Command == RDRM_CMD_PRESENT);
    assert(H->Size == Size - sizeof(*H) && Size == sizeof(*H) + sizeof(*P) + P->Count * sizeof(*R));
    assert(P->Count >= 1 && P->Count <= RDRM_MAX_PRESENT_RECTS);
    ++DrmRequests;
    *Returned = sizeof(*H);
    if (DrmBusy)
    {
        --DrmBusy;
        H->Result = -RDRM_EBUSY;
        return 0;
    }
    for (I = 0; I < P->Count; ++I)
    {
        /* rdrm.c's bounds check: inside the buffer placed at (X, Y). */
        assert(R[I].Left >= P->X && R[I].Top >= P->Y && R[I].Left < R[I].Right && R[I].Top < R[I].Bottom &&
               R[I].Right <= P->X + (LONG)P->Width && R[I].Bottom <= P->Y + (LONG)P->Height);
        Rects[I] = (FB_RECT){R[I].Left, R[I].Top, R[I].Right, R[I].Bottom};
    }
    DrmRectsSeen += P->Count;
    H->Result = P->Handle != 5 ? -RDRM_ENOENT :
                RadeonDmaPresent(&Engine.Queue, HEAP_GPU, P->Pitch, P->X, P->Y, Rects, P->Count) ?
                0 : -RDRM_EINVAL;
    return 0;
}

static void Display(const char *FileName)
{
    static ULONG Image[768][1408];
    PPDEV Dev = calloc(1, sizeof(*Dev));
    RECTL Rect = {0, 0, 1366, 768};
    POINTL Origin = {0, 0};
    SURFOBJ Src = {0}, Dst = {0};
    ULONG I, J;
    assert(Dev);
    Dev->hDriver = 42;
    Dev->hSurfEng = 2;
    Dev->HasUpload = 1;
    Dst.dhpdev = Dev;
    Dst.hsurf = 2;
    Dst.hdev = Src.hdev = 1;
    Src.hsurf = 1;
    Src.iBitmapFormat = BMF_32BPP;
    Src.pvBits = Src.pvScan0 = Image;
    Src.cjBits = sizeof(Image);
    Src.lDelta = PITCH;
    Dst.sizlBitmap.cx = Src.sizlBitmap.cx = 1366;
    Dst.sizlBitmap.cy = Src.sizlBitmap.cy = 768;
    if (FileName)
    {
        FILE *File = fopen(FileName, "rb");
        assert(File && fread(Image, 1, sizeof(Image), File) == sizeof(Image));
        assert(fgetc(File) == EOF);
        fclose(File);
    }
    else
        for (I = 0; I < 768; ++I)
            for (J = 0; J < 1366; ++J)
                Image[I][J] = I * 1408 + J;

    Prepare();
    memset(Screen, 0xa5, sizeof(Screen));
    assert(Start() && RadeonArubaReady(&Engine) && !Start());
    assert(!Copies && Probes == 1 && Screen[0][0] == 0xa5a5a5a5);
    Failure = LATE_RPTR;
#define BLIT() DrvBitBlt(&Dst, &Src, NULL, NULL, NULL, &Rect, &Origin, NULL, NULL, NULL, 0xcccc)
    assert(BLIT() && Copies == 1536 && !Software);
    assert(Dev->CompletedUploads == Copies);
    for (I = 0; I < 768; ++I)
    {
        assert(!memcmp(Screen[I], Image[I], 1366 * 4));
        for (J = 1366; J < 1408; ++J)
            assert(Screen[I][J] == 0xa5a5a5a5);
    }
    assert(RadeonArubaStop(&Engine) && !RadeonArubaReady(&Engine));
    assert(Restored());
    assert(Start() && Probes == 2);
    /* A 300x300 compatible bitmap models the default wglgears window.
     * The per-display counter must survive a queue restart. */
    Rect.right = Rect.bottom = 300;
    assert(BLIT() && Copies == 1536 + 300 && !Software);
    assert(Dev->CompletedUploads == Copies);
    Src.pvScan0 = Image[767];
    Src.lDelta = -(int32_t)PITCH;
    Rect.bottom = 2;
    Rect.right = 119;
    Origin.x = 5;
    assert(BLIT() && Copies == 1838 && !Software);
    assert(!memcmp(Screen[1], &Image[766][5], 119 * 4));
    Src.fjBitmap = BMF_USERMEM;
    assert(BLIT() && Software == 1 && Copies == 1838);
    Src.fjBitmap = 0;
    FailUpload = 1;
    assert(!BLIT() && Software == 1);
    FailUpload = 0;
    Failure = NO_FENCE;
    assert(BLIT() && Software == 2 && Engine.Blocked && !Engine.Uncertain);
    assert(!Start() && Restored());
    Prepare();
    assert(Start());
    Failure = STALL;
    assert(!BLIT() && Software == 2 && Engine.Uncertain);
    assert(Dev->CompletedUploads == 1838);
    assert(!Start() && !(R(0xd000) & 1));
    free(Dev);
    puts("PASS probe, 1536 panel and 300 window uploads, padding, drain, restore, restart, bottom-up and fault fallback");
}

/* The primary drawn through the shadow: GDI's result lands in ShadowBits,
 * and the framebuffer (Screen, a different pitch) must equal it after every
 * call, whether the GPU repeated the operation or the CPU copied it. */
static ULONG Old[768][1366], Want[768][1366], ShadowBits[768][1366];

static void Pattern(void)
{
    ULONG Y, X;
    for (Y = 0; Y < 768; ++Y)
        for (X = 0; X < 1408; ++X)
        {
            Screen[Y][X] = X < 1366 ? (Y << 16 | X) ^ 0x5a000000u : 0xa5a5a5a5u;
            if (X < 1366)
                ShadowBits[Y][X] = Screen[Y][X];
        }
    memcpy(Old, ShadowBits, sizeof(Old));
    memcpy(Want, ShadowBits, sizeof(Want));
}

static void Expect(const RECTL *Rect, const CLIPOBJ *Clip, LONG Dx, LONG Dy, int Fill, ULONG Color)
{
    LONG X, Y;
    for (Y = Rect->top; Y < Rect->bottom; ++Y)
        for (X = Rect->left; X < Rect->right; ++X)
            if (InClip(Clip, X, Y))
                Want[Y][X] = Fill ? Color : Old[Y + Dy][X + Dx];
}

/* Shadow equals the reference, the framebuffer equals the shadow, and the
 * row padding beyond the visible width is untouched. */
static void Same(void)
{
    ULONG Y, X;
    assert(!memcmp(ShadowBits, Want, sizeof(Want)));
    for (Y = 0; Y < 768; ++Y)
    {
        assert(!memcmp(Screen[Y], Want[Y], 1366 * 4));
        for (X = 1366; X < 1408; ++X)
            assert(Screen[Y][X] == 0xa5a5a5a5u);
    }
}

static void Blits(void)
{
    static const LONG Shifts[][2] = {
        {0, 5}, {0, -5}, {40, 0}, {-40, 0}, {8, 0}, {-8, 0}, {-300, -200}, {7, 1}, {1365, 0},
    };
    PPDEV Dev = calloc(1, sizeof(*Dev));
    SURFOBJ Dst = {0}, Shadow = {0}, Memory = {0};
    BRUSHOBJ Brush = {0x00123456};
    CLIPOBJ *Clip = calloc(1, sizeof(*Clip));
    static ULONG Bitmap[64][100];
    RECTL Rect;
    POINTL Origin;
    ULONG I, Calls, Flushes, Packets, Batches, Failures;
    assert(Dev && Clip);
    Dev->hDriver = 42;
    Dev->hSurfEng = 2;
    Dev->BlitCaps = FB_BLIT_COPY | FB_BLIT_FILL;
    Dev->ScreenWidth = 1366;
    Dev->ScreenHeight = 768;
    Dev->ScreenDelta = PITCH;
    Dev->ScreenPtr = Screen;
    Dev->ShadowLive = 1;
    Dev->psoShadow = &Shadow;
    Shadow.dhpdev = Dst.dhpdev = Dev;
    Shadow.hsurf = 3;
    Dst.hsurf = 2;
    Shadow.hdev = Dst.hdev = 1;
    Shadow.iBitmapFormat = Dst.iBitmapFormat = BMF_32BPP;
    Shadow.sizlBitmap.cx = Dst.sizlBitmap.cx = 1366;
    Shadow.sizlBitmap.cy = Dst.sizlBitmap.cy = 768;
    Shadow.lDelta = Dst.lDelta = 1366 * 4;
    Shadow.pvBits = Shadow.pvScan0 = Dst.pvBits = Dst.pvScan0 = ShadowBits;
    Memory.hsurf = 7;
    Memory.iBitmapFormat = BMF_32BPP;
    Memory.sizlBitmap.cx = 100;
    Memory.sizlBitmap.cy = 64;
    Memory.lDelta = 400;
    Memory.pvBits = Memory.pvScan0 = Bitmap;
    for (I = 0; I < 6400; ++I)
        Bitmap[I / 100][I % 100] = 0xb0000000u | I;
    /* A device that is not registered stays on the upload path. */
    assert(!FbShadowDevice(&Dst, NULL));
    FbShadows[0] = Dev;
    HookedPrimary = &Dst;
    assert(FbShadowDevice(&Dst, NULL) == Dev && FbShadowDevice(&Memory, &Dst) == Dev);
    assert(!FbShadowDevice(&Shadow, &Memory));
#define COPY() DrvBitBlt(&Dst, &Dst, NULL, Clip, NULL, &Rect, &Origin, NULL, NULL, NULL, 0xcccc)
#define FILL(R) DrvBitBlt(&Dst, NULL, NULL, Clip, NULL, &Rect, NULL, NULL, &Brush, NULL, (R))
#define GPU_ONLY() assert(Dev->FlushedRects == Flushes && Moves + Copies > Packets && \
                         Dev->GpuBatches > Batches && Dev->GpuFailures == Failures)
#define MARK() (Flushes = Dev->FlushedRects, Packets = Moves + Copies, \
                Batches = Dev->GpuBatches, Failures = Dev->GpuFailures)

    /* A COPY that reads back wrong leaves blits off but uploads on. */
    Prepare();
    Failure = BAD_COPY;
    assert(Start() && !Engine.Queue.CanCopy && RadeonArubaReady(&Engine));
    {
        FB_BLIT B = {FB_BLIT_FILL, 1, 0, 0, 1, {{0, 0, 10, 10}}};
        assert(!RadeonDmaBlit(&Engine.Queue, &B, FIELD_OFFSET(FB_BLIT, Rects) + sizeof(FB_RECT)));
    }
    assert(RadeonArubaStop(&Engine));

    Prepare();
    assert(Start() && Engine.Queue.CanCopy && Probes == 1);
    assert(Private.Scratch[0] == 0xc0b1e5ed && Private.Scratch[2] == 0xc0b1e5ed);

    /* Fills wider than one inline packet, unclipped and rectangle-clipped,
     * reach the framebuffer through the GPU alone. */
    Pattern();
    Rect = (RECTL){10, 20, 1210, 500};
    Clip->iDComplexity = DC_TRIVIAL;
    MARK();
    assert(FILL(0xf0f0));
    GPU_ONLY();
    Expect(&Rect, Clip, 0, 0, 1, 0x00123456);
    Same();
    memcpy(Old, ShadowBits, sizeof(Old));
    Clip->iDComplexity = DC_RECT;
    Clip->rclBounds = (RECTL){100, 0, 200, 700};
    MARK();
    assert(FILL(0x0000));
    GPU_ONLY();
    Expect(&Rect, Clip, 0, 0, 1, 0);
    Same();
    /* A pattern brush is drawn by GDI and copied by the CPU. */
    Brush.iSolidColor = 0xffffffff;
    MARK();
    assert(FILL(0xf0f0) && Dev->FlushedRects == Flushes + 1 && Moves + Copies == Packets);
    memcpy(Want, ShadowBits, sizeof(Want));
    Same();
    Brush.iSolidColor = 0x00123456;

    /* Overlapping moves in every direction, the whole visible width too. */
    for (I = 0; I < sizeof(Shifts) / sizeof(Shifts[0]); ++I)
    {
        LONG Dx = Shifts[I][0], Dy = Shifts[I][1];
        Pattern();
        Rect.left = Dx < 0 ? -Dx : 0;
        Rect.top = Dy < 0 ? -Dy : 0;
        Rect.right = 1366 - (Dx > 0 ? Dx : 0);
        Rect.bottom = 768 - (Dy > 0 ? Dy : 0);
        Origin.x = Rect.left + Dx;
        Origin.y = Rect.top + Dy;
        Clip->iDComplexity = DC_TRIVIAL;
        MARK();
        assert(COPY());
        GPU_ONLY();
        Expect(&Rect, Clip, Dx, Dy, 0, 0);
        Same();
    }
    /* DrvCopyBits takes the same GPU path. */
    Pattern();
    Rect = (RECTL){0, 100, 1366, 768};
    Origin = (POINTL){0, 0};
    MARK();
    assert(DrvCopyBits(&Dst, &Dst, Clip, NULL, &Rect, &Origin));
    GPU_ONLY();
    Expect(&Rect, Clip, 0, -100, 0, 0);
    Same();

    /* A same-row move narrower than FB_MIN_SHIFT is copied by the CPU. */
    Pattern();
    Rect = (RECTL){0, 0, 600, 100};
    Origin = (POINTL){3, 0};
    MARK();
    assert(COPY() && Dev->FlushedRects == Flushes + 1 && Moves + Copies == Packets);
    Expect(&Rect, Clip, 3, 0, 0, 0);
    Same();

    /* 120 clip tiles over an overlapping move need two batches and the
     * enumeration order; any other order reads overwritten pixels. */
    Pattern();
    Clip->iDComplexity = DC_COMPLEX;
    Clip->Count = 0;
    for (I = 0; I < 120; ++I)
        Clip->Rects[Clip->Count++] = (RECTL){(I % 12) * 100 + 3, (I / 12) * 70 + 1,
                                             (I % 12) * 100 + 100, (I / 12) * 70 + 70};
    Clip->rclBounds = (RECTL){3, 1, 1200, 700};
    Rect = (RECTL){33, 41, 1366, 700};
    Origin = (POINTL){0, 0};
    Calls = Ioctls;
    MARK();
    assert(COPY() && Ioctls == Calls + 2);
    GPU_ONLY();
    Expect(&Rect, Clip, -33, -41, 0, 0);
    Same();

    /* The second batch refused after the first moved pixels: the CPU copy
     * of the shadow repairs the framebuffer. */
    Pattern();
    FailBlitAfter = 2;
    MARK();
    assert(COPY() && Dev->FlushedRects == Flushes + 1 && !FailBlitAfter);
    assert(Dev->GpuBatches == Batches + 1 && Dev->GpuFailures == Failures + 1);
    Expect(&Rect, Clip, -33, -41, 0, 0);
    Same();

    /* Memory to screen is copied by the CPU, without the upload queue;
     * screen to memory reads the shadow and writes no framebuffer. */
    Pattern();
    Clip->iDComplexity = DC_TRIVIAL;
    Rect = (RECTL){500, 300, 600, 364};
    Origin = (POINTL){0, 0};
    Calls = Ioctls;
    MARK();
    assert(DrvBitBlt(&Dst, &Memory, NULL, Clip, NULL, &Rect, &Origin, NULL, NULL, NULL, 0xcccc));
    assert(Ioctls == Calls && Dev->FlushedRects == Flushes + 1);
    for (I = 0; I < 6400; ++I)
        Want[300 + I / 100][500 + I % 100] = Bitmap[I / 100][I % 100];
    Same();
    Rect = (RECTL){0, 0, 100, 64};
    Origin = (POINTL){10, 20};
    MARK();
    assert(DrvBitBlt(&Memory, &Dst, NULL, Clip, NULL, &Rect, &Origin, NULL, NULL, NULL, 0xcccc));
    assert(Ioctls == Calls && Dev->FlushedRects == Flushes);
    assert(Bitmap[0][0] == Want[20][10] && Bitmap[63][99] == Want[83][109]);

    /* Lines: both end points are covered by the copy. */
    Pattern();
    Brush.iSolidColor = 0x00abcdef;
    assert(DrvLineTo(&Dst, Clip, &Brush, 900, 10, 900, 400, NULL, 0));
    assert(DrvLineTo(&Dst, Clip, &Brush, 1365, 767, 1000, 767, NULL, 0));
    for (I = 10; I < 400; ++I)
        Want[I][900] = 0x00abcdef;
    for (I = 1001; I <= 1365; ++I)
        Want[767][I] = 0x00abcdef;
    Same();
    Brush.iSolidColor = 0x00123456;

    /* While the framebuffer belongs to someone else nothing is written;
     * GDI keeps drawing on the shadow. */
    Pattern();
    Dev->ShadowLive = 0;
    Rect = (RECTL){0, 0, 1366, 768};
    MARK();
    assert(FILL(0xf0f0) && Moves + Copies == Packets);
    assert(ShadowBits[0][0] == 0x00123456 && Screen[0][0] == Old[0][0]);
    Dev->ShadowLive = 1;
    FbShadowFlush(Dev, &Rect, NULL);
    Expect(&Rect, Clip, 0, 0, 1, 0x00123456);
    Same();

    /* A hang retires the queue; the CPU copy keeps the display right. */
    Pattern();
    Rect = (RECTL){0, 0, 1000, 700};
    Origin = (POINTL){0, 10};
    Failure = STALL_BLIT;
    MARK();
    assert(COPY() && Dev->FlushedRects == Flushes + 1 && !RadeonArubaReady(&Engine));
    Expect(&Rect, Clip, 0, 10, 0, 0);
    Same();
    Failure = NORMAL;
    Pattern();
    MARK();
    assert(FILL(0x0000) && Dev->FlushedRects == Flushes + 1);
    Expect(&Rect, Clip, 0, 0, 1, 0);
    Same();
    assert(!Unexpected);
#undef COPY
#undef FILL
#undef GPU_ONLY
#undef MARK
    FbShadows[0] = NULL;
    HookedPrimary = NULL;
    free(Clip);
    free(Dev);
    puts("PASS shadow: GPU fills and moves in 9 directions, clip order over batches, CPU copy for the rest, partial-batch repair, inactive framebuffer and hang");
}

/* A rendered frame, from a heap buffer to screen rectangles on DMA0. */
static void Presents(void)
{
    /* A 300 x 200 buffer, rows of 320 pixels, shown at (500, 400). */
    const ULONG BufPitch = 1280;
    const FB_RECT Two[2] = {{500, 400, 800, 450}, {600, 450, 650, 600}};
    FB_RECT Bad[1];
    ULONG I, X, Y, Rows;
    Prepare();
    assert(!RadeonDmaPresent(&Engine.Queue, HEAP_GPU, BufPitch, 500, 400, Two, 2)); /* unbound */
    assert(Start() && Engine.Queue.CanCopy);
    for (I = 0; I < 320 * 200; ++I)
        Heap[I] = 0xc3000000u | I;
    memset(Screen, 0xa5, sizeof(Screen));
    assert(RadeonDmaPresent(&Engine.Queue, HEAP_GPU, BufPitch, 500, 400, Two, 2));
    assert(Presented == 50 + 150 && !Moves && !Engine.Queue.Fault);
    for (Y = 0; Y < 768; ++Y)
        for (X = 0; X < 1408; ++X)
        {
            ULONG Want = 0xa5a5a5a5u;
            for (I = 0; I < 2; ++I)
                if ((LONG)X >= Two[I].left && (LONG)X < Two[I].right &&
                    (LONG)Y >= Two[I].top && (LONG)Y < Two[I].bottom)
                    Want = Heap[(Y - 400) * 320 + X - 500];
            assert(Screen[Y][X] == Want);
        }
    /* A full panel of rows needs several ring batches. */
    {
        FB_RECT All = {0, 0, 1366, 768};
        memset(Screen, 0, sizeof(Screen));
        Rows = Presented;
        assert(RadeonDmaPresent(&Engine.Queue, HEAP_GPU, 1366 * 4, 0, 0, &All, 1));
        assert(Presented == Rows + 768);
        assert(Screen[767][1365] == Heap[767 * 1366 + 1365] && Screen[0][0] == Heap[0]);
        assert(Screen[767][1366] == 0);
    }
    /* Refusals queue nothing. */
    Rows = Presented;
#define REFUSE(Change) do { Bad[0] = Two[0]; Change; \
        assert(!RadeonDmaPresent(&Engine.Queue, HEAP_GPU, BufPitch, 500, 400, Bad, 1)); } while (0)
    REFUSE(Bad[0].left = -1);
    REFUSE(Bad[0].top = -1);
    REFUSE(Bad[0].right = 1367);
    REFUSE(Bad[0].bottom = 769);
    REFUSE(Bad[0].right = Bad[0].left);
    REFUSE(Bad[0].bottom = Bad[0].top);
    REFUSE(Bad[0].left = 499);                  /* left of the buffer */
    REFUSE(Bad[0].top = 399);                   /* above the buffer */
#undef REFUSE
    assert(!RadeonDmaPresent(&Engine.Queue, HEAP_GPU + 2, BufPitch, 500, 400, Two, 1));
    assert(!RadeonDmaPresent(&Engine.Queue, HEAP_GPU, BufPitch + 2, 500, 400, Two, 1));
    assert(!RadeonDmaPresent(&Engine.Queue, HEAP_GPU, 0, 500, 400, Two, 1));
    assert(!RadeonDmaPresent(&Engine.Queue, HEAP_GPU, BufPitch, 500, 400, Two, 0));
    assert(!RadeonDmaPresent(&Engine.Queue, HEAP_GPU, BufPitch, 500, 400, NULL, 1));
    assert(!RadeonDmaPresent(&Engine.Queue, HEAP_GPU, BufPitch, 500, 400, Two, FB_MAX_RECTS + 1));
    assert(!RadeonDmaPresent(&Engine.Queue, (1ull << 40), BufPitch, 500, 400, Two, 1));
    /* A source on the screen itself, at its start and overlapping its end. */
    assert(!RadeonDmaPresent(&Engine.Queue, FB_BASE, BufPitch, 500, 400, Two, 1));
    assert(!RadeonDmaPresent(&Engine.Queue, FB_BASE + PITCH * 768 - 4096, BufPitch, 500, 400, Two, 1));
    assert(Presented == Rows && !Engine.Queue.Fault);
    /* A copy engine that read back wrong at the probe copies nothing. */
    Engine.Queue.CanCopy = 0;
    assert(!RadeonDmaPresent(&Engine.Queue, HEAP_GPU, BufPitch, 500, 400, Two, 2));
    Engine.Queue.CanCopy = 1;
    /* A hang faults the queue. */
    Failure = STALL;
    assert(!RadeonDmaPresent(&Engine.Queue, HEAP_GPU, BufPitch, 500, 400, Two, 2));
    assert(Engine.Queue.Fault);
    assert(!RadeonDmaPresent(&Engine.Queue, HEAP_GPU, BufPitch, 500, 400, Two, 2));
    Failure = NORMAL;
    puts("PASS present: heap buffer rows to screen rectangles, batches, refusals and hang");
}

/* What the framebuffer shows: Screen, visible width only. */
static void Truth(void)
{
    ULONG Y;
    for (Y = 0; Y < 768; ++Y)
        memcpy(Want[Y], Screen[Y], 1366 * 4);
    memcpy(Old, Want, sizeof(Old));
}

/* The shadow catches up wherever it is still stale; then both must match. */
static void Settle(PPDEV Dev)
{
    RECTL All = {0, 0, 1366, 768};
    FbStaleSync(Dev, &All, NULL);
    assert(!Dev->StaleCount);
    Same();
}

/* An OpenGL window shown by the GPU: WNDOBJ setup, clipped present, and
 * GDI drawing next to, over and from what the GPU wrote. */
static void Windowed(void)
{
    PPDEV Dev = calloc(1, sizeof(*Dev));
    SURFOBJ Dst = {0}, Shadow = {0}, Memory = {0};
    BRUSHOBJ Brush = {0x00654321};
    CLIPOBJ *Clip = calloc(1, sizeof(*Clip));
    static ULONG Bitmap[64][100];
    ULONGLONG Hwnd = 0x10020, Other = 0x30040;
    RDRM_PRESENT_WINDOW Req;
    WNDOBJ *W;
    RECTL Rect;
    POINTL Origin;
    LONG X, Y;
    ULONG I, Requests;
    assert(Dev && Clip);
    Dev->hDriver = 42;
    Dev->hSurfEng = 2;
    Dev->ScreenWidth = 1366;
    Dev->ScreenHeight = 768;
    Dev->ScreenDelta = PITCH;
    Dev->ScreenPtr = Screen;
    Dev->ShadowLive = 1;
    Dev->psoShadow = &Shadow;
    Shadow.dhpdev = Dst.dhpdev = Dev;
    Shadow.hsurf = 3;
    Dst.hsurf = 2;
    Shadow.hdev = Dst.hdev = 1;
    Shadow.iBitmapFormat = Dst.iBitmapFormat = BMF_32BPP;
    Shadow.sizlBitmap.cx = Dst.sizlBitmap.cx = 1366;
    Shadow.sizlBitmap.cy = Dst.sizlBitmap.cy = 768;
    Shadow.lDelta = Dst.lDelta = 1366 * 4;
    Shadow.pvBits = Shadow.pvScan0 = Dst.pvBits = Dst.pvScan0 = ShadowBits;
    Memory.hsurf = 7;
    Memory.iBitmapFormat = BMF_32BPP;
    Memory.sizlBitmap.cx = 100;
    Memory.sizlBitmap.cy = 64;
    Memory.lDelta = 400;
    Memory.pvBits = Memory.pvScan0 = Bitmap;
    FbShadows[0] = Dev;
    HookedPrimary = &Dst;
    Prepare();
    assert(Start() && Engine.Queue.CanCopy);
    Pattern();

    /* Setup needs GPU blits, a 64-bit handle and a free slot. */
    assert(!FbWindowSetup(Dev, &Dst, sizeof(Hwnd), &Hwnd));
    Dev->BlitCaps = FB_BLIT_COPY | FB_BLIT_FILL;
    assert(!FbWindowSetup(Dev, &Dst, 4, &Hwnd));
    FailCreate = 1;
    assert(!FbWindowSetup(Dev, &Dst, sizeof(Hwnd), &Hwnd) && !Dev->Windows[0]);
    FailCreate = 0;
    assert(FbWindowSetup(Dev, &Dst, sizeof(Hwnd), &Hwnd));
    W = CreatedWindow;
    assert(W->pvConsumer == Dev && W->Hwnd == (HWND)(uintptr_t)Hwnd && Dev->Windows[0] == W);
    assert(FbWindowSetup(Dev, &Dst, sizeof(Hwnd), &Hwnd) && CreatedWindow == W);

    /* A 320 x 200 client at (500, 400). Another window covers its middle,
     * leaving three visible pieces; the buffer is 300 x 200. */
    W->rclClient = (RECTL){500, 400, 820, 600};
    W->coClient.iDComplexity = DC_COMPLEX;
    W->coClient.rclBounds = W->rclClient;
    W->coClient.Count = 3;
    W->coClient.Rects[0] = (RECTL){500, 400, 820, 450};
    W->coClient.Rects[1] = (RECTL){500, 450, 600, 600};
    W->coClient.Rects[2] = (RECTL){700, 450, 820, 600};
    for (I = 0; I < 320 * 200; ++I)
        Heap[I] = 0xd1000000u | I;
    Req = (RDRM_PRESENT_WINDOW){Hwnd, 5, 1280, 300, 200};
    assert(!FbPresent(Dev, sizeof(Req) - 1, &Req));
    /* A window this PDEV does not track: the ICD is to set it up. */
    Req.Window = Other;
    assert(FbPresent(Dev, sizeof(Req), &Req) == RDRM_PRESENT_SETUP);
    Req.Window = Hwnd;
    DrmBusy = 3;
    Requests = DrmRequests;
    assert(FbPresent(Dev, sizeof(Req), &Req));
    assert(DrmRequests == Requests + 4 && Dev->Presents == 1);
    /* Exactly the visible pieces of the buffer, cut at its width. */
    for (Y = 0; Y < 768; ++Y)
        for (X = 0; X < 1366; ++X)
        {
            int Shown = X >= 500 && X < 800 && Y >= 400 && Y < 600 &&
                        (Y < 450 || X < 600 || X >= 700);
            assert(Screen[Y][X] == (Shown ? Heap[(Y - 400) * 320 + X - 500] : Old[Y][X]));
        }
    assert(!memcmp(ShadowBits, Old, sizeof(Old)) && Dev->StaleCount == 3);
    Truth();

    /* Reading the screen gets the GPU's pixels (GetPixel, a screenshot). */
    Rect = (RECTL){0, 0, 100, 64};
    Origin = (POINTL){480, 420};
    assert(DrvCopyBits(&Memory, &Dst, NULL, NULL, &Rect, &Origin));
    for (Y = 0; Y < 64; ++Y)
        for (X = 0; X < 100; ++X)
            assert(Bitmap[Y][X] == Want[420 + Y][480 + X]);
    /* A move out of the window carries the GPU's pixels. */
    Clip->iDComplexity = DC_TRIVIAL;
    Rect = (RECTL){100, 100, 300, 250};
    Origin = (POINTL){550, 380};
    assert(DrvBitBlt(&Dst, &Dst, NULL, Clip, NULL, &Rect, &Origin, NULL, NULL, NULL, 0xcccc));
    Expect(&Rect, Clip, 450, 280, 0, 0);
    /* A fill over part of the window: what it leaves stays the GPU's. */
    Rect = (RECTL){520, 500, 760, 520};
    assert(DrvBitBlt(&Dst, NULL, NULL, Clip, NULL, &Rect, NULL, NULL, &Brush, NULL, 0xf0f0));
    Expect(&Rect, Clip, 0, 0, 1, 0x00654321);
    /* So does a line through it. */
    assert(DrvLineTo(&Dst, Clip, &Brush, 510, 410, 810, 410, NULL, 0x0d));
    Rect = (RECTL){510, 410, 810, 411};
    Expect(&Rect, Clip, 0, 0, 1, 0x00654321);
    assert(Dev->StaleCount && Dev->StaleSyncs);
    Settle(Dev);

    /* The next frame over the same window replaces its stale pieces. */
    Pattern();
    assert(FbPresent(Dev, sizeof(Req), &Req) && FbPresent(Dev, sizeof(Req), &Req));
    assert(Dev->StaleCount == 3);
    Truth();
    Settle(Dev);
    /* More pieces than the list holds become one rectangle around them. */
    Pattern();
    for (I = 0; I < 40; ++I)
    {
        RECTL Piece = {(LONG)I * 30, (LONG)I * 15, (LONG)I * 30 + 10, (LONG)I * 15 + 5};
        for (Y = Piece.top; Y < Piece.bottom; ++Y)
            for (X = Piece.left; X < Piece.right; ++X)
                Screen[Y][X] = 0xe0000000u | I;
        FbStaleAdd(Dev, &Piece);
        assert(Dev->StaleCount <= FB_MAX_STALE);
    }
    Truth();
    Settle(Dev);
    /* Without the framebuffer nothing is presented. */
    Dev->ShadowLive = 0;
    assert(!FbPresent(Dev, sizeof(Req), &Req));
    Dev->ShadowLive = 1;
    /* Nor while a sprite (GDI's software pointer) is over the window: the
     * copy would overwrite it, and GDI excludes it from what it draws. GDI
     * says so with WOC_SPRITE_OVERLAP, as Windows does for WO_SPRITE_NOTIFY;
     * a sprite elsewhere does not stop the window's presents. */
    Requests = DrmRequests;
    W->Change(W, WOC_SPRITE_OVERLAP);
    assert(!FbPresent(Dev, sizeof(Req), &Req) && DrmRequests == Requests);
    W->Change(W, WOC_SPRITE_NO_OVERLAP);
    Pattern();
    assert(FbPresent(Dev, sizeof(Req), &Req) && DrmRequests == Requests + 1);
    Truth();
    Settle(Dev);

    /* A miniport that stays busy or refuses: no stale pieces, not shown. */
    Requests = DrmRequests;
    DrmBusy = FB_PRESENT_RETRIES + 5;
    assert(!FbPresent(Dev, sizeof(Req), &Req) && DrmRequests == Requests + FB_PRESENT_RETRIES);
    DrmBusy = 0;
    Req.Handle = 6;
    assert(!FbPresent(Dev, sizeof(Req), &Req) && !Dev->StaleCount);
    Req.Handle = 5;
    /* A window off the screen or smaller than nothing presents nothing. */
    W->rclClient = (RECTL){1400, 0, 1700, 200};
    Requests = DrmRequests;
    assert(FbPresent(Dev, sizeof(Req), &Req) && DrmRequests == Requests);
    /* Many visible pieces go out in batches of RDRM_MAX_PRESENT_RECTS. */
    W->rclClient = (RECTL){0, 0, 300, 200};
    W->coClient.Count = 150;
    for (I = 0; I < 150; ++I)
        W->coClient.Rects[I] = (RECTL){(LONG)I * 2, (LONG)I, (LONG)I * 2 + 1, (LONG)I + 1};
    Requests = DrmRequests;
    I = DrmRectsSeen;
    Req.Pitch = 1200;
    assert(FbPresent(Dev, sizeof(Req), &Req) && DrmRequests == Requests + 3 && DrmRectsSeen == I + 150);
    Req.Pitch = 1280;

    /* The display mode changes. GDI deletes the old PDEV's WNDOBJ with
     * WOC_DELETE; the next PDEV does not track the window and says so, and
     * presents again once the ICD has set the window up on it. */
    GdiDeleteWnd(W);
    Requests = DrmRequests;
    assert(!Dev->Windows[0] && FbPresent(Dev, sizeof(Req), &Req) == RDRM_PRESENT_SETUP);
    assert(DrmRequests == Requests);
    assert(FbWindowSetup(Dev, &Dst, sizeof(Hwnd), &Hwnd) && Dev->Windows[0] == CreatedWindow);
    W = CreatedWindow;
    W->rclClient = (RECTL){0, 0, 300, 200};
    assert(FbPresent(Dev, sizeof(Req), &Req) == 1 && DrmRequests == Requests + 1);

    /* The window goes away: its slot frees and GDI frees the WNDOBJ. */
    GdiDeleteWnd(W);
    assert(!Dev->Windows[0] && FbPresent(Dev, sizeof(Req), &Req) == RDRM_PRESENT_SETUP);
    assert(FbWindowSetup(Dev, &Dst, sizeof(Hwnd), &Hwnd) && Dev->Windows[0] == CreatedWindow);
    FbWindowsDisable(Dev);
    assert(!Dev->Windows[0] && !CreatedWindow->pvConsumer);
    free(CreatedWindow);
    assert(RadeonArubaStop(&Engine));
    FbShadows[0] = NULL;
    HookedPrimary = NULL;
    free(Clip);
    free(Dev);
    puts("PASS window present: clipped GPU copy, retries, refusals, batches, and GDI reading, moving and drawing over it");
}

#include "test_pm4.h"
#include "test_aruba_gfx.h"

int main(int argc, char **argv)
{
    Pm4Tests();
    Rejections();
    Faults();
    FirmwareTests();
    GraphicsTests();
    Display(argc > 1 ? argv[1] : NULL);
    Blits();
    Presents();
    Windowed();
    return 0;
}
