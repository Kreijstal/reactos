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
static ULONG Writes, Probes, Copies, Ignore, Failure, Flushed;
enum { NORMAL, STALL, BAD_PROBE, NO_FENCE, LATE_RPTR, REFUSE_ENABLE };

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

static void DmaDelay(void)
{
    ULONG Word, Count;
    ULONGLONG Destination;
    if (Failure == STALL || R(0xd008) == R(0xd00c))
        return;
    assert(R(0xd000) == 25 && R(0xd004) == (FB_BASE + RING_OFFSET) >> 8);
    if (!Private.Fence)
    {
        Word = Take();
        assert((Word >> 16) == 0x2000);
        Count = Word & 0xffff;
        Destination = Address();
        if (Destination == FB_BASE + RING_OFFSET + 16388)
        {
            assert(Count == 1 && Private.Probe == ~0x7adac0deu);
            Private.Probe = Take() ^ (Failure == BAD_PROBE);
            ++Probes;
        }
        else
        {
            ULONG X, Y;
            assert(Probes && Destination >= FB_BASE && Destination < FB_BASE + sizeof(Screen));
            X = (Destination - FB_BASE) % PITCH / 4;
            Y = (Destination - FB_BASE) / PITCH;
            assert(!(Destination & 3) && Count && Count <= 1000 && X + Count <= R(0x6834));
            while (Count--)
                Screen[Y][X++] = Take();
            ++Copies;
        }
        assert(Take() == 0x60000000 && Address() == FB_BASE + RING_OFFSET + 16384);
        Word = Take();
        assert(Word);
        if (Failure != NO_FENCE)
            Private.Fence = Word;
        if (Failure == LATE_RPTR && R(0xd008) != R(0xd00c))
            return;
    }
    while (R(0xd008) != R(0xd00c))
        assert(Take() == 0xf0000000);
    R(0xd034) = 1;
    R(0x0ec4) = 0;
}

static void Reset(void)
{
    memset(&Engine, 0, sizeof(Engine));
    memset(&Private, 0, sizeof(Private));
    memset(Regs, 0, sizeof(Regs));
    memset(Bios, 0, sizeof(Bios));
    Failure = Ignore = Writes = Probes = Copies = Flushed = 0;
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
#define CTL_CODE(Type,Func,Method,Access) (Func)
#define EngAllocMem(Flags,Size,Tag) malloc(Size)
#define EngFreeMem free
#define RtlCopyMemory memcpy
#define min(X,Y) ((X) < (Y) ? (X) : (Y))
typedef int BOOL, BRUSHOBJ;
typedef ULONG ROP4;
typedef unsigned char *PUCHAR;
typedef struct { int32_t left, top, right, bottom; } RECTL;
typedef struct { int32_t x, y; } POINTL;
typedef struct { ULONG iDComplexity; } CLIPOBJ;
typedef struct { ULONG flXlate; } XLATEOBJ;
typedef struct { ULONG hDriver, hSurfEng, HasUpload, CompletedUploads; } *PPDEV;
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
    assert(!MaskPoint && !Brush && !BrushPoint);
    ++Software;
    return TRUE;
}
#define EngBitBlt(D,S,M,C,X,R,O,MP,B,BP,Op) SoftwareBlt(MP,B,BP)

static ULONG EngDeviceIoControl(ULONG Handle, ULONG Code, FB_UPLOAD *U, ULONG Size,
                                ULONG *Limit, ULONG Length, ULONG *Returned)
{
    assert(Handle == 42);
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
    return 0;
}
