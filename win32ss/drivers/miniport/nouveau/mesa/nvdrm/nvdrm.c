/* SPDX-License-Identifier: MIT
 * nvdrm: libdrm for Mesa's nouveau winsys on ReactOS. Every call becomes
 * one NDRM request (ndrm_proto.h) through ExtEscape(NDRM_ESCAPE) to the
 * display driver, which passes it to nouveau.sys in this thread. The
 * Linux structures carry user pointers; the requests carry the data.
 *
 * Requests are short in the kernel (GDI holds the device lock around the
 * escape): a CPU_PREP that may block and a GEM_PUSHBUF that finds the ring
 * full come back with EBUSY, and nvdrm asks again, up to Linux's limits.
 *
 * NVDRM_MODEL=<dll> sends the requests to that DLL's NvdrmModelRequest
 * instead: the host model of nouveau.sys used to run Mesa under Wine.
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
#include "nvdrm.h"
#include "drm-uapi/nouveau_drm.h"
#include "ndrm_proto.h"

/* The Linux structures are the requests' payloads. */
_Static_assert(sizeof(struct drm_nouveau_getparam) == sizeof(NDRM_GETPARAM), "getparam");
_Static_assert(sizeof(struct drm_nouveau_channel_alloc) == sizeof(NDRM_CHANNEL_ALLOC), "chan");
_Static_assert(sizeof(struct drm_nouveau_channel_free) == sizeof(NDRM_CHANNEL_FREE), "chan");
_Static_assert(sizeof(struct drm_nouveau_gpuobj_free) == sizeof(NDRM_GPUOBJ_FREE), "gpuobj");
_Static_assert(sizeof(struct drm_nouveau_gem_info) == sizeof(NDRM_GEM_INFO), "info");
_Static_assert(sizeof(struct drm_nouveau_gem_new) == sizeof(NDRM_GEM_NEW), "new");
_Static_assert(sizeof(struct drm_nouveau_gem_cpu_prep) == sizeof(NDRM_GEM_CPU_PREP), "prep");
_Static_assert(sizeof(struct drm_nouveau_gem_pushbuf_bo) == sizeof(NDRM_PUSHBUF_BO), "bo");
_Static_assert(sizeof(struct drm_nouveau_gem_pushbuf_push) == sizeof(NDRM_PUSHBUF_PUSH), "push");

typedef unsigned int (*NVDRM_MODEL_REQUEST)(void *Buffer, unsigned int InBytes,
                                             unsigned int Capacity);

#define NVDRM_PREP_MS 30000u  /* Linux: 30 s, then EBUSY */
#define NVDRM_PUSH_MS 10000u

static INIT_ONCE Once = INIT_ONCE_STATIC_INIT;
static HDC Display;
static NVDRM_MODEL_REQUEST Model;

static BOOL CALLBACK
NvdrmInit(PINIT_ONCE InitOnce, PVOID Parameter, PVOID *Context)
{
    const char *Name = getenv("NVDRM_MODEL");
    (void)InitOnce;
    (void)Parameter;
    (void)Context;
    if (Name && *Name)
    {
        HMODULE Dll = LoadLibraryA(Name);
        if (Dll)
            Model = (NVDRM_MODEL_REQUEST)(void *)GetProcAddress(Dll, "NvdrmModelRequest");
    }
    else
        Display = CreateDCA("DISPLAY", NULL, NULL, NULL);
    return TRUE;
}

/* Linux errno, as nouveau.sys returns it, in this C library's numbering. */
static int
NvdrmErrno(int Linux)
{
    switch (Linux)
    {
    case NDRM_ENOENT: return ENOENT;
    case NDRM_EINTR: return EINTR;
    case NDRM_ENOMEM: return ENOMEM;
    case NDRM_EACCES: return EACCES;
    case NDRM_EFAULT: return EFAULT;
    case NDRM_EBUSY: return EBUSY;
    case NDRM_ENODEV: return ENODEV;
    case NDRM_ENOSPC: return ENOSPC;
    case NDRM_EDEADLK: return EDEADLK;
    case NDRM_ENOSYS: return ENOSYS;
    case NDRM_ETIMEDOUT: return ETIMEDOUT;
    default: return EINVAL;
    }
}

/* One request. Payload holds Size bytes in and receives up to Reply bytes.
 * Returns 0 or -errno (*Linux the kernel's errno); -ENODEV if the device
 * does not answer. */
static int
NvdrmRequestEx(uint32_t Command, void *Payload, uint32_t Size, uint32_t Reply, int *Linux)
{
    uint32_t Room = Size > Reply ? Size : Reply;
    uint32_t Capacity = (uint32_t)sizeof(NDRM_HEADER) +
                        (Room > sizeof(NDRM_STATS) ? Room : (uint32_t)sizeof(NDRM_STATS));
    unsigned char *Buffer = malloc(Capacity);
    NDRM_HEADER H = {NDRM_PROTOCOL, Command, Size, 0};
    unsigned int Out = 0;
    int Result;

    InitOnceExecuteOnce(&Once, NvdrmInit, NULL, NULL);
    if (Linux)
        *Linux = 0;
    if (!Buffer)
        return -ENOMEM;
    memcpy(Buffer, &H, sizeof(H));
    memcpy(Buffer + sizeof(H), Payload, Size);
    if (Model)
        Out = Model(Buffer, sizeof(H) + Size, Capacity);
    else if (Display)
    {
        int r = ExtEscape(Display, NDRM_ESCAPE, (int)(sizeof(H) + Size), (LPCSTR)Buffer,
                          (int)Capacity, (LPSTR)Buffer);
        Out = r > 0 ? (unsigned int)r : 0;
    }
    if (Out < sizeof(H))
    {
        free(Buffer);
        return -ENODEV;
    }
    memcpy(&H, Buffer, sizeof(H));
    if (H.Size > Reply || H.Size > Out - sizeof(H))
        Result = -EINVAL;
    else
    {
        memcpy(Payload, Buffer + sizeof(H), H.Size);
        Result = H.Result < 0 ? -NvdrmErrno(-H.Result) : 0;
        if (Linux)
            *Linux = H.Result;
    }
    free(Buffer);
    return Result;
}

static int
NvdrmRequest(uint32_t Command, void *Payload, uint32_t Size, uint32_t Reply)
{
    return NvdrmRequestEx(Command, Payload, Size, Reply, NULL);
}

/* nouveau_gem_ioctl_pushbuf(): the arrays travel inline; presumed offsets
 * come back into the caller's buffer list. */
static int
NvdrmPushbuf(struct drm_nouveau_gem_pushbuf *P)
{
    struct drm_nouveau_gem_pushbuf_bo *Bufs = (void *)(uintptr_t)P->buffers;
    const struct drm_nouveau_gem_pushbuf_push *Push = (const void *)(uintptr_t)P->push;
    uint32_t Size, Reply, Waited = 0;
    NDRM_PUSHBUF *R;
    int r, Linux;

    if (P->nr_buffers > NDRM_MAX_BUFFERS || P->nr_push > NDRM_MAX_PUSH ||
        (P->nr_buffers && !Bufs) || (P->nr_push && !Push))
        return -EINVAL;
    if (P->nr_relocs)
        return -EINVAL; /* NVC0 needs none */
    Size = sizeof(*R) + P->nr_buffers * sizeof(NDRM_PUSHBUF_BO) +
           P->nr_push * sizeof(NDRM_PUSHBUF_PUSH);
    Reply = sizeof(*R) + P->nr_buffers * sizeof(NDRM_PUSHBUF_BO);
    R = malloc(Size);
    if (!R)
        return -ENOMEM;
    for (;;)
    {
        memset(R, 0, sizeof(*R));
        R->Channel = (uint32_t)P->channel;
        R->Buffers = P->nr_buffers;
        R->Pushes = P->nr_push;
        R->VramAvailable = P->vram_available & NOUVEAU_GEM_PUSHBUF_SYNC;
        memcpy(R + 1, Bufs, P->nr_buffers * sizeof(NDRM_PUSHBUF_BO));
        memcpy((NDRM_PUSHBUF_BO *)(R + 1) + P->nr_buffers, Push,
               P->nr_push * sizeof(NDRM_PUSHBUF_PUSH));
        r = NvdrmRequestEx(NDRM_CMD_GEM_PUSHBUF, R, Size, Reply, &Linux);
        /* A full ring: nothing was queued, ask again. */
        if (Linux != -NDRM_EBUSY || Waited >= NVDRM_PUSH_MS)
            break;
        Sleep(1);
        ++Waited;
    }
    if (!r || Linux)
    {
        P->suffix0 = R->Suffix0;
        P->suffix1 = R->Suffix1;
        P->vram_available = R->VramAvailable;
        P->gart_available = R->GartAvailable;
    }
    if (!r)
        memcpy(Bufs, R + 1, P->nr_buffers * sizeof(NDRM_PUSHBUF_BO));
    free(R);
    return r;
}

static int
NvdrmCpuPrep(struct drm_nouveau_gem_cpu_prep *P)
{
    uint32_t Waited = 0;
    int r, Linux;
    for (;;)
    {
        NDRM_GEM_CPU_PREP R = {P->handle, P->flags};
        r = NvdrmRequestEx(NDRM_CMD_GEM_CPU_PREP, &R, sizeof(R), sizeof(R), &Linux);
        if (Linux != -NDRM_EBUSY || (P->flags & NOUVEAU_GEM_CPU_PREP_NOWAIT) ||
            Waited >= NVDRM_PREP_MS)
            return r;
        Sleep(Waited < 10 ? 0 : 1);
        ++Waited;
    }
}

int
drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size)
{
    if (fd < 0 || !data)
        return -EINVAL;
    switch (index)
    {
    case DRM_NOUVEAU_GETPARAM:
        return size == sizeof(NDRM_GETPARAM) ?
               NvdrmRequest(NDRM_CMD_GETPARAM, data, size, size) : -EINVAL;
    case DRM_NOUVEAU_CHANNEL_ALLOC:
        return size == sizeof(NDRM_CHANNEL_ALLOC) ?
               NvdrmRequest(NDRM_CMD_CHANNEL_ALLOC, data, size, size) : -EINVAL;
    case DRM_NOUVEAU_CHANNEL_FREE:
        return size == sizeof(NDRM_CHANNEL_FREE) ?
               NvdrmRequest(NDRM_CMD_CHANNEL_FREE, data, size, size) : -EINVAL;
    case DRM_NOUVEAU_GPUOBJ_FREE:
        return size == sizeof(NDRM_GPUOBJ_FREE) ?
               NvdrmRequest(NDRM_CMD_GPUOBJ_FREE, data, size, size) : -EINVAL;
    case DRM_NOUVEAU_NVIF:
        return size <= NDRM_MAX_NVIF ?
               NvdrmRequest(NDRM_CMD_NVIF, data, size, size) : -EINVAL;
    case DRM_NOUVEAU_GEM_NEW:
        return size == sizeof(NDRM_GEM_NEW) ?
               NvdrmRequest(NDRM_CMD_GEM_NEW, data, size, size) : -EINVAL;
    case DRM_NOUVEAU_GEM_INFO:
        return size == sizeof(NDRM_GEM_INFO) ?
               NvdrmRequest(NDRM_CMD_GEM_INFO, data, size, size) : -EINVAL;
    case DRM_NOUVEAU_GEM_CPU_PREP:
        return size == sizeof(NDRM_GEM_CPU_PREP) ? NvdrmCpuPrep(data) : -EINVAL;
    case DRM_NOUVEAU_GEM_CPU_FINI:
    {
        uint32_t R[2] = {((struct drm_nouveau_gem_cpu_fini *)data)->handle, 0};
        return size == sizeof(struct drm_nouveau_gem_cpu_fini) ?
               NvdrmRequest(NDRM_CMD_GEM_CPU_FINI, R, sizeof(R), sizeof(R)) : -EINVAL;
    }
    case DRM_NOUVEAU_GEM_PUSHBUF:
        return size == sizeof(struct drm_nouveau_gem_pushbuf) ? NvdrmPushbuf(data) : -EINVAL;
    default:
        /* NOTIFIEROBJ_ALLOC (pre-NVC0), VM_BIND, EXEC and the rest. */
        return -EINVAL;
    }
}

int
drmCommandWrite(int fd, unsigned long index, void *data, unsigned long size)
{
    return drmCommandWriteRead(fd, index, data, size);
}

int
drmCloseBufferHandle(int fd, uint32_t handle)
{
    NDRM_GEM_CLOSE R = {handle, 0};
    if (fd < 0)
        return -EINVAL;
    return NvdrmRequest(NDRM_CMD_GEM_CLOSE, &R, sizeof(R), sizeof(R));
}

int
drmIoctl(int fd, unsigned long request, void *arg)
{
    int r = -EINVAL;
    if (fd >= 0 && arg && request == DRM_IOCTL_GEM_CLOSE)
        r = drmCloseBufferHandle(fd, ((struct drm_gem_close *)arg)->handle);
    if (!r)
        return 0;
    /* GEM_FLINK/GEM_OPEN: no sharing between processes. */
    errno = -r;
    return -1;
}

drmVersionPtr
drmGetVersion(int fd)
{
    NDRM_VERSION V;
    drmVersionPtr Version;
    if (fd < 0 || NvdrmRequest(NDRM_CMD_VERSION, &V, 0, sizeof(V)))
        return NULL;
    Version = calloc(1, sizeof(*Version) + sizeof(V.Name) + 2);
    if (!Version)
        return NULL;
    Version->version_major = (int)V.Major;
    Version->version_minor = (int)V.Minor;
    Version->version_patchlevel = (int)V.Patch;
    Version->name = (char *)(Version + 1);
    memcpy(Version->name, V.Name, sizeof(V.Name));
    Version->name[sizeof(V.Name)] = 0;
    Version->name_len = (int)strlen(Version->name);
    Version->date = Version->desc = Version->name + sizeof(V.Name) + 1;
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
    NDRM_STATS S;
    struct
    {
        drmDevice Device;
        drmPciBusInfo Bus;
        drmPciDeviceInfo Pci;
    } *D;
    int r;
    (void)flags;
    if (fd < 0 || !device)
        return -EINVAL;
    if ((r = NvdrmRequest(NDRM_CMD_STATS, &S, 0, sizeof(S))))
        return r;
    D = calloc(1, sizeof(*D));
    if (!D)
        return -ENOMEM;
    D->Device.bustype = DRM_BUS_PCI;
    D->Device.businfo.pci = &D->Bus;
    D->Device.deviceinfo.pci = &D->Pci;
    D->Pci.vendor_id = 0x10de;
    D->Pci.device_id = (uint16_t)S.DeviceId;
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

/* offset is a GEM_INFO map_handle; nouveau.sys maps the buffer once per
 * process and hands back the same address until munmap. */
void *
mmap(void *addr, size_t length, int prot, int flags, int fd, long long offset)
{
    NDRM_MMAP R = {(unsigned long long)offset, 0};
    int r;
    (void)addr;
    (void)prot;
    (void)flags;
    if (fd < 0 || !length || offset <= 0)
    {
        errno = EINVAL;
        return MAP_FAILED;
    }
    r = NvdrmRequest(NDRM_CMD_MMAP, &R, sizeof(R), sizeof(R));
    if (r || !R.Address)
    {
        errno = r ? -r : ENOMEM;
        return MAP_FAILED;
    }
    return (void *)(uintptr_t)R.Address;
}

int
munmap(void *addr, size_t length)
{
    NDRM_MUNMAP R = {(uintptr_t)addr};
    int r;
    (void)length;
    if (!addr)
    {
        errno = EINVAL;
        return -1;
    }
    r = NvdrmRequest(NDRM_CMD_MUNMAP, &R, sizeof(R), sizeof(R));
    if (!r)
        return 0;
    errno = -r;
    return -1;
}

int
nvdrm_open(void)
{
    NDRM_STATS S;
    if (NvdrmRequest(NDRM_CMD_STATS, &S, 0, sizeof(S)) || !S.Ready || S.Lost)
        return -1;
    /* Any descriptor will do: the winsys dups it. */
    return _open("NUL", _O_RDWR);
}
