/* SPDX-License-Identifier: MIT
 * Message format of the radeon KMS subset that radeonfb serves to Mesa.
 * Shared by radeonfb.sys, the display driver escape and rosdrm.dll.
 *
 * One ExtEscape(RDRM_ESCAPE) carries one request: an RDRM_HEADER and the
 * command's payload. The reply has the same layout. Result is 0 or a
 * negative Linux errno, as the Linux ioctl would return it. Commands below
 * 0x100 are DRM_RADEON_* numbers with the payloads defined here; nothing
 * in a payload is a pointer, except the address GEM_MMAP returns, which
 * is valid in the calling process only.
 */
#pragma once

#define RDRM_ESCAPE 0x4d524452u /* 'RDRM' */
#define RDRM_PROTOCOL 1u
#define IOCTL_RADEON_DRM CTL_CODE(FILE_DEVICE_VIDEO, 0x987, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Linux errno values. rosdrm maps them to its C library's. */
#define RDRM_ENOENT 2
#define RDRM_ENOMEM 12
#define RDRM_EACCES 13
#define RDRM_EFAULT 14
#define RDRM_EBUSY 16
#define RDRM_ENODEV 19
#define RDRM_EINVAL 22
#define RDRM_ENOSPC 28
#define RDRM_EDEADLK 35
#define RDRM_ENOSYS 38

/* DRM_RADEON_* command numbers the kernel accepts. */
#define RDRM_CMD_GEM_INFO 0x1c
#define RDRM_CMD_GEM_CREATE 0x1d
#define RDRM_CMD_GEM_MMAP 0x1e
#define RDRM_CMD_GEM_SET_DOMAIN 0x23
#define RDRM_CMD_GEM_WAIT_IDLE 0x24
#define RDRM_CMD_CS 0x26
#define RDRM_CMD_INFO 0x27
#define RDRM_CMD_GEM_SET_TILING 0x28
#define RDRM_CMD_GEM_GET_TILING 0x29
#define RDRM_CMD_GEM_BUSY 0x2a
#define RDRM_CMD_GEM_VA 0x2b
#define RDRM_CMD_GEM_OP 0x2c
#define RDRM_CMD_GEM_USERPTR 0x2d
/* Core DRM and this transport. */
#define RDRM_CMD_VERSION 0x100   /* drmGetVersion */
#define RDRM_CMD_GEM_CLOSE 0x101 /* DRM_IOCTL_GEM_CLOSE */
#define RDRM_CMD_GEM_MUNMAP 0x102 /* munmap of a GEM_MMAP address */
#define RDRM_CMD_STATS 0x103
#define RDRM_CMD_PRESENT 0x104 /* from the display driver only */

typedef struct
{
    unsigned int Protocol; /* RDRM_PROTOCOL */
    unsigned int Command;
    unsigned int Size;     /* payload bytes after this header */
    int Result;            /* reply: 0 or -errno */
} RDRM_HEADER;

typedef struct
{
    unsigned int Major, Minor, Patch, Reserved;
    char Name[16];
} RDRM_VERSION;

/* drm_radeon_info: Value is the input value (RING_WORKING, WANT_*) and
 * the result. Size is 4 or 8, the bytes Linux would store. */
typedef struct
{
    unsigned int Request, Size;
    unsigned long long Value;
} RDRM_INFO;

typedef struct
{
    unsigned long long GartSize, VramSize, VramVisible;
} RDRM_GEM_INFO;

typedef struct
{
    unsigned long long Size, Alignment;
    unsigned int Handle, InitialDomain, Flags, Reserved;
} RDRM_GEM_CREATE;

typedef struct
{
    unsigned int Handle, Reserved;
    unsigned long long Offset, Size, Address;
} RDRM_GEM_MMAP;

typedef struct
{
    unsigned int Handle, Reserved;
    unsigned long long Address;
} RDRM_GEM_MUNMAP;

/* GEM_CLOSE, GEM_WAIT_IDLE, GEM_BUSY (Value = domain), GEM_SET_DOMAIN
 * (Value = read domains, Extra = write domain) and GEM_SET/GET_TILING
 * (Value = tiling flags, Extra = pitch). */
typedef struct
{
    unsigned int Handle, Value, Extra, Reserved;
} RDRM_GEM_ARGS;

typedef struct
{
    unsigned int Handle, Op;
    unsigned long long Value;
} RDRM_GEM_OP;

/* CS: Chunks chunk headers, then each chunk's dwords in the same order.
 * The reply payload is the fence sequence number of the submission. */
typedef struct
{
    unsigned int Id, Dwords;
} RDRM_CS_CHUNK;

typedef struct
{
    unsigned int Chunks, Reserved;
    /* RDRM_CS_CHUNK Chunk[Chunks]; unsigned int Data[]; */
} RDRM_CS;

typedef struct
{
    unsigned long long Sequence;
} RDRM_CS_REPLY;

/* Read by wglgears -aruba and the KD extension: what the GPU did. */
typedef struct
{
    unsigned int Ready;       /* GFX ring accepts work */
    unsigned int Lost;        /* a submission timed out; the CP is halted */
    unsigned int Submitted;   /* command streams the checker accepted */
    unsigned int Rejected;    /* command streams the checker refused */
    unsigned int Emitted;     /* last fence sequence written to the ring */
    unsigned int Signaled;    /* last fence sequence the GPU wrote back */
    unsigned int Buffers;     /* live buffer objects */
    unsigned int Owners;      /* processes holding buffers */
    unsigned long long VramUsed, VramSize;
    unsigned int LastError;   /* -errno of the last refused request */
    unsigned int LastCommand;
    unsigned long long Dwords; /* IB dwords submitted */
    unsigned int Presents;    /* PRESENT requests copied to the screen */
    unsigned int PresentRects;
    unsigned long long GttUsed, GttSize; /* GART; GttSize 0 without one */
} RDRM_STATS;

/* PRESENT: copy screen rectangles from a linear 32-bit buffer of the
 * caller to the visible primary. Pixel (0, 0) of the buffer lands on
 * screen pixel (X, Y). The rectangles, in screen pixels, lie inside both
 * the buffer and the screen. The copy is finished when the reply comes.
 * The display driver sends it, clipped to the window; it refuses the
 * command from ExtEscape(RDRM_ESCAPE). */
#define RDRM_MAX_PRESENT_RECTS 64u
typedef struct
{
    int Left, Top, Right, Bottom;
} RDRM_RECT;

typedef struct
{
    unsigned int Handle, Pitch;  /* Pitch in bytes */
    unsigned int Width, Height;  /* in pixels */
    int X, Y;
    unsigned int Count, Reserved;
    /* RDRM_RECT Rects[Count]; */
} RDRM_PRESENT;

/* The ICD's request to the display driver: ExtEscape(RDRM_PRESENT_ESCAPE)
 * on a DC of Window, after ExtEscape(WNDOBJ_SETUP) with the same window.
 * The buffer's pixel (0, 0) is the top left of the client area. The
 * reply is one int: 1 if presented, 0 if the ICD must draw it itself,
 * RDRM_PRESENT_SETUP if the display driver does not track the window (the
 * display mode changed since WNDOBJ_SETUP, or it never was): the ICD sets
 * it up again and asks again. */
#define RDRM_PRESENT_ESCAPE 0x52505244u /* 'DRPR' */
#define RDRM_PRESENT_SETUP 2
typedef struct
{
    unsigned long long Window;   /* HWND */
    unsigned int Handle, Pitch, Width, Height;
} RDRM_PRESENT_WINDOW;

/* Size limits: Mesa's IB is 16K dwords; a stream may use 4096 relocations. */
#define RDRM_MAX_IB_DWORDS 16384u
#define RDRM_MAX_RELOCS 4096u
#define RDRM_MAX_CHUNKS 8u
#define RDRM_MAX_REQUEST (sizeof(RDRM_HEADER) + sizeof(RDRM_CS) + \
                          RDRM_MAX_CHUNKS * sizeof(RDRM_CS_CHUNK) + \
                          4u * (RDRM_MAX_IB_DWORDS + 4u * RDRM_MAX_RELOCS + 16u))
