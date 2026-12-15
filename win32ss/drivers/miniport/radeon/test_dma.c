/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host-only NI/SI ring consumer. Interpret published DMA words independently
 * of the encoder, including packets straddling the end of the ring.
 */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef int32_t LONG;
typedef int64_t LONGLONG;
#define FIELD_OFFSET(T,F) offsetof(T,F)
#define RADEON_HOST_TEST
#define DmaRead(P) (*(P))
#define DmaWrite(P,V) (*(P) = (V))
#define DmaBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
static void DmaDelay(void);
#include "dma.c"

#define BASE 0x1234500000ULL
#define TARGET 0x2240000000ULL
static RADEON_DMA_QUEUE Queue;
static RADEON_DMA_MEMORY Memory;
static ULONG *Screen, Width, Height, Stride, Get, Put, Stall, Packets;

static ULONG Take(void)
{
    ULONG Word;
    assert(Get != Put && Get < 16384);
    Word = Memory.Ring[Get / 4];
    Get = (Get + 4) % 16384;
    return Word;
}

static ULONGLONG Address(void)
{
    ULONG Low = Take();
    return Low | ((ULONGLONG)Take() << 32);
}

static void DmaDelay(void)
{
    ULONG Header, X, Y, Count;
    ULONGLONG Offset;
    if (Stall)
        return;
    assert(!(Put & 31) && Put < 16384 && !Memory.Fence);
    Header = Take();
    assert((Header >> 16) == 0x2000);
    Count = Header & 0xffff;
    Offset = Address() - TARGET;
    assert(!(Offset & 3) && Offset < (ULONGLONG)Stride * Height * 4);
    Y = (ULONG)(Offset / 4 / Stride);
    X = (ULONG)(Offset / 4 % Stride);
    assert(Count && X + Count <= Width);
    while (Count--)
        Screen[Y * Stride + X++] = Take();
    assert(Take() == 0x60000000 && Address() == BASE + 16384);
    Memory.Fence = Take();
    assert(Memory.Fence);
    while (Get != Put)
        assert(Take() == 0xf0000000);
    ++Packets;
}

#define BIND(F,B) RadeonDmaBind(&Queue, F, &Memory, B, &Get, &Put, TARGET, \
                                Width, Height, Stride * 4, Stride * Height * 4)

static void Reset(ULONG W, ULONG H, ULONG PitchPixels)
{
    memset(&Queue, 0, sizeof(Queue));
    memset(&Memory, 0, sizeof(Memory));
    Width = W;
    Height = H;
    Stride = PitchPixels;
    Screen = calloc(Stride * Height, sizeof(*Screen));
    assert(Screen);
    Get = Put = Stall = Packets = 0;
}

static void Run(ULONG Family, const void *Pixels)
{
    FB_UPLOAD Job = {0, 0, 128, {0}};
    Reset(1008, 128, 1024);
    assert(!RadeonDmaUpload(&Queue, &Job, 524));
    assert(!BIND(Family, TARGET));
    assert(!BIND(Family, BASE + 1));
    assert(!BIND(Family, GPU_LIMIT - 256));
    assert(!BIND(CHIP_R100, BASE));
    assert(BIND(Family, BASE));
    assert(!BIND(Family, BASE));
    Job.Y = 128;
    assert(!RadeonDmaUpload(&Queue, &Job, 524));
    Job.Y = 0;
    Job.X = 881;
    assert(!RadeonDmaUpload(&Queue, &Job, 524));
    Job.X = 0;
    assert(!RadeonDmaUpload(&Queue, &Job, 523));
    Get = 4;
    assert(!RadeonDmaUpload(&Queue, &Job, 524));
    Get = 0;
    assert(!Put && !Queue.Fault);
    Queue.Sequence = UINT32_MAX;
    for (Job.Y = 0; Job.Y < 128; Job.Y++)
    {
        if (Pixels)
            memcpy(Job.Pixels, (const unsigned char *)Pixels + Job.Y * 512, 512);
        else
            for (ULONG I = 0; I < 128; I++)
                Job.Pixels[I] = (I << 24) | Job.Y;
        assert(RadeonDmaUpload(&Queue, &Job, 524));
        assert(!memcmp(&Screen[Job.Y * Stride], Job.Pixels, 512));
        assert(!Screen[Job.Y * Stride + 128]);
    }
    assert(Packets == 128 && Queue.Sequence == 128);
    Job.Count = 1000;
    Job.X = 8;
    Job.Y = 127;
    assert(RadeonDmaUpload(&Queue, &Job, sizeof(Job)));
    assert(!memcmp(&Screen[127 * Stride + 8], Job.Pixels, 4000));
    Stall = 1;
    assert(!RadeonDmaUpload(&Queue, &Job, sizeof(Job)));
    assert(Queue.Fault);
    Stall = 0;
    assert(!RadeonDmaUpload(&Queue, &Job, sizeof(Job)));
    assert(Packets == 129);
    free(Screen);
    printf("PASS %s simulated ring, 128 rows, wraparound and timeout\n",
           Family == CHIP_ARUBA ? "Aruba" : Family == CHIP_OLAND ? "Oland" : "Hainan");
}

#ifdef NV_MESA_TEST
void TestRadeonUpload(const void *Pixels)
{
    Run(CHIP_ARUBA, Pixels);
    Run(CHIP_OLAND, Pixels);
    Run(CHIP_HAINAN, Pixels);
}
#else
/* Replay an entire padded 32-bit framebuffer through the production encoder.
 * The firmware mode needs one packet per row. The wider panel needs two,
 * including a short packet ending exactly at the last visible pixel. */
static void TestFrame(ULONG W, ULONG H, ULONG PitchPixels, const char *Path)
{
    FB_UPLOAD Job;
    ULONG *Row, X, Y;
    FILE *Input = Path ? fopen(Path, "rb") : NULL;

    assert(!Path || Input);
    Reset(W, H, PitchPixels);
    Row = malloc(Stride * sizeof(*Row));
    assert(Row);
    memset(Screen, 0xa5, Stride * Height * sizeof(*Screen));
    assert(BIND(CHIP_ARUBA, BASE));
    for (Y = 0; Y < Height; Y++)
    {
        if (Input)
        {
            size_t Read = fread(Row, sizeof(*Row), Stride, Input);
            assert(Read == Stride);
        }
        else
        {
            for (X = 0; X < Width; X++)
                Row[X] = (Y << 16) | X;
        }
        Job.Y = Y;
        for (X = 0; X < Width; X += Job.Count)
        {
            Job.X = X;
            Job.Count = Width - X > FB_MAX_PIXELS ? FB_MAX_PIXELS : Width - X;
            memcpy(Job.Pixels, Row + X, Job.Count * sizeof(*Row));
            assert(RadeonDmaUpload(&Queue, &Job,
                                   offsetof(FB_UPLOAD, Pixels) + Job.Count * sizeof(*Row)));
        }
        assert(!memcmp(&Screen[Y * Stride], Row, Width * sizeof(*Row)));
        for (X = Width; X < Stride; X++)
            assert(Screen[Y * Stride + X] == 0xa5a5a5a5);
    }
    if (Input)
    {
        assert(fgetc(Input) == EOF && !ferror(Input));
        fclose(Input);
    }
    assert(Packets == Height * ((Width + FB_MAX_PIXELS - 1) / FB_MAX_PIXELS));
    printf("PASS Aruba %ux%u stride %u, %u packets, padding intact\n",
           Width, Height, Stride, Packets);
    free(Row);
    free(Screen);
}

int main(int argc, char **argv)
{
    if (argc != 1 && argc != 3 && argc != 4)
    {
        fprintf(stderr, "Usage: %s [800x600-stride832.raw 1366x768-stride1408.raw "
                        "[1360x768-stride1408.raw]]\n", argv[0]);
        return EXIT_FAILURE;
    }
    Run(CHIP_ARUBA, NULL);
    Run(CHIP_OLAND, NULL);
    Run(CHIP_HAINAN, NULL);
    TestFrame(800, 600, 832, argc >= 3 ? argv[1] : NULL);
    TestFrame(1366, 768, 1408, argc >= 3 ? argv[2] : NULL);
    TestFrame(1360, 768, 1408, argc == 4 ? argv[3] : NULL);
    return 0;
}
#endif
