/* SPDX-License-Identifier: MIT
 * The nouveau kernel ABI subset for Mesa nvc0 on GF114; see ndrm.h.
 *
 * Follows Linux v6.6 nouveau: nouveau_abi16.c (GETPARAM, CHANNEL_ALLOC/
 * FREE, GPUOBJ_FREE), nouveau_nvif.c and nvkm/core/ioctl.c (the NVIF
 * object calls Mesa makes), nouveau_gem.c (GEM_NEW/INFO/CPU_PREP/PUSHBUF)
 * and nouveau_fence.c/nvc0_fence.c (a 32-bit semaphore release after every
 * submission). Buffers live in VRAM only; a GART buffer is a VRAM buffer
 * that reports the domain it asked for. There are no interrupts: fences,
 * software methods and faults are polled on every request.
 */
#include "ndrm.h"

#define NDRM_SQ(Subc, Mthd, Count) (0x20000000u | (Count) << 16 | (Subc) << 13 | (Mthd) >> 2)
#define NDRM_CLASS_SW_GF100 (-7)

static const int NdrmClasses[] = { 0x9097, 0x9039, 0x902d, 0x90c0, NDRM_CLASS_SW_GF100 };

static u64
NdrmNow(NDRM_DEVICE *D)
{
    struct nvkm_device *Dev = D->Gpu->device;
    return Dev->hw->nsec(Dev->ctx) / 1000;
}

static void
NdrmPause(NDRM_DEVICE *D)
{
    udelay_dev(D->Gpu->device, 20);
}

/******************************************************************************
 * Buffers
 *****************************************************************************/

static NDRM_CLIENT *
NdrmClient(NDRM_DEVICE *D, unsigned long long Owner, bool Create)
{
    NDRM_CLIENT *C;
    for (C = D->Clients; C; C = C->Next)
        if (C->Owner == Owner)
            return C;
    if (!Create || !Owner)
        return NULL;
    C = D->Ops->Alloc(D->Context, sizeof(*C));
    if (!C)
        return NULL;
    C->Owner = Owner;
    C->Next = D->Clients;
    D->Clients = C;
    D->Stats.Clients++;
    return C;
}

static NDRM_BO *
NdrmLookup(NDRM_DEVICE *D, unsigned long long Owner, u32 Handle)
{
    NDRM_BO *Bo;
    for (Bo = D->Bos; Bo; Bo = Bo->Next)
        if (Bo->Handle == Handle && Bo->Owner == Owner && !Bo->Closed)
            return Bo;
    return NULL;
}

static bool
NdrmBusy(const NDRM_BO *Bo)
{
    return Bo->Chan && (int)(Bo->Sequence - Bo->Chan->Completed) > 0;
}

static void
NdrmZero(NDRM_DEVICE *D, u64 Vram, u64 Size)
{
    if (D->Ops->Zero)
    {
        D->Ops->Zero(D->Context, Vram, Size);
        return;
    }
    while (Size)
    {
        u32 Chunk = Size > 0x100000 ? 0x100000 : (u32)Size;
        nv_vram_zero(D->Gpu, Vram, Chunk);
        Vram += Chunk;
        Size -= Chunk;
    }
}

/* Map Bo into every channel of its owner. */
static int
NdrmMapAll(NDRM_DEVICE *D, NDRM_CLIENT *C, NDRM_BO *Bo)
{
    u32 i;
    int r;
    for (i = 0; i < NDRM_CHANNELS; ++i)
    {
        NDRM_CHAN *Ch = C->Chan[i];
        if (!Ch)
            continue;
        r = nv_vmm_map_kind(D->Gpu, &Ch->Chan.vmm, Bo->Va, Bo->Vram, Bo->Size, NV_MEM_VRAM,
                            false, Bo->Kind);
        if (!r)
            r = nv_vmm_flush(D->Gpu, &Ch->Chan.vmm);
        if (r)
            return r;
    }
    return 0;
}

static void
NdrmUnmapAll(NDRM_DEVICE *D, NDRM_CLIENT *C, NDRM_BO *Bo)
{
    u32 i;
    if (!C)
        return;
    for (i = 0; i < NDRM_CHANNELS; ++i)
    {
        NDRM_CHAN *Ch = C->Chan[i];
        if (!Ch)
            continue;
        nv_vmm_unmap(D->Gpu, &Ch->Chan.vmm, Bo->Va, Bo->Size);
        nv_vmm_flush(D->Gpu, &Ch->Chan.vmm);
    }
}

/* Unmap from the CPU, which must run in the owner's process. */
static void
NdrmCpuUnmap(NDRM_DEVICE *D, NDRM_BO *Bo)
{
    if (!Bo->Address)
        return;
    D->Ops->Unmap(D->Context, Bo->Address, Bo->Vram, Bo->Size);
    Bo->Address = 0;
    D->Stats.Mapped--;
}

static void
NdrmFree(NDRM_DEVICE *D, NDRM_BO *Bo)
{
    NDRM_BO **P;
    for (P = &D->Bos; *P != Bo; P = &(*P)->Next)
        ;
    *P = Bo->Next;
    D->Used -= Bo->Size;
    D->Stats.Buffers--;
    D->Ops->Free(D->Context, Bo);
}

/* Closed buffers go when the GPU is done with them and the process has
 * unmapped them (Linux: the fence and the VMA hold a reference). */
static void
NdrmReap(NDRM_DEVICE *D)
{
    NDRM_BO *Bo = D->Bos, *Next;
    for (; Bo; Bo = Next)
    {
        Next = Bo->Next;
        if (Bo->Closed && !NdrmBusy(Bo) && !Bo->Address)
        {
            NdrmUnmapAll(D, NdrmClient(D, Bo->Owner, false), Bo);
            NdrmFree(D, Bo);
        }
    }
}

static int
NdrmCreate(NDRM_DEVICE *D, NDRM_CLIENT *C, u64 Size, u32 Align, u32 Domain, u32 Kind,
           u32 TileMode, NDRM_BO **Out)
{
    NDRM_BO *Bo, **P, *Prev = NULL;
    u64 At = D->HeapStart;
    int Mapped, r;

    Mapped = nv_vmm_kind(Kind);
    if (!Size || Size > D->HeapEnd - D->HeapStart || Mapped < 0 ||
        (Align & (Align - 1)) || Align > (1u << 24) ||
        !(Domain & (NDRM_DOMAIN_VRAM | NDRM_DOMAIN_GART)))
        return -NDRM_EINVAL;
    Size = (Size + 0xfff) & ~0xfffull;
    if (Align < 0x1000)
        Align = 0x1000;
    /* First fit between the buffers, which are kept by address. */
    for (P = &D->Bos;; P = &(*P)->Next)
    {
        At = (At + Align - 1) & ~(u64)(Align - 1);
        if (!*P || At + Size <= (*P)->Vram)
            break;
        Prev = *P;
        At = Prev->Vram + Prev->Size;
    }
    if (At + Size > D->HeapEnd)
        return -NDRM_ENOMEM;
    Bo = D->Ops->Alloc(D->Context, sizeof(*Bo));
    if (!Bo)
        return -NDRM_ENOMEM;
    Bo->Owner = C->Owner;
    Bo->Vram = At;
    Bo->Size = Size;
    Bo->Va = NDRM_USER_VA + (At - D->HeapStart);
    Bo->Domain = Domain & (NDRM_DOMAIN_VRAM | NDRM_DOMAIN_GART);
    Bo->Kind = (u32)Mapped;
    Bo->TileMode = TileMode;
    do
        Bo->Handle = ++D->NextHandle;
    while (!Bo->Handle);
    /* Nothing of a previous owner may show through. */
    NdrmZero(D, At, Size);
    Bo->Next = *P;
    *P = Bo;
    D->Used += Size;
    D->Stats.Buffers++;
    r = NdrmMapAll(D, C, Bo);
    if (r)
    {
        NdrmUnmapAll(D, C, Bo);
        NdrmFree(D, Bo);
        return r;
    }
    *Out = Bo;
    return 0;
}

static void
NdrmInfo(const NDRM_BO *Bo, NDRM_GEM_INFO *I)
{
    I->handle = Bo->Handle;
    I->domain = Bo->Domain;
    I->size = Bo->Size;
    I->offset = Bo->Va;
    I->map_handle = (unsigned long long)Bo->Handle << 12;
    I->tile_mode = Bo->TileMode;
    I->tile_flags = Bo->Kind << 8;
}

static void
NdrmClose(NDRM_DEVICE *D, NDRM_BO *Bo)
{
    Bo->Closed = true;
    NdrmReap(D);
}

/******************************************************************************
 * Channels and fences
 *****************************************************************************/

static u32
NdrmFenceRead(NDRM_DEVICE *D, NDRM_CHAN *Ch)
{
    return nv_vram_rd32(D->Gpu->disp, Ch->Ring + 0x2000);
}

static bool
NdrmSoftware(void *Context, int Chid, u32 Subc, u32 Mthd, u32 Data)
{
    NDRM_DEVICE *D = Context;
    NDRM_CLIENT *C;
    u32 i, j;

    for (C = D->Clients; C; C = C->Next)
    {
        for (i = 0; i < NDRM_CHANNELS; ++i)
        {
            NDRM_CHAN *Ch = C->Chan[i];
            if (!Ch || Ch->Chan.id != Chid)
                continue;
            /* gf100_sw_chan_mthd(): the object binds; its methods (page
             * flip semaphores) have nothing to do without a flip. */
            for (j = 0; j < NDRM_OBJECTS; ++j)
            {
                if (Ch->Object[j].Class != NDRM_CLASS_SW_GF100 || !Ch->Object[j].Cookie)
                    continue;
                if (Subc >= 5 && (Mthd != 0 || Data == Ch->Object[j].Handle))
                {
                    D->Stats.SwMethods++;
                    return true;
                }
            }
            return false;
        }
    }
    return false;
}

static void
NdrmLose(NDRM_DEVICE *D, const char *Why)
{
    struct nv_gpu_fault F;
    if (D->Lost)
        return;
    D->Lost = true;
    D->Stats.Lost = 1;
    D->Stats.Faults++;
    nv_gpu_faulted(D->Gpu, &F);
    nvkm_error(&D->Gpu->device->subdev, "drm: %s; PFIFO %08x MMU %08x unit %u inst %08x "
               "addr %08x%08x type %08x PGRAPH %08x/%08x, no further work\n", Why,
               F.fifo_intr, F.mmu_units, F.unit, F.inst, (u32)(F.addr >> 32), (u32)F.addr,
               F.type, F.gr_intr, F.gr_status);
}

void
NdrmPoll(NDRM_DEVICE *D)
{
    struct nv_gpu_fault F;
    NDRM_CLIENT *C;
    int Chid = -1;
    u32 i;

    if (!D->Ready)
        return;
    if (nv_fifo_pbdma_intr(D->Gpu, NdrmSoftware, D, &Chid))
        NdrmLose(D, "PBDMA error");
    if (nv_gpu_faulted(D->Gpu, &F) && (F.mmu_units || F.gr_intr))
        NdrmLose(D, F.mmu_units ? "MMU fault" : "PGRAPH error");
    for (C = D->Clients; C; C = C->Next)
    {
        for (i = 0; i < NDRM_CHANNELS; ++i)
        {
            NDRM_CHAN *Ch = C->Chan[i];
            u32 Seq;
            if (!Ch)
                continue;
            Seq = NdrmFenceRead(D, Ch);
            if (Seq != Ch->Completed && (int)(Seq - Ch->Completed) > 0 &&
                (int)(Ch->Emitted - Seq) >= 0)
            {
                Ch->Completed = Seq;
                Ch->Progress = NdrmNow(D);
            }
            else if (Ch->Completed != Ch->Emitted && NdrmNow(D) - Ch->Progress > NDRM_HANG_US)
            {
                Ch->Dead = true;
                NdrmLose(D, "channel hung");
            }
        }
    }
    NdrmReap(D);
}

/* Wait for Done(), at most NDRM_WAIT_US in this request. */
static bool
NdrmWaitChan(NDRM_DEVICE *D, NDRM_CHAN *Ch, u32 Sequence)
{
    u64 Start = NdrmNow(D);
    for (;;)
    {
        NdrmPoll(D);
        if ((int)(Sequence - Ch->Completed) <= 0)
            return true;
        if (D->Lost || NdrmNow(D) - Start > NDRM_WAIT_US)
            return false;
        NdrmPause(D);
    }
}

static void
NdrmChanFree(NDRM_DEVICE *D, NDRM_CLIENT *C, u32 Index)
{
    NDRM_CHAN *Ch = C->Chan[Index];
    NDRM_BO *Bo;

    if (!Ch)
        return;
    /* Linux waits for the channel to idle, then kills it either way. */
    if (!D->Lost)
        NdrmWaitChan(D, Ch, Ch->Emitted);
    nv_chan_stop(D->Gpu, &Ch->Chan);
    nv_chan_del(D->Gpu, &Ch->Chan);
    nv_heap_free(D->Gpu, Ch->Ring, 0x3000);
    for (Bo = D->Bos; Bo; Bo = Bo->Next)
    {
        if (Bo->Chan == Ch)
            Bo->Chan = NULL;
        if (Bo->Handle == Ch->Notifier && Bo->Owner == C->Owner)
            Bo->Closed = true;
    }
    C->Chan[Index] = NULL;
    D->Ops->Free(D->Context, Ch);
    D->Stats.Channels--;
    NdrmReap(D);
}

static int
NdrmChanAlloc(NDRM_DEVICE *D, NDRM_CLIENT *C, NDRM_CHANNEL_ALLOC *A)
{
    struct nv_gpu *Gpu = D->Gpu;
    NDRM_CHAN *Ch;
    NDRM_BO *Bo, *Notifier;
    u32 Index;
    int r;

    for (Index = 0; Index < NDRM_CHANNELS && C->Chan[Index]; ++Index)
        ;
    if (Index == NDRM_CHANNELS)
        return -NDRM_ENOSPC;
    Ch = D->Ops->Alloc(D->Context, sizeof(*Ch));
    if (!Ch)
        return -NDRM_ENOMEM;
    Ch->Client = C;
    r = nv_chan_new(Gpu, &Ch->Chan, NDRM_GPFIFO_VA, NDRM_GPFIFO_NR);
    if (r)
    {
        D->Ops->Free(D->Context, Ch);
        return r;
    }
    C->Chan[Index] = Ch;
    D->Stats.Channels++;
    Ch->Ring = nv_heap_alloc(Gpu, 0x3000, 0x1000);
    if (!Ch->Ring)
    {
        r = -NDRM_ENOMEM;
        goto Fail;
    }
    nv_vram_zero(Gpu, Ch->Ring, 0x3000);
    r = nv_vmm_map(Gpu, &Ch->Chan.vmm, NDRM_GPFIFO_VA, Ch->Ring, 0x3000, NV_MEM_VRAM, false);
    if (!r)
        r = nv_chan_gr(Gpu, &Ch->Chan, NDRM_GR_VA);
    /* The client's buffers, at the addresses it already knows. */
    for (Bo = D->Bos; !r && Bo; Bo = Bo->Next)
        if (Bo->Owner == C->Owner && !Bo->Closed)
            r = nv_vmm_map_kind(Gpu, &Ch->Chan.vmm, Bo->Va, Bo->Vram, Bo->Size, NV_MEM_VRAM,
                                false, Bo->Kind);
    if (!r)
        r = nv_vmm_flush(Gpu, &Ch->Chan.vmm);
    if (!r)
        r = nv_chan_start(Gpu, &Ch->Chan);
    /* The notifier Linux allocates for every channel; nvc0 ignores it. */
    if (!r)
        r = NdrmCreate(D, C, 0x1000, 0, NDRM_DOMAIN_GART, 0, 0, &Notifier);
    if (r)
        goto Fail;
    Ch->Notifier = Notifier->Handle;
    Ch->Progress = NdrmNow(D);
    A->channel = Ch->Chan.id;
    A->pushbuf_domains = NDRM_DOMAIN_VRAM | NDRM_DOMAIN_GART;
    A->notifier_handle = Ch->Notifier;
    A->nr_subchan = 0;
    return 0;
Fail:
    NdrmChanFree(D, C, Index);
    return r;
}

static NDRM_CHAN *
NdrmChan(NDRM_CLIENT *C, int Id, u32 *Index)
{
    u32 i;
    for (i = 0; C && i < NDRM_CHANNELS; ++i)
    {
        if (C->Chan[i] && C->Chan[i]->Chan.id == Id)
        {
            if (Index)
                *Index = i;
            return C->Chan[i];
        }
    }
    return NULL;
}

/******************************************************************************
 * GEM_PUSHBUF
 *****************************************************************************/

static u32
NdrmGpfifoFree(NDRM_DEVICE *D, NDRM_CHAN *Ch)
{
    u32 Get = nv_chan_get(D->Gpu, &Ch->Chan) % NDRM_GPFIFO_NR;
    u32 Pending = (Ch->Put % NDRM_GPFIFO_NR + NDRM_GPFIFO_NR - Get) % NDRM_GPFIFO_NR;
    return NDRM_GPFIFO_NR - 1 - Pending;
}

static void
NdrmGpfifo(NDRM_DEVICE *D, NDRM_CHAN *Ch, u64 Va, u32 Words, bool NoPrefetch)
{
    u64 Entry = Ch->Ring + (Ch->Put % NDRM_GPFIFO_NR) * 8;
    nv_vram_wr32(D->Gpu->disp, Entry, (u32)Va);
    nv_vram_wr32(D->Gpu->disp, Entry + 4,
                 (u32)(Va >> 32) | Words << 10 | (NoPrefetch ? 0x80000000u : 0));
    Ch->Put++;
}

static int
NdrmPushbuf(NDRM_DEVICE *D, NDRM_CLIENT *C, void *Payload, u32 Size, u32 *Reply)
{
    NDRM_PUSHBUF *P = Payload;
    NDRM_PUSHBUF_BO *Bufs = (NDRM_PUSHBUF_BO *)(P + 1);
    NDRM_PUSHBUF_PUSH *Push;
    NDRM_BO *Bo[64], *B;
    NDRM_CHAN *Ch;
    u64 Start, Slot;
    u32 i, n;

    if (Size < sizeof(*P) || P->Buffers > NDRM_MAX_BUFFERS || P->Pushes > NDRM_MAX_PUSH ||
        Size != sizeof(*P) + P->Buffers * sizeof(*Bufs) + P->Pushes * sizeof(*Push))
        return -NDRM_EINVAL;
    Push = (NDRM_PUSHBUF_PUSH *)(Bufs + P->Buffers);
    Ch = NdrmChan(C, (int)P->Channel, NULL);
    if (!Ch)
        return -NDRM_ENOENT;
    *Reply = sizeof(*P) + P->Buffers * sizeof(*Bufs);
    P->Suffix0 = P->Suffix1 = 0;
    P->VramAvailable = P->GartAvailable = D->HeapEnd - D->HeapStart;
    if (!P->Pushes)
        return 0;
    if (P->Relocs)
        return -NDRM_EINVAL;
    if (D->Lost || Ch->Dead)
        return -NDRM_ENODEV;

    /* nouveau_gem_pushbuf_validate(): every buffer is the caller's. */
    for (i = 0; i < P->Buffers; ++i)
    {
        B = NdrmLookup(D, C->Owner, Bufs[i].handle);
        if (!B || !(Bufs[i].valid_domains & (NDRM_DOMAIN_VRAM | NDRM_DOMAIN_GART)))
            return -NDRM_ENOENT;
        for (n = 0; n < i; ++n)
            if (Bufs[n].handle == Bufs[i].handle)
                return -NDRM_EINVAL;
        if (i < 64)
            Bo[i] = B;
    }
    for (i = 0; i < P->Pushes; ++i)
    {
        u64 Length = Push[i].length & ~(u64)NDRM_PUSH_NO_PREFETCH;
        if (Push[i].bo_index >= P->Buffers || !Length || (Length & 3) ||
            Length > 0x7fffff || (Push[i].offset & 3))
            return -NDRM_EINVAL;
        B = Push[i].bo_index < 64 ? Bo[Push[i].bo_index] :
            NdrmLookup(D, C->Owner, Bufs[Push[i].bo_index].handle);
        if (Push[i].offset > B->Size || Length > B->Size - Push[i].offset)
            return -NDRM_EINVAL;
    }

    /* Room for the pushes and the fence, and a fence slot to reuse. */
    Start = NdrmNow(D);
    for (;;)
    {
        NdrmPoll(D);
        if (D->Lost)
            return -NDRM_ENODEV;
        if (NdrmGpfifoFree(D, Ch) >= P->Pushes + 1 &&
            Ch->Emitted - Ch->Completed < NDRM_FENCE_SLOTS - 1)
            break;
        if (NdrmNow(D) - Start > NDRM_WAIT_US)
            return -NDRM_EBUSY;
        NdrmPause(D);
    }

    for (i = 0; i < P->Pushes; ++i)
    {
        u64 Length = Push[i].length & ~(u64)NDRM_PUSH_NO_PREFETCH;
        B = Push[i].bo_index < 64 ? Bo[Push[i].bo_index] :
            NdrmLookup(D, C->Owner, Bufs[Push[i].bo_index].handle);
        NdrmGpfifo(D, Ch, B->Va + Push[i].offset, (u32)(Length / 4),
                   (Push[i].length & NDRM_PUSH_NO_PREFETCH) != 0);
    }
    /* nvc0_fence_emit32(): release the sequence after everything before. */
    Ch->Emitted++;
    Slot = Ch->Ring + 0x1000 + (Ch->Emitted % NDRM_FENCE_SLOTS) * 32;
    nv_vram_wr32(D->Gpu->disp, Slot + 0, NDRM_SQ(0, 0x0010, 4));
    nv_vram_wr32(D->Gpu->disp, Slot + 4, (u32)((NDRM_GPFIFO_VA + 0x2000) >> 32));
    nv_vram_wr32(D->Gpu->disp, Slot + 8, (u32)(NDRM_GPFIFO_VA + 0x2000));
    nv_vram_wr32(D->Gpu->disp, Slot + 12, Ch->Emitted);
    nv_vram_wr32(D->Gpu->disp, Slot + 16, 0x00000002); /* RELEASE, WFI, 16 bytes */
    NdrmGpfifo(D, Ch, NDRM_GPFIFO_VA + 0x1000 + (Ch->Emitted % NDRM_FENCE_SLOTS) * 32, 5,
               false);
    nv_chan_kick(D->Gpu, &Ch->Chan, Ch->Put % NDRM_GPFIFO_NR);
    D->Stats.Submitted++;

    for (i = 0; i < P->Buffers; ++i)
    {
        B = i < 64 ? Bo[i] : NdrmLookup(D, C->Owner, Bufs[i].handle);
        B->Chan = Ch;
        B->Sequence = Ch->Emitted;
        /* nouveau_gem_pushbuf_validate(): tell userspace where it lives. */
        if (Bufs[i].presumed.offset != B->Va ||
            Bufs[i].presumed.domain != (B->Domain & NDRM_DOMAIN_VRAM ? NDRM_DOMAIN_VRAM :
                                        NDRM_DOMAIN_GART))
        {
            Bufs[i].presumed.offset = B->Va;
            Bufs[i].presumed.domain = B->Domain & NDRM_DOMAIN_VRAM ? NDRM_DOMAIN_VRAM :
                                      NDRM_DOMAIN_GART;
            Bufs[i].presumed.valid = 0;
        }
        else
            Bufs[i].presumed.valid = 1;
    }
    if (P->VramAvailable & 1) /* NOUVEAU_GEM_PUSHBUF_SYNC, as far as one request waits */
        NdrmWaitChan(D, Ch, Ch->Emitted);
    P->VramAvailable = P->GartAvailable = D->HeapEnd - D->HeapStart;
    return 0;
}

/******************************************************************************
 * NVIF: the device, its info, and objects on channels
 *****************************************************************************/

/* nvif_ioctl_v0 and what follows it (Mesa src/nouveau/drm/nvif). */
#define NVIF_HDR 24u
#define NVIF_SCLASS 1
#define NVIF_NEW 2
#define NVIF_DEL 3
#define NVIF_MTHD 4

static u32 NdrmRd32(const u8 *P) { u32 v; memcpy(&v, P, 4); return v; }
static u64 NdrmRd64(const u8 *P) { u64 v; memcpy(&v, P, 8); return v; }
static void NdrmWr32(u8 *P, u32 V) { memcpy(P, &V, 4); }
static void NdrmWr64(u8 *P, u64 V) { memcpy(P, &V, 8); }

static int
NdrmNvif(NDRM_DEVICE *D, NDRM_CLIENT *C, u8 *A, u32 Size)
{
    u8 Type, Route;
    u64 Token, Object;
    NDRM_CHAN *Ch;
    u32 i, j;

    if (Size < NVIF_HDR || Size > NDRM_MAX_NVIF || A[0] != 0)
        return -NDRM_EINVAL;
    Type = A[1];
    Route = A[7];
    Token = NdrmRd64(A + 8);
    Object = NdrmRd64(A + 16);

    switch (Type)
    {
    case NVIF_NEW:
    {
        u64 NewObject;
        u32 Handle;
        int Class;
        if (Size < NVIF_HDR + 32 || A[NVIF_HDR] != 0)
            return -NDRM_EINVAL;
        NewObject = NdrmRd64(A + NVIF_HDR + 16);
        Handle = NdrmRd32(A + NVIF_HDR + 24);
        Class = (int)NdrmRd32(A + NVIF_HDR + 28);
        if (Route == 0x00 && Object == 0 && Class == 0x0080)
        {
            /* nv_device_v0: only the client's default device. */
            if (Size < NVIF_HDR + 32 + 16 || NdrmRd64(A + NVIF_HDR + 32 + 8) != ~0ull ||
                C->Device)
                return -NDRM_EINVAL;
            C->Device = NewObject;
            return 0;
        }
        if (Route != 0xff || !(Ch = NdrmChan(C, (int)Token, NULL)) || !NewObject)
            return -NDRM_ENOENT;
        for (i = 0; i < sizeof(NdrmClasses) / sizeof(NdrmClasses[0]); ++i)
            if (NdrmClasses[i] == Class)
                break;
        if (i == sizeof(NdrmClasses) / sizeof(NdrmClasses[0]))
            return -NDRM_ENODEV;
        for (j = 0; j < NDRM_OBJECTS && Ch->Object[j].Cookie; ++j)
            if (Ch->Object[j].Cookie == NewObject)
                return -NDRM_EINVAL;
        if (j == NDRM_OBJECTS)
            return -NDRM_ENOSPC;
        Ch->Object[j].Cookie = NewObject;
        Ch->Object[j].Handle = Handle;
        Ch->Object[j].Class = Class;
        return 0;
    }
    case NVIF_DEL:
        if (Object && Object == C->Device)
        {
            C->Device = 0;
            return 0;
        }
        for (i = 0; i < NDRM_CHANNELS; ++i)
        {
            Ch = C->Chan[i];
            for (j = 0; Ch && Object && j < NDRM_OBJECTS; ++j)
            {
                if (Ch->Object[j].Cookie == Object)
                {
                    Ch->Object[j].Cookie = 0;
                    Ch->Object[j].Class = 0;
                    return 0;
                }
            }
        }
        return -NDRM_ENOENT;
    case NVIF_SCLASS:
    {
        u32 Count, Listed = sizeof(NdrmClasses) / sizeof(NdrmClasses[0]) - 1;
        if (Route != 0xff || !NdrmChan(C, (int)Token, NULL) || Size < NVIF_HDR + 8 ||
            A[NVIF_HDR] != 0)
            return -NDRM_ENOENT;
        Count = A[NVIF_HDR + 1];
        if (Size < NVIF_HDR + 8 + Count * 8)
            return -NDRM_EINVAL;
        /* gf104_gr: FERMI_A, M2MF, 2D, COMPUTE (the SW class is hidden). */
        for (i = 0; i < Count && i < Listed; ++i)
        {
            NdrmWr32(A + NVIF_HDR + 8 + i * 8, (u32)NdrmClasses[i]);
            NdrmWr32(A + NVIF_HDR + 8 + i * 8 + 4, 0); /* minver, maxver */
        }
        A[NVIF_HDR + 1] = (u8)Listed;
        return 0;
    }
    case NVIF_MTHD:
    {
        u8 *Info = A + NVIF_HDR + 8;
        struct nvkm_device *Dev = D->Gpu->device;
        if (Route != 0x00 || !Object || Object != C->Device || Size < NVIF_HDR + 8 ||
            A[NVIF_HDR] != 0)
            return -NDRM_ENOENT;
        if (A[NVIF_HDR + 1] == 0x00) /* NV_DEVICE_V0_INFO */
        {
            if (Size < NVIF_HDR + 8 + 104)
                return -NDRM_EINVAL;
            memset(Info, 0, 104);
            Info[1] = 0x03;           /* PCIE */
            Info[2] = (u8)D->Chipset;
            Info[3] = (u8)(D->Chipset >> 8);
            Info[4] = (u8)D->Revision;
            Info[5] = 0x07;           /* FERMI */
            NdrmWr64(Info + 8, D->VramSize);
            NdrmWr64(Info + 16, D->HeapEnd - D->HeapStart);
            memcpy(Info + 24, "GF114", 6);
            memcpy(Info + 40, "GeForce GTX 560 Ti (nouveau)", 29);
            return 0;
        }
        if (A[NVIF_HDR + 1] == 0x01) /* NV_DEVICE_V0_TIME */
        {
            u32 Hi, Lo;
            if (Size < NVIF_HDR + 8 + 16)
                return -NDRM_EINVAL;
            do
            {
                Hi = nvkm_rd32(Dev, 0x009410);
                Lo = nvkm_rd32(Dev, 0x009400);
            } while (Hi != nvkm_rd32(Dev, 0x009410));
            NdrmWr64(Info + 8, (u64)Hi << 32 | Lo);
            return 0;
        }
        return -NDRM_EINVAL;
    }
    }
    return -NDRM_EINVAL;
}

/******************************************************************************
 * Requests
 *****************************************************************************/

static int
NdrmGetparam(NDRM_DEVICE *D, NDRM_GETPARAM *G)
{
    struct nvkm_device *Dev = D->Gpu->device;
    struct nv_gpu *Gpu = D->Gpu;
    u32 Hi, Lo;

    switch (G->param)
    {
    case 3: G->value = 0x10de; return 0;                       /* PCI_VENDOR */
    case 4: G->value = D->DeviceId; return 0;                  /* PCI_DEVICE */
    case 5: G->value = 2; return 0;                            /* BUS_TYPE: PCIE */
    case 8:                                                    /* FB_SIZE */
    case 9: G->value = D->HeapEnd - D->HeapStart; return 0;    /* AGP_SIZE */
    case 11: G->value = D->Chipset; return 0;                  /* CHIPSET_ID */
    case 12: G->value = 0; return 0;                           /* VM_VRAM_BASE */
    case 13:                                                   /* GRAPH_UNITS */
        /* gf100_gr_units(): ROPs in the high word */
        G->value = Gpu->gpc_nr | Gpu->tpc_total << 8 | (u64)Gpu->rop_nr << 32;
        return 0;
    case 14:                                                   /* PTIMER_TIME */
        do
        {
            Hi = nvkm_rd32(Dev, 0x009410);
            Lo = nvkm_rd32(Dev, 0x009400);
        } while (Hi != nvkm_rd32(Dev, 0x009410));
        G->value = (u64)Hi << 32 | Lo;
        return 0;
    case 15: G->value = 1; return 0;                           /* HAS_BO_USAGE */
    case 16: G->value = 0; return 0;                           /* HAS_PAGEFLIP */
    case 17: G->value = NDRM_MAX_PUSH; return 0;               /* EXEC_PUSH_MAX */
    }
    return -NDRM_EINVAL;
}

static int
NdrmDispatch(NDRM_DEVICE *D, unsigned long long Owner, u32 Command, void *Payload, u32 Size,
             u32 *Reply)
{
    NDRM_CLIENT *C;
    NDRM_BO *Bo;
    int r;

#define NDRM_FIXED(T) do { if (Size != sizeof(T)) return -NDRM_EINVAL; *Reply = sizeof(T); } while (0)
    switch (Command)
    {
    case NDRM_CMD_VERSION:
    {
        /* nouveau_drv.h: DRIVER_MAJOR 1, MINOR 4, PATCHLEVEL 0 */
        NDRM_VERSION *V = Payload;
        if (Size)
            return -NDRM_EINVAL;
        memset(V, 0, sizeof(*V));
        V->Major = 1;
        V->Minor = 4;
        memcpy(V->Name, "nouveau", 8);
        *Reply = sizeof(*V);
        return 0;
    }
    case NDRM_CMD_STATS:
    {
        NDRM_STATS *S = Payload;
        if (Size)
            return -NDRM_EINVAL;
        D->Stats.Ready = D->Ready && !D->Lost;
        D->Stats.Chipset = D->Chipset;
        D->Stats.DeviceId = D->DeviceId;
        D->Stats.VramUsed = D->Used;
        D->Stats.VramSize = D->HeapEnd - D->HeapStart;
        memcpy(S, &D->Stats, sizeof(*S));
        *Reply = sizeof(*S);
        return 0;
    }
    }
    if (!D->Ready)
        return -NDRM_ENODEV;
    C = NdrmClient(D, Owner, true);
    if (!C)
        return -NDRM_ENOMEM;

    switch (Command)
    {
    case NDRM_CMD_GETPARAM:
        NDRM_FIXED(NDRM_GETPARAM);
        return NdrmGetparam(D, Payload);
    case NDRM_CMD_NVIF:
        *Reply = Size;
        return NdrmNvif(D, C, Payload, Size);
    case NDRM_CMD_CHANNEL_ALLOC:
        NDRM_FIXED(NDRM_CHANNEL_ALLOC);
        if (D->Lost)
            return -NDRM_ENODEV;
        return NdrmChanAlloc(D, C, Payload);
    case NDRM_CMD_CHANNEL_FREE:
    {
        u32 Index;
        NDRM_FIXED(NDRM_CHANNEL_FREE);
        if (!NdrmChan(C, ((NDRM_CHANNEL_FREE *)Payload)->channel, &Index))
            return -NDRM_ENOENT;
        NdrmChanFree(D, C, Index);
        return 0;
    }
    case NDRM_CMD_GPUOBJ_FREE:
        NDRM_FIXED(NDRM_GPUOBJ_FREE);
        return NdrmChan(C, ((NDRM_GPUOBJ_FREE *)Payload)->channel, NULL) ? 0 : -NDRM_ENOENT;
    case NDRM_CMD_GEM_NEW:
    {
        NDRM_GEM_NEW *N = Payload;
        NDRM_FIXED(NDRM_GEM_NEW);
        r = NdrmCreate(D, C, N->info.size, N->align, N->info.domain,
                       (N->info.tile_flags & NDRM_TILE_LAYOUT_MASK) >> 8, N->info.tile_mode,
                       &Bo);
        if (r)
            return r;
        NdrmInfo(Bo, &N->info);
        return 0;
    }
    case NDRM_CMD_GEM_INFO:
    {
        NDRM_GEM_INFO *I = Payload;
        NDRM_FIXED(NDRM_GEM_INFO);
        Bo = NdrmLookup(D, Owner, I->handle);
        if (!Bo)
            return -NDRM_ENOENT;
        NdrmInfo(Bo, I);
        return 0;
    }
    case NDRM_CMD_GEM_CLOSE:
        NDRM_FIXED(NDRM_GEM_CLOSE);
        Bo = NdrmLookup(D, Owner, ((NDRM_GEM_CLOSE *)Payload)->Handle);
        if (!Bo)
            return -NDRM_ENOENT;
        NdrmClose(D, Bo);
        return 0;
    case NDRM_CMD_GEM_CPU_PREP:
    {
        NDRM_GEM_CPU_PREP *P = Payload;
        u64 Start;
        NDRM_FIXED(NDRM_GEM_CPU_PREP);
        Bo = NdrmLookup(D, Owner, P->handle);
        if (!Bo)
            return -NDRM_ENOENT;
        Start = NdrmNow(D);
        for (;;)
        {
            NdrmPoll(D);
            if (!NdrmBusy(Bo))
                return 0;
            if (D->Lost)
                return -NDRM_ENODEV;
            /* Longer waits are the caller's loop: GDI holds a lock. */
            if ((P->flags & NDRM_CPU_PREP_NOWAIT) || NdrmNow(D) - Start > NDRM_WAIT_US)
                return -NDRM_EBUSY;
            NdrmPause(D);
        }
    }
    case NDRM_CMD_GEM_CPU_FINI:
        if (Size != 8)
            return -NDRM_EINVAL;
        *Reply = 8;
        return NdrmLookup(D, Owner, ((u32 *)Payload)[0]) ? 0 : -NDRM_ENOENT;
    case NDRM_CMD_GEM_PUSHBUF:
        r = NdrmPushbuf(D, C, Payload, Size, Reply);
        if (r)
            D->Stats.Rejected++;
        return r;
    case NDRM_CMD_MMAP:
    {
        NDRM_MMAP *M = Payload;
        NDRM_FIXED(NDRM_MMAP);
        if (M->MapHandle & 0xfff || M->MapHandle >> 44)
            return -NDRM_EINVAL;
        Bo = NdrmLookup(D, Owner, (u32)(M->MapHandle >> 12));
        if (!Bo)
            return -NDRM_ENOENT;
        if (!Bo->Address)
        {
            r = D->Ops->Map(D->Context, Bo->Vram, Bo->Size, &Bo->Address);
            if (r)
            {
                Bo->Address = 0;
                return r;
            }
            D->Stats.Mapped++;
        }
        M->Address = Bo->Address;
        return 0;
    }
    case NDRM_CMD_MUNMAP:
        NDRM_FIXED(NDRM_MUNMAP);
        for (Bo = D->Bos; Bo; Bo = Bo->Next)
        {
            if (Bo->Owner == Owner && Bo->Address &&
                Bo->Address == ((NDRM_MUNMAP *)Payload)->Address)
            {
                NdrmCpuUnmap(D, Bo);
                NdrmReap(D);
                return 0;
            }
        }
        return -NDRM_EINVAL;
    }
#undef NDRM_FIXED
    return -NDRM_EINVAL;
}

u32
NdrmRequest(NDRM_DEVICE *D, unsigned long long Owner, void *Buffer, u32 InBytes, u32 Capacity)
{
    NDRM_HEADER H;
    u32 Reply = 0;
    int r;

    if (InBytes < sizeof(H) || Capacity < sizeof(H) + sizeof(NDRM_STATS) || InBytes > Capacity)
        return 0;
    memcpy(&H, Buffer, sizeof(H));
    if (H.Protocol != NDRM_PROTOCOL || H.Size != InBytes - sizeof(H))
        return 0;
    r = NdrmDispatch(D, Owner, H.Command, (char *)Buffer + sizeof(H), H.Size, &Reply);
    if (r)
    {
        D->Stats.LastError = (u32)-r;
        D->Stats.LastCommand = H.Command;
        Reply = r == -NDRM_EBUSY || H.Command == NDRM_CMD_GEM_PUSHBUF ? Reply : 0;
    }
    if (Reply > Capacity - sizeof(H))
        Reply = 0;
    H.Result = r;
    H.Size = Reply;
    memcpy(Buffer, &H, sizeof(H));
    return sizeof(H) + Reply;
}

void
NdrmRelease(NDRM_DEVICE *D, unsigned long long Owner)
{
    NDRM_CLIENT *C = NdrmClient(D, Owner, false), **P;
    NDRM_BO *Bo;
    u32 i;

    for (Bo = D->Bos; Bo; Bo = Bo->Next)
    {
        if (Bo->Owner != Owner)
            continue;
        NdrmCpuUnmap(D, Bo);
        Bo->Closed = true;
    }
    if (C)
    {
        for (i = 0; i < NDRM_CHANNELS; ++i)
            NdrmChanFree(D, C, i);
        for (P = &D->Clients; *P != C; P = &(*P)->Next)
            ;
        *P = C->Next;
        D->Ops->Free(D->Context, C);
        D->Stats.Clients--;
    }
    /* With the channels gone nothing is busy: every buffer goes now. */
    for (Bo = D->Bos; Bo; Bo = Bo->Next)
        if (Bo->Owner == Owner)
        {
            Bo->Owner = 0;
            Bo->Chan = NULL;
        }
    NdrmReap(D);
}

void
NdrmInit(NDRM_DEVICE *D, const NDRM_OPS *Ops, void *Context, struct nv_gpu *Gpu,
         u32 DeviceId, u64 HeapStart, u64 HeapEnd)
{
    memset(D, 0, sizeof(*D));
    D->Ops = Ops;
    D->Context = Context;
    D->Gpu = Gpu;
    D->Chipset = Gpu->device->chipset;
    D->Revision = nvkm_rd32(Gpu->device, 0x000000) & 0xff;
    D->DeviceId = DeviceId;
    D->VramSize = Gpu->disp->vram_size;
    D->HeapStart = (HeapStart + 0xffff) & ~0xffffull;
    D->HeapEnd = HeapEnd & ~0xfffull;
    D->Ready = D->HeapEnd > D->HeapStart &&
               D->HeapEnd - D->HeapStart <= NV_VMM_LIMIT - NDRM_USER_VA;
}
