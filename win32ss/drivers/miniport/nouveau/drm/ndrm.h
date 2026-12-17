/* SPDX-License-Identifier: MIT
 * The nouveau kernel ABI subset (Linux v6.6 nouveau_abi16.c, nouveau_gem.c,
 * nouveau_nvif.c) that Mesa 25.0.7's nvc0 driver uses, on top of the
 * polled GF114 engines of nvkm/gpu_gf100.c. Portable: the miniport and the
 * host model supply NDRM_OPS; the caller serializes every entry point.
 *
 * Each process is a client with its own GPU address spaces: one per
 * channel, holding the kernel's ring pages, the PGRAPH context and the
 * client's own buffers, nothing of any other client. A buffer's GPU
 * virtual address is fixed when it is created and is the same in every
 * channel of its client.
 */
#pragma once
#include "../nvkm/nvkm.h"
#include "../nvkm/nvkm_glue.h"
#include "ndrm_proto.h"

#define NDRM_GPFIFO_VA 0x00100000ull  /* GPFIFO, then fence pushes, then semaphores */
#define NDRM_GPFIFO_NR 512u
#define NDRM_FENCE_SLOTS 64u          /* fence pushes of 32 bytes in one page */
#define NDRM_GR_VA 0x01000000ull      /* PGRAPH buffers and context */
#define NDRM_USER_VA 0x20000000ull    /* buffers: VA = this + heap offset */
#define NDRM_CHANNELS 4u              /* per client */
#define NDRM_OBJECTS 16u              /* NVIF objects per channel */
#define NDRM_WAIT_US 2000u            /* longest wait inside one request */
#define NDRM_HANG_US 2000000u         /* no fence progress for 2 s with work queued */

typedef struct ndrm_bo NDRM_BO;
typedef struct ndrm_chan NDRM_CHAN;
typedef struct ndrm_client NDRM_CLIENT;

struct ndrm_bo
{
    NDRM_BO *Next;            /* by Vram */
    unsigned long long Owner; /* process; 0 once it is gone */
    u64 Vram, Size, Va;
    u64 Address;              /* mapping in Owner, 0 if none */
    u32 Handle, Domain, Kind, TileMode;
    NDRM_CHAN *Chan;          /* last channel that used it */
    u32 Sequence;             /* and the fence of that use */
    bool Closed;              /* freed once idle */
};

struct ndrm_chan
{
    NDRM_CLIENT *Client;
    struct nv_chan Chan;
    u64 Ring;                 /* VRAM: GPFIFO page, fence page, semaphore page */
    u32 Put;                  /* GPFIFO entries written */
    u32 Emitted, Completed;   /* fence sequence numbers */
    u64 Progress;             /* time of the last Completed change */
    u32 Notifier;             /* buffer handle Linux hands out per channel */
    struct
    {
        unsigned long long Cookie; /* nvif object as Mesa named it */
        u32 Handle;
        int Class;
    } Object[NDRM_OBJECTS];
    bool Dead;                /* faulted: refuses work */
};

struct ndrm_client
{
    NDRM_CLIENT *Next;
    unsigned long long Owner;
    unsigned long long Device; /* the nvif device object's cookie */
    NDRM_CHAN *Chan[NDRM_CHANNELS];
};

typedef struct
{
    /* Map VRAM [Vram, Vram + Size) into the calling process. 0 or -errno. */
    int (*Map)(void *Context, u64 Vram, u64 Size, u64 *Address);
    void (*Unmap)(void *Context, u64 Address, u64 Vram, u64 Size);
    /* Zero VRAM; NULL: through PRAMIN. */
    void (*Zero)(void *Context, u64 Vram, u64 Size);
    void *(*Alloc)(void *Context, u32 Bytes); /* zeroed */
    void (*Free)(void *Context, void *Pointer);
} NDRM_OPS;

typedef struct
{
    const NDRM_OPS *Ops;
    void *Context;
    struct nv_gpu *Gpu;
    u32 Chipset, DeviceId, Revision;
    u64 VramSize;
    u64 HeapStart, HeapEnd;   /* VRAM of the buffer heap */
    u64 Used;
    NDRM_BO *Bos;
    NDRM_CLIENT *Clients;
    u32 NextHandle;
    bool Ready, Lost;
    NDRM_STATS Stats;
} NDRM_DEVICE;

/* Gpu must have passed the engine self-test. */
void NdrmInit(NDRM_DEVICE *D, const NDRM_OPS *Ops, void *Context, struct nv_gpu *Gpu,
              u32 DeviceId, u64 HeapStart, u64 HeapEnd);
/* One request in Buffer (InBytes), reply into the same buffer (Capacity).
 * Returns the reply size, 0 if malformed or not ours. */
u32 NdrmRequest(NDRM_DEVICE *D, unsigned long long Owner, void *Buffer, u32 InBytes, u32 Capacity);
/* The process is gone: stop its channels, unmap and free its buffers.
 * Runs in that process. */
void NdrmRelease(NDRM_DEVICE *D, unsigned long long Owner);
/* Service software methods, read fences, notice faults and hangs. */
void NdrmPoll(NDRM_DEVICE *D);
