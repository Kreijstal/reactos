/* SPDX-License-Identifier: MIT
 * The i915 kernel ABI subset for Mesa's iris driver: buffers, address spaces,
 * contexts, fences and submission. Portable; the miniport and the host test
 * supply IDRM_OPS. The caller serializes every entry point.
 *
 * Nothing here waits for the GPU, except the exit of a process. Work of one
 * engine completes in the order of submission, so that a sequence number for
 * each engine tells what is done.
 */
#pragma once
#include "idrm_proto.h"

typedef unsigned char IDRM_U8;
typedef unsigned short IDRM_U16;
typedef unsigned int IDRM_U32;
typedef unsigned long long IDRM_U64;

#define IDRM_ENGINES 2u                 /* render and copy */
#define IDRM_HANG_US 5000000u           /* no progress with work queued */
#define IDRM_MAX_SUBSLICES 16u
#define IDRM_ADDRESS_BITS 48

typedef struct
{
    IDRM_U32 DeviceId, Revision;
    IDRM_U32 EngineCount;
    IDRM_U16 EngineClass[IDRM_ENGINES]; /* I915_ENGINE_CLASS_* */
    /* One slice. EuMask has a bit for each execution unit of a subslice. */
    IDRM_U32 MaxSubslices, MaxEus, SubsliceMask;
    IDRM_U32 EuMask[IDRM_MAX_SUBSLICES];
    IDRM_U32 TimestampHz;
    IDRM_U64 MemoryBytes;               /* of the machine */
    IDRM_U64 ApertureBytes;
    /* The bits of a page table entry besides the address */
    IDRM_U32 PteCached, PteUncached, PdeFlags;
} IDRM_CONFIG;

typedef struct
{
    /* Zeroed system memory, or the pages of a user buffer in the calling process */
    void *(*AllocPages)(void *Context, IDRM_U64 Bytes);
    void *(*LockUser)(void *Context, IDRM_U64 Address, IDRM_U64 Bytes, int ReadOnly);
    void (*FreePages)(void *Context, void *Pages, int IsUser);
    IDRM_U64 (*PagePhysical)(void *Context, void *Pages, IDRM_U64 Index);
    /* In the calling process, which owns the buffer. 0 on failure. */
    IDRM_U64 (*Map)(void *Context, void *Pages, IDRM_U64 Bytes, int WriteCombined);
    void (*Unmap)(void *Context, void *Pages, IDRM_U64 Address);
    /* One zeroed page that the CPU and the GPU see alike, for page tables */
    IDRM_U64 *(*AllocTable)(void *Context, IDRM_U64 *Physical);
    void (*FreeTable)(void *Context, IDRM_U64 *Table, IDRM_U64 Physical);
    /* The hardware's state of a context on one engine, with the page tables at Root */
    void *(*CreateState)(void *Context, IDRM_U32 Engine, IDRM_U64 Root);
    void (*DestroyState)(void *Context, void *State);
    /* Runs the batch at a GPU address, then writes Sequence. Invalidates the
     * GPU's caches of translations first. 0, or -EBUSY if there is no room. */
    int (*Submit)(void *Context, IDRM_U32 Engine, void *State, IDRM_U64 Batch, IDRM_U32 Sequence);
    IDRM_U32 (*Signaled)(void *Context, IDRM_U32 Engine);
    /* Stops what the engine does; afterwards it no longer touches memory, however
     * that is achieved. Nonzero if it takes work again. */
    int (*Reset)(void *Context, IDRM_U32 Engine);
    void (*FlushTlb)(void *Context);
    IDRM_U64 (*Timestamp)(void *Context);
    IDRM_U64 (*Now)(void *Context);     /* microseconds */
    void (*Pause)(void *Context);       /* a short moment, when a process exits */
    void *(*Alloc)(void *Context, IDRM_U64 Bytes); /* zeroed */
    void (*Free)(void *Context, void *Pointer);
} IDRM_OPS;

typedef struct _IDRM_BO IDRM_BO;
typedef struct _IDRM_CONTEXT IDRM_CONTEXT;
typedef struct _IDRM_SYNC IDRM_SYNC;
typedef struct _IDRM_TABLE IDRM_TABLE;

/* Handles are indices into one of these, plus one */
typedef struct
{
    void **Entry;
    IDRM_U32 Size, Count, Hint;
} IDRM_HANDLES;

typedef struct
{
    const IDRM_OPS *Ops;
    void *Context;
    IDRM_CONFIG Config;
    IDRM_HANDLES Bos, Contexts, Syncs;
    IDRM_BO *Closed;                    /* the GPU or a mapping still uses them */
    IDRM_CONTEXT *ClosedContexts;       /* the GPU still uses them */
    IDRM_U32 Emitted[IDRM_ENGINES], Signaled[IDRM_ENGINES];
    IDRM_CONTEXT *Last[IDRM_ENGINES];   /* the context submitted last */
    IDRM_U64 Progress[IDRM_ENGINES];
    /* What unused addresses lead to: a page of zeros, through each level */
    IDRM_U64 *Scratch[4];
    IDRM_U64 ScratchPhysical[4];
    IDRM_U32 Serial;
    int Ready, Lost;
    IDRM_STATS Stats;
} IDRM_DEVICE;

/* Nonzero on success. Ops and Context stay the caller's. */
int IdrmInit(IDRM_DEVICE *D, const IDRM_OPS *Ops, void *Context, const IDRM_CONFIG *Config);
/* One escape: Buffer holds InBytes of request and has room for Capacity bytes of
 * reply. Returns the size of the reply, 0 if the request is malformed. */
IDRM_U32 IdrmDeviceRequest(IDRM_DEVICE *D, IDRM_U64 Owner, void *Buffer, IDRM_U32 InBytes,
                           IDRM_U32 Capacity);
/* Owner is gone: ends its work and frees what it had. Runs in its process. */
void IdrmRelease(IDRM_DEVICE *D, IDRM_U64 Owner);
/* After the last IdrmRelease */
void IdrmFini(IDRM_DEVICE *D);
