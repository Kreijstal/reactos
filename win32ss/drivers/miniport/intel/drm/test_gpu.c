/* SPDX-License-Identifier: MIT
 * Tests intelfb's kernel half of iris from a program, on the GPU itself: buffers,
 * address spaces, fences, both engines, several processes, and a batch that hangs.
 * The GPU only writes numbers to memory, so no part of Mesa is needed.
 *
 * x86_64-w64-mingw32-gcc -O1 -Wall -Wextra test_gpu.c -o test_gpu.exe -lgdi32
 * test_gpu [nohang]
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "idrm_proto.h"

#define STORE_DATA (0x20u << 23 | 2)
#define BATCH_START (0x31u << 23 | 1 << 8 | 1)
#define BATCH_END (0x0au << 23)
#define PINNED (1u << 4 | 1u << 3)      /* EXEC_OBJECT_PINNED, _SUPPORTS_48B_ADDRESS */
#define WRITTEN (PINNED | 1u << 2)
#define EXEC_FLAGS (1ull << 11 | 1ull << 12 | 1ull << 18 | 1ull << 19)

static HDC Screen;
static int Failures, Checks;
#define CHECK(c, ...) do { ++Checks; if (!(c)) { ++Failures; printf("FAIL %d: ", __LINE__); \
    printf(__VA_ARGS__); printf("\n"); fflush(stdout); } } while (0)

typedef struct
{
    unsigned int Handle;
    volatile uint32_t *Cpu;
    uint64_t Size, Gpu;
} BUFFER;

static int
Send(unsigned int Command, void *Payload, unsigned int Size, unsigned int Room)
{
    static union { IDRM_HEADER H; unsigned char Bytes[65536]; } B;
    int Got;

    B.H = (IDRM_HEADER){IDRM_PROTOCOL, Command, Size, 0};
    memcpy(&B.H + 1, Payload, Size);
    Got = ExtEscape(Screen, IDRM_ESCAPE, sizeof(B.H) + Size, (char *)&B, sizeof(B.H) + Room, (char *)&B);
    if (Got < (int)sizeof(B.H))
        return -1000;
    memcpy(Payload, &B.H + 1, B.H.Size < Room ? B.H.Size : Room);
    return B.H.Result;
}
#define SEND(c, p) Send(c, &(p), sizeof(p), sizeof(p))

/* Repeats what the GPU is not ready for */
static int
SendWait(unsigned int Command, void *Payload, unsigned int Size)
{
    DWORD Start = GetTickCount();
    char Copy[32768];
    int r;

    memcpy(Copy, Payload, Size);
    while ((r = Send(Command, Payload, Size, Size)) == -IDRM_EBUSY && GetTickCount() - Start < 20000)
    {
        memcpy(Payload, Copy, Size);
        Sleep(0);
    }
    return r;
}

static int
Create(BUFFER *B, uint64_t Size, uint64_t Gpu)
{
    IDRM_GEM_CREATE C = {Size, 0, 0};
    IDRM_GEM_MMAP M = {0};
    int r = SEND(IDRM_CMD_GEM_CREATE, C);

    memset(B, 0, sizeof(*B));
    if (r)
        return r;
    B->Handle = C.Handle;
    B->Size = Size;
    B->Gpu = Gpu;
    M.Handle = C.Handle;
    M.Mode = IDRM_MMAP_WB;
    M.Size = Size;
    r = SEND(IDRM_CMD_GEM_MMAP, M);
    B->Cpu = (volatile uint32_t *)(uintptr_t)M.Address;
    return r;
}

static int
Close(BUFFER *B)
{
    IDRM_GEM_MMAP M = {B->Handle, 0, B->Size, (uintptr_t)B->Cpu};
    IDRM_ARGS A = {B->Handle, {0}};
    int r = B->Cpu ? SEND(IDRM_CMD_GEM_MUNMAP, M) : 0;

    return r ? r : SEND(IDRM_CMD_GEM_CLOSE, A);
}

static unsigned int
Context(void)
{
    IDRM_CONTEXT_CREATE C = {0};
    int r = SEND(IDRM_CMD_CONTEXT_CREATE, C);

    CHECK(!r && C.Context, "context (%d)", r);
    return C.Context;
}

static int
Execute(unsigned int Ctx, unsigned int Ring, const BUFFER *Batch, unsigned int Start, const BUFFER *Target,
        unsigned int Sync)
{
    struct { IDRM_EXECBUFFER X; IDRM_EXEC_BUFFER B[2]; IDRM_EXEC_FENCE F; } R = {0};
    unsigned int Size;

    R.X.Flags = EXEC_FLAGS | Ring;
    R.X.Context = Ctx;
    R.X.Buffers = Target ? 2 : 1;
    R.X.Fences = Sync ? 1 : 0;
    R.X.BatchStart = Start;
    R.B[0] = (IDRM_EXEC_BUFFER){Batch->Handle, PINNED, Batch->Gpu};
    if (Target)
        R.B[1] = (IDRM_EXEC_BUFFER){Target->Handle, WRITTEN, Target->Gpu};
    if (Sync)
        *(IDRM_EXEC_FENCE *)&R.B[R.X.Buffers] = (IDRM_EXEC_FENCE){Sync, 2};
    Size = sizeof(R.X) + R.X.Buffers * sizeof(R.B[0]) + R.X.Fences * sizeof(R.F);
    return SendWait(IDRM_CMD_EXECBUFFER, &R, Size);
}

static int
WaitBuffer(const BUFFER *B)
{
    IDRM_ARGS A = {B->Handle, {0}};

    return SendWait(IDRM_CMD_GEM_BUSY, &A, sizeof(A));
}

static uint32_t *
Store(uint32_t *Out, uint64_t Address, uint32_t Value)
{
    *Out++ = STORE_DATA;
    *Out++ = (uint32_t)Address;
    *Out++ = (uint32_t)(Address >> 32);
    *Out++ = Value;
    return Out;
}

/* Many batches in a row, each writes one number; Ring 1 renders, 3 copies */
static void
Stream(unsigned int Ctx, unsigned int Ring, unsigned int Count, uint32_t Seed, uint64_t Gpu)
{
    BUFFER Batch, Target;
    unsigned int i, Wrong = 0;
    int r = 0;

    if (Create(&Batch, 0x10000, Gpu) || Create(&Target, 0x10000, Gpu + 0x40000000))
    {
        CHECK(0, "buffers");
        return;
    }
    for (i = 0; i < Count && i < 2048; ++i)
    {
        uint32_t *Out = Store((uint32_t *)Batch.Cpu + i * 8, Target.Gpu + i * 4, Seed ^ i * 0x9e3779b1u);

        Out[0] = BATCH_END;
        Out[1] = 0;
    }
    for (i = 0; i < Count && i < 2048 && !r; ++i)
        r = Execute(Ctx, Ring, &Batch, i * 32, &Target, 0);
    CHECK(!r, "batch %u of ring %u (%d)", i, Ring, r);
    r = WaitBuffer(&Target);
    CHECK(!r, "wait (%d)", r);
    for (i = 0; i < Count; ++i)
        Wrong += Target.Cpu[i] != (Seed ^ i * 0x9e3779b1u);
    CHECK(!Wrong, "%u of %u numbers wrong on ring %u", Wrong, Count, Ring);
    CHECK(!Target.Cpu[Count], "written past the end");
    r = Close(&Batch) | Close(&Target);
    CHECK(!r, "close (%d)", r);
}

static void
TestDevice(IDRM_STATS *Stats, int *HasCopy)
{
    union { IDRM_QUERY Q; unsigned char Bytes[512]; } Q = {{1, 0, 0}}; /* DRM_I915_QUERY_TOPOLOGY_INFO */
    IDRM_GETPARAM P = {4, 0};           /* I915_PARAM_CHIPSET_ID */
    IDRM_REG_READ T1 = {0x2358 | 1, 0}, T2 = {0x2358 | 1, 0};
    int r, Size;

    r = SEND(IDRM_CMD_GETPARAM, P);
    CHECK(!r && (unsigned int)P.Value == Stats->DeviceId, "device %x (%d)", P.Value, r);
    r = Send(IDRM_CMD_QUERY, &Q, sizeof(Q.Q), sizeof(Q));
    Size = Q.Q.Length;
    CHECK(!r && Size > 0 && Size < 400, "size of the topology %d (%d)", Size, r);
    r = Send(IDRM_CMD_QUERY, &Q, sizeof(Q.Q), sizeof(Q));
    CHECK(!r && Q.Q.Length == Size, "topology (%d)", r);
    if (!r)
    {
        unsigned short *H = (unsigned short *)(&Q.Q + 1);
        printf("topology: %u slices, %u subslices, %u units, data", H[1], H[2], H[3]);
        for (r = 16; r < Size; ++r)
            printf(" %02x", Q.Bytes[sizeof(Q.Q) + r]);
        printf("\n");
    }
    P.Param = 11;                       /* I915_PARAM_HAS_BLT */
    *HasCopy = !SEND(IDRM_CMD_GETPARAM, P) && P.Value;
    r = SEND(IDRM_CMD_REG_READ, T1);
    Sleep(100);
    r |= SEND(IDRM_CMD_REG_READ, T2);
    CHECK(!r && T2.Value > T1.Value, "timestamp %llx, %llx (%d)", T1.Value, T2.Value, r);
    printf("timestamp: %llu ticks in 100 ms\n", T2.Value - T1.Value);
}

static void
TestMemory(void)
{
    static const uint64_t Places[] = {0x10000000, 0xfffff000, 0x100000000, 0x7fffc0000000, 0xffff800000000000,
                                      0xffffffffffc00000};
    unsigned int Ctx = Context(), i, k, Sync, Wrong;
    IDRM_ARGS A = {0};
    BUFFER Batch, Big;
    uint32_t *Out;
    void *Memory;
    int r;

    r = SEND(IDRM_CMD_SYNCOBJ_CREATE, A);
    Sync = A.Handle;
    CHECK(!r, "sync object (%d)", r);
    CHECK(!Create(&Batch, 0x1000, 0x200000), "batch buffer");
    /* All over the address space, and across the borders of page tables */
    for (i = 0; i < sizeof(Places) / sizeof(Places[0]); ++i)
    {
        struct { IDRM_SYNCOBJ S; unsigned int Handle; } W = {{0, 1, 0, 0}, Sync};

        r = Create(&Big, i == 5 ? 0x400000 : 0x401000, Places[i]);
        CHECK(!r, "buffer %u (%d)", i, r);
        for (Wrong = k = 0; k < Big.Size / 4; k += 1024)
            if (Big.Cpu[k])
            {
                ++Wrong;
                printf("buffer %u at %p, page %u: %x\n", i, (void *)Big.Cpu, k / 1024, Big.Cpu[k]);
            }
        CHECK(!Wrong, "%u old pages in a new buffer", Wrong);
        Out = (uint32_t *)Batch.Cpu;
        for (k = 0; k < 8; ++k)
            Out = Store(Out, Places[i] + (Big.Size / 8) * k + 4 * k, 0xabc00000 + (i << 8) + k);
        *Out++ = BATCH_END;
        *Out = 0;
        r = Execute(Ctx, 1, &Batch, 0, &Big, Sync);
        CHECK(!r, "batch for address %llx (%d)", (unsigned long long)Places[i], r);
        r = SendWait(IDRM_CMD_SYNCOBJ_WAIT, &W, sizeof(W));
        CHECK(!r, "fence (%d)", r);
        for (k = 0; k < 8; ++k)
            CHECK(Big.Cpu[(Big.Size / 8 * k) / 4 + k] == 0xabc00000 + (i << 8) + k, "address %llx, %u: %x",
                  (unsigned long long)Places[i], k, Big.Cpu[(Big.Size / 8 * k) / 4 + k]);
        CHECK(!Close(&Big), "close");
    }
    /* The program's own memory */
    Memory = VirtualAlloc(NULL, 0x20000, MEM_COMMIT, PAGE_READWRITE);
    {
        IDRM_GEM_USERPTR U = {(uintptr_t)Memory + 0x1000, 0x10000, 0, 0};
        BUFFER User = {0, Memory, 0x10000, 0x50000000};

        r = SEND(IDRM_CMD_GEM_USERPTR, U);
        CHECK(!r, "user memory (%d)", r);
        User.Handle = U.Handle;
        Out = Store((uint32_t *)Batch.Cpu, User.Gpu + 0xfffc, 0x600dda7a);
        *Out++ = BATCH_END;
        *Out = 0;
        r = Execute(Ctx, 1, &Batch, 0, &User, 0);
        if (!r)
            r = WaitBuffer(&User);
        CHECK(!r && User.Cpu[0x10ffc / 4] == 0x600dda7a, "write to user memory: %x (%d)", User.Cpu[0x10ffc / 4], r);
        A.Handle = User.Handle;
        CHECK(!SEND(IDRM_CMD_GEM_CLOSE, A), "close user memory");
    }
    VirtualFree(Memory, 0, MEM_RELEASE);
    CHECK(!Close(&Batch), "close batch");
    A.Handle = Sync;
    CHECK(!SEND(IDRM_CMD_SYNCOBJ_DESTROY, A), "destroy sync object");
    A.Handle = Ctx;
    CHECK(!SEND(IDRM_CMD_CONTEXT_DESTROY, A), "destroy context");
}

/* A batch that jumps to itself has to be ended, and only its context lost */
static void
TestHang(void)
{
    unsigned int Bad = Context(), Good = Context();
    DWORD Start = GetTickCount();
    IDRM_ARGS A = {Bad, {0}};
    BUFFER Batch;
    int r;

    CHECK(!Create(&Batch, 0x1000, 0x300000), "batch");
    Batch.Cpu[0] = BATCH_START;
    Batch.Cpu[1] = (uint32_t)Batch.Gpu;
    Batch.Cpu[2] = 0;
    r = Execute(Bad, 1, &Batch, 0, NULL, 0);
    CHECK(!r, "submission (%d)", r);
    r = WaitBuffer(&Batch);
    printf("hang: over after %lu ms (%d)\n", GetTickCount() - Start, r);
    CHECK(!r && GetTickCount() - Start < 12000, "the hang was not ended");
    CHECK(Execute(Bad, 1, &Batch, 0, NULL, 0) == -IDRM_EIO, "the hung context still works");
    Stream(Good, 1, 100, 0x4a4a, 0x1000000);
    CHECK(!Close(&Batch), "close");
    CHECK(!SEND(IDRM_CMD_CONTEXT_DESTROY, A), "destroy the hung context");
    A.Handle = Good;
    CHECK(!SEND(IDRM_CMD_CONTEXT_DESTROY, A), "destroy the good context");
}

static HANDLE
Child(const char *Argument, unsigned int Number)
{
    STARTUPINFOA S = {.cb = sizeof(S)};
    PROCESS_INFORMATION P = {0};
    char Path[MAX_PATH], Line[MAX_PATH + 64];

    GetModuleFileNameA(NULL, Path, sizeof(Path));
    snprintf(Line, sizeof(Line), "\"%s\" %s %u", Path, Argument, Number);
    CHECK(CreateProcessA(Path, Line, NULL, NULL, TRUE, 0, NULL, NULL, &S, &P), "child (%lu)", GetLastError());
    CloseHandle(P.hThread);
    return P.hProcess;
}

static void
TestProcesses(const IDRM_STATS *Before)
{
    HANDLE Children[6];
    IDRM_STATS Now = {0};
    DWORD Code;
    int i;

    for (i = 0; i < 4; ++i)
        Children[i] = Child("stream", i);
    for (; i < 6; ++i)
        Children[i] = Child("forever", i);
    Sleep(1500);
    for (i = 4; i < 6; ++i)
        TerminateProcess(Children[i], 0);
    CHECK(WaitForMultipleObjects(6, Children, TRUE, 60000) < 6, "children do not end");
    for (i = 0; i < 6; ++i)
    {
        GetExitCodeProcess(Children[i], &Code);
        CHECK(!Code, "child %d: %lu", i, Code);
        CloseHandle(Children[i]);
    }
    CHECK(!SEND(IDRM_CMD_STATS, Now), "stats");
    CHECK(Now.Buffers == Before->Buffers && Now.MemoryUsed == Before->MemoryUsed, "%u buffers, %llu bytes left over",
          Now.Buffers - Before->Buffers, Now.MemoryUsed - Before->MemoryUsed);
}

int
main(int Count, char **Arguments)
{
    IDRM_STATS Stats = {0};
    unsigned int Ctx, Other, i;
    int HasCopy = 0, r;
    DWORD Start;

    Screen = CreateDCA("DISPLAY", NULL, NULL, NULL);
    r = SEND(IDRM_CMD_STATS, Stats);
    if (r || !Stats.Ready)
    {
        printf("no 3D (%d)\n", r);
        return 1;
    }
    if (Count == 3)
    {
        /* A child of TestProcesses, with addresses like those of the others */
        const uint32_t Number = atoi(Arguments[2]);

        Ctx = Context();
        for (i = 0; i < 10 || !strcmp(Arguments[1], "forever"); ++i)
            Stream(Ctx, 1, 200, Number << 24 | i, 0x2000000);
        return Failures;
    }
    printf("device 8086:%04x revision %u, %llu bytes of addresses\n", Stats.DeviceId, Stats.Revision, Stats.GttSize);
    TestDevice(&Stats, &HasCopy);
    Ctx = Context();
    Other = Context();
    Start = GetTickCount();
    Stream(Ctx, 1, 2000, 0x1234, 0x1000000);
    printf("2000 batches in %lu ms\n", GetTickCount() - Start);
    if (HasCopy)
        Stream(Ctx, 3, 2000, 0x5678, 0x1000000);
    for (i = 0; i < 100; ++i)
        Stream(i & 1 ? Ctx : Other, HasCopy && i & 2 ? 3 : 1, 5, i, 0x1000000);
    printf("contexts done\n");
    TestMemory();
    printf("memory done\n");
    TestProcesses(&Stats);
    printf("processes done\n");
    if (Count < 2 || strcmp(Arguments[1], "nohang"))
        TestHang();
    SEND(IDRM_CMD_STATS, Stats);
    CHECK(!Stats.Lost, "the GPU is lost");
    printf("copy engine: %s; %d checks, %d failures\n", HasCopy ? "yes" : "no", Checks, Failures);
    return Failures != 0;
}
