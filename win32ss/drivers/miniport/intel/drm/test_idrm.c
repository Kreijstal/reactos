/* SPDX-License-Identifier: MIT
 * Host test of idrm_core.c with a GPU that walks the page tables:
 * cc -std=c11 -g -fsanitize=address,undefined -DIDRM_HOST_TEST -Wall -Wextra \
 *    idrm_core.c idrm_lrc.c test_idrm.c -o test_idrm && ./test_idrm
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "idrm_core.h"
#include "idrm_lrc.h"

#define PAGE 4096ull
#define HIGH 0xffff800000000000ull
#define PINNED 0x18u                    /* PINNED | SUPPORTS_48B */
#define WRITE 4u
#define ASYNC 0x40u
#define BATCH_FIRST (1ull << 18)

static int Checks, Failures;
#define CHECK(c) do { ++Checks; if (!(c)) { ++Failures; printf("%s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* --- the machine: page i of physical memory is at (i + 1) * PAGE --- */
#define FRAMES 200000u
static unsigned char *Frame[FRAMES];
static unsigned NextFrame, LiveFrames, LiveAllocs, LiveStates, LiveMaps, FlushCount;
static int FailAfter = -1;              /* allocations until one fails */

typedef struct { unsigned First, Count; unsigned char *Data; int IsUser; } PAGES;
typedef struct { IDRM_U32 Engine; IDRM_U64 Root; } STATE;
typedef struct { STATE State; IDRM_U64 Batch; IDRM_U32 Sequence; } JOB;
#define ROOM 4u
static JOB Job[IDRM_ENGINES][ROOM];
static unsigned Jobs[IDRM_ENGINES];
static IDRM_U32 Done[IDRM_ENGINES];
static IDRM_U64 Clock;
static int Hang, ResetWorks = 1, Resets, GpuFaults, AutoRun;
/* Translations that the GPU remembers until it is told to forget */
static unsigned char Tlb[FRAMES];

static int Fails(void) { return FailAfter >= 0 && FailAfter-- == 0; }

static unsigned AddFrames(unsigned char *Data, unsigned Count)
{
    unsigned i, First = NextFrame;

    if (NextFrame + Count > FRAMES) abort();
    for (i = 0; i < Count; ++i) Frame[NextFrame++] = Data + i * PAGE;
    LiveFrames += Count;
    return First;
}
static void DropFrames(unsigned First, unsigned Count)
{
    unsigned i;

    for (i = First; i < First + Count; ++i)
    {
        if (Tlb[i]) { ++Failures; printf("frame %u freed while the GPU can reach it\n", i); break; }
        Frame[i] = NULL;
    }
    LiveFrames -= Count;
}
static void *Pages(IDRM_U64 Bytes, unsigned char *Data, int IsUser)
{
    PAGES *P = calloc(1, sizeof(*P));

    P->Count = (unsigned)(Bytes / PAGE);
    P->Data = Data ? Data : calloc(1, Bytes);
    P->IsUser = IsUser;
    P->First = AddFrames(P->Data, P->Count);
    return P;
}
static void *AllocPages(void *X, IDRM_U64 Bytes) { (void)X; return Fails() ? NULL : Pages(Bytes, NULL, 0); }
static void *LockUser(void *X, IDRM_U64 A, IDRM_U64 Bytes, int R)
{ (void)X; (void)R; return A < 65536 || Fails() ? NULL : Pages(Bytes, (void *)(size_t)A, 1); }
static void FreePages(void *X, void *V, int IsUser)
{
    PAGES *P = V;

    (void)X;
    CHECK(P->IsUser == IsUser);
    DropFrames(P->First, P->Count);
    if (!IsUser) free(P->Data);
    free(P);
}
static IDRM_U64 PagePhysical(void *X, void *V, IDRM_U64 i)
{ (void)X; if (i >= ((PAGES *)V)->Count) abort(); return (((PAGES *)V)->First + i + 1) * PAGE; }
static IDRM_U64 Map(void *X, void *V, IDRM_U64 Bytes, int Wc)
{ (void)X; (void)Bytes; if (Fails()) return 0; ++LiveMaps; return (IDRM_U64)(size_t)((PAGES *)V)->Data + (Wc ? 1ull << 60 : 0); }
static void Unmap(void *X, void *V, IDRM_U64 A) { (void)X; (void)V; (void)A; --LiveMaps; }
static IDRM_U64 *AllocTable(void *X, IDRM_U64 *Physical)
{
    unsigned char *T;

    (void)X;
    if (Fails()) return NULL;
    T = calloc(1, PAGE);
    *Physical = (AddFrames(T, 1) + 1) * PAGE;
    return (IDRM_U64 *)T;
}
static void FreeTable(void *X, IDRM_U64 *T, IDRM_U64 P) { (void)X; DropFrames((unsigned)(P / PAGE) - 1, 1); free(T); }
static void *CreateState(void *X, IDRM_U32 Engine, IDRM_U64 Root)
{
    STATE *S;

    (void)X;
    if (Fails()) return NULL;
    S = malloc(sizeof(*S));
    S->Engine = Engine; S->Root = Root; ++LiveStates;
    return S;
}
static void DestroyState(void *X, void *S) { (void)X; free(S); --LiveStates; }
static void FlushTlb(void *X) { (void)X; ++FlushCount; memset(Tlb, 0, sizeof(Tlb)); }
static int Submit(void *X, IDRM_U32 e, void *S, IDRM_U64 Batch, IDRM_U32 Sequence)
{
    CHECK(((STATE *)S)->Engine == e);
    if (Jobs[e] == ROOM) return -IDRM_EBUSY;
    FlushTlb(X);
    Job[e][Jobs[e]].State = *(STATE *)S;
    Job[e][Jobs[e]].Batch = Batch;
    Job[e][Jobs[e]++].Sequence = Sequence;
    return 0;
}

static unsigned char *Translate(IDRM_U64 Root, IDRM_U64 Address)
{
    IDRM_U64 Entry = Root | 3;
    unsigned char *At = NULL;
    int Level;

    for (Level = 4; Level >= 0; --Level)
    {
        const IDRM_U64 n = (Entry & 0x7ffffffff000ull) / PAGE - 1;

        if (!(Entry & 1) || n >= FRAMES || !Frame[n]) { ++GpuFaults; return NULL; }
        Tlb[n] = 1;
        At = Frame[n];
        if (Level) Entry = ((IDRM_U64 *)At)[(Address >> (12 + 9 * (Level - 1))) & 511];
    }
    return At + (Address & 4095);
}
/* The page table entry for an address of a context */
static IDRM_U64 Pte(IDRM_U64 Root, IDRM_U64 Address)
{
    IDRM_U64 Entry = Root;
    int Level;

    for (Level = 3; Level >= 0; --Level)
        Entry = ((IDRM_U64 *)Frame[(Entry & 0x7ffffffff000ull) / PAGE - 1])[(Address >> (12 + 9 * Level)) & 511];
    return Entry;
}
/* A batch is a list of: destination, source or 0, value; until destination 0 */
static void Run(IDRM_U32 e)
{
    JOB J;
    IDRM_U64 *B;

    if (!Jobs[e] || Hang) return;
    J = Job[e][0];
    memmove(&Job[e][0], &Job[e][1], --Jobs[e] * sizeof(J));
    for (B = (IDRM_U64 *)Translate(J.State.Root, J.Batch); B && *B; B += 3)
    {
        IDRM_U64 *To = (IDRM_U64 *)Translate(J.State.Root, B[0]);
        IDRM_U64 *From = B[1] ? (IDRM_U64 *)Translate(J.State.Root, B[1]) : &B[2];

        if (To && From) *To = *From;
    }
    Done[e] = J.Sequence;
}
static IDRM_U32 Signaled(void *X, IDRM_U32 e) { (void)X; return Done[e]; }
static int Reset(void *X, IDRM_U32 e)
{
    FlushTlb(X);
    ++Resets;
    if (Jobs[e]) Done[e] = Job[e][Jobs[e] - 1].Sequence;
    Jobs[e] = 0;
    Hang = 0;
    return ResetWorks;
}
static IDRM_U64 Timestamp(void *X) { (void)X; return 0x123456789ull; }
static IDRM_U64 Now(void *X) { (void)X; return Clock; }
static void Pause(void *X) { (void)X; Clock += 1000; if (AutoRun) { Run(0); Run(1); } }
static void *Alloc(void *X, IDRM_U64 n) { (void)X; if (Fails()) return NULL; ++LiveAllocs; return calloc(1, n); }
static void Free(void *X, void *P) { (void)X; if (!P) abort(); --LiveAllocs; free(P); }

static const IDRM_OPS Ops = {AllocPages, LockUser, FreePages, PagePhysical, Map, Unmap, AllocTable, FreeTable,
    CreateState, DestroyState, Submit, Signaled, Reset, FlushTlb, Timestamp, Now, Pause, Alloc, Free};

/* --- the client --- */
static IDRM_DEVICE D;
static union { IDRM_HEADER H; IDRM_U64 Align; unsigned char Bytes[IDRM_MAX_REQUEST]; } M;
static IDRM_U64 Me = 1;

static int Send(IDRM_U32 Command, void *Payload, IDRM_U32 Size)
{
    IDRM_U32 n;

    memset(&M.H, 0, sizeof(M.H));
    M.H.Protocol = IDRM_PROTOCOL; M.H.Command = Command; M.H.Size = Size;
    memcpy(&M.H + 1, Payload, Size);
    n = IdrmDeviceRequest(&D, Me, &M, sizeof(M.H) + Size, sizeof(M));
    if (n != sizeof(M.H) + M.H.Size || !n) return -1000;
    memcpy(Payload, &M.H + 1, Size);
    return M.H.Result;
}
static int Args(IDRM_U32 Command, IDRM_U32 Handle, IDRM_U32 Value)
{ IDRM_ARGS A = {Handle, {Value, 0, 0}}; int r = Send(Command, &A, sizeof(A)); return Command == IDRM_CMD_SYNCOBJ_CREATE && !r ? (int)A.Handle : r; }
static IDRM_U32 NewBo(IDRM_U64 Size)
{ IDRM_GEM_CREATE G = {Size, 0, 0}; return Send(IDRM_CMD_GEM_CREATE, &G, sizeof(G)) ? 0 : G.Handle; }
static IDRM_U64 *MapBo(IDRM_U32 Bo, IDRM_U64 Size)
{ IDRM_GEM_MMAP G = {Bo, IDRM_MMAP_WB, Size, 0}; return Send(IDRM_CMD_GEM_MMAP, &G, sizeof(G)) ? NULL : (void *)(size_t)G.Address; }
static int UnmapBo(void *P) { IDRM_GEM_MMAP G = {0, 0, 0, (IDRM_U64)(size_t)P}; return Send(IDRM_CMD_GEM_MUNMAP, &G, sizeof(G)); }
static IDRM_U32 NewContext(int Two)
{
    IDRM_CONTEXT_CREATE C = {0};

    if (Two) { C.Engines = 3; C.Engine[2].Class = 1; }
    return Send(IDRM_CMD_CONTEXT_CREATE, &C, sizeof(C)) ? 0 : C.Context;
}
static int Exec(IDRM_U32 Context, IDRM_U64 Ring, const IDRM_EXEC_BUFFER *B, unsigned n, const IDRM_EXEC_FENCE *F, unsigned f)
{
    static union { IDRM_EXECBUFFER X; unsigned char Bytes[IDRM_MAX_REQUEST]; } U;

    memset(&U.X, 0, sizeof(U.X));
    U.X.Flags = Ring | BATCH_FIRST; U.X.Context = Context; U.X.Buffers = n; U.X.Fences = f;
    memcpy(&U.X + 1, B, n * sizeof(*B));
    if (f) memcpy((char *)(&U.X + 1) + n * sizeof(*B), F, f * sizeof(*F));
    return Send(IDRM_CMD_EXECBUFFER, &U, sizeof(U.X) + n * sizeof(*B) + f * sizeof(*F));
}
static int Wait(IDRM_U32 a, IDRM_U32 b, IDRM_U32 Flags, IDRM_U32 *First)
{
    struct { IDRM_SYNCOBJ S; IDRM_U32 h[2]; } W = {{Flags, b ? 2 : 1, 0, 0}, {a, b}};
    int r = Send(IDRM_CMD_SYNCOBJ_WAIT, &W, sizeof(W.S) + W.S.Count * 4);

    if (First) *First = W.S.First;
    return r;
}

static const IDRM_CONFIG Config = {.DeviceId = 0xa7a0, .Revision = 4, .EngineCount = 2, .EngineClass = {0, 1},
    .MaxSubslices = 6, .MaxEus = 16, .SubsliceMask = 0x3f, .EuMask = {0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff},
    .TimestampHz = 19200000, .MemoryBytes = 1ull << 30, .ApertureBytes = 1 << 28,
    .PteCached = 3, .PteUncached = 0x13, .PdeFlags = 3};

static void Start(IDRM_U32 Sequence)
{
    Done[0] = Done[1] = Sequence;
    Hang = 0; ResetWorks = 1; Resets = GpuFaults = 0; AutoRun = 0; FailAfter = -1; NextFrame = 0; Me = 1;
    CHECK(IdrmInit(&D, &Ops, NULL, &Config));
}
static void Stop(void)
{
    AutoRun = 1;
    IdrmRelease(&D, 1); IdrmRelease(&D, 2);
    CHECK(!D.Stats.Buffers && !D.Stats.MemoryUsed);
    IdrmFini(&D);
    CHECK(!LiveFrames && !LiveAllocs && !LiveStates && !LiveMaps && !GpuFaults);
    if (LiveFrames || LiveAllocs) { printf("left: %u frames, %u allocations\n", LiveFrames, LiveAllocs); exit(1); }
}

static void TestExec(IDRM_U32 Sequence)
{
    IDRM_U32 C, Batch, To, Big, s;
    IDRM_U64 *b, *t;
    IDRM_EXEC_BUFFER B[3];

    Start(Sequence);
    C = NewContext(0); Batch = NewBo(100); To = NewBo(3 * PAGE); Big = NewBo(5 << 20);
    CHECK(C && Batch && To && Big);
    b = MapBo(Batch, PAGE); t = MapBo(To, 3 * PAGE);
    /* across a 2 MB boundary, and in the upper half */
    B[0] = (IDRM_EXEC_BUFFER){Batch, PINNED, 0x1ff000};
    B[1] = (IDRM_EXEC_BUFFER){To, PINNED | WRITE, HIGH + 0x3fffe000};
    B[2] = (IDRM_EXEC_BUFFER){Big, PINNED, 0x7ffffe00000};
    b[0] = B[1].Offset + 2 * PAGE + 8; b[2] = 0x1122334455667788ull;
    b[3] = B[1].Offset; b[4] = 0x5000000; b[5] = 0; /* an unused address reads zeros */
    t[0] = 77;
    s = Args(IDRM_CMD_SYNCOBJ_CREATE, 0, 0);
    CHECK(Wait(s, 0, 0, NULL) == -IDRM_EINVAL);     /* nothing to wait for */
    CHECK(Wait(s, 0, 2, NULL) == -IDRM_EBUSY);
    CHECK(!Exec(C, 1, B, 3, &(IDRM_EXEC_FENCE){s, 2}, 1));
    CHECK(Args(IDRM_CMD_GEM_BUSY, To, 0) == -IDRM_EBUSY && Wait(s, 0, 0, NULL) == -IDRM_EBUSY);
    CHECK(!Wait(s, 0, 4, NULL));                    /* there is a fence */
    Run(0);
    CHECK(t[2 * 512 + 1] == 0x1122334455667788ull && t[0] == 0 && !GpuFaults);
    CHECK(!Args(IDRM_CMD_GEM_BUSY, To, 0) && !Wait(s, 0, 0, NULL));

    /* Another buffer at the same place: refused while busy, then replaces it */
    B[1].Handle = NewBo(PAGE);
    t = MapBo(B[1].Handle, PAGE);
    b[0] = B[1].Offset + 8; b[3] = 0;
    CHECK(!Exec(C, 1, (IDRM_EXEC_BUFFER[]){B[0], {To, PINNED | WRITE, B[1].Offset}}, 2, NULL, 0));
    CHECK(Exec(C, 1, B, 2, NULL, 0) == -IDRM_EBUSY);
    Run(0);
    CHECK(!Exec(C, 1, B, 2, NULL, 0)); Run(0);
    CHECK(t[1] == 0x1122334455667788ull);
    /* and one buffer to another place, over its old one, which leads nowhere then */
    B[2].Offset += 0x1000000;
    CHECK(!Exec(C, 1, B, 3, NULL, 0));
    CHECK(Pte(Job[0][0].State.Root, B[2].Offset - 0x1000000) == (D.ScratchPhysical[0] | 3) &&
          Pte(Job[0][0].State.Root, B[2].Offset) != (D.ScratchPhysical[0] | 3));
    Run(0);

    /* Closed while in use: freed only afterwards */
    CHECK(!Exec(C, 1, B, 3, NULL, 0));
    CHECK(!Args(IDRM_CMD_GEM_CLOSE, Big, 0) && Args(IDRM_CMD_GEM_BUSY, Big, 0) == -IDRM_ENOENT);
    CHECK(D.Stats.Buffers == 4); Run(0);
    CHECK(!Args(IDRM_CMD_GEM_BUSY, To, 0) && D.Stats.Buffers == 3);
    /* A mapping keeps it too */
    CHECK(!Args(IDRM_CMD_GEM_CLOSE, B[1].Handle, 0) && D.Stats.Buffers == 3);
    t[1] = 1; CHECK(!UnmapBo(t) && UnmapBo(t) == -IDRM_EINVAL);
    CHECK(!Args(IDRM_CMD_GEM_BUSY, To, 0) && D.Stats.Buffers == 2);
    /* A context, with its last batch still out */
    CHECK(!Exec(C, 1, B, 1, NULL, 0) && !Args(IDRM_CMD_CONTEXT_DESTROY, C, 0));
    CHECK(LiveStates == 2 && Exec(C, 1, B, 1, NULL, 0) == -IDRM_ENOENT);
    Run(0); CHECK(!Args(IDRM_CMD_GEM_BUSY, Batch, 0) && !LiveStates);
    Stop();
}

/* iris gives a buffer from its cache a new address, and the old one to another */
static void TestMoves(void)
{
    const IDRM_U64 X = 0x400000, Y = 0x800000;
    IDRM_U32 C, Batch, A, Other;
    IDRM_U64 *b, *a, *o;
    IDRM_EXEC_BUFFER B[3];

    Start(0);
    C = NewContext(0); Batch = NewBo(PAGE); A = NewBo(2 * PAGE); Other = NewBo(2 * PAGE);
    b = MapBo(Batch, PAGE); a = MapBo(A, 2 * PAGE); o = MapBo(Other, 2 * PAGE);
    B[0] = (IDRM_EXEC_BUFFER){Batch, PINNED, 0x10000};
    B[1] = (IDRM_EXEC_BUFFER){A, PINNED | WRITE, X};
    b[0] = X; b[2] = 1;
    CHECK(!Exec(C, 0, B, 2, NULL, 0));
    /* The other buffer comes first, while the old place is in use and after */
    B[1] = (IDRM_EXEC_BUFFER){Other, PINNED | WRITE, X}; B[2] = (IDRM_EXEC_BUFFER){A, PINNED | WRITE, Y};
    CHECK(Exec(C, 0, B, 3, NULL, 0) == -IDRM_EBUSY);
    Run(0); CHECK(a[0] == 1);
    b[2] = 2; CHECK(!Exec(C, 0, B, 3, NULL, 0)); Run(0); CHECK(o[0] == 2 && a[0] == 1);
    b[0] = Y; b[2] = 3; CHECK(!Exec(C, 0, B, 3, NULL, 0)); Run(0); CHECK(o[0] == 2 && a[0] == 3);
    /* They change places, with the batch in one of them the next time */
    B[1].Offset = Y; B[2].Offset = X;
    b[2] = 4; CHECK(!Exec(C, 0, B, 3, NULL, 0)); Run(0); CHECK(o[0] == 4 && a[0] == 3);
    B[0].Offset = Y; B[1].Offset = 0x10000; b[0] = X; b[2] = 5;
    CHECK(!Exec(C, 0, B, 3, NULL, 0)); Run(0); CHECK(o[0] == 4 && a[0] == 5);
    /* Real overlaps, by one page, in both orders */
    B[1].Offset = X + PAGE; CHECK(Exec(C, 0, B, 3, NULL, 0) == -IDRM_EINVAL);
    B[1].Offset = X - PAGE; CHECK(Exec(C, 0, B, 3, NULL, 0) == -IDRM_EINVAL && !Jobs[0]);
    Stop();
}

static void TestEngines(void)
{
    IDRM_U32 C, Batch, Batch2, To, s, s2, First = 9;
    IDRM_U64 *b, *t;
    IDRM_EXEC_BUFFER B[2], B2[2];
    unsigned i;

    Start(5);
    C = NewContext(1); Batch = NewBo(PAGE); Batch2 = NewBo(PAGE); To = NewBo(PAGE);
    b = MapBo(Batch, PAGE); t = MapBo(To, PAGE);
    B[0] = (IDRM_EXEC_BUFFER){Batch, PINNED, 0x10000}; B[1] = (IDRM_EXEC_BUFFER){To, PINNED | WRITE, 0x20000};
    B2[0] = (IDRM_EXEC_BUFFER){Batch2, PINNED, 0x30000}; B2[1] = (IDRM_EXEC_BUFFER){To, PINNED, 0x20000};
    b[0] = 0x20000; b[2] = 5;
    s = Args(IDRM_CMD_SYNCOBJ_CREATE, 0, 0); s2 = Args(IDRM_CMD_SYNCOBJ_CREATE, 0, 1);
    CHECK(!Exec(C, 0, B, 2, &(IDRM_EXEC_FENCE){s, 2}, 1));
    /* The copy engine must not read what the render engine still writes */
    CHECK(Exec(C, 2, B2, 2, NULL, 0) == -IDRM_EBUSY);
    B2[1].Flags |= ASYNC; CHECK(!Exec(C, 2, B2, 2, NULL, 0)); B2[1].Flags &= ~ASYNC;
    CHECK(Exec(C, 2, B2, 1, &(IDRM_EXEC_FENCE){s, 1}, 1) == -IDRM_EBUSY);
    CHECK(!Exec(C, 1, B, 1, &(IDRM_EXEC_FENCE){s, 1}, 1)); /* the same engine, in order */
    CHECK(!Wait(s, s2, 0, &First) && First == 1 && Wait(s, s2, 1, NULL) == -IDRM_EBUSY);
    Run(1);                                         /* the other order */
    CHECK(Args(IDRM_CMD_GEM_BUSY, To, 0) == -IDRM_EBUSY);
    Run(0); CHECK(t[0] == 5 && !Wait(s, s2, 1, NULL));
    CHECK(!Exec(C, 2, B2, 2, &(IDRM_EXEC_FENCE){s, 1}, 1));
    CHECK(Exec(C, 0, B, 2, NULL, 0) == -IDRM_EBUSY); /* a write after that read */
    B[1].Flags &= ~WRITE; CHECK(!Exec(C, 0, B, 2, NULL, 0)); /* two readers */
    while (Jobs[0]) Run(0);
    while (Jobs[1]) Run(1);
    /* A full ring */
    for (i = 0; i < ROOM; ++i) CHECK(!Exec(C, 0, B, 1, NULL, 0));
    CHECK(Exec(C, 0, B, 1, NULL, 0) == -IDRM_EBUSY && D.Emitted[0] == Job[0][ROOM - 1].Sequence);
    Run(0); CHECK(!Exec(C, 0, B, 1, NULL, 0));
    CHECK(Exec(C, 3, B, 1, NULL, 0) == -IDRM_EINVAL);
    Stop();
}

static void TestHang(int Works)
{
    IDRM_U32 C, C2, Batch, s;
    IDRM_EXEC_BUFFER B;
    IDRM_RESET_STATS R = {0};

    Start(0); ResetWorks = Works;
    C = NewContext(0); C2 = NewContext(0); Batch = NewBo(PAGE); B = (IDRM_EXEC_BUFFER){Batch, PINNED, 0x10000};
    s = Args(IDRM_CMD_SYNCOBJ_CREATE, 0, 0);
    Hang = 1;
    CHECK(!Exec(C, 0, &B, 1, &(IDRM_EXEC_FENCE){s, 2}, 1));
    Clock += IDRM_HANG_US - 1; CHECK(Wait(s, 0, 0, NULL) == -IDRM_EBUSY && !Resets);
    Clock += 1; CHECK(!Wait(s, 0, 0, NULL) && Resets == 1);
    CHECK(Exec(C, 0, &B, 1, NULL, 0) == -IDRM_EIO);
    R.Context = C; CHECK(!Send(IDRM_CMD_CONTEXT_RESET_STATS, &R, sizeof(R)) && R.Active == 1);
    CHECK(Exec(C2, 0, &B, 1, NULL, 0) == (Works ? 0 : -IDRM_EIO));
    R.Context = C2; CHECK(!Send(IDRM_CMD_CONTEXT_RESET_STATS, &R, sizeof(R)) && !R.Active && R.Pending == !Works);
    /* A long idle time is no hang; an exit with a hung batch ends */
    if (Works)
    {
        Run(0); Clock += IDRM_HANG_US * 3ull; CHECK(!Exec(C2, 0, &B, 1, NULL, 0) && Resets == 1);
        Hang = 1; IdrmRelease(&D, 1); CHECK(Resets == 2);
    }
    Stop();
}

static void TestRefusals(void)
{
    static const struct { IDRM_U64 Offset; IDRM_U32 Flags; } Bad[] = {
        {0x10001, PINNED}, {0x10000, 0x8}, {0x800000000000ull, PINNED}, {0xfffffffff000ull, PINNED},
        {HIGH + 0x7ffffffff000ull, PINNED}, {0x100000000ull, 0x10}, {0xfffff000, 0x10}, {0x10000, PINNED | 1}, {0x20000, PINNED}};
    IDRM_U32 C, C1, Batch, To, i, s;
    IDRM_EXEC_BUFFER B[2];
    IDRM_GEM_USERPTR U = {0};
    IDRM_GEM_CREATE G = {0};
    unsigned char *User = aligned_alloc(PAGE, 2 * PAGE);

    Start(0xfffffffe);
    C = NewContext(0); Batch = NewBo(PAGE); To = NewBo(2 * PAGE); s = Args(IDRM_CMD_SYNCOBJ_CREATE, 0, 0);
    B[0] = (IDRM_EXEC_BUFFER){Batch, PINNED, 0x20000};
    for (i = 0; i < sizeof(Bad) / sizeof(*Bad); ++i)
    {
        B[1] = (IDRM_EXEC_BUFFER){To, Bad[i].Flags, Bad[i].Offset};
        CHECK(Exec(C, 0, B, 2, NULL, 0) == -IDRM_EINVAL);
    }
    B[1] = B[0]; CHECK(Exec(C, 0, B, 2, NULL, 0) == -IDRM_EINVAL); /* twice */
    CHECK(Exec(C, 0, B, 1, &(IDRM_EXEC_FENCE){s, 1}, 1) == -IDRM_EINVAL);
    CHECK(Exec(C, 0, B, 1, &(IDRM_EXEC_FENCE){s, 4}, 1) == -IDRM_EINVAL && !Jobs[0]);
    /* Another process has none of these handles */
    Me = 2; C1 = NewContext(0);
    CHECK(Exec(C, 0, B, 1, NULL, 0) == -IDRM_ENOENT && Exec(C1, 0, B, 1, NULL, 0) == -IDRM_ENOENT);
    CHECK(Args(IDRM_CMD_GEM_CLOSE, Batch, 0) == -IDRM_ENOENT && Args(IDRM_CMD_CONTEXT_DESTROY, C, 0) == -IDRM_ENOENT);
    CHECK(Args(IDRM_CMD_SYNCOBJ_DESTROY, s, 0) == -IDRM_EINVAL && !MapBo(Batch, PAGE));
    Me = 1;
    G.Size = 0; CHECK(Send(IDRM_CMD_GEM_CREATE, &G, sizeof(G)) == -IDRM_EINVAL);
    G.Size = ~0ull; CHECK(Send(IDRM_CMD_GEM_CREATE, &G, sizeof(G)) == -IDRM_EINVAL);
    U.Address = (IDRM_U64)(size_t)User; U.Size = 2 * PAGE; U.Flags = 1;
    CHECK(Send(IDRM_CMD_GEM_USERPTR, &U, sizeof(U)) == -IDRM_ENODEV);
    U.Flags = 0; U.Size = PAGE + 1; CHECK(Send(IDRM_CMD_GEM_USERPTR, &U, sizeof(U)) == -IDRM_EINVAL);
    U.Size = 2 * PAGE; CHECK(!Send(IDRM_CMD_GEM_USERPTR, &U, sizeof(U)) && !MapBo(U.Handle, PAGE));
    /* The GPU writes to memory of the process */
    MapBo(Batch, PAGE)[0] = 0x51008; MapBo(Batch, PAGE)[2] = 99;
    B[1] = (IDRM_EXEC_BUFFER){U.Handle, PINNED | WRITE, 0x50000};
    CHECK(!Exec(C, 0, B, 2, NULL, 0)); Run(0); CHECK(((IDRM_U64 *)(User + PAGE))[1] == 99);
    /* Caching changes the page table entries of a bound buffer */
    CHECK(!Args(IDRM_CMD_GEM_SET_CACHING, Batch, 0) && !Exec(C, 0, B, 2, NULL, 0));
    CHECK((Pte(Job[0][0].State.Root, B[0].Offset) & 0xfff) == 0x13 && (Pte(Job[0][0].State.Root, B[1].Offset) & 0xfff) == 3);
    CHECK(Args(IDRM_CMD_GEM_SET_CACHING, Batch, 1) == -IDRM_EBUSY); Run(0);
    /* Sizes that do not match the command */
    for (i = 1; i < IDRM_CMD_PRESENT + 3; ++i)
    {
        IDRM_U32 One = 0;
        int r = Send(i, &One, 4);
        CHECK(r == -IDRM_EINVAL);
    }
    M.H.Protocol = 1; CHECK(!IdrmDeviceRequest(&D, 1, &M, sizeof(M.H), sizeof(M)));
    Stop(); free(User);
}

static void TestQuestions(void)
{
    struct { IDRM_QUERY Q; unsigned char Data[256]; } Q;
    IDRM_GETPARAM P = {34, 0};
    IDRM_CONTEXT_PARAM C = {0, 0, 3, 0};
    IDRM_REG_READ R = {0x2359, 0};

    Start(0);
    CHECK(!Send(IDRM_CMD_GETPARAM, &P, sizeof(P)) && P.Value == 96);
    P.Param = 9999; CHECK(Send(IDRM_CMD_GETPARAM, &P, sizeof(P)) == -IDRM_EINVAL);
    CHECK(!Send(IDRM_CMD_CONTEXT_GETPARAM, &C, sizeof(C)) && C.Value == 1ull << 48);
    CHECK(!Send(IDRM_CMD_REG_READ, &R, sizeof(R)) && R.Value == 0x123456789ull);
    memset(&Q, 0, sizeof(Q)); Q.Q.Id = 1;
    CHECK(!Send(IDRM_CMD_QUERY, &Q, sizeof(Q.Q)) && Q.Q.Length == 16 + 1 + 1 + 12);
    M.H.Protocol = IDRM_PROTOCOL; M.H.Command = IDRM_CMD_QUERY; M.H.Size = sizeof(Q.Q) + 30;
    memcpy(&M.H + 1, &Q, M.H.Size);
    CHECK(IdrmDeviceRequest(&D, 1, &M, sizeof(M.H) + M.H.Size, sizeof(M)) && !M.H.Result && M.H.Size == sizeof(Q.Q) + 30);
    CHECK(M.Bytes[sizeof(M.H) + 16 + 16] == 1 && M.Bytes[sizeof(M.H) + 16 + 17] == 0x3f && M.Bytes[sizeof(M.H) + 16 + 29] == 0xff);
    Q.Q.Id = 2; Q.Q.Length = 0; CHECK(!Send(IDRM_CMD_QUERY, &Q, sizeof(Q.Q)) && Q.Q.Length == 16 + 2 * 56);
    Q.Q.Id = 4; Q.Q.Length = 0; CHECK(!Send(IDRM_CMD_QUERY, &Q, sizeof(Q.Q)) && Q.Q.Length == 16 + 88);
    Q.Q.Id = 5; CHECK(Send(IDRM_CMD_QUERY, &Q, sizeof(Q.Q)) == -IDRM_ENODEV);
    Stop();
}

/* Random work of two processes against a model of what memory must hold, with
 * allocations failing now and then */
static void TestRandom(unsigned Seed, int Failing)
{
    enum { N = 12 };
    struct { IDRM_U32 h; IDRM_U64 *p; IDRM_U64 a, Want; unsigned Pages; } T[2][N];
    IDRM_U32 C[2][2];
    unsigned i, k, Step;
    IDRM_U64 Value = 1;

    srand(Seed); Start(Seed * 0x10000000u - 20);
    memset(T, 0, sizeof(T)); memset(C, 0, sizeof(C));
    for (Step = 0; Step < 3000; ++Step)
    {
        const unsigned o = rand() & 1, c = rand() & 1;

        Me = o + 1; i = rand() % N; k = rand() % N;
        if (Failing && rand() % 8 == 0) FailAfter = rand() % 6;
        switch (rand() % 8)
        {
        case 0:
            if (T[o][i].h || !(T[o][i].h = NewBo((T[o][i].Pages = 1 + rand() % 600) * PAGE))) break;
            T[o][i].p = MapBo(T[o][i].h, PAGE); T[o][i].Want = 0;
            T[o][i].a = (IDRM_U64)(rand() % 64) << 20 | (IDRM_U64)(rand() % 3) << 40;
            if (!T[o][i].p) { CHECK(!Args(IDRM_CMD_GEM_CLOSE, T[o][i].h, 0)); T[o][i].h = 0; }
            break;
        case 1:
            if (!T[o][i].h || rand() & 1) break;
            CHECK(!UnmapBo(T[o][i].p) && !Args(IDRM_CMD_GEM_CLOSE, T[o][i].h, 0));
            T[o][i].h = 0;
            break;
        case 2:
            if (!C[o][c]) C[o][c] = NewContext(0);
            else if (rand() % 8 == 0) { CHECK(!Args(IDRM_CMD_CONTEXT_DESTROY, C[o][c], 0)); C[o][c] = 0; }
            break;
        case 3: case 4: Run(rand() & 1); break;
        default:
        {
            IDRM_EXEC_BUFFER B[2];
            const IDRM_U64 At = (T[o][k].Pages - 1) * PAGE + 4088 * (T[o][k].Pages == 1);
            IDRM_U64 *b = T[o][i].p;
            int r;

            /* The first page of i is the batch, so only a buffer of its own */
            if (!C[o][c] || i == k || !T[o][i].h || !T[o][k].h || T[o][k].Pages != 1 ||
                Args(IDRM_CMD_GEM_BUSY, T[o][i].h, 0)) break;
            B[0] = (IDRM_EXEC_BUFFER){T[o][i].h, PINNED, T[o][i].a};
            B[1] = (IDRM_EXEC_BUFFER){T[o][k].h, PINNED | WRITE, T[o][k].a};
            b[0] = T[o][k].a + At; b[1] = 0; b[2] = ++Value; b[3] = 0;
            r = Exec(C[o][c], rand() & 1 ? 1 : 3, B, 2, NULL, 0);
            CHECK(!r || r == -IDRM_EBUSY || r == -IDRM_EINVAL || (Failing && r == -IDRM_ENOMEM));
            if (!r) T[o][k].Want = Value;
        }
        }
        FailAfter = -1;
        for (i = 0; i < N; ++i)
            if (T[o][i].h && T[o][i].Pages == 1 && !Args(IDRM_CMD_GEM_BUSY, T[o][i].h, 0) && T[o][i].Want)
                CHECK(T[o][i].p[511] == T[o][i].Want);
        CHECK(!GpuFaults);
        if (Failures > 20) exit(1);
    }
    Stop();
}

static IDRM_U32 Digest(const IDRM_U32 *Data, IDRM_U32 Count)
{ IDRM_U32 h = 2166136261u; while (Count--) h = (h ^ *Data++) * 16777619u; return h; }

/* The digests are of output that was compared with what the code of Linux 6.x
 * (the files named in idrm_lrc.c) makes of the same input, dword by dword */
static void TestImages(void)
{
    static const IDRM_U32 Want[4][5] = {
        {0x332a6678, 0x5364bde8, 0xb9dcf8e9, 0x10ebc797, 0x6059498f},
        {0xbb9053fe, 0xd6be5bec, 0xc4523906, 0x811c9dc5, 0},
        {0x55ef3c5e, 0xab8f2bf2, 0x14a108b9, 0xa77eda76, 0},
        {0x6c014f2b, 0x39e9a4a2, 0x64313037, 0x6155074e, 0}};
    static IDRM_U32 M[IDRM_LRC_MAX_PAGES * IDRM_LRC_PAGE];
    IDRM_U32 i, n, Tail, Got[5];

    for (i = 0; i < 4; ++i)
    {
        const IDRM_LRC_ENGINE E = {i & 2 ? 12 : 8, i & 1, 0, 0x77040, 0xabc000};

        memset(M, 0, sizeof(M));
        IdrmLrcBuild(&E, M, 0x123000, 0x55000, 16384, 0x7654321000ull, 1, 0x99000, i ? 0 : 128);
        Got[0] = Digest(M, IdrmLrcPages(&E) * IDRM_LRC_PAGE);
        for (n = 0; n < sizeof(M) / 4; ++n) M[n] = n * 2654435761u;
        IdrmLrcBuild(&E, M, 0x123000, 0x55000, 16384, 0x7654321000ull, 0, 0x99000, i ? 0 : 128);
        Got[1] = Digest(M, IdrmLrcPages(&E) * IDRM_LRC_PAGE);
        n = IdrmLrcRequest(&E, M, 0x7fff12345000ull, 0xcafe, &Tail);
        CHECK(n <= IDRM_LRC_REQUEST && !(Tail & 1) && !(n & 1) && n > Tail);
        Got[2] = Digest(M, n);
        n = IdrmLrcContextWa(&E, M);
        CHECK(n <= IDRM_LRC_CONTEXT_WA && !(n & 1));
        Got[3] = Digest(M, n);
        Got[4] = i ? 0 : Digest(M, IdrmLrcIndirect8(&E, M) / 4);
        for (n = 0; n < 5; ++n)
        {
            CHECK(Got[n] == Want[i][n]);
            if (Got[n] != Want[i][n]) printf("image %u part %u: 0x%08x\n", i, n, Got[n]);
        }
    }
}

int main(void)
{
    unsigned i;

    setvbuf(stdout, NULL, _IONBF, 0);
    TestExec(0); TestExec(0xfffffffd); TestExec(0x7ffffffe);
    TestMoves();
    TestEngines(); TestHang(1); TestHang(0); TestRefusals(); TestQuestions(); TestImages();
    for (i = 1; i <= 24; ++i) TestRandom(i, i & 1);
    printf("%d checks, %d failures\n", Checks, Failures);
    return Failures != 0;
}
