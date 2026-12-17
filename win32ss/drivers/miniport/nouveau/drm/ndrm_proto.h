/* SPDX-License-Identifier: MIT
 * Message format of the nouveau kernel ABI subset that nouveau.sys serves
 * to Mesa's nvc0 driver. Shared by nouveau.sys, the host model and the
 * nvdrm library linked into rosmesa.dll.
 *
 * The transport is radeonfb's: framebuf forwards ExtEscape(RDRM_ESCAPE)
 * unchanged to the miniport behind the DC as IOCTL 0x987, whatever the
 * adapter. A request starts with an NDRM_HEADER whose Protocol tells the
 * two kernel ABIs apart; each miniport refuses the other's. Result is 0 or
 * a negative Linux errno, as the Linux ioctl would return it.
 *
 * Commands below 0x100 are DRM_NOUVEAU_* numbers. Their payloads are the
 * Linux structures (drm-uapi/nouveau_drm.h, Linux v6.6), which hold no
 * pointers, except GEM_PUSHBUF, whose arrays follow its header inline,
 * and NVIF, which carries the raw nvif_ioctl_v0 argument block.
 */
#pragma once

#define NDRM_ESCAPE 0x4d524452u   /* RDRM_ESCAPE */
#define IOCTL_NOUVEAU_DRM CTL_CODE(FILE_DEVICE_VIDEO, 0x987, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define NDRM_PROTOCOL 0x3144564eu /* 'NVD1' */

#define NDRM_ENOENT 2
#define NDRM_EINTR 4
#define NDRM_ENOMEM 12
#define NDRM_EACCES 13
#define NDRM_EFAULT 14
#define NDRM_EBUSY 16
#define NDRM_ENODEV 19
#define NDRM_EINVAL 22
#define NDRM_ENOSPC 28
#define NDRM_EDEADLK 35
#define NDRM_ENOSYS 38
#define NDRM_ETIMEDOUT 110

/* DRM_NOUVEAU_* */
#define NDRM_CMD_GETPARAM 0x00
#define NDRM_CMD_CHANNEL_ALLOC 0x02
#define NDRM_CMD_CHANNEL_FREE 0x03
#define NDRM_CMD_NOTIFIEROBJ_ALLOC 0x05
#define NDRM_CMD_GPUOBJ_FREE 0x06
#define NDRM_CMD_NVIF 0x07
#define NDRM_CMD_GEM_NEW 0x40
#define NDRM_CMD_GEM_PUSHBUF 0x41
#define NDRM_CMD_GEM_CPU_PREP 0x42
#define NDRM_CMD_GEM_CPU_FINI 0x43
#define NDRM_CMD_GEM_INFO 0x44
/* Core DRM and this transport; 0x104 is RDRM's PRESENT, which framebuf
 * refuses from user mode, so it is never used here. */
#define NDRM_CMD_VERSION 0x110   /* drmGetVersion */
#define NDRM_CMD_GEM_CLOSE 0x111 /* DRM_IOCTL_GEM_CLOSE */
#define NDRM_CMD_MMAP 0x112      /* mmap of a GEM_INFO map_handle */
#define NDRM_CMD_MUNMAP 0x113
#define NDRM_CMD_STATS 0x114

typedef struct
{
    unsigned int Protocol; /* NDRM_PROTOCOL */
    unsigned int Command;
    unsigned int Size;     /* payload bytes after this header */
    int Result;            /* reply: 0 or -errno */
} NDRM_HEADER;

/* Linux uapi structures (nouveau_drm.h), same layout. */
typedef struct
{
    unsigned long long param, value;
} NDRM_GETPARAM;

typedef struct
{
    unsigned int fb_ctxdma_handle, tt_ctxdma_handle;
    int channel;
    unsigned int pushbuf_domains;
    unsigned int notifier_handle;
    struct { unsigned int handle, grclass; } subchan[8];
    unsigned int nr_subchan;
} NDRM_CHANNEL_ALLOC;

typedef struct
{
    int channel;
} NDRM_CHANNEL_FREE;

typedef struct
{
    unsigned int channel, handle, size, offset;
} NDRM_NOTIFIEROBJ_ALLOC;

typedef struct
{
    int channel;
    unsigned int handle;
} NDRM_GPUOBJ_FREE;

#define NDRM_DOMAIN_CPU 0x01
#define NDRM_DOMAIN_VRAM 0x02
#define NDRM_DOMAIN_GART 0x04
#define NDRM_DOMAIN_MAPPABLE 0x08
#define NDRM_DOMAIN_COHERENT 0x10
#define NDRM_DOMAIN_NO_SHARE 0x20
#define NDRM_TILE_NONCONTIG 0x00000008
#define NDRM_TILE_LAYOUT_MASK 0x0000ff00

typedef struct
{
    unsigned int handle, domain;
    unsigned long long size, offset, map_handle;
    unsigned int tile_mode, tile_flags;
} NDRM_GEM_INFO;

typedef struct
{
    NDRM_GEM_INFO info;
    unsigned int channel_hint, align;
} NDRM_GEM_NEW;

typedef struct
{
    unsigned int handle, flags;
} NDRM_GEM_CPU_PREP;
#define NDRM_CPU_PREP_NOWAIT 0x1
#define NDRM_CPU_PREP_WRITE 0x4

typedef struct
{
    unsigned long long user_priv; /* ignored */
    unsigned int handle, read_domains, write_domains, valid_domains;
    struct
    {
        unsigned int valid, domain;
        unsigned long long offset;
    } presumed;
} NDRM_PUSHBUF_BO;

typedef struct
{
    unsigned int bo_index, pad;
    unsigned long long offset, length;
} NDRM_PUSHBUF_PUSH;
#define NDRM_PUSH_NO_PREFETCH (1u << 23)

/* GEM_PUSHBUF: this header, then Buffers NDRM_PUSHBUF_BOs, then Pushes
 * NDRM_PUSHBUF_PUSHes. The reply is the same header and the buffers with
 * their presumed fields brought up to date. Relocations are refused: on
 * NVC0 every address is a GPU virtual address Mesa already knows. */
typedef struct
{
    unsigned int Channel, Buffers, Pushes, Relocs;
    unsigned int Suffix0, Suffix1;
    unsigned long long VramAvailable, GartAvailable; /* in: bit 0 = SYNC */
} NDRM_PUSHBUF;
#define NDRM_MAX_BUFFERS 1024u
#define NDRM_MAX_PUSH 512u

/* NVIF: the nvif_ioctl_v0 block as Mesa built it, at most this long. */
#define NDRM_MAX_NVIF 512u

typedef struct
{
    unsigned int Major, Minor, Patch;
    char Name[16];
} NDRM_VERSION;

typedef struct
{
    unsigned int Handle, Reserved;
} NDRM_GEM_CLOSE;

typedef struct
{
    unsigned long long MapHandle; /* in */
    unsigned long long Address;   /* out: valid in the calling process */
} NDRM_MMAP;

typedef struct
{
    unsigned long long Address;
} NDRM_MUNMAP;

typedef struct
{
    unsigned int Ready;      /* the engines run and the ABI accepts work */
    unsigned int Lost;       /* a channel faulted: no new work */
    unsigned int Chipset, DeviceId;
    unsigned int Clients, Channels, Buffers, Mapped;
    unsigned long long VramUsed, VramSize;
    unsigned int Submitted, Rejected, Faults, SwMethods;
    unsigned int LastError, LastCommand;
} NDRM_STATS;

/* Largest request: a full GEM_PUSHBUF. */
#define NDRM_MAX_REQUEST (sizeof(NDRM_HEADER) + sizeof(NDRM_PUSHBUF) + \
                          NDRM_MAX_BUFFERS * sizeof(NDRM_PUSHBUF_BO) + \
                          NDRM_MAX_PUSH * sizeof(NDRM_PUSHBUF_PUSH))
