/* SPDX-License-Identifier: MIT
 * idrm: libdrm and the i915 ioctls for Mesa's iris driver on ReactOS. Every
 * call becomes one request (idrm_proto.h) through ExtEscape(IDRM_ESCAPE) to the
 * display driver, which passes it to intelfb.sys in this thread. The Linux
 * structures carry user pointers; the requests carry the data.
 *
 * Nothing waits in the kernel. A wait that is not over and a full ring come
 * back with EBUSY, and idrm asks again until the caller's timeout.
 *
 * IDRM_MODEL=<dll> sends the requests to that DLL's IdrmModelRequest instead,
 * which is how Mesa is tested under Wine.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "xf86drm.h"
#include "sys/mman.h"
#include "sys/ioctl.h"
#include "idrm.h"
#include "drm-uapi/i915_drm.h"
#include "idrm_proto.h"

#undef ioctl
#undef mmap
#undef munmap

typedef unsigned int (*IDRM_MODEL_REQUEST)(void *Buffer, unsigned int InBytes,
                                           unsigned int Capacity);

#define IDRM_EXEC_MS 10000u

static INIT_ONCE Once = INIT_ONCE_STATIC_INIT;
static HDC Display;
static IDRM_MODEL_REQUEST Model;

static BOOL CALLBACK
IdrmInit(PINIT_ONCE InitOnce, PVOID Parameter, PVOID *Context)
{
    const char *Name = getenv("IDRM_MODEL");
    (void)InitOnce;
    (void)Parameter;
    (void)Context;
    if (Name && *Name)
    {
        HMODULE Dll = LoadLibraryA(Name);
        if (Dll)
            Model = (IDRM_MODEL_REQUEST)(void *)GetProcAddress(Dll, "IdrmModelRequest");
    }
    else
        Display = CreateDCA("DISPLAY", NULL, NULL, NULL);
    return TRUE;
}

/* Linux errno, as the kernel driver returns it, in this C library's numbering. */
static int
IdrmErrno(int Linux)
{
    switch (Linux)
    {
    case IDRM_ENOENT: return ENOENT;
    case IDRM_EIO: return EIO;
    case IDRM_ENOMEM: return ENOMEM;
    case IDRM_EFAULT: return EFAULT;
    case IDRM_EBUSY: return EBUSY;
    case IDRM_ENODEV: return ENODEV;
    case IDRM_ENOSPC: return ENOSPC;
    case IDRM_ENOSYS: return ENOSYS;
    default: return EINVAL;
    }
}

/* One request in Buffer, an IDRM_HEADER with room for Capacity bytes in all.
 * The header's payload size is Size on input. Returns 0 or a negative Linux
 * errno; -ENODEV if nobody answers. */
static int
IdrmSend(void *Buffer, uint32_t Command, uint32_t Size, uint32_t Capacity)
{
    IDRM_HEADER *H = Buffer;
    uint32_t Out = 0;

    InitOnceExecuteOnce(&Once, IdrmInit, NULL, NULL);
    H->Protocol = IDRM_PROTOCOL;
    H->Command = Command;
    H->Size = Size;
    H->Result = 0;
    if (Model)
        Out = Model(Buffer, sizeof(*H) + Size, Capacity);
    else if (Display)
    {
        int r = ExtEscape(Display, IDRM_ESCAPE, (int)(sizeof(*H) + Size), Buffer,
                          (int)Capacity, Buffer);
        Out = r > 0 ? (uint32_t)r : 0;
    }
    if (Out < sizeof(*H) || H->Size > Out - sizeof(*H))
        return -IDRM_ENODEV;
    return H->Result < 0 ? H->Result : 0;
}

/* A request whose reply is as large as itself. */
static int
IdrmRequest(uint32_t Command, void *Payload, uint32_t Size)
{
    union
    {
        IDRM_HEADER Header;
        unsigned char Bytes[sizeof(IDRM_HEADER) + 256];
    } B;
    int r;

    if (Size > sizeof(B.Bytes) - sizeof(B.Header))
        return -IDRM_EINVAL;
    memcpy(&B.Header + 1, Payload, Size);
    r = IdrmSend(&B, Command, Size, sizeof(B.Header) + Size);
    if (!r && B.Header.Size != Size)
        r = -IDRM_ENODEV;
    if (!r)
        memcpy(Payload, &B.Header + 1, Size);
    return r;
}

static int
IdrmArgs(uint32_t Command, uint32_t Handle, uint32_t *Value0, uint32_t *Value1, uint32_t *Value2)
{
    IDRM_ARGS A = {Handle, {Value0 ? *Value0 : 0, Value1 ? *Value1 : 0, Value2 ? *Value2 : 0}};
    int r = IdrmRequest(Command, &A, sizeof(A));

    if (!r && Value0)
        *Value0 = A.Value[0];
    if (!r && Value1)
        *Value1 = A.Value[1];
    if (!r && Value2)
        *Value2 = A.Value[2];
    return r;
}

/* Mesa's os_time_get_nano(), which the absolute timeouts are made of. */
static int64_t
IdrmNow(void)
{
    static LARGE_INTEGER Frequency;
    LARGE_INTEGER Counter;

    if (!Frequency.QuadPart)
        QueryPerformanceFrequency(&Frequency);
    QueryPerformanceCounter(&Counter);
    return Counter.QuadPart / Frequency.QuadPart * 1000000000ll +
           Counter.QuadPart % Frequency.QuadPart * 1000000000ll / Frequency.QuadPart;
}

/* Between two questions: spin first, as most waits are short. */
static void
IdrmPause(uint32_t *Rounds)
{
    if (++*Rounds < 64)
        YieldProcessor();
    else if (*Rounds < 256)
        SwitchToThread();
    else
        Sleep(1);
}

static int
IdrmWaitBuffer(struct drm_i915_gem_wait *W)
{
    int64_t Start = IdrmNow(), Left;
    uint32_t Rounds = 0;

    for (;;)
    {
        int r = IdrmArgs(IDRM_CMD_GEM_BUSY, W->bo_handle, NULL, NULL, NULL);

        Left = W->timeout_ns < 0 ? -1 : W->timeout_ns - (IdrmNow() - Start);
        if (r != -IDRM_EBUSY)
        {
            if (!r && W->timeout_ns >= 0)
                W->timeout_ns = Left > 0 ? Left : 0;
            return r;
        }
        if (W->timeout_ns >= 0 && Left <= 0)
        {
            W->timeout_ns = 0;
            errno = ETIME;
            return -1000; /* errno is set */
        }
        IdrmPause(&Rounds);
    }
}

static int
IdrmSyncobjs(uint32_t Command, uint64_t Handles, uint32_t Count, uint32_t Flags, uint32_t *First,
             int64_t Timeout)
{
    struct
    {
        IDRM_HEADER Header;
        IDRM_SYNCOBJ S;
        uint32_t Handle[IDRM_MAX_SYNCOBJS];
    } B;
    uint32_t Size = sizeof(B.S) + Count * 4, Rounds = 0;

    if (!Count || Count > IDRM_MAX_SYNCOBJS)
        return -IDRM_EINVAL;
    for (;;)
    {
        int r;

        memset(&B.S, 0, sizeof(B.S));
        B.S.Flags = Flags;
        B.S.Count = Count;
        memcpy(B.Handle, (const void *)(uintptr_t)Handles, Count * 4);
        r = IdrmSend(&B, Command, Size, sizeof(B.Header) + Size);
        if (!r && First)
            *First = B.S.First;
        if (r != -IDRM_EBUSY)
            return r;
        if (Timeout <= 0 || (Timeout != INT64_MAX && IdrmNow() >= Timeout))
        {
            errno = ETIME;
            return -1000;
        }
        IdrmPause(&Rounds);
    }
}

static int
IdrmExecbuffer(const struct drm_i915_gem_execbuffer2 *E)
{
    const struct drm_i915_gem_exec_object2 *Object = (const void *)(uintptr_t)E->buffers_ptr;
    const struct drm_i915_gem_exec_fence *Fence = (const void *)(uintptr_t)E->cliprects_ptr;
    uint32_t Fences = (E->flags & I915_EXEC_FENCE_ARRAY) ? E->num_cliprects : 0;
    uint32_t i, Size, Rounds = 0;
    IDRM_EXEC_BUFFER *B;
    IDRM_EXEC_FENCE *F;
    IDRM_EXECBUFFER *X;
    IDRM_HEADER *H;
    int64_t Start = IdrmNow();
    int r;

    if (!E->buffer_count || E->buffer_count > IDRM_MAX_BUFFERS || Fences > IDRM_MAX_FENCES ||
        !(E->flags & I915_EXEC_BATCH_FIRST))
        return -IDRM_EINVAL;
    Size = sizeof(*X) + E->buffer_count * sizeof(*B) + Fences * sizeof(*F);
    H = malloc(sizeof(*H) + Size);
    if (!H)
        return -IDRM_ENOMEM;
    X = (IDRM_EXECBUFFER *)(H + 1);
    B = (IDRM_EXEC_BUFFER *)(X + 1);
    F = (IDRM_EXEC_FENCE *)(B + E->buffer_count);
    do
    {
        memset(X, 0, sizeof(*X));
        X->Flags = E->flags;
        X->Context = (uint32_t)E->rsvd1;
        X->Buffers = E->buffer_count;
        X->Fences = Fences;
        X->BatchStart = E->batch_start_offset;
        X->BatchLength = E->batch_len;
        for (i = 0; i < E->buffer_count; ++i)
        {
            /* iris places every buffer itself */
            if (Object[i].relocation_count || !(Object[i].flags & EXEC_OBJECT_PINNED))
            {
                free(H);
                return -IDRM_EINVAL;
            }
            B[i].Handle = Object[i].handle;
            B[i].Flags = (uint32_t)Object[i].flags;
            B[i].Offset = Object[i].offset;
        }
        for (i = 0; i < Fences; ++i)
        {
            F[i].Handle = Fence[i].handle;
            F[i].Flags = Fence[i].flags;
        }
        r = IdrmSend(H, IDRM_CMD_EXECBUFFER, Size, sizeof(*H) + Size);
        /* A full ring: nothing was queued, ask again. */
        if (r == -IDRM_EBUSY)
            IdrmPause(&Rounds);
    } while (r == -IDRM_EBUSY && IdrmNow() - Start < IDRM_EXEC_MS * 1000000ll);
    free(H);
    return r;
}

static int
IdrmQuery(struct drm_i915_query *Q)
{
    struct drm_i915_query_item *Item = (void *)(uintptr_t)Q->items_ptr;
    struct
    {
        IDRM_HEADER Header;
        IDRM_QUERY Q;
        unsigned char Data[IDRM_MAX_QUERY];
    } *B;
    uint32_t i;

    if (Q->flags)
        return -IDRM_EINVAL;
    B = malloc(sizeof(*B));
    if (!B)
        return -IDRM_ENOMEM;
    for (i = 0; i < Q->num_items; ++i)
    {
        int r;

        memset(B, 0, sizeof(*B));
        B->Q.Id = Item[i].query_id;
        B->Q.Flags = Item[i].flags;
        B->Q.Length = Item[i].length;
        if (Item[i].length < 0 || Item[i].length > (int)IDRM_MAX_QUERY)
        {
            Item[i].length = -EINVAL;
            continue;
        }
        /* Some queries read their buffer */
        memcpy(B->Data, (const void *)(uintptr_t)Item[i].data_ptr, Item[i].length);
        r = IdrmSend(B, IDRM_CMD_QUERY, sizeof(B->Q) + Item[i].length, sizeof(*B));
        if (r)
        {
            Item[i].length = -IdrmErrno(-r);
            continue;
        }
        if (Item[i].length > 0 && B->Q.Length > 0)
            memcpy((void *)(uintptr_t)Item[i].data_ptr, B->Data, min(Item[i].length, B->Q.Length));
        Item[i].length = B->Q.Length;
    }
    free(B);
    return 0;
}

/* The flags and extensions that iris uses. */
static int
IdrmContextCreate(uint32_t Flags, uint64_t Extensions, uint32_t *Context)
{
    IDRM_CONTEXT_CREATE C = {0};
    IDRM_CONTEXT_PARAM Later[8];
    uint32_t i, Laters = 0;
    int r;

    if (Flags & ~I915_CONTEXT_CREATE_FLAGS_USE_EXTENSIONS)
        return -IDRM_EINVAL;
    while ((Flags & I915_CONTEXT_CREATE_FLAGS_USE_EXTENSIONS) && Extensions)
    {
        const struct drm_i915_gem_context_create_ext_setparam *P = (const void *)(uintptr_t)Extensions;

        if (P->base.name != I915_CONTEXT_CREATE_EXT_SETPARAM)
            return -IDRM_EINVAL;
        if (P->param.param == I915_CONTEXT_PARAM_ENGINES)
        {
            const struct i915_context_param_engines *E = (const void *)(uintptr_t)P->param.value;
            uint32_t Count = P->param.size < sizeof(*E) ? 0 :
                             (P->param.size - sizeof(*E)) / sizeof(E->engines[0]);

            if (!Count || Count > IDRM_MAX_ENGINES || E->extensions)
                return -IDRM_EINVAL;
            C.Engines = Count;
            for (i = 0; i < Count; ++i)
            {
                C.Engine[i].Class = E->engines[i].engine_class;
                C.Engine[i].Instance = E->engines[i].engine_instance;
            }
        }
        else if (Laters < 8)
        {
            Later[Laters].Param = P->param.param;
            Later[Laters++].Value = P->param.value;
        }
        else
            return -IDRM_EINVAL;
        Extensions = P->base.next_extension;
    }
    r = IdrmRequest(IDRM_CMD_CONTEXT_CREATE, &C, sizeof(C));
    for (i = 0; !r && i < Laters; ++i)
    {
        Later[i].Context = C.Context;
        Later[i].Reserved = 0;
        r = IdrmRequest(IDRM_CMD_CONTEXT_SETPARAM, &Later[i], sizeof(Later[i]));
        if (r)
            IdrmArgs(IDRM_CMD_CONTEXT_DESTROY, C.Context, NULL, NULL, NULL);
    }
    if (!r)
        *Context = C.Context;
    return r;
}

static int
IdrmDispatch(unsigned long Request, void *Arg)
{
    int r;

    switch (Request)
    {
    case DRM_IOCTL_I915_GETPARAM:
    {
        struct drm_i915_getparam *P = Arg;
        IDRM_GETPARAM R = {(uint32_t)P->param, 0};

        r = IdrmRequest(IDRM_CMD_GETPARAM, &R, sizeof(R));
        if (!r)
            *P->value = R.Value;
        return r;
    }
    case DRM_IOCTL_I915_QUERY:
        return IdrmQuery(Arg);
    case DRM_IOCTL_I915_REG_READ:
    {
        struct drm_i915_reg_read *P = Arg;
        IDRM_REG_READ R = {P->offset, 0};

        r = IdrmRequest(IDRM_CMD_REG_READ, &R, sizeof(R));
        P->val = R.Value;
        return r;
    }
    case DRM_IOCTL_I915_GEM_GET_APERTURE:
    {
        struct drm_i915_gem_get_aperture *P = Arg;
        IDRM_STATS S = {0};

        r = IdrmRequest(IDRM_CMD_STATS, &S, sizeof(S));
        P->aper_size = P->aper_available_size = S.ApertureSize;
        return r;
    }
    case DRM_IOCTL_I915_GEM_CREATE:
    {
        struct drm_i915_gem_create *P = Arg;
        IDRM_GEM_CREATE R = {P->size, 0, 0};

        r = IdrmRequest(IDRM_CMD_GEM_CREATE, &R, sizeof(R));
        P->size = R.Size;
        P->handle = R.Handle;
        return r;
    }
    case DRM_IOCTL_I915_GEM_CREATE_EXT:
    {
        /* System memory is the only region of an integrated GPU. */
        struct drm_i915_gem_create_ext *P = Arg;
        const struct i915_user_extension *Ext = (const void *)(uintptr_t)P->extensions;
        IDRM_GEM_CREATE R = {P->size, 0, 0};

        for (; Ext; Ext = (const void *)(uintptr_t)Ext->next_extension)
            if (Ext->name != I915_GEM_CREATE_EXT_MEMORY_REGIONS)
                return -IDRM_EINVAL;
        r = IdrmRequest(IDRM_CMD_GEM_CREATE, &R, sizeof(R));
        P->size = R.Size;
        P->handle = R.Handle;
        return r;
    }
    case DRM_IOCTL_GEM_CLOSE:
        return IdrmArgs(IDRM_CMD_GEM_CLOSE, ((struct drm_gem_close *)Arg)->handle, NULL, NULL, NULL);
    case DRM_IOCTL_I915_GEM_USERPTR:
    {
        struct drm_i915_gem_userptr *P = Arg;
        IDRM_GEM_USERPTR R = {P->user_ptr, P->user_size, P->flags, 0};

        r = IdrmRequest(IDRM_CMD_GEM_USERPTR, &R, sizeof(R));
        P->handle = R.Handle;
        return r;
    }
    case DRM_IOCTL_I915_GEM_MMAP_OFFSET:
    {
        /* The offset of mmap() below: the handle and the caching mode. */
        struct drm_i915_gem_mmap_offset *P = Arg;

        if (P->extensions || (P->flags != I915_MMAP_OFFSET_WC && P->flags != I915_MMAP_OFFSET_WB))
            return -IDRM_EINVAL;
        P->offset = ((uint64_t)P->handle << 16) |
                    ((P->flags == I915_MMAP_OFFSET_WB ? IDRM_MMAP_WB : IDRM_MMAP_WC) << 12);
        return 0;
    }
    case DRM_IOCTL_I915_GEM_SET_DOMAIN:
    {
        struct drm_i915_gem_set_domain *P = Arg;
        return IdrmArgs(IDRM_CMD_GEM_SET_DOMAIN, P->handle, &P->read_domains, &P->write_domain, NULL);
    }
    case DRM_IOCTL_I915_GEM_SET_CACHING:
    {
        struct drm_i915_gem_caching *P = Arg;
        return IdrmArgs(IDRM_CMD_GEM_SET_CACHING, P->handle, &P->caching, NULL, NULL);
    }
    case DRM_IOCTL_I915_GEM_SET_TILING:
    {
        struct drm_i915_gem_set_tiling *P = Arg;
        return IdrmArgs(IDRM_CMD_GEM_SET_TILING, P->handle, &P->tiling_mode, &P->stride,
                        &P->swizzle_mode);
    }
    case DRM_IOCTL_I915_GEM_GET_TILING:
    {
        struct drm_i915_gem_get_tiling *P = Arg;
        r = IdrmArgs(IDRM_CMD_GEM_GET_TILING, P->handle, &P->tiling_mode, NULL, &P->swizzle_mode);
        P->phys_swizzle_mode = P->swizzle_mode;
        return r;
    }
    case DRM_IOCTL_I915_GEM_MADVISE:
    {
        struct drm_i915_gem_madvise *P = Arg;
        return IdrmArgs(IDRM_CMD_GEM_MADVISE, P->handle, &P->madv, &P->retained, NULL);
    }
    case DRM_IOCTL_I915_GEM_BUSY:
    {
        struct drm_i915_gem_busy *P = Arg;
        r = IdrmArgs(IDRM_CMD_GEM_BUSY, P->handle, NULL, NULL, NULL);
        P->busy = r == -IDRM_EBUSY;
        return P->busy ? 0 : r;
    }
    case DRM_IOCTL_I915_GEM_WAIT:
        return IdrmWaitBuffer(Arg);
    case DRM_IOCTL_I915_GEM_CONTEXT_CREATE:
        return IdrmContextCreate(0, 0, &((struct drm_i915_gem_context_create *)Arg)->ctx_id);
    case DRM_IOCTL_I915_GEM_CONTEXT_CREATE_EXT:
    {
        struct drm_i915_gem_context_create_ext *P = Arg;
        return IdrmContextCreate(P->flags, P->extensions, &P->ctx_id);
    }
    case DRM_IOCTL_I915_GEM_CONTEXT_DESTROY:
        return IdrmArgs(IDRM_CMD_CONTEXT_DESTROY,
                        ((struct drm_i915_gem_context_destroy *)Arg)->ctx_id, NULL, NULL, NULL);
    case DRM_IOCTL_I915_GEM_CONTEXT_GETPARAM:
    case DRM_IOCTL_I915_GEM_CONTEXT_SETPARAM:
    {
        struct drm_i915_gem_context_param *P = Arg;
        IDRM_CONTEXT_PARAM R = {P->ctx_id, 0, P->param, P->value};

        if (P->size)
            return -IDRM_EINVAL;
        r = IdrmRequest(Request == DRM_IOCTL_I915_GEM_CONTEXT_GETPARAM ?
                        IDRM_CMD_CONTEXT_GETPARAM : IDRM_CMD_CONTEXT_SETPARAM, &R, sizeof(R));
        P->value = R.Value;
        return r;
    }
    case DRM_IOCTL_I915_GET_RESET_STATS:
    {
        struct drm_i915_reset_stats *P = Arg;
        IDRM_RESET_STATS R = {P->ctx_id, 0, 0, 0};

        r = IdrmRequest(IDRM_CMD_CONTEXT_RESET_STATS, &R, sizeof(R));
        P->reset_count = R.ResetCount;
        P->batch_active = R.Active;
        P->batch_pending = R.Pending;
        return r;
    }
    case DRM_IOCTL_I915_GEM_EXECBUFFER2:
        return IdrmExecbuffer(Arg);
    case DRM_IOCTL_SYNCOBJ_CREATE:
    {
        struct drm_syncobj_create *P = Arg;
        IDRM_ARGS A = {0, {P->flags, 0, 0}};

        r = IdrmRequest(IDRM_CMD_SYNCOBJ_CREATE, &A, sizeof(A));
        P->handle = A.Handle;
        return r;
    }
    case DRM_IOCTL_SYNCOBJ_DESTROY:
        return IdrmArgs(IDRM_CMD_SYNCOBJ_DESTROY, ((struct drm_syncobj_destroy *)Arg)->handle,
                        NULL, NULL, NULL);
    case DRM_IOCTL_SYNCOBJ_SIGNAL:
    {
        struct drm_syncobj_array *P = Arg;
        return IdrmSyncobjs(IDRM_CMD_SYNCOBJ_SIGNAL, P->handles, P->count_handles, 0, NULL, 0);
    }
    case DRM_IOCTL_SYNCOBJ_WAIT:
    {
        struct drm_syncobj_wait *P = Arg;
        return IdrmSyncobjs(IDRM_CMD_SYNCOBJ_WAIT, P->handles, P->count_handles, P->flags,
                            &P->first_signaled, P->timeout_nsec);
    }
    case DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT:
    {
        /* Without points, for WAIT_AVAILABLE. */
        struct drm_syncobj_timeline_wait *P = Arg;
        return P->points ? -IDRM_EINVAL :
               IdrmSyncobjs(IDRM_CMD_SYNCOBJ_WAIT, P->handles, P->count_handles, P->flags,
                            &P->first_signaled, P->timeout_nsec);
    }
    default:
        /* Sharing between processes, protected content, performance counters. */
        return -IDRM_EINVAL;
    }
}

int
idrm_ioctl(int fd, unsigned long request, void *arg)
{
    int r;

    if (fd < 0 || !arg)
    {
        errno = EINVAL;
        return -1;
    }
    r = IdrmDispatch(request, arg);
    if (!r)
        return 0;
    if (r != -1000)
        errno = IdrmErrno(-r);
    return -1;
}

int
drmIoctl(int fd, unsigned long request, void *arg)
{
    return idrm_ioctl(fd, request, arg);
}

drmVersionPtr
drmGetVersion(int fd)
{
    static char Name[] = "i915", Empty[] = "";
    drmVersionPtr Version;

    if (fd < 0)
        return NULL;
    Version = calloc(1, sizeof(*Version));
    if (!Version)
        return NULL;
    Version->version_major = 1;
    Version->version_minor = 6;
    Version->name = Name;
    Version->name_len = 4;
    Version->date = Version->desc = Empty;
    return Version;
}

void
drmFreeVersion(drmVersionPtr version)
{
    free(version);
}

/* The PCI identity Mesa reports; the bus address is not known here. */
int
drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device)
{
    IDRM_STATS S = {0};
    struct
    {
        drmDevice Device;
        drmPciBusInfo Bus;
        drmPciDeviceInfo Pci;
    } *D;

    (void)flags;
    if (fd < 0 || !device || IdrmRequest(IDRM_CMD_STATS, &S, sizeof(S)))
        return -EINVAL;
    D = calloc(1, sizeof(*D));
    if (!D)
        return -ENOMEM;
    D->Device.bustype = DRM_BUS_PCI;
    D->Device.businfo.pci = &D->Bus;
    D->Device.deviceinfo.pci = &D->Pci;
    D->Bus.dev = 2;
    D->Pci.vendor_id = 0x8086;
    D->Pci.device_id = (uint16_t)S.DeviceId;
    D->Pci.revision_id = (uint8_t)S.Revision;
    *device = &D->Device;
    return 0;
}

void
drmFreeDevice(drmDevicePtr *device)
{
    if (device)
    {
        free(*device);
        *device = NULL;
    }
}

int
drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{
    (void)fd;
    (void)handle;
    (void)flags;
    (void)prime_fd;
    return -ENOSYS;
}

int
drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle)
{
    (void)fd;
    (void)prime_fd;
    (void)handle;
    return -ENOSYS;
}

/* offset is the one of DRM_IOCTL_I915_GEM_MMAP_OFFSET above. */
void *
idrm_mmap(void *addr, size_t length, int prot, int flags, int fd, long long offset)
{
    IDRM_GEM_MMAP R = {(uint32_t)(offset >> 16), (uint32_t)(offset >> 12) & 15, length, 0};
    int r;

    (void)addr;
    (void)prot;
    (void)flags;
    if (fd < 0 || !length || offset <= 0)
    {
        errno = EINVAL;
        return MAP_FAILED;
    }
    r = IdrmRequest(IDRM_CMD_GEM_MMAP, &R, sizeof(R));
    if (r || !R.Address)
    {
        errno = r ? IdrmErrno(-r) : ENOMEM;
        return MAP_FAILED;
    }
    return (void *)(uintptr_t)R.Address;
}

int
idrm_munmap(void *addr, size_t length)
{
    IDRM_GEM_MMAP R = {0, 0, length, (uintptr_t)addr};
    int r = IdrmRequest(IDRM_CMD_GEM_MUNMAP, &R, sizeof(R));

    if (!r)
        return 0;
    errno = IdrmErrno(-r);
    return -1;
}

int
idrm_open(void)
{
    IDRM_STATS S = {0};

    if (IdrmRequest(IDRM_CMD_STATS, &S, sizeof(S)) || !S.Ready || S.Lost)
        return -1;
    /* Any descriptor will do: iris dups it. */
    return _open("NUL", _O_RDWR);
}
