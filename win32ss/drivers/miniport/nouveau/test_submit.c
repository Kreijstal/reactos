/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host-only PFIFO consumer. Decode the actual words published by submit.c.
 */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef int32_t LONG;
#define FIELD_OFFSET(T, F) offsetof(T, F)
#define NV_HOST_TEST
#define NvBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define NvLoad(P) (*(P))
#define InterlockedCompareExchange(P,V,C) __sync_val_compare_and_swap(P,C,V)
#define InterlockedExchange(P,V) __atomic_exchange_n(P,V,__ATOMIC_SEQ_CST)
static void NvDelay(void);
static void NvStore(volatile ULONG *P, ULONG Value);
#include "submit.c"
#include "channel.c"

#define DMA_BASE 0x1234500000ULL
#define FB_BASE  0x3456700000ULL
static NV_QUEUE Queue;
static NV_DMA Dma;
static ULONG Userd[64], Screen[128][1024], Writes, Ticks, Pending;
static int Stall;

static void NvStore(volatile ULONG *P, ULONG Value)
{
    assert(P == Userd + 0x8c / 4);
    assert(Value == ((*P + 1) % NV_SLOTS));
    Pending = *P;
    *P = Value;
    Userd[0x88 / 4] = Value; /* Fetch is complete, execution is pending. */
    ++Writes;
}

static void NvDelay(void)
{
    ULONG *Gp = Dma.Gp[Pending], *Words = Dma.Push[Pending];
    ULONG Count = Words[4] / 4, N, X, Y;
    ULONGLONG Addr = ((ULONGLONG)(Gp[1] & 255) << 32) | Gp[0];
    ULONGLONG Dest = ((ULONGLONG)Words[1] << 32) | Words[2];
    ++Ticks;
    if (Stall || (Ticks % 3))
        return;

    assert(Addr == DMA_BASE + offsetof(NV_DMA, Push) + Pending * 4096);
    assert(!Dma.Fence[Pending][0]);
    assert(Count && Count <= 1000 && Words[4] == Count * 4 && Words[5] == 1);
    assert(Dest >= FB_BASE && Dest < FB_BASE + sizeof(Screen));
    X = ((Dest - FB_BASE) % 4096) / 4;
    Y = (Dest - FB_BASE) / 4096;
    assert(X + Count <= 1008);
    if (Queue.Chip == NV_GF114)
    {
        assert(Words[0] == 0x2002408e && Words[3] == 0x200240c7);
        assert(Words[6] == 0x200140c0 && Words[7] == 0x100111);
        assert(Words[8] == (0x600040c1 | (Count << 16)));
        N = 9;
    }
    else
    {
        assert(Words[0] == 0x20024062 && Words[3] == 0x20024060);
        assert(Words[6] == (0xa000406c | ((Count + 1) << 16)));
        assert(Words[7] == 0x1001);
        N = 8;
    }
    memcpy(&Screen[Y][X], Words + N, Count * 4);
    N += Count;
    assert((Gp[1] >> 8) == (N + 5) * 4);
    assert(Words[N] == 0x20040004 && Words[N+4] == 2);
    Addr = ((ULONGLONG)Words[N+1] << 32) | Words[N+2];
    assert(Addr == DMA_BASE + offsetof(NV_DMA, Fence) + Pending * 16);
    assert(Words[N+3] != 0);
    Dma.Fence[Pending][0] = Words[N+3];
}

static void CheckChannel(ULONG Chip)
{
    NV_CHANNEL_CONFIG C = {0x1122300000ULL, 0x1122310000ULL, DMA_BASE, 17, 128, 0, 0xfff};
    ULONG Page[1024], Entry[2];
    memset(Page, 0x55, sizeof(Page));
    C.Userd = C.Instance;
    assert(NvPrepareChannel(Chip, &C, Page, sizeof(Page), Entry) == NvInvalid);
    assert(Page[0] == 0x55555555);
    C.Userd += 0x10000;
    C.RunQueue = 1;
    if (Chip == NV_GF114)
    {
        assert(NvPrepareChannel(Chip, &C, Page, sizeof(Page), Entry) == NvInvalid);
        C.RunQueue = 0;
    }
    assert(NvPrepareChannel(Chip, &C, Page, sizeof(Page), Entry) == NvOk);
    assert(Page[0x48 / 4] == 0x34500000 && Page[0x4c / 4] == 0x40012);
    assert(Page[0x08 / 4] == 0x22310000 && Page[0x0c / 4] == 0x11);
    assert(Page[0x100 / 4] == 0x55555555);
    if (Chip == NV_GF114)
        assert(Entry[0] == 17 && Entry[1] == 4 && Page[0x54 / 4] == 2);
    else
        assert(Entry[0] == 0x4011 && Entry[1] == C.Instance >> 12 && Page[0xe8 / 4] == 17);
}

#ifdef NV_MESA_TEST
/* Feed shader output from the Wine integration test into both encoders.
 * Only the PFIFO consumer and its backing memory are simulated. */
void TestMesaUpload(const void *Pixels)
{
    const ULONG Chips[] = {NV_GF114, NV_GP106};
    FB_UPLOAD U = {0, 0, 128, {0}};
    for (ULONG C = 0; C < 2; ++C)
    {
        CheckChannel(Chips[C]);
        memset(&Queue, 0, sizeof(Queue));
        memset(&Dma, 0, sizeof(Dma));
        memset(Userd, 0, sizeof(Userd));
        memset(Screen, 0, sizeof(Screen));
        Writes = Ticks = 0;
        assert(NvBindQueue(&Queue, Chips[C], &Dma, DMA_BASE, Userd, FB_BASE,
                           sizeof(Screen), 4096, 1008, 128) == NvOk);
        for (U.Y = 0; U.Y < 128; ++U.Y)
        {
            memcpy(U.Pixels, (const unsigned char *)Pixels + U.Y * 512, 512);
            assert(NvUploadSync(&Queue, &U, offsetof(FB_UPLOAD, Pixels) + 512) == NvOk);
            assert(!memcmp(Screen[U.Y], U.Pixels, 512));
        }
        assert(Writes == 128);
        printf("PASS NV%03x simulated upload of 128 Mesa rows\n", Chips[C]);
    }
}
#else
static void Run(ULONG Chip)
{
    FB_UPLOAD U = {8, 3, 1000, {0}};
    ULONG I, Before;
    CheckChannel(Chip);
    memset(&Queue, 0, sizeof(Queue));
    memset(&Dma, 0, sizeof(Dma));
    memset(Userd, 0, sizeof(Userd));
    memset(Screen, 0, sizeof(Screen));
    Writes = Ticks = Stall = 0;
    assert(NvUploadSync(&Queue, &U, sizeof(U)) == NvOffline);
#define BIND(Base, Fb) NvBindQueue(&Queue, Chip, &Dma, Base, Userd, Fb, 4 * 4096, 4096, 1008, 4)
    assert(BIND(DMA_BASE, DMA_BASE) == NvInvalid);
    assert(BIND(DMA_BASE + 1, FB_BASE) == NvInvalid);
    assert(BIND(NV_VA_LIMIT - 4096, FB_BASE) == NvInvalid);
    assert(BIND(DMA_BASE, NV_VA_LIMIT - 4) == NvInvalid);
    Userd[NV_GET] = 1;
    assert(BIND(DMA_BASE, FB_BASE) == NvBusy);
    Userd[NV_GET] = 0;
    assert(BIND(DMA_BASE, FB_BASE) == NvOk);
    assert(BIND(DMA_BASE, FB_BASE) == NvInvalid);
    assert(NvUploadSync(&Queue, &U, sizeof(U)-1) == NvInvalid);
    U.X++;
    assert(NvUploadSync(&Queue, &U, sizeof(U)) == NvInvalid);
    U.X = 8;
    U.Y = UINT32_MAX;
    assert(NvUploadSync(&Queue, &U, sizeof(U)) == NvInvalid);
    U.Y = 3;
    U.Count = UINT32_MAX;
    assert(NvUploadSync(&Queue, &U, sizeof(U)) == NvInvalid);
    U.Count = 1000;
    Queue.Busy = 1;
    assert(NvUploadSync(&Queue, &U, sizeof(U)) == NvBusy);
    Queue.Busy = 0;
    Userd[NV_GET] = 1;
    assert(NvUploadSync(&Queue, &U, sizeof(U)) == NvBusy);
    Userd[NV_GET] = 0;
    assert(!Writes && !Queue.Put);
    for (I = 0; I < U.Count; I++)
        U.Pixels[I] = 0x20040004u + I;
    Queue.Sequence = UINT32_MAX;
    assert(NvUploadSync(&Queue, &U, sizeof(U)) == NvOk);
    assert(Queue.Sequence == 1 && Ticks == 3);
    assert(!memcmp(&Screen[3][8], U.Pixels, 4000));
    assert(!Screen[3][7] && !Screen[3][1008]);
    U.Count = 1;
    for (I = 1; I < 3 * NV_SLOTS; ++I)
    {
        U.X = I;
        U.Pixels[0] = I;
        assert(NvUploadSync(&Queue, &U, 16) == NvOk);
        assert(Screen[3][I] == I);
    }
    assert(Writes == 3 * NV_SLOTS && Queue.Put == 0);
    Before = Ticks;
    Stall = 1;
    assert(NvUploadSync(&Queue, &U, 16) == NvFault);
    assert(Ticks == Before + 2000 && !Queue.Busy);
    assert(NvUploadSync(&Queue, &U, 16) == NvFault);
    assert(Writes == 3 * NV_SLOTS + 1);
    printf("NV%03x upload packets, fences, wraparound and fault handling passed\n", Chip);
}

int main(void)
{
    Run(NV_GF114);
    Run(NV_GP106);
    return 0;
}
#endif
