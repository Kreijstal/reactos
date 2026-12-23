/* SPDX-License-Identifier: MIT
 * Message format of the i915 kernel ABI subset that Mesa's iris driver uses.
 * Shared by intelfb.sys, the display driver escape and idrm (libdrm for iris).
 *
 * One ExtEscape(IDRM_ESCAPE) carries one request: an IDRM_HEADER and the
 * command's payload. The reply has the same layout. Result is 0 or a negative
 * Linux errno, as the Linux ioctl would return it. Nothing in a payload is a
 * pointer, except the addresses of GEM_MMAP and GEM_USERPTR, which are valid
 * in the calling process only.
 *
 * No request waits for the GPU: a wait that is not over, or a full ring, is
 * EBUSY, and idrm asks again. GDI holds the device lock around the escape.
 */
#pragma once

#define IDRM_ESCAPE 0x4d524449u /* 'IDRM' */
/* What the display driver sends to the miniport; radeonfb and nouveau use the same number */
#define IOCTL_INTEL_DRM CTL_CODE(FILE_DEVICE_VIDEO, 0x987, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IDRM_PROTOCOL 0x31444949u /* 'IID1' */

/* Linux errno values. idrm maps them to its C library's. */
#define IDRM_ENOENT 2
#define IDRM_EIO 5
#define IDRM_ENOMEM 12
#define IDRM_EFAULT 14
#define IDRM_EBUSY 16
#define IDRM_ENODEV 19
#define IDRM_EINVAL 22
#define IDRM_ENOSPC 28
#define IDRM_ENOSYS 38

enum
{
    IDRM_CMD_STATS = 1,
    IDRM_CMD_GETPARAM,
    IDRM_CMD_QUERY,
    IDRM_CMD_REG_READ,
    IDRM_CMD_GEM_CREATE,
    IDRM_CMD_GEM_CLOSE,
    IDRM_CMD_GEM_USERPTR,
    IDRM_CMD_GEM_MMAP,
    IDRM_CMD_GEM_MUNMAP,
    IDRM_CMD_GEM_SET_DOMAIN,
    IDRM_CMD_GEM_SET_CACHING,
    IDRM_CMD_GEM_SET_TILING,
    IDRM_CMD_GEM_GET_TILING,
    IDRM_CMD_GEM_MADVISE,
    IDRM_CMD_GEM_BUSY, /* 0, or EBUSY if the GPU still uses the buffer */
    IDRM_CMD_CONTEXT_CREATE,
    IDRM_CMD_CONTEXT_DESTROY,
    IDRM_CMD_CONTEXT_GETPARAM,
    IDRM_CMD_CONTEXT_SETPARAM,
    IDRM_CMD_CONTEXT_RESET_STATS,
    IDRM_CMD_EXECBUFFER,
    IDRM_CMD_SYNCOBJ_CREATE,
    IDRM_CMD_SYNCOBJ_DESTROY,
    IDRM_CMD_SYNCOBJ_SIGNAL,
    IDRM_CMD_SYNCOBJ_WAIT, /* EBUSY while the condition does not hold */
    IDRM_CMD_PRESENT,      /* from the display driver only */
};

typedef struct
{
    unsigned int Protocol; /* IDRM_PROTOCOL */
    unsigned int Command;
    unsigned int Size;     /* payload bytes after this header */
    int Result;            /* reply: 0 or -errno */
} IDRM_HEADER;

/* What the GPU did; also tells idrm whether there is one. */
typedef struct
{
    unsigned int DeviceId, Revision;
    unsigned int Ready;      /* accepts work */
    unsigned int Lost;       /* a submission hung; no more work until reboot */
    unsigned int Submitted, Rejected;
    unsigned int Emitted, Signaled; /* fence sequence numbers */
    unsigned int Buffers, Owners;
    unsigned int LastCommand;       /* last refused request */
    int LastError;
    unsigned long long MemoryUsed;
    unsigned long long GttSize, ApertureSize;
    unsigned int Presents, Reserved;
} IDRM_STATS;

/* I915_PARAM_* */
typedef struct
{
    unsigned int Param;
    int Value;
} IDRM_GETPARAM;

/* DRM_I915_QUERY_*: one item. Length is the room for the data on input (0 asks
 * for the size) and the size on output; the data follows in the reply. */
typedef struct
{
    unsigned long long Id;
    unsigned int Flags;
    int Length;
} IDRM_QUERY;

typedef struct
{
    unsigned long long Offset, Value;
} IDRM_REG_READ;

typedef struct
{
    unsigned long long Size;
    unsigned int Handle, Reserved;
} IDRM_GEM_CREATE;

typedef struct
{
    unsigned long long Address, Size;
    unsigned int Flags, Handle;
} IDRM_GEM_USERPTR;

#define IDRM_MMAP_WC 1u
#define IDRM_MMAP_WB 2u
typedef struct
{
    unsigned int Handle, Mode;
    unsigned long long Size, Address;
} IDRM_GEM_MMAP; /* GEM_MUNMAP: Address and Size */

/* The requests with a buffer, context or sync object and a few words.
 * SET_DOMAIN: read and write domains. SET_CACHING: the caching mode.
 * SET/GET_TILING: mode, stride, swizzle. MADVISE: advice; reply retained. */
typedef struct
{
    unsigned int Handle, Value[3];
} IDRM_ARGS;

#define IDRM_MAX_ENGINES 8u
typedef struct
{
    unsigned int Context;
    unsigned int Engines; /* 0: the legacy engine selectors */
    struct
    {
        unsigned short Class, Instance;
    } Engine[IDRM_MAX_ENGINES];
} IDRM_CONTEXT_CREATE;

typedef struct
{
    unsigned int Context, Reserved;
    unsigned long long Param, Value;
} IDRM_CONTEXT_PARAM;

typedef struct
{
    unsigned int Context, ResetCount, Active, Pending;
} IDRM_RESET_STATS;

typedef struct
{
    unsigned int Handle, Flags; /* EXEC_OBJECT_* */
    unsigned long long Offset;  /* the GPU address of the buffer */
} IDRM_EXEC_BUFFER;

typedef struct
{
    unsigned int Handle, Flags; /* I915_EXEC_FENCE_WAIT, _SIGNAL */
} IDRM_EXEC_FENCE;

typedef struct
{
    unsigned long long Flags; /* I915_EXEC_*; the first buffer is the batch */
    unsigned int Context, Buffers, Fences, BatchStart, BatchLength, Reserved;
    /* IDRM_EXEC_BUFFER Buffer[Buffers]; IDRM_EXEC_FENCE Fence[Fences]; */
} IDRM_EXECBUFFER;

typedef struct
{
    unsigned int Flags; /* DRM_SYNCOBJ_WAIT_FLAGS_* */
    unsigned int Count;
    unsigned int First; /* reply */
    unsigned int Reserved;
    /* unsigned int Handle[Count]; */
} IDRM_SYNCOBJ; /* SIGNAL and WAIT */

/* PRESENT: copy screen rectangles from a 32-bit buffer of the caller to the
 * visible primary; see RDRM_PRESENT (radeon/drm/rdrm_proto.h). Tiling is the
 * I915_TILING_* mode of the buffer. */
#define IDRM_MAX_PRESENT_RECTS 64u
typedef struct
{
    int Left, Top, Right, Bottom;
} IDRM_RECT;

typedef struct
{
    unsigned int Handle, Pitch, Width, Height;
    int X, Y;
    unsigned int Count, Tiling;
    /* IDRM_RECT Rects[Count]; */
} IDRM_PRESENT;

#define IDRM_MAX_BUFFERS 4096u
#define IDRM_MAX_FENCES 256u
#define IDRM_MAX_SYNCOBJS 256u
#define IDRM_MAX_QUERY 4096u
#define IDRM_MAX_REQUEST (sizeof(IDRM_HEADER) + sizeof(IDRM_EXECBUFFER) + \
                          IDRM_MAX_BUFFERS * sizeof(IDRM_EXEC_BUFFER) + \
                          IDRM_MAX_FENCES * sizeof(IDRM_EXEC_FENCE))
