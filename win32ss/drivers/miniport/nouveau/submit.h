/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "chip.h"
#include "../../displays/framebuf/upload.h"

/* One private channel with subchannel 2 already bound to M2MF or P2MF.
 * The channel owner pins these coherent mappings and the scanout until
 * teardown has stopped DMA. CPU pointers and GPU VAs are distinct. */
#define NV_SLOTS 16u
#define NV_SLOT_WORDS 1024u
typedef struct
{
    ULONG Gp[NV_SLOTS][2];
    ULONG Fence[NV_SLOTS][4];
    ULONG Push[NV_SLOTS][NV_SLOT_WORDS];
} NV_DMA;

typedef struct
{
    volatile NV_DMA *Dma;
    volatile ULONG *Userd;
    ULONGLONG DmaVa, SurfaceVa;
    ULONG SurfaceBytes, Pitch, Width, Height;
    ULONG Chip, Put, Sequence;
    LONG Busy;
    ULONG Fault;
} NV_QUEUE;

typedef enum
{
    NvOk, NvOffline, NvInvalid, NvBusy, NvFault
} NV_RESULT;

/* The owner serializes bind and teardown with all submissions. Bind only
 * after programming the channel's GP base to DmaVa and its size to NV_SLOTS.
 * The DMA allocation must be freshly zeroed, and the channel idle. */
NV_RESULT NvBindQueue(NV_QUEUE *Queue, ULONG Chip, volatile NV_DMA *Dma,
                      ULONGLONG DmaVa, volatile ULONG *Userd, ULONGLONG SurfaceVa,
                      ULONG SurfaceBytes, ULONG Pitch, ULONG Width, ULONG Height);
NV_RESULT NvUploadSync(NV_QUEUE *Queue, const FB_UPLOAD *Upload, ULONG InputBytes);

/* Build the channel-specific fields in a fresh 4 KiB instance page. The
 * page directory and engine contexts are populated separately by the owner.
 * Instance and USERD are GPU physical addresses, GpVa is virtual. */
typedef struct
{
    ULONGLONG Instance, Userd, GpVa;
    ULONG ChannelId, ChannelCount, RunQueue, DeviceMask;
} NV_CHANNEL_CONFIG;

NV_RESULT NvPrepareChannel(ULONG Chip, const NV_CHANNEL_CONFIG *Config,
                           ULONG *InstancePage, ULONG PageBytes, ULONG RunEntry[2]);
