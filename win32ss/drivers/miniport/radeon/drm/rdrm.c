/* SPDX-License-Identifier: GPL-2.0-or-later
 * Buffer objects, command submission and fences for Mesa r600, following
 * Linux v6.6 radeon_gem.c, radeon_cs.c and radeon_object.c. A buffer
 * lives in VRAM, or, if it asks for GTT only and there is a GART, in
 * cached system pages behind the GART, at one GPU address for its whole
 * life. A command stream names buffers by relocation; the
 * ported evergreen_cs.c checker patches their addresses into the stream
 * and refuses anything it cannot prove stays inside them.
 */
#include <string.h>
#include "rdrm.h"

#define PAGE 4096u
#define OPS (D->Ops)
#define CTX (D->Context)

static int
After(u32 Sequence, u32 Signaled)
{
    return (int)(Sequence - Signaled) > 0;
}

u64
RcsBoSize(struct radeon_bo *Bo)
{
    return Bo->Size;
}

/* Fences and timeouts */

/* Read the fence; with work queued and no progress for RDRM_HANG_US,
 * stop the CP and fail all further work. */
static void
RdrmPoll(RDRM_DEVICE *D)
{
    u64 Now = OPS->Now(CTX);
    u32 Fence;
    if (D->Lost)
        return;
    Fence = OPS->Fence(CTX);
    /* The GPU never writes back a sequence it was not given. */
    if (After(Fence, D->Emitted) || After(D->Signaled, Fence))
        Fence = D->Signaled;
    if (Fence != D->Signaled)
    {
        D->Signaled = Fence;
        D->Progress = Now;
    }
    if (D->Signaled != D->Emitted && Now - D->Progress > RDRM_HANG_US)
    {
        RcsLog("radeonfb: GFX fence %u stuck below %u for %u ms, CP halted\n",
               D->Signaled, D->Emitted, RDRM_HANG_US / 1000);
        D->Lost = 1;
        D->ResetCounter++;
        D->Stopped = !OPS->Halt(CTX);
        if (D->Stopped)
            RcsLog("radeonfb: GFX CP did not halt, its buffers stay reserved\n");
    }
    D->Stats.Signaled = D->Signaled;
}

/* Has the GPU finished with Bo? After a timeout everything counts as
 * finished once the CP is halted; nothing will touch the memory. */
static int
RdrmIdle(RDRM_DEVICE *D, RDRM_BO *Bo)
{
    RdrmPoll(D);
    if (!Bo->Fenced || !After(Bo->Fence, D->Signaled))
        return 1;
    return D->Lost && !D->Stopped;
}

/* Waits up to Limit microseconds, short of a timeout. */
static int
RdrmWait(RDRM_DEVICE *D, RDRM_BO *Bo, u64 Limit)
{
    u64 Start = OPS->Now(CTX);
    while (!RdrmIdle(D, Bo))
    {
        if (D->Lost || OPS->Now(CTX) - Start >= Limit)
            return 0;
        OPS->Pause(CTX, RDRM_PAUSE_US);
    }
    return 1;
}

/* Buffer objects */

static RDRM_BO *
RdrmLookup(RDRM_DEVICE *D, unsigned long long Owner, u32 Handle)
{
    RDRM_BO *Bo;
    for (Bo = D->Bos; Bo; Bo = Bo->Next)
        if (Bo->Handle == Handle && Bo->Owner == Owner && !Bo->Closed)
            return Bo;
    return NULL;
}

/* The GPU address of Bo's first byte. */
static u64
RdrmGpuAddress(const RDRM_DEVICE *D, const RDRM_BO *Bo)
{
    return Bo->Gtt ? D->GttBase + (Bo->Offset - RDRM_GTT_OFFSET) : D->VramBase + Bo->Offset;
}

/* Unlink Bo and give back its range; Bound: its GTT pages too. */
static void
RdrmDrop(RDRM_DEVICE *D, RDRM_BO *Bo, int Bound)
{
    RDRM_BO **Link = &D->Bos;
    while (*Link != Bo)
        Link = &(*Link)->Next;
    *Link = Bo->Next;
    if (Bo->Offset >= RDRM_GTT_OFFSET)
        D->GttUsed -= Bo->Size;
    else
        D->Used -= Bo->Size;
    D->Count--;
    if (Bound)
        OPS->GttUnbind(CTX, Bo);
    OPS->Free(CTX, Bo);
}

static void
RdrmFree(RDRM_DEVICE *D, RDRM_BO *Bo)
{
    RdrmDrop(D, Bo, Bo->Gtt);
}

/* Free closed buffers the GPU is done with. */
static void
RdrmReap(RDRM_DEVICE *D)
{
    RDRM_BO *Bo = D->Bos, *Next;
    for (; Bo; Bo = Next)
    {
        Next = Bo->Next;
        if (Bo->Closed && RdrmIdle(D, Bo))
            RdrmFree(D, Bo);
    }
}

/* First fit in [Low, High): the VRAM heap or the GTT. */
static RDRM_BO *
RdrmAllocate(RDRM_DEVICE *D, u64 Size, u64 Align, u64 Low, u64 High)
{
    RDRM_BO **Link = &D->Bos, *Bo;
    u64 Start = Low;
    while (*Link && (*Link)->Offset < Low)
        Link = &(*Link)->Next;
    for (;;)
    {
        u64 Base = (Start + Align - 1) & ~(Align - 1);
        u64 Limit = *Link && (*Link)->Offset < High ? (*Link)->Offset : High;
        if (Base >= Start && Base <= Limit && Limit - Base >= Size)
        {
            Bo = OPS->Alloc(CTX, sizeof(*Bo));
            if (!Bo)
                return NULL;
            memset(Bo, 0, sizeof(*Bo));
            Bo->Offset = Base;
            Bo->Size = Size;
            Bo->Next = *Link;
            *Link = Bo;
            if (Low >= RDRM_GTT_OFFSET)
                D->GttUsed += Size;
            else
                D->Used += Size;
            D->Count++;
            return Bo;
        }
        if (!*Link || (*Link)->Offset >= High)
            return NULL;
        Start = (*Link)->Offset + (*Link)->Size;
        Link = &(*Link)->Next;
    }
}

/* A range in the GTT and its pages. */
static RDRM_BO *
RdrmAllocateGtt(RDRM_DEVICE *D, u64 Size, u64 Align)
{
    RDRM_BO *Bo = RdrmAllocate(D, Size, Align, RDRM_GTT_OFFSET, RDRM_GTT_OFFSET + D->GttSize);
    if (!Bo)
        return NULL;
    if (!OPS->GttBind(CTX, Bo, D->GttBase + (Bo->Offset - RDRM_GTT_OFFSET)))
    {
        RdrmDrop(D, Bo, 0);
        return NULL;
    }
    Bo->Gtt = 1;
    return Bo;
}

/* radeon_gem_object_create: the first domain that has room. Without
 * VRAM in the domain, GTT; a VRAM buffer that does not fit is retried
 * in GTT. Without a GART, everything is VRAM. */
static RDRM_BO *
RdrmPlace(RDRM_DEVICE *D, u32 Domain, u64 Size, u64 Align)
{
    int Gtt = D->GttSize && Domain && !(Domain & RADEON_GEM_DOMAIN_VRAM);
    RDRM_BO *Bo = Gtt ? RdrmAllocateGtt(D, Size, Align) :
                        RdrmAllocate(D, Size, Align, D->HeapStart, D->HeapEnd);
    if (!Bo && !Gtt && D->GttSize)
        Bo = RdrmAllocateGtt(D, Size, Align);
    return Bo;
}

static void
RdrmUnmap(RDRM_DEVICE *D, RDRM_BO *Bo)
{
    if (Bo->Address)
        OPS->Unmap(CTX, Bo);
    Bo->Address = 0;
}

/* radeon_gem_create_ioctl */
static int
RdrmCreate(RDRM_DEVICE *D, unsigned long long Owner, RDRM_GEM_CREATE *A)
{
    u64 Size = A->Size, Align = A->Alignment;
    RDRM_BO *Bo;
    if (!Owner || !Size || Size > (D->HeapEnd - D->HeapStart > D->GttSize ?
                                   D->HeapEnd - D->HeapStart : D->GttSize) ||
        (A->InitialDomain & ~(u32)(RADEON_GEM_DOMAIN_CPU | RADEON_GEM_DOMAIN_GTT |
                                   RADEON_GEM_DOMAIN_VRAM)))
        return -RDRM_EINVAL;
    Size = (Size + PAGE - 1) & ~(u64)(PAGE - 1);
    if (Align > (1u << 24))
        return -RDRM_EINVAL;
    if (Align < PAGE)
        Align = PAGE;
    while (Align & (Align - 1))
        Align += Align & (~Align + 1); /* the lowest set bit */
    Bo = RdrmPlace(D, A->InitialDomain, Size, Align);
    if (!Bo)
    {
        RdrmReap(D);
        Bo = RdrmPlace(D, A->InitialDomain, Size, Align);
        if (!Bo)
            return -RDRM_ENOMEM;
    }
    Bo->Owner = Owner;
    Bo->Domain = A->InitialDomain;
    Bo->Flags = A->Flags;
    /* Handles are unique across processes and never 0, also once the
     * counter wraps. */
    do
    {
        RDRM_BO *Other;
        Bo->Handle = D->NextHandle++;
        for (Other = D->Bos; Other && (Other == Bo || Other->Handle != Bo->Handle); Other = Other->Next)
            ;
        if (Other)
            Bo->Handle = 0;
    } while (!Bo->Handle);
    A->Size = Size;
    A->Handle = Bo->Handle;
    return 0;
}

/* radeon_bo_set_tiling_flags */
static int
RdrmSetTiling(RDRM_BO *Bo, u32 Tiling, u32 Pitch)
{
    u32 BankW = (Tiling >> RADEON_TILING_EG_BANKW_SHIFT) & RADEON_TILING_EG_BANKW_MASK;
    u32 BankH = (Tiling >> RADEON_TILING_EG_BANKH_SHIFT) & RADEON_TILING_EG_BANKH_MASK;
    u32 Aspect = (Tiling >> RADEON_TILING_EG_MACRO_TILE_ASPECT_SHIFT) &
                 RADEON_TILING_EG_MACRO_TILE_ASPECT_MASK;
    u32 Split = (Tiling >> RADEON_TILING_EG_TILE_SPLIT_SHIFT) & RADEON_TILING_EG_TILE_SPLIT_MASK;
    u32 StencilSplit = (Tiling >> RADEON_TILING_EG_STENCIL_TILE_SPLIT_SHIFT) &
                       RADEON_TILING_EG_STENCIL_TILE_SPLIT_MASK;
    if ((BankW & (BankW - 1)) || BankW > 8 || (BankH & (BankH - 1)) || BankH > 8 ||
        (Aspect & (Aspect - 1)) || Aspect > 8 || Split > 6 || StencilSplit > 6)
        return -RDRM_EINVAL;
    Bo->Tiling = Tiling;
    Bo->Pitch = Pitch;
    return 0;
}

/* Command submission: radeon_cs_parser_init, radeon_cs_parser_relocs and
 * radeon_cs_ib_chunk for a ring with a checker and no VM. */
static int
RdrmCs(RDRM_DEVICE *D, unsigned long long Owner, u32 *Payload, u32 Bytes, u64 *Sequence)
{
    const RDRM_CS *Cs = (const RDRM_CS *)Payload;
    const RDRM_CS_CHUNK *Chunk;
    struct radeon_cs_chunk Ib = {0}, Relocs = {0};
    struct radeon_device Device = {0};
    struct radeon_cs_parser P = {0};
    struct radeon_bo_list *List = NULL;
    u32 *Data, Left, i, Flags = 0, Ring = RADEON_CS_RING_GFX, Slot;
    int HaveIb = 0, HaveRelocs = 0, r;

    if (Bytes < sizeof(*Cs) || !Cs->Chunks || Cs->Chunks > RDRM_MAX_CHUNKS ||
        (Bytes - sizeof(*Cs)) / sizeof(*Chunk) < Cs->Chunks || (Bytes & 3))
        return -RDRM_EINVAL;
    Chunk = (const RDRM_CS_CHUNK *)(Cs + 1);
    Data = (u32 *)(Chunk + Cs->Chunks);
    Left = (Bytes - sizeof(*Cs) - Cs->Chunks * sizeof(*Chunk)) / 4;
    for (i = 0; i < Cs->Chunks; ++i)
    {
        u32 Dwords = Chunk[i].Dwords;
        if (Dwords > Left)
            return -RDRM_EINVAL;
        switch (Chunk[i].Id)
        {
        case RADEON_CHUNK_ID_IB:
            if (HaveIb || !Dwords || Dwords > RDRM_MAX_IB_DWORDS)
                return -RDRM_EINVAL;
            HaveIb = 1;
            Ib.length_dw = Dwords;
            P.ib.ptr = Data;
            P.ib.length_dw = Dwords;
            break;
        case RADEON_CHUNK_ID_RELOCS:
            /* Linux assumes four dwords per relocation and would index
             * past the list for a partial one. */
            if (HaveRelocs || (Dwords & 3) || Dwords / 4 > RDRM_MAX_RELOCS)
                return -RDRM_EINVAL;
            HaveRelocs = 1;
            Relocs.length_dw = Dwords;
            Relocs.kdata = Data;
            break;
        case RADEON_CHUNK_ID_FLAGS:
            if (!Dwords)
                return -RDRM_EINVAL;
            Flags = Data[0];
            if (Dwords > 1)
                Ring = Data[1];
            break;
        default:
            /* CONST_IB is SI only; Linux ignores unknown chunks. */
            if (Chunk[i].Id == RADEON_CHUNK_ID_CONST_IB)
                return -RDRM_EINVAL;
            break;
        }
        Data += Dwords;
        Left -= Dwords;
    }
    if (!HaveIb)
        return 0; /* Linux: nothing to do */
    /* No VM. Tiling only as the stream sets it: Mesa has sent
     * KEEP_TILING_FLAGS on Evergreen since 2011, and the checker's other
     * path, which takes the tiling from each buffer, is left unreachable. */
    if ((Flags & RADEON_CS_USE_VM) || !(Flags & RADEON_CS_KEEP_TILING_FLAGS) ||
        (Ring != RADEON_CS_RING_GFX && Ring != RADEON_CS_RING_COMPUTE))
        return -RDRM_EINVAL;
    RdrmReap(D);
    if (!D->Ready || D->Lost)
        return -RDRM_EDEADLK;

    if (HaveRelocs && Relocs.length_dw)
    {
        P.nrelocs = Relocs.length_dw / 4;
        List = OPS->Alloc(CTX, (u64)P.nrelocs * sizeof(*List));
        if (!List)
            return -RDRM_ENOMEM;
        memset(List, 0, (u64)P.nrelocs * sizeof(*List));
        for (i = 0; i < P.nrelocs; ++i)
        {
            const struct drm_radeon_cs_reloc *R =
                (const struct drm_radeon_cs_reloc *)&Relocs.kdata[i * 4];
            u32 Domain = R->write_domain ? R->write_domain : R->read_domains;
            RDRM_BO *Bo = RdrmLookup(D, Owner, R->handle);
            if (!Bo)
            {
                RcsLog("gem object lookup failed 0x%x\n", R->handle);
                OPS->Free(CTX, List);
                return -RDRM_ENOENT;
            }
            if (Domain & RADEON_GEM_DOMAIN_CPU)
            {
                RcsLog("RADEON_GEM_DOMAIN_CPU is not valid for command submission\n");
                OPS->Free(CTX, List);
                return -RDRM_EINVAL;
            }
            List[i].robj = Bo;
            List[i].gpu_offset = RdrmGpuAddress(D, Bo);
            List[i].tiling_flags = Bo->Tiling;
            List[i].preferred_domains = Domain;
            List[i].allowed_domains = Domain;
        }
    }
    Device.family = (enum radeon_family)D->Config.Family;
    Device.config.cayman.tile_config = Device.config.evergreen.tile_config = RdrmTileConfig(&D->Config);
    P.rdev = &Device;
    P.family = D->Config.Family;
    P.cs_flags = Flags;
    P.chunk_ib = &Ib;
    P.chunk_relocs = HaveRelocs ? &Relocs : NULL;
    P.relocs = List;
    r = evergreen_cs_parse(&P);
    if (r)
    {
        if (List)
            OPS->Free(CTX, List);
        D->Stats.Rejected++;
        return r == -ENOMEM ? -RDRM_ENOMEM : -RDRM_EINVAL;
    }

    /* An IB slot the GPU has finished with. */
    Slot = D->NextSlot;
    for (;;)
    {
        RdrmPoll(D);
        if (D->Lost)
            break;
        if (!After(D->Slot[Slot], D->Signaled))
            break;
        /* Bounded: without progress RdrmPoll declares a timeout. */
        OPS->Pause(CTX, RDRM_PAUSE_US);
    }
    if (D->Lost)
    {
        if (List)
            OPS->Free(CTX, List);
        return -RDRM_EDEADLK;
    }
    if (D->Signaled == D->Emitted)
        D->Progress = OPS->Now(CTX);
    if (!OPS->Submit(CTX, Slot, P.ib.ptr, P.ib.length_dw, D->Emitted + 1))
    {
        if (List)
            OPS->Free(CTX, List);
        D->Lost = 1;
        D->ResetCounter++;
        D->Stopped = !OPS->Halt(CTX);
        return -RDRM_EDEADLK;
    }
    D->Emitted++;
    D->Slot[Slot] = D->Emitted;
    D->NextSlot = (Slot + 1) % RDRM_IB_SLOTS;
    for (i = 0; i < P.nrelocs; ++i)
    {
        List[i].robj->Fence = D->Emitted;
        List[i].robj->Fenced = 1;
    }
    if (List)
        OPS->Free(CTX, List);
    D->Stats.Submitted++;
    D->Stats.Emitted = D->Emitted;
    D->Stats.Dwords += Ib.length_dw;
    *Sequence = D->Emitted;
    return 0;
}

void
RdrmInit(RDRM_DEVICE *D, const RDRM_OPS *Ops, void *Context, const RDRM_CONFIG *Config,
         u64 VramBase, u64 HeapStart, u64 HeapEnd, int Ready)
{
    memset(D, 0, sizeof(*D));
    D->Ops = Ops;
    D->Context = Context;
    D->Config = *Config;
    D->VramBase = VramBase;
    D->HeapStart = (HeapStart + PAGE - 1) & ~(u64)(PAGE - 1);
    D->HeapEnd = HeapEnd & ~(u64)(PAGE - 1);
    if (D->HeapEnd < D->HeapStart)
        D->HeapEnd = D->HeapStart;
    D->Ready = Ready;
    D->NextHandle = 1;
    D->Emitted = D->Signaled = Ops->Fence(Context);
    D->Progress = Ops->Now(Context);
}

static int
RdrmGemArgs(RDRM_DEVICE *D, unsigned long long Owner, u32 Command, RDRM_GEM_ARGS *A)
{
    RDRM_BO *Bo = RdrmLookup(D, Owner, A->Handle);
    if (!Bo)
        return -RDRM_ENOENT;
    switch (Command)
    {
    case RDRM_CMD_GEM_CLOSE:
        /* The handle goes now; the memory once the GPU is done with it. */
        RdrmUnmap(D, Bo);
        Bo->Closed = 1;
        if (RdrmIdle(D, Bo))
            RdrmFree(D, Bo);
        return 0;
    case RDRM_CMD_GEM_WAIT_IDLE:
        /* radeon_gem_wait_idle_ioctl. -EBUSY tells Mesa to ask again. */
        if (!RdrmWait(D, Bo, RDRM_WAIT_US))
            return D->Lost ? -RDRM_EDEADLK : -RDRM_EBUSY;
        OPS->Flush(CTX);
        return 0;
    case RDRM_CMD_GEM_BUSY:
        A->Value = Bo->Gtt ? RADEON_GEM_DOMAIN_GTT : RADEON_GEM_DOMAIN_VRAM;
        return RdrmIdle(D, Bo) ? 0 : -RDRM_EBUSY;
    case RDRM_CMD_GEM_SET_DOMAIN:
        /* radeon_gem_set_domain: only the CPU domain waits. */
        if ((A->Value | A->Extra) & RADEON_GEM_DOMAIN_CPU)
        {
            if (!RdrmWait(D, Bo, RDRM_WAIT_US))
                return D->Lost ? -RDRM_EDEADLK : -RDRM_EBUSY;
            OPS->Flush(CTX);
        }
        return 0;
    case RDRM_CMD_GEM_SET_TILING:
        return RdrmSetTiling(Bo, A->Value, A->Extra);
    case RDRM_CMD_GEM_GET_TILING:
        A->Value = Bo->Tiling;
        A->Extra = Bo->Pitch;
        return 0;
    }
    return -RDRM_EINVAL;
}

/* Copy a finished linear buffer of the caller to the screen. */
static int
RdrmPresent(RDRM_DEVICE *D, unsigned long long Owner, const RDRM_PRESENT *P, u32 Size)
{
    const RDRM_RECT *R = (const RDRM_RECT *)(P + 1);
    RDRM_BO *Bo;
    u32 i;
    int r;
    if (Size < sizeof(*P) || !P->Count || P->Count > RDRM_MAX_PRESENT_RECTS ||
        Size != sizeof(*P) + P->Count * sizeof(*R))
        return -RDRM_EINVAL;
    if (!OPS->Present)
        return -RDRM_ENODEV;
    Bo = RdrmLookup(D, Owner, P->Handle);
    if (!Bo)
        return -RDRM_ENOENT;
    if (!P->Width || !P->Height || (P->Pitch & 3) || P->Pitch / 4 < P->Width ||
        (u64)P->Pitch * (P->Height - 1) + 4ull * P->Width > Bo->Size ||
        (Bo->Tiling & (RADEON_TILING_MACRO | RADEON_TILING_MICRO)))
        return -RDRM_EINVAL;
    for (i = 0; i < P->Count; ++i)
        if (R[i].Left >= R[i].Right || R[i].Top >= R[i].Bottom ||
            (long long)R[i].Left < P->X || (long long)R[i].Top < P->Y ||
            (long long)R[i].Right > (long long)P->X + P->Width ||
            (long long)R[i].Bottom > (long long)P->Y + P->Height)
            return -RDRM_EINVAL;
    /* The rendering that wrote it has to be done; the fence flushed CB.
     * A wait that ends in a timeout halted the CP mid-frame instead. */
    if (!RdrmWait(D, Bo, RDRM_WAIT_US) || D->Lost)
        return D->Lost ? -RDRM_EDEADLK : -RDRM_EBUSY;
    r = OPS->Present(CTX, RdrmGpuAddress(D, Bo), P, R);
    if (!r)
    {
        ++D->Stats.Presents;
        D->Stats.PresentRects += P->Count;
    }
    return r;
}

static int
RdrmDispatch(RDRM_DEVICE *D, unsigned long long Owner, u32 Command, void *Payload,
             u32 Size, u32 *ReplySize)
{
    RDRM_BO *Bo;
    switch (Command)
    {
    case RDRM_CMD_VERSION:
    {
        static const char Name[] = "radeon";
        RDRM_VERSION *V = Payload;
        memset(V, 0, sizeof(*V));
        V->Major = 2;
        V->Minor = 50;
        memcpy(V->Name, Name, sizeof(Name));
        *ReplySize = sizeof(*V);
        return 0;
    }
    case RDRM_CMD_INFO:
    {
        RDRM_INFO *I = Payload;
        if (Size < sizeof(*I))
            return -RDRM_EINVAL;
        *ReplySize = sizeof(*I);
        return RdrmInfo(D, I->Request, &I->Value, &I->Size);
    }
    case RDRM_CMD_GEM_INFO:
    {
        RDRM_GEM_INFO *G = Payload;
        /* An APU has no dedicated VRAM; Mesa sizes its heaps by GART.
         * Without a GART every domain is backed by the carve-out. */
        G->VramSize = G->VramVisible = D->HeapEnd - D->HeapStart;
        G->GartSize = D->GttSize ? D->GttSize : D->HeapEnd - D->HeapStart;
        *ReplySize = sizeof(*G);
        return 0;
    }
    case RDRM_CMD_GEM_CREATE:
        if (Size < sizeof(RDRM_GEM_CREATE))
            return -RDRM_EINVAL;
        *ReplySize = sizeof(RDRM_GEM_CREATE);
        return RdrmCreate(D, Owner, Payload);
    case RDRM_CMD_GEM_MMAP:
    {
        RDRM_GEM_MMAP *M = Payload;
        if (Size < sizeof(*M))
            return -RDRM_EINVAL;
        *ReplySize = sizeof(*M);
        Bo = RdrmLookup(D, Owner, M->Handle);
        if (!Bo)
            return -RDRM_ENOENT;
        if (M->Offset || (M->Size && M->Size > Bo->Size))
            return -RDRM_EINVAL;
        if (!Bo->Address && !OPS->Map(CTX, Bo, &Bo->Address))
        {
            Bo->Address = 0;
            return -RDRM_ENOMEM;
        }
        M->Address = Bo->Address;
        M->Size = Bo->Size;
        return 0;
    }
    case RDRM_CMD_GEM_MUNMAP:
    {
        RDRM_GEM_MUNMAP *M = Payload;
        if (Size < sizeof(*M))
            return -RDRM_EINVAL;
        Bo = RdrmLookup(D, Owner, M->Handle);
        if (!Bo || !Bo->Address || Bo->Address != M->Address)
            return -RDRM_EINVAL;
        RdrmUnmap(D, Bo);
        return 0;
    }
    case RDRM_CMD_GEM_CLOSE:
    case RDRM_CMD_GEM_WAIT_IDLE:
    case RDRM_CMD_GEM_BUSY:
    case RDRM_CMD_GEM_SET_DOMAIN:
    case RDRM_CMD_GEM_SET_TILING:
    case RDRM_CMD_GEM_GET_TILING:
        if (Size < sizeof(RDRM_GEM_ARGS))
            return -RDRM_EINVAL;
        *ReplySize = sizeof(RDRM_GEM_ARGS);
        return RdrmGemArgs(D, Owner, Command, Payload);
    case RDRM_CMD_GEM_OP:
    {
        RDRM_GEM_OP *O = Payload;
        if (Size < sizeof(*O))
            return -RDRM_EINVAL;
        *ReplySize = sizeof(*O);
        Bo = RdrmLookup(D, Owner, O->Handle);
        if (!Bo)
            return -RDRM_ENOENT;
        if (O->Op == RADEON_GEM_OP_GET_INITIAL_DOMAIN)
        {
            O->Value = Bo->Domain;
            return 0;
        }
        if (O->Op == RADEON_GEM_OP_SET_INITIAL_DOMAIN &&
            !(O->Value & ~(u64)(RADEON_GEM_DOMAIN_CPU | RADEON_GEM_DOMAIN_GTT | RADEON_GEM_DOMAIN_VRAM)))
        {
            Bo->Domain = (u32)O->Value;
            return 0;
        }
        return -RDRM_EINVAL;
    }
    case RDRM_CMD_CS:
    {
        u64 Sequence = 0;
        int r = RdrmCs(D, Owner, Payload, Size, &Sequence);
        ((RDRM_CS_REPLY *)Payload)->Sequence = Sequence;
        *ReplySize = sizeof(RDRM_CS_REPLY);
        return r;
    }
    case RDRM_CMD_STATS:
    {
        RDRM_STATS *S = Payload;
        RDRM_BO *B;
        u32 Owners = 0;
        RdrmPoll(D);
        for (B = D->Bos; B; B = B->Next)
        {
            RDRM_BO *C;
            for (C = D->Bos; C != B && C->Owner != B->Owner; C = C->Next)
                ;
            Owners += C == B;
        }
        D->Stats.Ready = D->Ready && !D->Lost;
        D->Stats.Lost = D->Lost;
        D->Stats.Buffers = D->Count;
        D->Stats.Owners = Owners;
        D->Stats.VramUsed = D->Used;
        D->Stats.VramSize = D->HeapEnd - D->HeapStart;
        D->Stats.GttUsed = D->GttUsed;
        D->Stats.GttSize = D->GttSize;
        *S = D->Stats;
        *ReplySize = sizeof(*S);
        return 0;
    }
    case RDRM_CMD_GEM_VA:
        return -25; /* -ENOTTY: no VM manager */
    case RDRM_CMD_PRESENT:
        return RdrmPresent(D, Owner, Payload, Size);
    }
    /* GEM_USERPTR: unsupported, as before Linux 3.18 (Mesa wants -EACCES
     * to use it). Everything else is unknown. */
    return -RDRM_EINVAL;
}

u32
RdrmRequest(RDRM_DEVICE *D, unsigned long long Owner, void *Buffer, u32 InBytes, u32 Capacity)
{
    RDRM_HEADER H;
    u32 ReplySize = 0;
    int r;
    if (InBytes < sizeof(H) || Capacity < sizeof(H) + sizeof(RDRM_STATS) || InBytes > Capacity)
        return 0;
    memcpy(&H, Buffer, sizeof(H));
    if (H.Protocol != RDRM_PROTOCOL || H.Size != InBytes - sizeof(H))
        return 0;
    /* Replies that are longer than the request (VERSION, GEM_INFO, STATS)
     * are written whole by their handler, into the Capacity checked above. */
    r = RdrmDispatch(D, Owner, H.Command, (char *)Buffer + sizeof(H), H.Size, &ReplySize);
    if (r)
    {
        D->Stats.LastError = (u32)-r;
        D->Stats.LastCommand = H.Command;
    }
    H.Result = r;
    H.Size = ReplySize;
    memcpy(Buffer, &H, sizeof(H));
    return sizeof(H) + ReplySize;
}

void
RdrmRelease(RDRM_DEVICE *D, unsigned long long Owner)
{
    RDRM_BO *Bo;
    for (Bo = D->Bos; Bo; Bo = Bo->Next)
        if (Bo->Owner == Owner)
        {
            RdrmUnmap(D, Bo);
            Bo->Closed = 1;
            Bo->Owner = 0;
        }
    /* Wait for the GPU, up to the timeout that stops it. */
    for (;;)
    {
        RdrmReap(D);
        for (Bo = D->Bos; Bo && !(Bo->Closed && !Bo->Owner); Bo = Bo->Next)
            ;
        if (!Bo || D->Lost)
            break;
        OPS->Pause(CTX, 100);
    }
    RdrmReap(D);
}

void
RdrmEnableGtt(RDRM_DEVICE *D, u64 Base, u64 Size)
{
    if (!D->Bos && OPS->GttBind && OPS->GttUnbind && !(Base & (PAGE - 1)))
    {
        D->GttBase = Base;
        D->GttSize = Size & ~(u64)(PAGE - 1);
    }
}

int
RdrmQuiesce(RDRM_DEVICE *D)
{
    D->Ready = 0;
    for (;;)
    {
        RdrmPoll(D);
        if (D->Signaled == D->Emitted)
            return 1;
        if (D->Lost)
            return !D->Stopped;
        OPS->Pause(CTX, 100);
    }
}
