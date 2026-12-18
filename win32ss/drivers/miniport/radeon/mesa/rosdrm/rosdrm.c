/* SPDX-License-Identifier: MIT
 * rosdrm: libdrm for Mesa's radeon winsys on ReactOS. Every call becomes
 * one RDRM request (rdrm_proto.h) through ExtEscape(RDRM_ESCAPE) to the
 * display driver, which passes it to radeonfb.sys in this thread. The
 * Linux structures carry user pointers; the requests carry the data.
 *
 * ROSDRM_MODEL=<dll> sends the requests to that DLL's RosdrmModelRequest
 * instead: the host model of radeonfb used to run Mesa under Wine.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN /* winsock.h has its own _IOR and _IOW */
#endif
#include <windows.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "xf86drm.h"
#include "sys/ioctl.h"
#include "sys/mman.h"
#include "unistd.h"
#include "rosdrm.h"
#include "drm-uapi/radeon_drm.h"
#include "rdrm_proto.h"

typedef unsigned int (*ROSDRM_MODEL_REQUEST)(void *Buffer, unsigned int InBytes,
                                              unsigned int Capacity);

static INIT_ONCE Once = INIT_ONCE_STATIC_INIT;
static HDC Display;
static ROSDRM_MODEL_REQUEST Model;

/* GEM_MMAP addresses and their handles, for munmap. */
#define ROSDRM_MAPS 4096
static SRWLOCK MapLock = SRWLOCK_INIT;
static struct
{
    uintptr_t Address;
    uint32_t Handle;
} Maps[ROSDRM_MAPS];

/* One request through ExtEscape(RDRM_ESCAPE) on Dc. Returns the bytes the
 * display driver wrote back, 0 if it did not answer. */
static unsigned int
RosdrmEscape(HDC Dc, void *Buffer, unsigned int InBytes, unsigned int Capacity)
{
    int r = ExtEscape(Dc, RDRM_ESCAPE, (int)InBytes, (LPCSTR)Buffer, (int)Capacity,
                      (LPSTR)Buffer);
    return r > 0 ? (unsigned int)r : 0;
}

/* The DC of the display radeonfb drives. CreateDC("DISPLAY") would be the
 * desktop, which on a desktop of several displays gives every escape but
 * the OpenGL ones to every display: each request would reach every head.
 * The first display on the desktop whose driver answers RDRM_CMD_VERSION. */
static HDC
RosdrmOpenDisplay(void)
{
    DISPLAY_DEVICEA Device;
    DWORD i;

    for (i = 0;; ++i)
    {
        /* radeonfb wants room for its largest fixed reply. */
        unsigned char Buffer[sizeof(RDRM_HEADER) + sizeof(RDRM_STATS)];
        RDRM_HEADER H = {RDRM_PROTOCOL, RDRM_CMD_VERSION, 0, 0};
        HDC Dc;

        memset(&Device, 0, sizeof(Device));
        Device.cb = sizeof(Device);
        if (!EnumDisplayDevicesA(NULL, i, &Device, 0))
            return NULL;
        if (!(Device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP))
            continue;
        Dc = CreateDCA(Device.DeviceName, NULL, NULL, NULL);
        if (!Dc)
            continue;
        memcpy(Buffer, &H, sizeof(H));
        if (RosdrmEscape(Dc, Buffer, sizeof(H), sizeof(Buffer)) >= sizeof(H))
        {
            memcpy(&H, Buffer, sizeof(H));
            if (H.Protocol == RDRM_PROTOCOL && !H.Result)
                return Dc;
        }
        DeleteDC(Dc);
    }
}

static BOOL CALLBACK
RosdrmInit(PINIT_ONCE InitOnce, PVOID Parameter, PVOID *Context)
{
    const char *Name = getenv("ROSDRM_MODEL");
    (void)InitOnce;
    (void)Parameter;
    (void)Context;
    if (Name && *Name)
    {
        HMODULE Dll = LoadLibraryA(Name);
        if (Dll)
            Model = (ROSDRM_MODEL_REQUEST)(void *)GetProcAddress(Dll, "RosdrmModelRequest");
    }
    else
        Display = RosdrmOpenDisplay();
    return TRUE;
}

/* Linux errno, as radeonfb returns it, in this C library's numbering. */
static int
RosdrmErrno(int Linux)
{
    switch (Linux)
    {
    case RDRM_ENOENT: return ENOENT;
    case RDRM_ENOMEM: return ENOMEM;
    case RDRM_EACCES: return EACCES;
    case RDRM_EFAULT: return EFAULT;
    case RDRM_EBUSY: return EBUSY;
    case RDRM_ENODEV: return ENODEV;
    case RDRM_ENOSPC: return ENOSPC;
    case RDRM_EDEADLK: return EDEADLK;
    case RDRM_ENOSYS: return ENOSYS;
    default: return EINVAL;
    }
}

/* One request. Payload holds Size bytes in and receives up to Reply bytes.
 * Returns 0 or -errno; -ENODEV if the device does not answer. */
static int
RosdrmRequest(uint32_t Command, void *Payload, uint32_t Size, uint32_t Reply)
{
    /* radeonfb wants room for its largest fixed reply, whatever the command. */
    uint32_t Room = Size > Reply ? Size : Reply;
    uint32_t Capacity = (uint32_t)sizeof(RDRM_HEADER) +
                        (Room > sizeof(RDRM_STATS) ? Room : (uint32_t)sizeof(RDRM_STATS));
    unsigned char *Buffer = malloc(Capacity);
    RDRM_HEADER H = {RDRM_PROTOCOL, Command, Size, 0};
    unsigned int Out = 0;
    int Result;

    InitOnceExecuteOnce(&Once, RosdrmInit, NULL, NULL);
    if (!Buffer)
        return -ENOMEM;
    memcpy(Buffer, &H, sizeof(H));
    memcpy(Buffer + sizeof(H), Payload, Size);
    if (Model)
        Out = Model(Buffer, sizeof(H) + Size, Capacity);
    else if (Display)
        Out = RosdrmEscape(Display, Buffer, sizeof(H) + Size, Capacity);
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
        Result = H.Result < 0 ? -RosdrmErrno(-H.Result) : 0;
    }
    free(Buffer);
    return Result;
}

static int
RosdrmGem(uint32_t Command, uint32_t Handle, uint32_t *Value, uint32_t *Extra)
{
    RDRM_GEM_ARGS A = {Handle, Value ? *Value : 0, Extra ? *Extra : 0, 0};
    int r = RosdrmRequest(Command, &A, sizeof(A), sizeof(A));
    if (!r && Value)
        *Value = A.Value;
    if (!r && Extra)
        *Extra = A.Extra;
    return r;
}

static int
RosdrmInfo(struct drm_radeon_info *I)
{
    void *Value = (void *)(uintptr_t)I->value;
    RDRM_INFO R = {I->request, 0, 0};
    int r;
    if (!Value)
        return -EFAULT;
    /* Linux reads a 32-bit input (ring, hyper-z or cmask request). */
    memcpy(&R.Value, Value, sizeof(uint32_t));
    r = RosdrmRequest(RDRM_CMD_INFO, &R, sizeof(R), sizeof(R));
    if (r)
        return r;
    if (R.Size != 4 && R.Size != 8)
        return -EINVAL;
    memcpy(Value, &R.Value, R.Size);
    return 0;
}

/* The chunk table holds pointers to chunk headers, which hold pointers to
 * the data; the request holds the headers, then the data in order. */
static int
RosdrmCs(struct drm_radeon_cs *Cs)
{
    const uint64_t *Table = (const uint64_t *)(uintptr_t)Cs->chunks;
    uint32_t i, Dwords = 0, Size;
    RDRM_CS *R;
    RDRM_CS_CHUNK *Chunk;
    uint32_t *Data;
    int r;
    if (!Cs->num_chunks || Cs->num_chunks > RDRM_MAX_CHUNKS || !Table)
        return -EINVAL;
    for (i = 0; i < Cs->num_chunks; ++i)
    {
        const struct drm_radeon_cs_chunk *C = (const void *)(uintptr_t)Table[i];
        if (C->length_dw > RDRM_MAX_REQUEST / 4 - Dwords)
            return -EINVAL;
        Dwords += C->length_dw;
    }
    Size = sizeof(*R) + Cs->num_chunks * sizeof(*Chunk) + 4 * Dwords;
    R = malloc(Size > sizeof(RDRM_CS_REPLY) ? Size : sizeof(RDRM_CS_REPLY));
    if (!R)
        return -ENOMEM;
    R->Chunks = Cs->num_chunks;
    R->Reserved = 0;
    Chunk = (RDRM_CS_CHUNK *)(R + 1);
    Data = (uint32_t *)(Chunk + Cs->num_chunks);
    for (i = 0; i < Cs->num_chunks; ++i)
    {
        const struct drm_radeon_cs_chunk *C = (const void *)(uintptr_t)Table[i];
        Chunk[i].Id = C->chunk_id;
        Chunk[i].Dwords = C->length_dw;
        memcpy(Data, (const void *)(uintptr_t)C->chunk_data, 4ull * C->length_dw);
        Data += C->length_dw;
    }
    r = RosdrmRequest(RDRM_CMD_CS, R, Size, sizeof(RDRM_CS_REPLY));
    if (!r)
        Cs->cs_id = (uint32_t)((RDRM_CS_REPLY *)R)->Sequence;
    free(R);
    return r;
}

static int
RosdrmMmap(struct drm_radeon_gem_mmap *M)
{
    RDRM_GEM_MMAP R = {M->handle, 0, M->offset, M->size, 0};
    uint32_t i;
    int r = RosdrmRequest(RDRM_CMD_GEM_MMAP, &R, sizeof(R), sizeof(R));
    if (r)
        return r;
    AcquireSRWLockExclusive(&MapLock);
    for (i = 0; i < ROSDRM_MAPS && Maps[i].Address && Maps[i].Address != R.Address; ++i)
        ;
    if (i < ROSDRM_MAPS)
    {
        Maps[i].Address = (uintptr_t)R.Address;
        Maps[i].Handle = M->handle;
    }
    ReleaseSRWLockExclusive(&MapLock);
    if (i == ROSDRM_MAPS)
    {
        /* munmap could not find it: undo the mapping now. */
        RDRM_GEM_MUNMAP U = {M->handle, 0, R.Address};
        RosdrmRequest(RDRM_CMD_GEM_MUNMAP, &U, sizeof(U), sizeof(U));
        return -ENOMEM;
    }
    M->addr_ptr = R.Address;
    return 0;
}

int
drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size)
{
    if (fd < 0 || !data)
        return -EINVAL;
    switch (index)
    {
    case DRM_RADEON_INFO:
        return size == sizeof(struct drm_radeon_info) ? RosdrmInfo(data) : -EINVAL;
    case DRM_RADEON_CS:
        return size == sizeof(struct drm_radeon_cs) ? RosdrmCs(data) : -EINVAL;
    case DRM_RADEON_GEM_INFO:
    {
        struct drm_radeon_gem_info *I = data;
        RDRM_GEM_INFO R;
        int r;
        if (size != sizeof(*I))
            return -EINVAL;
        if ((r = RosdrmRequest(RDRM_CMD_GEM_INFO, &R, 0, sizeof(R))))
            return r;
        I->gart_size = R.GartSize;
        I->vram_size = R.VramSize;
        I->vram_visible = R.VramVisible;
        return 0;
    }
    case DRM_RADEON_GEM_CREATE:
    {
        struct drm_radeon_gem_create *C = data;
        RDRM_GEM_CREATE R = {C->size, C->alignment, 0, C->initial_domain, C->flags, 0};
        int r;
        if (size != sizeof(*C))
            return -EINVAL;
        if ((r = RosdrmRequest(RDRM_CMD_GEM_CREATE, &R, sizeof(R), sizeof(R))))
            return r;
        C->handle = R.Handle;
        return 0;
    }
    case DRM_RADEON_GEM_MMAP:
        return size == sizeof(struct drm_radeon_gem_mmap) ? RosdrmMmap(data) : -EINVAL;
    case DRM_RADEON_GEM_BUSY:
    {
        struct drm_radeon_gem_busy *B = data;
        return size == sizeof(*B) ? RosdrmGem(RDRM_CMD_GEM_BUSY, B->handle, &B->domain, NULL) : -EINVAL;
    }
    case DRM_RADEON_GEM_SET_DOMAIN:
    {
        struct drm_radeon_gem_set_domain *S = data;
        return size == sizeof(*S) ?
               RosdrmGem(RDRM_CMD_GEM_SET_DOMAIN, S->handle, &S->read_domains, &S->write_domain) :
               -EINVAL;
    }
    case DRM_RADEON_GEM_SET_TILING:
    {
        struct drm_radeon_gem_set_tiling *T = data;
        return size == sizeof(*T) ?
               RosdrmGem(RDRM_CMD_GEM_SET_TILING, T->handle, &T->tiling_flags, &T->pitch) : -EINVAL;
    }
    case DRM_RADEON_GEM_GET_TILING:
    {
        struct drm_radeon_gem_get_tiling *T = data;
        return size == sizeof(*T) ?
               RosdrmGem(RDRM_CMD_GEM_GET_TILING, T->handle, &T->tiling_flags, &T->pitch) : -EINVAL;
    }
    case DRM_RADEON_GEM_WAIT_IDLE:
    {
        struct drm_radeon_gem_wait_idle *W = data;
        return size == sizeof(*W) ? RosdrmGem(RDRM_CMD_GEM_WAIT_IDLE, W->handle, NULL, NULL) : -EINVAL;
    }
    case DRM_RADEON_GEM_OP:
    {
        struct drm_radeon_gem_op *O = data;
        RDRM_GEM_OP R = {O->handle, O->op, O->value};
        int r;
        if (size != sizeof(*O))
            return -EINVAL;
        if ((r = RosdrmRequest(RDRM_CMD_GEM_OP, &R, sizeof(R), sizeof(R))))
            return r;
        O->value = R.Value;
        return 0;
    }
    default:
        /* GEM_VA, GEM_USERPTR and the rest: no virtual memory, no GART. */
        return -EINVAL;
    }
}

int
drmCommandWrite(int fd, unsigned long index, void *data, unsigned long size)
{
    return drmCommandWriteRead(fd, index, data, size);
}

int
drmIoctl(int fd, unsigned long request, void *arg)
{
    int r = -EINVAL;
    if (fd >= 0 && arg && request == DRM_IOCTL_GEM_CLOSE)
        r = RosdrmGem(RDRM_CMD_GEM_CLOSE, ((struct drm_gem_close *)arg)->handle, NULL, NULL);
    if (!r)
        return 0;
    errno = -r;
    return -1;
}

int
ioctl(int fd, unsigned long request, ...)
{
    va_list Args;
    void *Arg;
    va_start(Args, request);
    Arg = va_arg(Args, void *);
    va_end(Args);
    return drmIoctl(fd, request, Arg);
}

drmVersionPtr
drmGetVersion(int fd)
{
    RDRM_VERSION V;
    drmVersionPtr Version;
    if (fd < 0 || RosdrmRequest(RDRM_CMD_VERSION, &V, 0, sizeof(V)))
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

void *
mmap(void *addr, size_t length, int prot, int flags, int fd, long long offset)
{
    uint32_t i;
    (void)addr;
    (void)prot;
    (void)flags;
    AcquireSRWLockShared(&MapLock);
    for (i = 0; i < ROSDRM_MAPS && Maps[i].Address != (uintptr_t)offset; ++i)
        ;
    ReleaseSRWLockShared(&MapLock);
    if (fd < 0 || !length || !offset || i == ROSDRM_MAPS)
    {
        errno = EINVAL;
        return MAP_FAILED;
    }
    return (void *)(uintptr_t)offset;
}

int
munmap(void *addr, size_t length)
{
    RDRM_GEM_MUNMAP R = {0, 0, (uintptr_t)addr};
    uint32_t i;
    int r;
    (void)length;
    AcquireSRWLockExclusive(&MapLock);
    for (i = 0; i < ROSDRM_MAPS && Maps[i].Address != (uintptr_t)addr; ++i)
        ;
    if (addr && i < ROSDRM_MAPS)
    {
        R.Handle = Maps[i].Handle;
        Maps[i].Address = 0;
    }
    ReleaseSRWLockExclusive(&MapLock);
    if (!addr || i == ROSDRM_MAPS)
    {
        errno = EINVAL;
        return -1;
    }
    r = RosdrmRequest(RDRM_CMD_GEM_MUNMAP, &R, sizeof(R), sizeof(R));
    if (!r)
        return 0;
    errno = -r;
    return -1;
}

long
sysconf(int name)
{
    SYSTEM_INFO Info;
    GetSystemInfo(&Info);
    switch (name)
    {
    case _SC_PAGESIZE: return (long)Info.dwPageSize;
    case _SC_NPROCESSORS_ONLN: return (long)Info.dwNumberOfProcessors;
    default: errno = EINVAL; return -1;
    }
}

int
rosdrm_open(void)
{
    RDRM_STATS S;
    if (RosdrmRequest(RDRM_CMD_STATS, &S, 0, sizeof(S)) || !S.Ready || S.Lost)
        return -1;
    /* Any descriptor will do: the winsys dups and closes it. */
    return _open("NUL", _O_RDWR);
}
