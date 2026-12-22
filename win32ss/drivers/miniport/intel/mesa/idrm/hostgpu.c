/* SPDX-License-Identifier: MIT
 * hostgpu.dll: runs idrm's requests on the Intel GPU of the Linux host, to test
 * Mesa's Windows build under Wine on real hardware (IDRM_MODEL=hostgpu.dll).
 * It makes Linux system calls from Windows code, so it is for x86-64 Wine only.
 * HOSTGPU_NODE names the render node, HOSTGPU_LOG=1 lists what was refused.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "drm-uapi/i915_drm.h"
#include "../../drm/idrm_proto.h"

static long
Syscall(long Number, long long A, long long B, long long C, long long D, long long E, long long F)
{
    register long long R10 __asm__("r10") = D;
    register long long R8 __asm__("r8") = E;
    register long long R9 __asm__("r9") = F;
    long long Result;

    __asm__ volatile("syscall" : "=a"(Result)
                     : "a"((long long)Number), "D"(A), "S"(B), "d"(C), "r"(R10), "r"(R8), "r"(R9)
                     : "rcx", "r11", "memory");
    return (long)Result;
}

#define LINUX_MMAP 9
#define LINUX_MUNMAP 11
#define LINUX_IOCTL 16
#define LINUX_OPENAT 257

static int Node = -1;
static int Log;
static IDRM_STATS Stats;

/* sys/ioccom.h numbers read and write the other way around than Linux. */
static int
Ioctl(unsigned long Request, void *Arg)
{
    unsigned long Direction = Request & 0xC0000000ul;
    long r;

    if (Direction == 0x40000000ul || Direction == 0x80000000ul)
        Request ^= 0xC0000000ul;
    else if (Request & 0x20000000ul && !Direction)
        Request &= ~0x20000000ul;
    do
        r = Syscall(LINUX_IOCTL, Node, Request, (long long)(uintptr_t)Arg, 0, 0, 0);
    while (r == -4 /* EINTR */ || r == -11 /* EAGAIN */);
    return (int)r;
}

static int
GetParam(int Param, int *Value)
{
    struct drm_i915_getparam P = {.param = Param, .value = Value};
    return Ioctl(DRM_IOCTL_I915_GETPARAM, &P);
}

static BOOL CALLBACK
Init(PINIT_ONCE Once, PVOID Parameter, PVOID *Context)
{
    const char *Path = getenv("HOSTGPU_NODE");
    struct drm_i915_gem_get_aperture Aperture = {0};
    struct drm_i915_gem_context_param Gtt = {.param = I915_CONTEXT_PARAM_GTT_SIZE};
    int Value = 0;

    (void)Once;
    (void)Parameter;
    (void)Context;
    Log = getenv("HOSTGPU_LOG") != NULL;
    Node = (int)Syscall(LINUX_OPENAT, -100, (long long)(uintptr_t)(Path ? Path : "/dev/dri/renderD128"),
                        02 | 02000000 /* O_RDWR | O_CLOEXEC */, 0, 0, 0);
    if (Node < 0 || GetParam(I915_PARAM_CHIPSET_ID, &Value))
    {
        fprintf(stderr, "hostgpu: no i915 render node (%d)\n", Node);
        return TRUE;
    }
    Stats.DeviceId = Value;
    if (!GetParam(I915_PARAM_REVISION, &Value))
        Stats.Revision = Value;
    if (!Ioctl(DRM_IOCTL_I915_GEM_GET_APERTURE, &Aperture))
        Stats.ApertureSize = Aperture.aper_size;
    if (!Ioctl(DRM_IOCTL_I915_GEM_CONTEXT_GETPARAM, &Gtt))
        Stats.GttSize = Gtt.value;
    Stats.Ready = 1;
    return TRUE;
}

static int
Execbuffer(IDRM_EXECBUFFER *X)
{
    IDRM_EXEC_BUFFER *B = (IDRM_EXEC_BUFFER *)(X + 1);
    IDRM_EXEC_FENCE *F = (IDRM_EXEC_FENCE *)(B + X->Buffers);
    struct drm_i915_gem_exec_object2 *Object = calloc(X->Buffers, sizeof(*Object));
    struct drm_i915_gem_exec_fence *Fence = calloc(X->Fences + 1, sizeof(*Fence));
    struct drm_i915_gem_execbuffer2 E = {
        .buffers_ptr = (uintptr_t)Object,
        .buffer_count = X->Buffers,
        .batch_start_offset = X->BatchStart,
        .batch_len = X->BatchLength,
        .cliprects_ptr = X->Fences ? (uintptr_t)Fence : 0,
        .num_cliprects = X->Fences,
        .flags = X->Flags,
        .rsvd1 = X->Context,
    };
    unsigned int i;
    int r;

    for (i = 0; i < X->Buffers; ++i)
    {
        Object[i].handle = B[i].Handle;
        Object[i].flags = B[i].Flags;
        Object[i].offset = B[i].Offset;
    }
    for (i = 0; i < X->Fences; ++i)
    {
        Fence[i].handle = F[i].Handle;
        Fence[i].flags = F[i].Flags;
    }
    r = Ioctl(DRM_IOCTL_I915_GEM_EXECBUFFER2, &E);
    free(Object);
    free(Fence);
    return r;
}

static int
Request(IDRM_HEADER *H, unsigned int Capacity)
{
    void *P = H + 1;
    IDRM_ARGS *A = P;
    int r;

    switch (H->Command)
    {
    case IDRM_CMD_STATS:
        memcpy(P, &Stats, sizeof(Stats));
        return 0;
    case IDRM_CMD_GETPARAM:
        return GetParam(((IDRM_GETPARAM *)P)->Param, &((IDRM_GETPARAM *)P)->Value);
    case IDRM_CMD_QUERY:
    {
        IDRM_QUERY *Q = P;
        struct drm_i915_query_item Item = {.query_id = Q->Id, .length = Q->Length,
                                           .flags = Q->Flags,
                                           .data_ptr = Q->Length ? (uintptr_t)(Q + 1) : 0};
        struct drm_i915_query All = {.num_items = 1, .items_ptr = (uintptr_t)&Item};

        r = Ioctl(DRM_IOCTL_I915_QUERY, &All);
        if (r || Item.length < 0)
            return r ? r : Item.length;
        if (Q->Length && sizeof(*H) + sizeof(*Q) + Item.length <= Capacity)
            H->Size = sizeof(*Q) + Item.length;
        Q->Length = Item.length;
        return 0;
    }
    case IDRM_CMD_REG_READ:
        return Ioctl(DRM_IOCTL_I915_REG_READ, P);
    case IDRM_CMD_GEM_CREATE:
        ++Stats.Buffers;
        return Ioctl(DRM_IOCTL_I915_GEM_CREATE, P);
    case IDRM_CMD_GEM_CLOSE:
    {
        struct drm_gem_close C = {.handle = A->Handle};
        --Stats.Buffers;
        return Ioctl(DRM_IOCTL_GEM_CLOSE, &C);
    }
    case IDRM_CMD_GEM_USERPTR:
        return Ioctl(DRM_IOCTL_I915_GEM_USERPTR, P);
    case IDRM_CMD_GEM_MMAP:
    {
        IDRM_GEM_MMAP *M = P;
        struct drm_i915_gem_mmap_offset O = {.handle = M->Handle,
            .flags = M->Mode == IDRM_MMAP_WB ? I915_MMAP_OFFSET_WB : I915_MMAP_OFFSET_WC};
        long long Address;

        r = Ioctl(DRM_IOCTL_I915_GEM_MMAP_OFFSET, &O);
        if (r)
            return r;
        __asm__ volatile("" ::: "memory");
        {
            register long long R10 __asm__("r10") = 1; /* MAP_SHARED */
            register long long R8 __asm__("r8") = Node;
            register long long R9 __asm__("r9") = O.offset;
            __asm__ volatile("syscall" : "=a"(Address)
                             : "a"((long long)LINUX_MMAP), "D"(0ll), "S"(M->Size), "d"(3ll),
                               "r"(R10), "r"(R8), "r"(R9)
                             : "rcx", "r11", "memory");
        }
        if (Address < 0 && Address > -4096)
            return (int)Address;
        M->Address = Address;
        return 0;
    }
    case IDRM_CMD_GEM_MUNMAP:
        return (int)Syscall(LINUX_MUNMAP, ((IDRM_GEM_MMAP *)P)->Address, ((IDRM_GEM_MMAP *)P)->Size,
                            0, 0, 0, 0);
    case IDRM_CMD_GEM_SET_DOMAIN:
        return Ioctl(DRM_IOCTL_I915_GEM_SET_DOMAIN, P);
    case IDRM_CMD_GEM_SET_CACHING:
        return Ioctl(DRM_IOCTL_I915_GEM_SET_CACHING, P);
    case IDRM_CMD_GEM_SET_TILING:
        return Ioctl(DRM_IOCTL_I915_GEM_SET_TILING, P);
    case IDRM_CMD_GEM_GET_TILING:
    {
        struct drm_i915_gem_get_tiling T = {.handle = A->Handle};
        r = Ioctl(DRM_IOCTL_I915_GEM_GET_TILING, &T);
        A->Value[0] = T.tiling_mode;
        A->Value[2] = T.swizzle_mode;
        return r;
    }
    case IDRM_CMD_GEM_MADVISE:
        return Ioctl(DRM_IOCTL_I915_GEM_MADVISE, P);
    case IDRM_CMD_GEM_BUSY:
    {
        struct drm_i915_gem_busy B = {.handle = A->Handle};
        r = Ioctl(DRM_IOCTL_I915_GEM_BUSY, &B);
        return r ? r : B.busy ? -IDRM_EBUSY : 0;
    }
    case IDRM_CMD_CONTEXT_CREATE:
    {
        IDRM_CONTEXT_CREATE *C = P;
        struct
        {
            __u64 extensions;
            struct i915_engine_class_instance engines[IDRM_MAX_ENGINES];
        } Engines = {0};
        struct drm_i915_gem_context_create_ext_setparam Set = {
            .base.name = I915_CONTEXT_CREATE_EXT_SETPARAM,
            .param = {.param = I915_CONTEXT_PARAM_ENGINES, .value = (uintptr_t)&Engines,
                      .size = 8 + C->Engines * 4}};
        struct drm_i915_gem_context_create_ext E = {0};
        unsigned int i;

        for (i = 0; i < C->Engines && i < IDRM_MAX_ENGINES; ++i)
        {
            Engines.engines[i].engine_class = C->Engine[i].Class;
            Engines.engines[i].engine_instance = C->Engine[i].Instance;
        }
        if (C->Engines)
        {
            E.flags = I915_CONTEXT_CREATE_FLAGS_USE_EXTENSIONS;
            E.extensions = (uintptr_t)&Set;
        }
        r = Ioctl(DRM_IOCTL_I915_GEM_CONTEXT_CREATE_EXT, &E);
        C->Context = E.ctx_id;
        return r;
    }
    case IDRM_CMD_CONTEXT_DESTROY:
    {
        struct drm_i915_gem_context_destroy D = {.ctx_id = A->Handle};
        return Ioctl(DRM_IOCTL_I915_GEM_CONTEXT_DESTROY, &D);
    }
    case IDRM_CMD_CONTEXT_GETPARAM:
    case IDRM_CMD_CONTEXT_SETPARAM:
    {
        IDRM_CONTEXT_PARAM *C = P;
        struct drm_i915_gem_context_param G = {.ctx_id = C->Context, .param = C->Param, .value = C->Value};
        r = Ioctl(H->Command == IDRM_CMD_CONTEXT_GETPARAM ? DRM_IOCTL_I915_GEM_CONTEXT_GETPARAM :
                  DRM_IOCTL_I915_GEM_CONTEXT_SETPARAM, &G);
        C->Value = G.value;
        return r;
    }
    case IDRM_CMD_CONTEXT_RESET_STATS:
    {
        IDRM_RESET_STATS *S = P;
        struct drm_i915_reset_stats R = {.ctx_id = S->Context};
        r = Ioctl(DRM_IOCTL_I915_GET_RESET_STATS, &R);
        S->ResetCount = R.reset_count;
        S->Active = R.batch_active;
        S->Pending = R.batch_pending;
        return r;
    }
    case IDRM_CMD_EXECBUFFER:
        r = Execbuffer(P);
        InterlockedIncrement((LONG *)(r ? &Stats.Rejected : &Stats.Submitted));
        return r;
    case IDRM_CMD_SYNCOBJ_CREATE:
    {
        struct drm_syncobj_create C = {.flags = A->Value[0]};
        r = Ioctl(DRM_IOCTL_SYNCOBJ_CREATE, &C);
        A->Handle = C.handle;
        return r;
    }
    case IDRM_CMD_SYNCOBJ_DESTROY:
    {
        struct drm_syncobj_destroy D = {.handle = A->Handle};
        return Ioctl(DRM_IOCTL_SYNCOBJ_DESTROY, &D);
    }
    case IDRM_CMD_SYNCOBJ_SIGNAL:
    {
        IDRM_SYNCOBJ *S = P;
        struct drm_syncobj_array Array = {.handles = (uintptr_t)(S + 1), .count_handles = S->Count};
        return Ioctl(DRM_IOCTL_SYNCOBJ_SIGNAL, &Array);
    }
    case IDRM_CMD_SYNCOBJ_WAIT:
    {
        IDRM_SYNCOBJ *S = P;
        struct drm_syncobj_timeline_wait W = {.handles = (uintptr_t)(S + 1),
                                              .count_handles = S->Count, .flags = S->Flags};
        r = Ioctl(DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &W);
        S->First = W.first_signaled;
        return r == -62 /* ETIME */ ? -IDRM_EBUSY : r;
    }
    default:
        return -IDRM_EINVAL;
    }
}

__declspec(dllexport) unsigned int
IdrmModelRequest(void *Buffer, unsigned int InBytes, unsigned int Capacity)
{
    static INIT_ONCE Once = INIT_ONCE_STATIC_INIT;
    IDRM_HEADER *H = Buffer;

    InitOnceExecuteOnce(&Once, Init, NULL, NULL);
    if (!Stats.Ready || InBytes < sizeof(*H) || H->Protocol != IDRM_PROTOCOL ||
        H->Size != InBytes - sizeof(*H))
        return 0;
    H->Result = Request(H, Capacity);
    if (Log && H->Result && H->Result != -IDRM_EBUSY)
        fprintf(stderr, "hostgpu: command %u refused (%d)\n", H->Command, H->Result);
    return sizeof(*H) + H->Size;
}

BOOL WINAPI
DllMain(HINSTANCE Instance, DWORD Reason, LPVOID Reserved)
{
    (void)Instance;
    (void)Reserved;
    if (Reason == DLL_PROCESS_DETACH && Stats.Ready)
        fprintf(stderr, "hostgpu: device %04x, submitted %u, rejected %u\n", Stats.DeviceId,
                Stats.Submitted, Stats.Rejected);
    return TRUE;
}
