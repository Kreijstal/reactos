/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host-only MMIO model. Keep the hardware offsets and units independent of
 * the implementation. No display, device access or privileges required.
 */
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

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
static unsigned char Bios[256];
static ULONG Writes, Probes, Copies, Moves, Ignore, Failure, Flushed;
enum { NORMAL, STALL, BAD_PROBE, NO_FENCE, LATE_RPTR, REFUSE_ENABLE, BAD_COPY, STALL_BLIT };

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
    if (Failure == STALL || R(0xd008) == R(0xd00c))
        return;
    assert(R(0xd000) == 25 && R(0xd004) == (FB_BASE + RING_OFFSET) >> 8);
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
            if (OnScreen(Destination))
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
    R(0xd034) = 1;
    R(0x0ec4) = 0;
}

static void Reset(void)
{
    memset(&Engine, 0, sizeof(Engine));
    memset(&Private, 0, sizeof(Private));
    memset(Regs, 0, sizeof(Regs));
    memset(Bios, 0, sizeof(Bios));
    Failure = Ignore = Writes = Probes = Copies = Moves = Flushed = 0;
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

static int Plan(void)
{
    return RadeonArubaPlan(&Engine, Regs, sizeof(Regs), 256 * MB, CAP,
                           sizeof(Screen) + 16384, Bios, sizeof(Bios), 16, 2);
}

static void Prepare(void)
{
    Reset();
    assert(Plan() && Engine.Offset == RING_OFFSET && !Writes);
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
#define REJECT(Change) do { Reset(); Change; assert(!Plan() && !Writes && !Engine.Offset); } while (0)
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
    assert(!memcmp(Regs, Initial, sizeof(Regs)));
    Prepare();
    Failure = REFUSE_ENABLE;
    assert(!Start() && Engine.Blocked && !Probes && !Engine.Queue.Memory);
    assert(!memcmp(Regs, Initial, sizeof(Regs)));
    Prepare();
    Failure = BAD_PROBE;
    assert(!Start() && Engine.Blocked && !Copies && Probes == 1);
    assert(!memcmp(Regs, Initial, sizeof(Regs)));
    Prepare();
    Failure = NO_FENCE;
    assert(!Start() && Engine.Blocked && !Copies && Probes == 1);
    assert(!strcmp(Engine.Failure, "private WRITE or FENCE failed"));
    assert(!memcmp(Regs, Initial, sizeof(Regs)));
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
    R(0x1410) = 1;
    assert(!RadeonArubaReady(&Engine) && Engine.Blocked && !Engine.Queue.Memory);
    R(0x1410) = 0;
    R(0x6834) = 1366;
    assert(!memcmp(Regs, Initial, sizeof(Regs)));
    Prepare();
    assert(Start());
    R(0xd004) = 0x777777;
    Count = Writes;
    assert(!RadeonArubaReady(&Engine) && Engine.Uncertain && Count == Writes);
    puts("PASS rejected MMIO writes, probe corruption, missing fence, hang and ownership loss");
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
typedef struct { ULONG hDriver, hSurfEng, HasUpload, CompletedUploads, BlitCaps; } *PPDEV;
#define _InterlockedIncrement(P) __atomic_add_fetch((P), 1, __ATOMIC_SEQ_CST)
typedef struct
{
    PPDEV dhpdev;
    ULONG iType, iBitmapFormat, hdev, hsurf, fjBitmap, cjBits;
    int32_t lDelta;
    struct { int32_t cx, cy; } sizlBitmap;
    void *pvBits, *pvScan0;
} SURFOBJ;

static ULONG Software, FailUpload;
static BOOL SoftwareBlt(POINTL *MaskPoint, BRUSHOBJ *Brush, POINTL *BrushPoint)
{
    (void)Brush;
    assert(!MaskPoint && !BrushPoint);
    ++Software;
    return TRUE;
}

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
#define EngBitBlt(D,S,M,C,X,R,O,MP,B,BP,Op) SoftwareBlt(MP,B,BP)

static ULONG Ioctls, FailBlitAfter;
static ULONG EngDeviceIoControl(ULONG Handle, ULONG Code, void *U, ULONG Size,
                                ULONG *Limit, ULONG Length, ULONG *Returned)
{
    assert(Handle == 42);
    ++Ioctls;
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
#include "../../displays/framebuf/upload.c"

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
#ifdef RADEON_ARUBA_GFX_PROBE
    assert(Dev->CompletedUploads == Copies);
#endif
    for (I = 0; I < 768; ++I)
    {
        assert(!memcmp(Screen[I], Image[I], 1366 * 4));
        for (J = 1366; J < 1408; ++J)
            assert(Screen[I][J] == 0xa5a5a5a5);
    }
    assert(RadeonArubaStop(&Engine) && !RadeonArubaReady(&Engine));
    assert(!memcmp(Regs, Initial, sizeof(Regs)));
    assert(Start() && Probes == 2);
    /* A 300x300 compatible bitmap models the default wglgears window.
     * The per-display counter must survive a queue restart. */
    Rect.right = Rect.bottom = 300;
    assert(BLIT() && Copies == 1536 + 300 && !Software);
#ifdef RADEON_ARUBA_GFX_PROBE
    assert(Dev->CompletedUploads == Copies);
#endif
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
    assert(!Start() && !memcmp(Regs, Initial, sizeof(Regs)));
    Prepare();
    assert(Start());
    Failure = STALL;
    assert(!BLIT() && Software == 2 && Engine.Uncertain);
#ifdef RADEON_ARUBA_GFX_PROBE
    assert(Dev->CompletedUploads == 1838);
#endif
    assert(!Start() && !(R(0xd000) & 1));
    free(Dev);
    puts("PASS probe, 1536 panel and 300 window uploads, padding, drain, restore, restart, bottom-up and fault fallback");
}

/* Screen-to-screen copies and solid fills against a CPU reference that
 * reads every source pixel before any destination pixel changes. */
static ULONG Old[768][1408], Want[768][1408];

static void Pattern(void)
{
    ULONG Y, X;
    for (Y = 0; Y < 768; ++Y)
        for (X = 0; X < 1408; ++X)
            Screen[Y][X] = X < 1366 ? (Y << 16 | X) ^ 0x5a000000u : 0xa5a5a5a5u;
    memcpy(Old, Screen, sizeof(Old));
    memcpy(Want, Screen, sizeof(Want));
}

static int Inside(const RECTL *R, LONG X, LONG Y)
{
    return X >= R->left && X < R->right && Y >= R->top && Y < R->bottom;
}

static void Expect(const RECTL *Rect, const CLIPOBJ *Clip, LONG Dx, LONG Dy, int Fill, ULONG Color)
{
    LONG X, Y;
    ULONG I;
    for (Y = Rect->top; Y < Rect->bottom; ++Y)
        for (X = Rect->left; X < Rect->right; ++X)
        {
            int In = !Clip || Clip->iDComplexity == DC_TRIVIAL;
            if (Clip && Clip->iDComplexity == DC_RECT)
                In = Inside(&Clip->rclBounds, X, Y);
            for (I = 0; Clip && Clip->iDComplexity == DC_COMPLEX && I < Clip->Count; ++I)
                In |= Inside(&Clip->Rects[I], X, Y);
            if (In)
                Want[Y][X] = Fill ? Color : Old[Y + Dy][X + Dx];
        }
}

static void Blits(void)
{
    static const LONG Shifts[][2] = {
        {0, 5}, {0, -5}, {40, 0}, {-40, 0}, {8, 0}, {-8, 0}, {-300, -200}, {7, 1}, {1365, 0},
    };
    PPDEV Dev = calloc(1, sizeof(*Dev));
    SURFOBJ Dst = {0};
    BRUSHOBJ Brush = {0x00123456};
    CLIPOBJ *Clip = calloc(1, sizeof(*Clip));
    RECTL Rect;
    POINTL Origin;
    ULONG I, Before, Calls;
    assert(Dev && Clip);
    Dev->hDriver = 42;
    Dev->hSurfEng = 2;
    Dev->BlitCaps = FB_BLIT_COPY | FB_BLIT_FILL;
    Dst.dhpdev = Dev;
    Dst.hsurf = 2;
    Dst.hdev = 1;
    Dst.iBitmapFormat = BMF_32BPP;
    Dst.sizlBitmap.cx = 1366;
    Dst.sizlBitmap.cy = 768;
#define COPY() DrvBitBlt(&Dst, &Dst, NULL, Clip, NULL, &Rect, &Origin, NULL, NULL, NULL, 0xcccc)
#define FILL(R) DrvBitBlt(&Dst, NULL, NULL, Clip, NULL, &Rect, NULL, NULL, &Brush, NULL, (R))

    /* A COPY that reads back wrong leaves blits off but uploads on. */
    Prepare();
    Failure = BAD_COPY;
    assert(Start() && !Engine.Queue.CanCopy && RadeonArubaReady(&Engine));
    Rect = (RECTL){0, 0, 10, 10};
    {
        FB_BLIT B = {FB_BLIT_FILL, 1, 0, 0, 1, {{0, 0, 10, 10}}};
        assert(!RadeonDmaBlit(&Engine.Queue, &B, FIELD_OFFSET(FB_BLIT, Rects) + sizeof(FB_RECT)));
    }
    assert(RadeonArubaStop(&Engine));

    Prepare();
    assert(Start() && Engine.Queue.CanCopy && Probes == 1);
    assert(Private.Scratch[0] == 0xc0b1e5ed && Private.Scratch[2] == 0xc0b1e5ed);

    /* Fill wider than one inline packet, unclipped, then rectangle-clipped. */
    Pattern();
    Software = 0;
    Rect = (RECTL){10, 20, 1210, 500};
    Clip->iDComplexity = DC_TRIVIAL;
    assert(FILL(0xf0f0) && !Software);
    Expect(&Rect, Clip, 0, 0, 1, 0x00123456);
    assert(!memcmp(Screen, Want, sizeof(Want)));
    memcpy(Old, Screen, sizeof(Old));
    Clip->iDComplexity = DC_RECT;
    Clip->rclBounds = (RECTL){100, 0, 200, 700};
    assert(FILL(0x0000) && !Software);
    Expect(&Rect, Clip, 0, 0, 1, 0);
    assert(!memcmp(Screen, Want, sizeof(Want)));
    Brush.iSolidColor = 0xffffffff; /* pattern brush: GDI draws it */
    assert(FILL(0xf0f0) && Software == 1);
    Brush.iSolidColor = 0x00123456;
    assert(FILL(0x5a5a) && Software == 2);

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
        Before = Moves;
        assert(COPY() && Software == 2 && Moves > Before);
        Expect(&Rect, Clip, Dx, Dy, 0, 0);
        assert(!memcmp(Screen, Want, sizeof(Want)));
    }

    /* A same-row move narrower than FB_MIN_SHIFT stays in software. */
    Pattern();
    Rect = (RECTL){0, 0, 600, 100};
    Origin = (POINTL){3, 0};
    Before = Moves;
    assert(COPY() && Software == 3 && Moves == Before);
    assert(!memcmp(Screen, Want, sizeof(Want)));
    /* A source outside the surface is GDI's to handle. */
    Origin = (POINTL){800, 0};
    assert(COPY() && Software == 4 && Moves == Before);

    /* 120 clip tiles over an overlapping move need two batches and the
     * enumeration order; any other order reads overwritten pixels. */
    Pattern();
    Clip->iDComplexity = DC_COMPLEX;
    Clip->Count = 0;
    for (I = 0; I < 120; ++I)
        Clip->Rects[Clip->Count++] = (RECTL){(I % 12) * 100 + 3, (I / 12) * 70 + 1,
                                             (I % 12) * 100 + 100, (I / 12) * 70 + 70};
    Rect = (RECTL){33, 41, 1366, 700};
    Origin = (POINTL){0, 0};
    Calls = Ioctls;
    assert(COPY() && Software == 4 && Ioctls == Calls + 2);
    Expect(&Rect, Clip, -33, -41, 0, 0);
    assert(!memcmp(Screen, Want, sizeof(Want)));

    /* A refused second batch of a copy cannot be redrawn by GDI; a fill can. */
    Pattern();
    FailBlitAfter = 2;
    assert(!COPY() && Software == 4);
    FailBlitAfter = 1;
    assert(COPY() && Software == 5);
    FailBlitAfter = 2;
    Rect = (RECTL){0, 0, 1366, 768};
    assert(FILL(0xf0f0) && Software == 6);
    FailBlitAfter = 0;

    /* A hang retires the queue and GDI draws instead. */
    Clip->iDComplexity = DC_TRIVIAL;
    Rect = (RECTL){0, 0, 1000, 700};
    Origin = (POINTL){0, 10};
    Failure = STALL_BLIT;
    assert(COPY() && Software == 7 && !RadeonArubaReady(&Engine));
    assert(Engine.Queue.Fault || !Engine.Queue.Memory);
#undef COPY
#undef FILL
    free(Clip);
    free(Dev);
    puts("PASS GPU fill, overlapping moves in 9 directions, clip order across batches, refusals and hang fallback");
}

#ifdef RADEON_ARUBA_GFX_PROBE
#include "test_aruba_gfx.h"
#endif

int main(int argc, char **argv)
{
    Rejections();
    Faults();
#ifdef RADEON_ARUBA_GFX_PROBE
    GraphicsTests();
#endif
    Display(argc > 1 ? argv[1] : NULL);
    Blits();
    return 0;
}
