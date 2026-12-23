/* SPDX-License-Identifier: MIT
 * The i915 kernel ABI subset for Mesa's iris driver; see idrm_core.h.
 * Behaviour and values follow Linux's i915 (Copyright (c) 2008-2024 Intel
 * Corporation): i915_getparam.c, i915_query.c, gem/i915_gem_execbuffer.c,
 * gt/gen8_ppgtt.c.
 */
#ifdef IDRM_HOST_TEST
#include <string.h>
#else
#include <ntddk.h>
#endif
#include "idrm_core.h"

#define PAGE 4096ull
#define ADDRESS_MASK ((1ull << IDRM_ADDRESS_BITS) - 1)

/* i915_drm.h and drm.h */
#define EXEC_RING_MASK 0x3full
#define EXEC_NO_RELOC (1ull << 11)
#define EXEC_HANDLE_LUT (1ull << 12)
#define EXEC_BATCH_FIRST (1ull << 18)
#define EXEC_FENCE_ARRAY (1ull << 19)
#define EXEC_KNOWN (EXEC_RING_MASK | EXEC_NO_RELOC | EXEC_HANDLE_LUT | EXEC_BATCH_FIRST | EXEC_FENCE_ARRAY)
#define OBJECT_WRITE (1u << 2)
#define OBJECT_48B (1u << 3)
#define OBJECT_PINNED (1u << 4)
#define OBJECT_ASYNC (1u << 6)
#define OBJECT_CAPTURE (1u << 7)
#define OBJECT_KNOWN (OBJECT_WRITE | OBJECT_48B | OBJECT_PINNED | OBJECT_ASYNC | OBJECT_CAPTURE)
#define FENCE_WAIT 1u
#define FENCE_SIGNAL 2u
#define WAIT_ALL 1u
#define WAIT_FOR_SUBMIT 2u
#define WAIT_AVAILABLE 4u
#define USERPTR_READ_ONLY 1u
#define USERPTR_PROBE 2u
#define CLASS_RENDER 0
#define CLASS_COPY 1

typedef struct
{
    IDRM_BO *Bo;
    IDRM_U64 Address;                   /* page aligned, 48 bits */
} IDRM_VMA;

/* A page table and, except on the last level, the tables below it */
struct _IDRM_TABLE
{
    IDRM_U64 *Entry;
    IDRM_U64 Physical;
    IDRM_TABLE *Child[512];
};

struct _IDRM_BO
{
    IDRM_U64 Owner, Size;
    void *Pages;
    IDRM_BO *NextClosed;
    IDRM_U64 Address[2];                /* user mappings: write combined, cached */
    IDRM_U32 Mappings[2];
    IDRM_U32 Tiling, Bindings, Serial;
    IDRM_U64 Wanted;                    /* address in the batch with that Serial */
    IDRM_U32 Used[IDRM_ENGINES], Written[IDRM_ENGINES]; /* sequence numbers */
    IDRM_U8 IsUsed[IDRM_ENGINES], IsWritten[IDRM_ENGINES];
    IDRM_U8 IsUser, Uncached;
};

struct _IDRM_CONTEXT
{
    IDRM_U64 Owner;
    IDRM_CONTEXT *NextClosed;
    IDRM_TABLE *Root;
    IDRM_VMA *Vma;                      /* by address, without overlaps */
    IDRM_U32 VmaCount, VmaSize;
    IDRM_U32 Engines;                   /* 0: the legacy selectors */
    IDRM_U8 Engine[IDRM_MAX_ENGINES];
    void *State[IDRM_MAX_ENGINES];      /* for each slot, or each engine */
    IDRM_U32 Used[IDRM_ENGINES];
    IDRM_U8 IsUsed[IDRM_ENGINES];
    IDRM_U32 Hung;
    IDRM_U8 Banned;
};

struct _IDRM_SYNC
{
    IDRM_U64 Owner;
    IDRM_U32 Engine, Sequence;
    IDRM_U8 HasFence, Signaled;
};

/* --- handles ------------------------------------------------------------ */

static IDRM_U32
HandleAdd(IDRM_DEVICE *D, IDRM_HANDLES *H, void *Entry)
{
    IDRM_U32 i;

    if (H->Count == H->Size)
    {
        IDRM_U32 Size = H->Size ? H->Size * 2 : 64;
        void **New = D->Ops->Alloc(D->Context, (IDRM_U64)Size * sizeof(*New));

        if (!New)
            return 0;
        if (H->Entry)
        {
            memcpy(New, H->Entry, H->Size * sizeof(*New));
            D->Ops->Free(D->Context, H->Entry);
        }
        H->Hint = H->Size;
        H->Entry = New;
        H->Size = Size;
    }
    for (i = H->Hint; H->Entry[i]; i = (i + 1) % H->Size)
        ;
    H->Entry[i] = Entry;
    H->Hint = (i + 1) % H->Size;
    ++H->Count;
    return i + 1;
}

static void
HandleRemove(IDRM_HANDLES *H, IDRM_U32 Handle)
{
    H->Entry[Handle - 1] = NULL;
    --H->Count;
}

/* Each kind of object starts with its owner */
static void *
HandleFind(const IDRM_HANDLES *H, IDRM_U64 Owner, IDRM_U32 Handle)
{
    void *Entry = Handle && Handle <= H->Size ? H->Entry[Handle - 1] : NULL;

    return Entry && *(IDRM_U64 *)Entry == Owner ? Entry : NULL;
}

/* --- fences ------------------------------------------------------------- */

static int
Passed(const IDRM_DEVICE *D, IDRM_U32 Engine, IDRM_U32 Sequence)
{
    /* Not one of those that are still out. However old a number is, it does not
     * look like a new one for long. */
    return Sequence - D->Signaled[Engine] - 1 >= D->Emitted[Engine] - D->Signaled[Engine];
}

/* Used by the GPU, on another engine than ExceptEngine */
static int
BoBusy(IDRM_DEVICE *D, IDRM_BO *Bo, IDRM_U32 ExceptEngine, int WritesOnly)
{
    IDRM_U32 e;
    int Busy = 0;

    for (e = 0; e < D->Config.EngineCount; ++e)
    {
        if (Bo->IsUsed[e] && Passed(D, e, Bo->Used[e]))
            Bo->IsUsed[e] = 0;
        if (Bo->IsWritten[e] && Passed(D, e, Bo->Written[e]))
            Bo->IsWritten[e] = 0;
        if (e != ExceptEngine && (WritesOnly ? Bo->IsWritten[e] : Bo->IsUsed[e]))
            Busy = 1;
    }
    return Busy;
}

static int
ContextBusy(IDRM_DEVICE *D, IDRM_CONTEXT *C)
{
    IDRM_U32 e;
    int Busy = 0;

    for (e = 0; e < D->Config.EngineCount; ++e)
    {
        if (C->IsUsed[e] && Passed(D, e, C->Used[e]))
            C->IsUsed[e] = 0;
        Busy |= C->IsUsed[e];
    }
    return Busy;
}

static void
SyncUpdate(const IDRM_DEVICE *D, IDRM_SYNC *S)
{
    if (S->HasFence && !S->Signaled && Passed(D, S->Engine, S->Sequence))
        S->Signaled = 1;
}

/* --- address spaces ------------------------------------------------------- */

static void
FillTable(IDRM_U64 *Table, IDRM_U64 Entry)
{
    IDRM_U32 i;

    for (i = 0; i < 512; ++i)
        Table[i] = Entry;
}

/* Level 3 is the root (PML4), level 0 has the pages */
static IDRM_TABLE *
TableCreate(IDRM_DEVICE *D, IDRM_U32 Level)
{
    IDRM_TABLE *T = D->Ops->Alloc(D->Context, sizeof(*T));

    if (!T)
        return NULL;
    T->Entry = D->Ops->AllocTable(D->Context, &T->Physical);
    if (!T->Entry)
    {
        D->Ops->Free(D->Context, T);
        return NULL;
    }
    FillTable(T->Entry, D->ScratchPhysical[Level] | (Level ? D->Config.PdeFlags : D->Config.PteCached));
    return T;
}

static void
TableDestroy(IDRM_DEVICE *D, IDRM_TABLE *T, IDRM_U32 Level)
{
    IDRM_U32 i;

    if (!T)
        return;
    for (i = 0; Level && i < 512; ++i)
        TableDestroy(D, T->Child[i], Level - 1);
    D->Ops->FreeTable(D->Context, T->Entry, T->Physical);
    D->Ops->Free(D->Context, T);
}

/* The last-level table for an address; NULL if there is none and Create is 0,
 * or without memory */
static IDRM_TABLE *
TableFind(IDRM_DEVICE *D, IDRM_CONTEXT *C, IDRM_U64 Address, int Create)
{
    IDRM_TABLE *T = C->Root;
    IDRM_U32 Level;

    for (Level = 3; T && Level; --Level)
    {
        IDRM_U32 i = (IDRM_U32)(Address >> (12 + 9 * Level)) & 511;

        if (!T->Child[i] && Create)
        {
            T->Child[i] = TableCreate(D, Level - 1);
            if (T->Child[i])
                T->Entry[i] = T->Child[i]->Physical | D->Config.PdeFlags;
        }
        T = T->Child[i];
    }
    return T;
}

/* The first mapping that ends after Address */
static IDRM_U32
VmaFind(const IDRM_CONTEXT *C, IDRM_U64 Address)
{
    IDRM_U32 Low = 0, High = C->VmaCount;

    while (Low < High)
    {
        IDRM_U32 Middle = (Low + High) / 2;

        if (C->Vma[Middle].Address + C->Vma[Middle].Bo->Size <= Address)
            Low = Middle + 1;
        else
            High = Middle;
    }
    return Low;
}

/* The GPU no longer uses the buffer */
static void
VmaRemove(IDRM_DEVICE *D, IDRM_CONTEXT *C, IDRM_U32 Index)
{
    IDRM_VMA V = C->Vma[Index];
    IDRM_TABLE *T = NULL;
    IDRM_U64 a;

    for (a = V.Address; a < V.Address + V.Bo->Size; a += PAGE)
    {
        if (!T || !((a >> 12) & 511))
            T = TableFind(D, C, a, 0);
        T->Entry[(a >> 12) & 511] = D->ScratchPhysical[0] | D->Config.PteCached;
    }
    --V.Bo->Bindings;
    --C->VmaCount;
    memmove(&C->Vma[Index], &C->Vma[Index + 1], (C->VmaCount - Index) * sizeof(V));
}

static int
VmaBind(IDRM_DEVICE *D, IDRM_CONTEXT *C, IDRM_BO *Bo, IDRM_U64 Address)
{
    const IDRM_U32 Flags = Bo->Uncached ? D->Config.PteUncached : D->Config.PteCached;
    IDRM_U32 Index = VmaFind(C, Address), i;
    IDRM_TABLE *T = NULL;
    IDRM_U64 a;

    if (Index < C->VmaCount && C->Vma[Index].Bo == Bo && C->Vma[Index].Address == Address)
        return 0;
    /* Whatever else is there, or the buffer's old place, goes if it is idle.
     * The search for the old place is slow, but iris rarely moves buffers. */
    while (Index < C->VmaCount && C->Vma[Index].Address < Address + Bo->Size)
    {
        IDRM_BO *Other = C->Vma[Index].Bo;

        /* Two buffers of this batch overlap, unless the other one is about to
         * move away */
        if (Other != Bo && Other->Serial == D->Serial && Other->Wanted < Address + Bo->Size &&
            Address < Other->Wanted + Other->Size)
            return -IDRM_EINVAL;
        if (BoBusy(D, Other, ~0u, 0))
            return -IDRM_EBUSY;
        VmaRemove(D, C, Index);
    }
    for (i = 0; Bo->Bindings && i < C->VmaCount; ++i)
    {
        if (C->Vma[i].Bo != Bo)
            continue;
        if (BoBusy(D, Bo, ~0u, 0))
            return -IDRM_EBUSY;
        VmaRemove(D, C, i);
        Index = VmaFind(C, Address);
        break;
    }
    if (C->VmaCount == C->VmaSize)
    {
        IDRM_U32 Size = C->VmaSize ? C->VmaSize * 2 : 64;
        IDRM_VMA *New = D->Ops->Alloc(D->Context, (IDRM_U64)Size * sizeof(*New));

        if (!New)
            return -IDRM_ENOMEM;
        if (C->Vma)
        {
            memcpy(New, C->Vma, C->VmaCount * sizeof(*New));
            D->Ops->Free(D->Context, C->Vma);
        }
        C->Vma = New;
        C->VmaSize = Size;
    }
    /* All tables first: a failure leaves no half mapping */
    for (a = Address & ~(PAGE * 512 - 1); a < Address + Bo->Size; a += PAGE * 512)
        if (!TableFind(D, C, a, 1))
            return -IDRM_ENOMEM;
    for (a = Address; a < Address + Bo->Size; a += PAGE)
    {
        if (!T || !((a >> 12) & 511))
            T = TableFind(D, C, a, 0);
        T->Entry[(a >> 12) & 511] = D->Ops->PagePhysical(D->Context, Bo->Pages, (a - Address) >> 12) | Flags;
    }
    memmove(&C->Vma[Index + 1], &C->Vma[Index], (C->VmaCount - Index) * sizeof(*C->Vma));
    C->Vma[Index].Bo = Bo;
    C->Vma[Index].Address = Address;
    ++C->VmaCount;
    ++Bo->Bindings;
    return 0;
}

/* From all address spaces; the GPU is done with it */
static void
BoUnbind(IDRM_DEVICE *D, IDRM_BO *Bo)
{
    IDRM_CONTEXT *C, *Closed = D->ClosedContexts;
    IDRM_U32 i = 0, v;

    while (Bo->Bindings && (Closed || i < D->Contexts.Size))
    {
        if (Closed)
        {
            C = Closed;
            Closed = C->NextClosed;
        }
        else
            C = D->Contexts.Entry[i++];
        for (v = 0; C && v < C->VmaCount; ++v)
        {
            if (C->Vma[v].Bo == Bo)
            {
                VmaRemove(D, C, v);
                break;
            }
        }
    }
}

/* --- buffers --------------------------------------------------------------- */

static void ContextFree(IDRM_DEVICE *D, IDRM_CONTEXT *C);

/* Frees closed contexts and buffers that nothing uses any more */
static void
Collect(IDRM_DEVICE *D)
{
    IDRM_BO **Link = &D->Closed, *Free = NULL, *Bo;
    IDRM_CONTEXT **ContextLink = &D->ClosedContexts, *C;

    while ((C = *ContextLink) != NULL)
    {
        if (ContextBusy(D, C))
        {
            ContextLink = &C->NextClosed;
            continue;
        }
        *ContextLink = C->NextClosed;
        ContextFree(D, C);
    }
    while ((Bo = *Link) != NULL)
    {
        if (Bo->Mappings[0] || Bo->Mappings[1] || BoBusy(D, Bo, ~0u, 0))
        {
            Link = &Bo->NextClosed;
            continue;
        }
        BoUnbind(D, Bo);
        *Link = Bo->NextClosed;
        Bo->NextClosed = Free;
        Free = Bo;
    }
    /* The GPU must not reach the pages through an old translation */
    if (Free)
        D->Ops->FlushTlb(D->Context);
    while ((Bo = Free) != NULL)
    {
        Free = Bo->NextClosed;
        D->Ops->FreePages(D->Context, Bo->Pages, Bo->IsUser);
        if (!Bo->IsUser)
            D->Stats.MemoryUsed -= Bo->Size;
        --D->Stats.Buffers;
        D->Ops->Free(D->Context, Bo);
    }
}

/* Reads the GPU's progress; ends work that hangs */
static void
Update(IDRM_DEVICE *D)
{
    IDRM_U32 e;

    for (e = 0; e < D->Config.EngineCount; ++e)
    {
        IDRM_U32 Now = D->Ops->Signaled(D->Context, e);
        IDRM_CONTEXT *C = D->Last[e];

        /* Nothing but a number between the last one and what was sent counts */
        if (Now != D->Signaled[e] && (int)(Now - D->Signaled[e]) > 0 && (int)(D->Emitted[e] - Now) >= 0)
        {
            D->Signaled[e] = Now;
            D->Progress[e] = D->Ops->Now(D->Context);
        }
        if (D->Signaled[e] == D->Emitted[e] || D->Lost ||
            D->Ops->Now(D->Context) - D->Progress[e] < IDRM_HANG_US)
            continue;
        if (C)
        {
            C->Banned = 1;
            ++C->Hung;
        }
        if (!D->Ops->Reset(D->Context, e))
            D->Lost = 1;
        D->Signaled[e] = D->Emitted[e];
    }
    /* After a failed reset nothing runs on the other engine either */
    for (e = 0; D->Lost && e < D->Config.EngineCount; ++e)
        D->Signaled[e] = D->Emitted[e];
    D->Stats.Emitted = D->Emitted[0];
    D->Stats.Signaled = D->Signaled[0];
    D->Stats.Lost = D->Lost;
    Collect(D);
}

static int
BoCreate(IDRM_DEVICE *D, IDRM_U64 Owner, IDRM_U64 Size, void *Pages, int IsUser, IDRM_U32 *Handle)
{
    IDRM_BO *Bo = D->Ops->Alloc(D->Context, sizeof(*Bo));

    if (Bo)
    {
        Bo->Owner = Owner;
        Bo->Size = Size;
        Bo->Pages = Pages;
        Bo->IsUser = (IDRM_U8)IsUser;
        *Handle = HandleAdd(D, &D->Bos, Bo);
        if (*Handle)
        {
            ++D->Stats.Buffers;
            if (!IsUser)
                D->Stats.MemoryUsed += Size;
            return 0;
        }
        D->Ops->Free(D->Context, Bo);
    }
    D->Ops->FreePages(D->Context, Pages, IsUser);
    return -IDRM_ENOMEM;
}

static int
GemCreate(IDRM_DEVICE *D, IDRM_U64 Owner, IDRM_GEM_CREATE *G)
{
    /* Leaves the system a quarter of its memory */
    const IDRM_U64 Limit = D->Config.MemoryBytes / 4 * 3;
    void *Pages;

    if (!G->Size || G->Size > Limit)
        return -IDRM_EINVAL;
    G->Size = (G->Size + PAGE - 1) & ~(PAGE - 1);
    if (G->Size > Limit || D->Stats.MemoryUsed > Limit - G->Size)
        return -IDRM_ENOMEM;
    Pages = D->Ops->AllocPages(D->Context, G->Size);
    return Pages ? BoCreate(D, Owner, G->Size, Pages, 0, &G->Handle) : -IDRM_ENOMEM;
}

static int
GemUserptr(IDRM_DEVICE *D, IDRM_U64 Owner, IDRM_GEM_USERPTR *G)
{
    void *Pages;

    if (!G->Size || (G->Size | G->Address) & (PAGE - 1) || G->Address + G->Size < G->Address ||
        G->Size > D->Config.MemoryBytes / 2 || G->Flags & ~(USERPTR_READ_ONLY | USERPTR_PROBE))
        return -IDRM_EINVAL;
    /* A page table entry cannot keep the GPU from writing on every generation */
    if (G->Flags & USERPTR_READ_ONLY)
        return -IDRM_ENODEV;
    Pages = D->Ops->LockUser(D->Context, G->Address, G->Size, 0);
    return Pages ? BoCreate(D, Owner, G->Size, Pages, 1, &G->Handle) : -IDRM_EFAULT;
}

static void
BoClose(IDRM_DEVICE *D, IDRM_BO *Bo, IDRM_U32 Handle)
{
    HandleRemove(&D->Bos, Handle);
    Bo->NextClosed = D->Closed;
    D->Closed = Bo;
}

static int
GemMmap(IDRM_DEVICE *D, IDRM_BO *Bo, IDRM_GEM_MMAP *M)
{
    const IDRM_U32 i = M->Mode == IDRM_MMAP_WB;

    if ((M->Mode != IDRM_MMAP_WB && M->Mode != IDRM_MMAP_WC) || !M->Size || M->Size > Bo->Size)
        return -IDRM_EINVAL;
    if (Bo->IsUser)
        return -IDRM_ENODEV;
    if (!Bo->Mappings[i])
    {
        Bo->Address[i] = D->Ops->Map(D->Context, Bo->Pages, Bo->Size, !i);
        if (!Bo->Address[i])
            return -IDRM_ENOMEM;
    }
    ++Bo->Mappings[i];
    M->Address = Bo->Address[i];
    return 0;
}

static int
BoUnmap(IDRM_DEVICE *D, IDRM_BO *Bo, IDRM_U64 Owner, IDRM_U64 Address)
{
    IDRM_U32 i;

    for (i = 0; i < 2; ++i)
    {
        if (!Bo || Bo->Owner != Owner || !Bo->Mappings[i] || Bo->Address[i] != Address)
            continue;
        if (!--Bo->Mappings[i])
            D->Ops->Unmap(D->Context, Bo->Pages, Address);
        return 1;
    }
    return 0;
}

static int
GemMunmap(IDRM_DEVICE *D, IDRM_U64 Owner, const IDRM_GEM_MMAP *M)
{
    IDRM_U32 i;
    IDRM_BO *Bo;

    if (!M->Address)
        return -IDRM_EINVAL;
    for (Bo = D->Closed; Bo; Bo = Bo->NextClosed)
        if (BoUnmap(D, Bo, Owner, M->Address))
            return 0;
    for (i = 0; i < D->Bos.Size; ++i)
        if (BoUnmap(D, D->Bos.Entry[i], Owner, M->Address))
            return 0;
    return -IDRM_EINVAL;
}

/* --- contexts ------------------------------------------------------------------ */

static void
ContextFree(IDRM_DEVICE *D, IDRM_CONTEXT *C)
{
    IDRM_U32 i;

    /* The GPU remembers page tables too */
    D->Ops->FlushTlb(D->Context);
    for (i = 0; i < IDRM_MAX_ENGINES; ++i)
        if (C->State[i])
            D->Ops->DestroyState(D->Context, C->State[i]);
    for (i = 0; i < C->VmaCount; ++i)
        --C->Vma[i].Bo->Bindings;
    TableDestroy(D, C->Root, 3);
    if (C->Vma)
        D->Ops->Free(D->Context, C->Vma);
    for (i = 0; i < IDRM_ENGINES; ++i)
        if (D->Last[i] == C)
            D->Last[i] = NULL;
    D->Ops->Free(D->Context, C);
}

static void
ContextClose(IDRM_DEVICE *D, IDRM_CONTEXT *C, IDRM_U32 Handle)
{
    HandleRemove(&D->Contexts, Handle);
    C->NextClosed = D->ClosedContexts;
    D->ClosedContexts = C;
}

static int
ContextCreate(IDRM_DEVICE *D, IDRM_U64 Owner, IDRM_CONTEXT_CREATE *P)
{
    const IDRM_U32 States = P->Engines ? P->Engines : D->Config.EngineCount;
    IDRM_CONTEXT *C;
    IDRM_U32 i, e;

    if (P->Engines > IDRM_MAX_ENGINES)
        return -IDRM_EINVAL;
    C = D->Ops->Alloc(D->Context, sizeof(*C));
    if (!C)
        return -IDRM_ENOMEM;
    C->Owner = Owner;
    C->Engines = P->Engines;
    for (i = 0; i < States; ++i)
    {
        for (e = 0; P->Engines && e < D->Config.EngineCount; ++e)
            if (P->Engine[i].Class == D->Config.EngineClass[e] && !P->Engine[i].Instance)
                break;
        C->Engine[i] = (IDRM_U8)(P->Engines ? e : i);
        if (P->Engines && e == D->Config.EngineCount)
        {
            ContextFree(D, C);
            return -IDRM_ENOENT;
        }
    }
    C->Root = TableCreate(D, 3);
    for (i = 0; C->Root && i < States; ++i)
    {
        C->State[i] = D->Ops->CreateState(D->Context, C->Engine[i], C->Root->Physical);
        if (!C->State[i])
            break;
    }
    P->Context = C->Root && i == States ? HandleAdd(D, &D->Contexts, C) : 0;
    if (P->Context)
        return 0;
    ContextFree(D, C);
    return -IDRM_ENOMEM;
}

static int
ContextParam(IDRM_DEVICE *D, IDRM_U64 Owner, IDRM_CONTEXT_PARAM *P, int Set)
{
    enum { ParamGttSize = 3, ParamPriority = 6, ParamRecoverable = 8 };

    /* Context 0 is the default one, which iris asks for the size of the GTT */
    if (P->Context && !HandleFind(&D->Contexts, Owner, P->Context))
        return -IDRM_ENOENT;
    if (!Set && P->Param == ParamGttSize)
        P->Value = D->Stats.GttSize;
    else if (!Set && P->Param == ParamPriority)
        P->Value = 0;
    else if (!Set && P->Param == ParamRecoverable)
        P->Value = 0;
    else if (Set && P->Param == ParamPriority && !P->Value)
        ;                               /* there is one priority */
    else if (Set && P->Param == ParamRecoverable && P->Value <= 1)
        ;                               /* a hung context is always lost */
    else
        return -IDRM_EINVAL;
    return 0;
}

/* --- submission ------------------------------------------------------------------ */

static int
Execbuffer(IDRM_DEVICE *D, IDRM_U64 Owner, IDRM_EXECBUFFER *X, IDRM_U32 Bytes)
{
    const IDRM_EXEC_BUFFER *B = (const IDRM_EXEC_BUFFER *)(X + 1);
    const IDRM_EXEC_FENCE *F;
    IDRM_CONTEXT *C = HandleFind(&D->Contexts, Owner, X->Context);
    IDRM_U32 Slot = (IDRM_U32)(X->Flags & EXEC_RING_MASK), Engine, Sequence, i;
    int Error;

    if (!X->Buffers || X->Buffers > IDRM_MAX_BUFFERS || X->Fences > IDRM_MAX_FENCES ||
        Bytes != sizeof(*X) + X->Buffers * sizeof(*B) + X->Fences * sizeof(*F) ||
        X->Flags & ~EXEC_KNOWN || !(X->Flags & EXEC_BATCH_FIRST))
        return -IDRM_EINVAL;
    F = (const IDRM_EXEC_FENCE *)(B + X->Buffers);
    if (!C)
        return -IDRM_ENOENT;
    if (D->Lost || C->Banned)
        return -IDRM_EIO;
    if (C->Engines)
    {
        if (Slot >= C->Engines)
            return -IDRM_EINVAL;
    }
    else
    {
        /* I915_EXEC_DEFAULT, _RENDER and _BLT */
        const IDRM_U16 Class = Slot == 3 ? CLASS_COPY : CLASS_RENDER;

        if (Slot > 1 && Slot != 3)
            return -IDRM_EINVAL;
        for (Slot = 0; Slot < D->Config.EngineCount && D->Config.EngineClass[Slot] != Class; ++Slot)
            ;
        if (Slot == D->Config.EngineCount)
            return -IDRM_EINVAL;
    }
    Engine = C->Engine[Slot];

    /* Everything is checked before anything changes */
    ++D->Serial;
    for (i = 0; i < X->Buffers; ++i)
    {
        IDRM_BO *Bo = HandleFind(&D->Bos, Owner, B[i].Handle);
        const IDRM_U64 Address = B[i].Offset & ADDRESS_MASK;

        if (!Bo)
            return -IDRM_ENOENT;
        /* The upper bits repeat bit 47 */
        if (Bo->Serial == D->Serial || B[i].Flags & ~OBJECT_KNOWN || !(B[i].Flags & OBJECT_PINNED) ||
            Address & (PAGE - 1) || Address + Bo->Size > ADDRESS_MASK + 1 ||
            (Address >> 47 ? B[i].Offset != (Address | ~ADDRESS_MASK) : B[i].Offset != Address) ||
            (!(B[i].Flags & OBJECT_48B) && Address + Bo->Size > 1ull << 32))
            return -IDRM_EINVAL;
        Bo->Serial = D->Serial;
        Bo->Wanted = Address;
        /* The other engine first, unless the client takes care of that */
        if (!(B[i].Flags & OBJECT_ASYNC) && BoBusy(D, Bo, Engine, !(B[i].Flags & OBJECT_WRITE)))
            return -IDRM_EBUSY;
        if (!i && (X->BatchStart & 7 || X->BatchLength & 7 || X->BatchStart >= Bo->Size ||
                   X->BatchLength > Bo->Size - X->BatchStart))
            return -IDRM_EINVAL;
    }
    for (i = 0; i < X->Fences; ++i)
    {
        IDRM_SYNC *S = HandleFind(&D->Syncs, Owner, F[i].Handle);

        if (!S)
            return -IDRM_ENOENT;
        if (!(F[i].Flags & (FENCE_WAIT | FENCE_SIGNAL)) || F[i].Flags & ~(FENCE_WAIT | FENCE_SIGNAL))
            return -IDRM_EINVAL;
        if (!(F[i].Flags & FENCE_WAIT))
            continue;
        SyncUpdate(D, S);
        if (!S->HasFence)
            return -IDRM_EINVAL;
        if (!S->Signaled && S->Engine != Engine)
            return -IDRM_EBUSY;
    }
    for (i = 0; i < X->Buffers; ++i)
    {
        Error = VmaBind(D, C, HandleFind(&D->Bos, Owner, B[i].Handle), B[i].Offset & ADDRESS_MASK);
        if (Error)
            return Error;
    }

    if (D->Emitted[Engine] == D->Signaled[Engine])
        D->Progress[Engine] = D->Ops->Now(D->Context);
    Sequence = D->Emitted[Engine] + 1;
    Error = D->Ops->Submit(D->Context, Engine, C->State[Slot], (B[0].Offset & ADDRESS_MASK) + X->BatchStart,
                           Sequence);
    if (Error)
        return Error;
    D->Emitted[Engine] = Sequence;
    D->Last[Engine] = C;
    C->Used[Engine] = Sequence;
    C->IsUsed[Engine] = 1;
    for (i = 0; i < X->Buffers; ++i)
    {
        IDRM_BO *Bo = HandleFind(&D->Bos, Owner, B[i].Handle);

        Bo->Used[Engine] = Sequence;
        Bo->IsUsed[Engine] = 1;
        if (B[i].Flags & OBJECT_WRITE)
        {
            Bo->Written[Engine] = Sequence;
            Bo->IsWritten[Engine] = 1;
        }
    }
    for (i = 0; i < X->Fences; ++i)
    {
        IDRM_SYNC *S = HandleFind(&D->Syncs, Owner, F[i].Handle);

        if (!(F[i].Flags & FENCE_SIGNAL))
            continue;
        S->HasFence = 1;
        S->Signaled = 0;
        S->Engine = Engine;
        S->Sequence = Sequence;
    }
    return 0;
}

static int
Syncobjs(IDRM_DEVICE *D, IDRM_U64 Owner, IDRM_SYNCOBJ *P, IDRM_U32 Bytes, int Wait)
{
    const IDRM_U32 *Handle = (const IDRM_U32 *)(P + 1);
    IDRM_U32 i, Done = 0;

    if (!P->Count || P->Count > IDRM_MAX_SYNCOBJS || Bytes != sizeof(*P) + P->Count * sizeof(*Handle) ||
        P->Flags & ~(WAIT_ALL | WAIT_FOR_SUBMIT | WAIT_AVAILABLE))
        return -IDRM_EINVAL;
    for (i = 0; i < P->Count; ++i)
        if (!HandleFind(&D->Syncs, Owner, Handle[i]))
            return -IDRM_ENOENT;
    for (i = 0; i < P->Count; ++i)
    {
        IDRM_SYNC *S = HandleFind(&D->Syncs, Owner, Handle[i]);

        if (!Wait)
        {
            S->HasFence = S->Signaled = 1;
            continue;
        }
        SyncUpdate(D, S);
        if (!S->HasFence && !(P->Flags & (WAIT_FOR_SUBMIT | WAIT_AVAILABLE)))
            return -IDRM_EINVAL;
        if (S->HasFence && (S->Signaled || P->Flags & WAIT_AVAILABLE) && !Done++)
            P->First = i;
    }
    return !Wait || Done == P->Count || (Done && !(P->Flags & WAIT_ALL)) ? 0 : -IDRM_EBUSY;
}

/* --- questions --------------------------------------------------------------------- */

static IDRM_U32
CountBits(IDRM_U32 Value)
{
    IDRM_U32 n;

    for (n = 0; Value; Value &= Value - 1)
        ++n;
    return n;
}

static int
GetParam(const IDRM_DEVICE *D, IDRM_GETPARAM *P)
{
    const IDRM_CONFIG *G = &D->Config;
    IDRM_U32 i, Eus = 0;

    for (i = 0; i < G->MaxSubslices; ++i)
        if (G->SubsliceMask & 1u << i)
            Eus += CountBits(G->EuMask[i]);
    switch (P->Param)
    {
    case 4: P->Value = (int)G->DeviceId; return 0;
    case 32: P->Value = (int)G->Revision; return 0;
    case 11: P->Value = G->EngineCount > 1; return 0;     /* HAS_BLT */
    case 17: P->Value = 1; return 0;                      /* HAS_LLC */
    case 18: P->Value = 3; return 0;                      /* HAS_ALIASING_PPGTT: 48 bits */
    case 33: P->Value = (int)CountBits(G->SubsliceMask); return 0;
    case 34: P->Value = (int)Eus; return 0;
    case 35: P->Value = 2; return 0;                      /* HAS_GPU_RESET: one engine */
    case 40: P->Value = 4; return 0;                      /* MMAP_GTT_VERSION: MMAP_OFFSET */
    case 46: P->Value = 1; return 0;                      /* SLICE_MASK */
    case 47: P->Value = (int)G->SubsliceMask; return 0;
    case 50: P->Value = G->EngineCount > 1 ? 3 : 1; return 0; /* HAS_CONTEXT_ISOLATION: by class */
    case 51: P->Value = (int)G->TimestampHz; return 0;
    case 5: case 9: case 19: case 25: case 30: case 37: case 43: case 45: case 48: case 49: case 56:
        /* HAS_GEM, HAS_EXECBUF2, HAS_WAIT_TIMEOUT, HAS_EXEC_NO_RELOC, MMAP_VERSION,
         * HAS_EXEC_SOFTPIN, HAS_EXEC_ASYNC, HAS_EXEC_CAPTURE, HAS_EXEC_BATCH_FIRST,
         * HAS_EXEC_FENCE_ARRAY, HAS_USERPTR_PROBE */
    case 26:                                              /* HAS_EXEC_HANDLE_LUT */
        P->Value = 1;
        return 0;
    default:
        return -IDRM_EINVAL;
    }
}

/* The structures of i915_drm.h */
typedef struct
{
    IDRM_U16 Flags, MaxSlices, MaxSubslices, MaxEus;
    IDRM_U16 SubsliceOffset, SubsliceStride, EuOffset, EuStride;
} IDRM_TOPOLOGY;

typedef struct
{
    IDRM_U32 Count, Reserved[3];
} IDRM_LIST;

typedef struct
{
    IDRM_U16 Class, Instance;
    IDRM_U32 Reserved0;
    IDRM_U64 Flags, Capabilities;
    IDRM_U16 LogicalInstance, Reserved1[3];
    IDRM_U64 Reserved2[3];
} IDRM_ENGINE_INFO;

typedef struct
{
    IDRM_U16 Class, Instance;
    IDRM_U32 Reserved0;
    IDRM_U64 Probed, Unallocated, Reserved1[8];
} IDRM_REGION_INFO;

static int
Query(const IDRM_DEVICE *D, IDRM_QUERY *Q, IDRM_U32 Room, IDRM_U32 *Written)
{
    const IDRM_CONFIG *G = &D->Config;
    IDRM_U8 *Out = (IDRM_U8 *)(Q + 1);
    IDRM_U32 Length, i, j;

    switch (Q->Id)
    {
    case 1:                             /* TOPOLOGY_INFO */
    case 6:                             /* GEOMETRY_SUBSLICES */
    {
        const IDRM_U32 SubsliceBytes = (G->MaxSubslices + 7) / 8, EuBytes = (G->MaxEus + 7) / 8;
        IDRM_TOPOLOGY T = {0, 1, 0, 0, 1, 0, 0, 0};

        T.MaxSubslices = (IDRM_U16)G->MaxSubslices;
        T.MaxEus = (IDRM_U16)G->MaxEus;
        T.SubsliceStride = (IDRM_U16)SubsliceBytes;
        T.EuOffset = (IDRM_U16)(1 + SubsliceBytes);
        T.EuStride = (IDRM_U16)EuBytes;
        /* The second one exists since Xe HP */
        if (Q->Id == 6)
            return -IDRM_ENODEV;
        if (Q->Flags)
            return -IDRM_EINVAL;
        Length = sizeof(T) + 1 + SubsliceBytes + G->MaxSubslices * EuBytes;
        if (!Q->Length)
            break;
        if ((IDRM_U32)Q->Length < Length || Room < Length)
            return -IDRM_EINVAL;
        memcpy(Out, &T, sizeof(T));
        Out += sizeof(T);
        *Out++ = 1;
        for (i = 0; i < SubsliceBytes; ++i)
            *Out++ = (IDRM_U8)(G->SubsliceMask >> 8 * i);
        for (i = 0; i < G->MaxSubslices; ++i)
            for (j = 0; j < EuBytes; ++j)
                *Out++ = G->SubsliceMask & 1u << i ? (IDRM_U8)(G->EuMask[i] >> 8 * j) : 0;
        break;
    }
    case 2:                             /* ENGINE_INFO */
    {
        IDRM_LIST L = {0, {0, 0, 0}};

        if (Q->Flags)
            return -IDRM_EINVAL;
        L.Count = G->EngineCount;
        Length = sizeof(L) + L.Count * sizeof(IDRM_ENGINE_INFO);
        if (!Q->Length)
            break;
        if ((IDRM_U32)Q->Length < Length || Room < Length)
            return -IDRM_EINVAL;
        memcpy(Out, &L, sizeof(L));
        for (i = 0; i < L.Count; ++i)
        {
            IDRM_ENGINE_INFO E;

            memset(&E, 0, sizeof(E));
            E.Class = G->EngineClass[i];
            E.Flags = 1;                /* the logical instance is valid */
            memcpy(Out + sizeof(L) + i * sizeof(E), &E, sizeof(E));
        }
        break;
    }
    case 4:                             /* MEMORY_REGIONS */
    {
        IDRM_LIST L = {1, {0, 0, 0}};
        IDRM_REGION_INFO R;

        if (Q->Flags)
            return -IDRM_EINVAL;
        Length = sizeof(L) + sizeof(R);
        if (!Q->Length)
            break;
        if ((IDRM_U32)Q->Length < Length || Room < Length)
            return -IDRM_EINVAL;
        memset(&R, 0, sizeof(R));
        R.Probed = R.Unallocated = G->MemoryBytes; /* system memory, class 0 */
        memcpy(Out, &L, sizeof(L));
        memcpy(Out + sizeof(L), &R, sizeof(R));
        break;
    }
    case 5: case 7:                     /* HWCONFIG_BLOB, GUC_SUBMISSION_VERSION: no GuC */
        return -IDRM_ENODEV;
    default:
        return -IDRM_EINVAL;
    }
    *Written = Q->Length ? Length : 0;
    Q->Length = (int)Length;
    return 0;
}

/* --- entry points -------------------------------------------------------------------- */

static int
Dispatch(IDRM_DEVICE *D, IDRM_U64 Owner, IDRM_HEADER *H, IDRM_U32 Capacity)
{
    void *P = H + 1;
    IDRM_ARGS *A = P;
    const IDRM_U32 Size = H->Size;
    IDRM_BO *Bo = NULL;

#define NEED(Type) do { if (Size != sizeof(Type)) return -IDRM_EINVAL; } while (0)
    switch (H->Command)
    {
    case IDRM_CMD_STATS:
        NEED(IDRM_STATS);
        memcpy(P, &D->Stats, sizeof(D->Stats));
        return 0;
    case IDRM_CMD_GETPARAM:
        NEED(IDRM_GETPARAM);
        return GetParam(D, P);
    case IDRM_CMD_QUERY:
    {
        IDRM_U32 Written = 0;
        int Error;

        if (Size < sizeof(IDRM_QUERY) || ((IDRM_QUERY *)P)->Length < 0)
            return -IDRM_EINVAL;
        Error = Query(D, P, Capacity - sizeof(*H) - sizeof(IDRM_QUERY), &Written);
        if (!Error)
            H->Size = sizeof(IDRM_QUERY) + Written;
        return Error;
    }
    case IDRM_CMD_REG_READ:
        NEED(IDRM_REG_READ);
        /* RCS_TIMESTAMP, with or without the flag for a 64-bit read */
        if ((((IDRM_REG_READ *)P)->Offset & ~1ull) != 0x2358)
            return -IDRM_EINVAL;
        ((IDRM_REG_READ *)P)->Value = D->Ops->Timestamp(D->Context);
        return 0;
    case IDRM_CMD_GEM_CREATE:
        NEED(IDRM_GEM_CREATE);
        return GemCreate(D, Owner, P);
    case IDRM_CMD_GEM_USERPTR:
        NEED(IDRM_GEM_USERPTR);
        return GemUserptr(D, Owner, P);
    case IDRM_CMD_GEM_MMAP:
        NEED(IDRM_GEM_MMAP);
        Bo = HandleFind(&D->Bos, Owner, ((IDRM_GEM_MMAP *)P)->Handle);
        return Bo ? GemMmap(D, Bo, P) : -IDRM_ENOENT;
    case IDRM_CMD_GEM_MUNMAP:
        NEED(IDRM_GEM_MMAP);
        return GemMunmap(D, Owner, P);
    case IDRM_CMD_CONTEXT_CREATE:
        NEED(IDRM_CONTEXT_CREATE);
        return ContextCreate(D, Owner, P);
    case IDRM_CMD_CONTEXT_GETPARAM:
    case IDRM_CMD_CONTEXT_SETPARAM:
        NEED(IDRM_CONTEXT_PARAM);
        return ContextParam(D, Owner, P, H->Command == IDRM_CMD_CONTEXT_SETPARAM);
    case IDRM_CMD_CONTEXT_RESET_STATS:
    {
        IDRM_RESET_STATS *S = P;
        IDRM_CONTEXT *C;

        NEED(IDRM_RESET_STATS);
        C = HandleFind(&D->Contexts, Owner, S->Context);
        if (!C)
            return -IDRM_ENOENT;
        S->ResetCount = 0;              /* for administrators only */
        S->Active = C->Hung;
        S->Pending = D->Lost && !C->Hung;
        return 0;
    }
    case IDRM_CMD_EXECBUFFER:
    {
        int Error = Size < sizeof(IDRM_EXECBUFFER) ? -IDRM_EINVAL : Execbuffer(D, Owner, P, Size);

        if (!Error)
            ++D->Stats.Submitted;
        else if (Error != -IDRM_EBUSY)
            ++D->Stats.Rejected;
        return Error;
    }
    case IDRM_CMD_SYNCOBJ_SIGNAL:
    case IDRM_CMD_SYNCOBJ_WAIT:
        return Size < sizeof(IDRM_SYNCOBJ) ? -IDRM_EINVAL :
               Syncobjs(D, Owner, P, Size, H->Command == IDRM_CMD_SYNCOBJ_WAIT);
    default:
        break;
    }

    NEED(IDRM_ARGS);
#undef NEED
    switch (H->Command)
    {
    case IDRM_CMD_CONTEXT_DESTROY:
    {
        IDRM_CONTEXT *C = HandleFind(&D->Contexts, Owner, A->Handle);

        if (!C)
            return -IDRM_ENOENT;
        ContextClose(D, C, A->Handle);
        Collect(D);
        return 0;
    }
    case IDRM_CMD_SYNCOBJ_CREATE:
    {
        IDRM_SYNC *S;

        if (A->Value[0] > 1)
            return -IDRM_EINVAL;
        S = D->Ops->Alloc(D->Context, sizeof(*S));
        if (!S)
            return -IDRM_ENOMEM;
        S->Owner = Owner;
        S->HasFence = S->Signaled = (IDRM_U8)A->Value[0]; /* DRM_SYNCOBJ_CREATE_SIGNALED */
        A->Handle = HandleAdd(D, &D->Syncs, S);
        if (A->Handle)
            return 0;
        D->Ops->Free(D->Context, S);
        return -IDRM_ENOMEM;
    }
    case IDRM_CMD_SYNCOBJ_DESTROY:
    {
        IDRM_SYNC *S = HandleFind(&D->Syncs, Owner, A->Handle);

        if (!S)
            return -IDRM_EINVAL;
        HandleRemove(&D->Syncs, A->Handle);
        D->Ops->Free(D->Context, S);
        return 0;
    }
    default:
        break;
    }

    Bo = HandleFind(&D->Bos, Owner, A->Handle);
    if (!Bo)
        return H->Command > IDRM_CMD_GEM_BUSY || H->Command < IDRM_CMD_GEM_CLOSE ? -IDRM_EINVAL : -IDRM_ENOENT;
    switch (H->Command)
    {
    case IDRM_CMD_GEM_CLOSE:
        BoClose(D, Bo, A->Handle);
        Collect(D);
        return 0;
    case IDRM_CMD_GEM_SET_DOMAIN:       /* the caches are coherent */
    case IDRM_CMD_GEM_BUSY:
        return BoBusy(D, Bo, ~0u, 0) ? -IDRM_EBUSY : 0;
    case IDRM_CMD_GEM_SET_CACHING:
        /* I915_CACHING_NONE, _CACHED, _DISPLAY */
        if (A->Value[0] > 2)
            return -IDRM_EINVAL;
        if (Bo->Uncached == (A->Value[0] != 1))
            return 0;
        if (BoBusy(D, Bo, ~0u, 0))
            return -IDRM_EBUSY;
        BoUnbind(D, Bo);
        Bo->Uncached = A->Value[0] != 1;
        return 0;
    case IDRM_CMD_GEM_SET_TILING:
        if (A->Value[0] > 2)
            return -IDRM_EINVAL;
        Bo->Tiling = A->Value[0];
        A->Value[2] = 0;
        return 0;
    case IDRM_CMD_GEM_GET_TILING:
        A->Value[0] = Bo->Tiling;
        A->Value[2] = 0;
        return 0;
    case IDRM_CMD_GEM_MADVISE:
        if (A->Value[0] > 1)
            return -IDRM_EINVAL;
        A->Value[1] = 1;                /* nothing is ever thrown away */
        return 0;
    default:
        return -IDRM_EINVAL;
    }
}

IDRM_U32
IdrmDeviceRequest(IDRM_DEVICE *D, IDRM_U64 Owner, void *Buffer, IDRM_U32 InBytes, IDRM_U32 Capacity)
{
    IDRM_HEADER *H = Buffer;

    if (!D->Ready || !Owner || InBytes < sizeof(*H) || InBytes > IDRM_MAX_REQUEST || Capacity < InBytes ||
        H->Protocol != IDRM_PROTOCOL || H->Size != InBytes - sizeof(*H))
        return 0;
    Update(D);
    H->Result = Dispatch(D, Owner, H, Capacity);
    if (H->Result && H->Result != -IDRM_EBUSY)
    {
        D->Stats.LastCommand = H->Command;
        D->Stats.LastError = H->Result;
    }
    return sizeof(*H) + H->Size;
}

void
IdrmRelease(IDRM_DEVICE *D, IDRM_U64 Owner)
{
    IDRM_CONTEXT *C;
    IDRM_U32 i, e;
    IDRM_BO *Bo;

    if (!D->Ready)
        return;
    /* What runs ends by itself, or by the reset in Update; its contexts go then */
    for (i = 0; i < D->Contexts.Size; ++i)
    {
        C = D->Contexts.Entry[i];
        if (C && C->Owner == Owner)
            ContextClose(D, C, i + 1);
    }
    for (;;)
    {
        Update(D);
        for (C = D->ClosedContexts; C && C->Owner != Owner; C = C->NextClosed)
            ;
        if (!C)
            break;
        D->Ops->Pause(D->Context);
    }
    for (i = 0; i < D->Syncs.Size; ++i)
    {
        IDRM_SYNC *S = D->Syncs.Entry[i];

        if (S && S->Owner == Owner)
        {
            HandleRemove(&D->Syncs, i + 1);
            D->Ops->Free(D->Context, S);
        }
    }
    for (i = 0; i < D->Bos.Size; ++i)
    {
        Bo = D->Bos.Entry[i];
        if (Bo && Bo->Owner == Owner)
            BoClose(D, Bo, i + 1);
    }
    for (Bo = D->Closed; Bo; Bo = Bo->NextClosed)
    {
        for (e = 0; Bo->Owner == Owner && e < 2; ++e)
        {
            if (Bo->Mappings[e])
                D->Ops->Unmap(D->Context, Bo->Pages, Bo->Address[e]);
            Bo->Mappings[e] = 0;
        }
    }
    Collect(D);
}

void
IdrmFini(IDRM_DEVICE *D)
{
    IDRM_U32 i;

    D->Ready = 0;
    D->Ops->FlushTlb(D->Context);
    for (i = 0; i < 4; ++i)
        if (D->Scratch[i])
            D->Ops->FreeTable(D->Context, D->Scratch[i], D->ScratchPhysical[i]);
    if (D->Bos.Entry)
        D->Ops->Free(D->Context, D->Bos.Entry);
    if (D->Contexts.Entry)
        D->Ops->Free(D->Context, D->Contexts.Entry);
    if (D->Syncs.Entry)
        D->Ops->Free(D->Context, D->Syncs.Entry);
}

int
IdrmInit(IDRM_DEVICE *D, const IDRM_OPS *Ops, void *Context, const IDRM_CONFIG *Config)
{
    IDRM_U32 i;

    memset(D, 0, sizeof(*D));
    if (!Config->EngineCount || Config->EngineCount > IDRM_ENGINES ||
        Config->MaxSubslices > IDRM_MAX_SUBSLICES || Config->MaxEus > 32)
        return 0;
    D->Ops = Ops;
    D->Context = Context;
    D->Config = *Config;
    for (i = 0; i < 4; ++i)
    {
        D->Scratch[i] = Ops->AllocTable(Context, &D->ScratchPhysical[i]);
        if (!D->Scratch[i])
        {
            IdrmFini(D);
            return 0;
        }
        /* Entry 0 stays a page of zeros; each other one leads to the one before */
        if (i)
            FillTable(D->Scratch[i], D->ScratchPhysical[i - 1] | (i > 1 ? Config->PdeFlags : Config->PteCached));
    }
    for (i = 0; i < Config->EngineCount; ++i)
        D->Signaled[i] = D->Emitted[i] = Ops->Signaled(Context, i);
    D->Stats.DeviceId = Config->DeviceId;
    D->Stats.Revision = Config->Revision;
    D->Stats.Ready = 1;
    D->Stats.GttSize = 1ull << IDRM_ADDRESS_BITS;
    D->Stats.ApertureSize = Config->ApertureBytes;
    D->Ready = 1;
    return 1;
}
