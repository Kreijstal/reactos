/* SPDX-License-Identifier: GPL-2.0-or-later
 * The radeon KMS subset for Mesa r600 on Cayman-family (ARUBA) graphics:
 * buffer objects in VRAM, command stream checking and fencing. Portable;
 * the miniport and the host tests supply RDRM_OPS. The caller serializes
 * every entry point.
 */
#pragma once
#include "rcs_compat.h"
#include "rdrm_proto.h"

#define RDRM_IB_SLOTS 8u
#define RDRM_HANG_US 2000000u    /* no fence progress for 2 s with work queued */
#define RDRM_WAIT_US 2000u       /* longest wait inside one request */
#define RDRM_PAUSE_US 20u

typedef struct radeon_bo RDRM_BO;
/* GTT buffers sort after every VRAM buffer: their Offset is this plus
 * their offset in the GTT. */
#define RDRM_GTT_OFFSET (1ull << 48)

struct radeon_bo
{
    RDRM_BO *Next;               /* by Offset */
    unsigned long long Owner;    /* process; 0 for none */
    u64 Offset, Size;            /* in VRAM or (Gtt) the GTT, page aligned */
    void *Backing;               /* the GTT pages, the ops' own */
    int Gtt;
    u64 Address;                 /* user mapping in Owner, 0 if none */
    u32 Handle, Domain, Flags, Tiling, Pitch;
    u32 Fence;                   /* last submission that referenced it */
    int Fenced, Closed;
};

/* What the hardware is, in the terms of Linux cayman_gpu_init. */
typedef struct
{
    u32 DeviceId, Family;
    u32 GbAddrConfig, BackendMap;
    u32 Backends, TilePipes, Simds, PipesPerSimd, ShaderEngines;
    u32 CrystalKHz, MaxSclkKHz;
    int Igp;
} RDRM_CONFIG;

typedef struct
{
    /* Map Bo into the calling process, which is its owner. Nonzero if mapped. */
    int (*Map)(void *Context, RDRM_BO *Bo, u64 *Address);
    void (*Unmap)(void *Context, RDRM_BO *Bo);
    /* The sequence number the GPU wrote back last. */
    u32 (*Fence)(void *Context);
    /* Copy Ib to slot Slot and run it, then write Sequence. Nonzero if queued. */
    int (*Submit)(void *Context, u32 Slot, const u32 *Ib, u32 Dwords, u32 Sequence);
    /* After a timeout: stop the CP. Nonzero if it no longer touches memory. */
    int (*Halt)(void *Context);
    void (*Flush)(void *Context);    /* HDP: CPU reads see GPU writes */
    u64 (*Now)(void *Context);       /* microseconds */
    void (*Pause)(void *Context, u32 Microseconds);
    void *(*Alloc)(void *Context, u64 Bytes);
    void (*Free)(void *Context, void *Pointer);
    /* Copy the rectangles of P to the screen from Source, the GPU address
     * of the buffer's pixel (0, 0), and wait until done. The GPU has
     * finished writing the buffer. Returns 0 or -errno; NULL if the
     * device cannot present. */
    int (*Present)(void *Context, u64 Source, const RDRM_PRESENT *P, const RDRM_RECT *Rects);
    /* A GTT buffer: back Bo with zeroed system pages and enter them in
     * the GART at GPU address Address. Nonzero if done. Map and Unmap
     * also take GTT buffers. */
    int (*GttBind)(void *Context, RDRM_BO *Bo, u64 Address);
    /* Take Bo's pages out of the GART and free them; the GPU is done. */
    void (*GttUnbind)(void *Context, RDRM_BO *Bo);
} RDRM_OPS;

typedef struct
{
    const RDRM_OPS *Ops;
    void *Context;
    RDRM_CONFIG Config;
    u64 VramBase;                /* GPU address of VRAM offset 0 */
    u64 HeapStart, HeapEnd;      /* VRAM offsets of the buffer heap */
    u64 GttBase, GttSize;        /* GPU address and size of the GTT; 0 without */
    u64 GttUsed;
    RDRM_BO *Bos;
    u32 NextHandle, Count;
    u64 Used;
    u32 Emitted, Signaled;
    u64 Progress;                /* Now() of the last fence progress */
    u32 Slot[RDRM_IB_SLOTS], NextSlot;
    int Ready, Lost, Stopped;    /* Stopped: Halt failed, memory stays reserved */
    u32 ResetCounter;
    RDRM_STATS Stats;
} RDRM_DEVICE;

/* Ready says whether the CP accepts work. */
void RdrmInit(RDRM_DEVICE *D, const RDRM_OPS *Ops, void *Context, const RDRM_CONFIG *Config,
              u64 VramBase, u64 HeapStart, u64 HeapEnd, int Ready);
/* One escape: Buffer holds InBytes of request and has room for Capacity
 * bytes of reply (they may overlap). Returns the reply size, 0 if the
 * request is malformed. */
u32 RdrmRequest(RDRM_DEVICE *D, unsigned long long Owner, void *Buffer, u32 InBytes, u32 Capacity);
/* Owner is gone: wait for its work, unmap and free its buffers. Runs in
 * the owner's context. */
void RdrmRelease(RDRM_DEVICE *D, unsigned long long Owner);
/* Buffers that ask for GTT only go to the GART aperture at GPU address
 * Base, through Ops->GttBind. Call once, before the first request. */
void RdrmEnableGtt(RDRM_DEVICE *D, u64 Base, u64 Size);
/* Stop accepting work and wait until the GPU is idle. Nonzero if idle. */
int RdrmQuiesce(RDRM_DEVICE *D);
/* Linux radeon tile_config from GB_ADDR_CONFIG (cayman_gpu_init). */
u32 RdrmTileConfig(const RDRM_CONFIG *C);
/* Linux radeon_info_ioctl for this device. Returns 0 or -errno. */
int RdrmInfo(const RDRM_DEVICE *D, u32 Request, u64 *Value, u32 *Size);
