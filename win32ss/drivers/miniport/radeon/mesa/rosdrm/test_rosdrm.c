/* SPDX-License-Identifier: GPL-2.0-or-later
 * The libdrm calls rosdrm answers for Mesa's radeon winsys, run under Wine
 * against the host model (ROSDRM_MODEL=rdrmmodel.dll): what the winsys
 * passes in and gets back, errno included. test-wine.sh builds and runs it.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "xf86drm.h"
#include "sys/mman.h"
#include "unistd.h"
#include "rosdrm.h"
#include "drm-uapi/radeon_drm.h"

static int Failed;

#define EXPECT(expr) do { if (!(expr)) { \
    fprintf(stderr, "test_rosdrm: line %d: %s\n", __LINE__, #expr); ++Failed; } } while (0)

static int
Info(int Fd, unsigned Request, uint64_t *Value)
{
    struct drm_radeon_info I = {Request, 0, (uintptr_t)Value};
    return drmCommandWriteRead(Fd, DRM_RADEON_INFO, &I, sizeof(I));
}

int
main(void)
{
    struct drm_radeon_gem_create Create = {65536, 4096, 0, RADEON_GEM_DOMAIN_VRAM, 0};
    struct drm_radeon_gem_mmap Map = {0};
    struct drm_radeon_gem_info Gem = {0};
    struct drm_gem_close Close = {0};
    struct drm_radeon_gem_va Va = {0};
    uint64_t Value;
    drmVersionPtr Version;
    volatile uint32_t *P;
    void *Address;
    int Fd = rosdrm_open();

    EXPECT(Fd >= 0);
    Version = drmGetVersion(Fd);
    EXPECT(Version && !strcmp(Version->name, "radeon") && Version->version_major == 2 &&
           Version->version_minor == 50);
    drmFreeVersion(Version);

    /* INFO writes through the value pointer, 4 bytes or 8. */
    Value = 0xaaaaaaaaaaaaaaaaull;
    EXPECT(!Info(Fd, RADEON_INFO_DEVICE_ID, &Value) && Value == 0xaaaaaaaa0000990dull);
    Value = 0;
    EXPECT(!Info(Fd, RADEON_INFO_VRAM_USAGE, &Value));
    /* ... and reads the ring to ask about from it. */
    Value = RADEON_CS_RING_GFX;
    EXPECT(!Info(Fd, RADEON_INFO_RING_WORKING, &Value) && Value == 1);
    Value = RADEON_CS_RING_DMA;
    EXPECT(!Info(Fd, RADEON_INFO_RING_WORKING, &Value) && Value == 0);
    EXPECT(Info(Fd, RADEON_INFO_MAX_SH_PER_SE, &Value) == -EINVAL);
    EXPECT(Info(Fd, RADEON_INFO_DEVICE_ID, NULL) == -EFAULT);

    EXPECT(!drmCommandWriteRead(Fd, DRM_RADEON_GEM_INFO, &Gem, sizeof(Gem)));
    EXPECT(Gem.vram_size >= (16u << 20) && Gem.vram_visible == Gem.vram_size);
    EXPECT(drmCommandWriteRead(Fd, DRM_RADEON_GEM_INFO, &Gem, sizeof(Gem) - 1) == -EINVAL);

    /* A buffer, mapped the way the winsys does it: GEM_MMAP, then mmap. */
    EXPECT(!drmCommandWriteRead(Fd, DRM_RADEON_GEM_CREATE, &Create, sizeof(Create)) && Create.handle);
    Map.handle = Create.handle;
    Map.size = Create.size;
    EXPECT(!drmCommandWriteRead(Fd, DRM_RADEON_GEM_MMAP, &Map, sizeof(Map)) && Map.addr_ptr);
    Address = mmap(NULL, Map.size, PROT_READ | PROT_WRITE, MAP_SHARED, Fd, (long long)Map.addr_ptr);
    EXPECT(Address == (void *)(uintptr_t)Map.addr_ptr);
    if (Address != MAP_FAILED && Address)
    {
        P = Address;
        P[0] = 0x12345678;
        P[16383] = 0x9abcdef0;
        EXPECT(P[0] == 0x12345678 && P[16383] == 0x9abcdef0);
    }
    errno = 0;
    EXPECT(mmap(NULL, 4096, PROT_READ, MAP_SHARED, Fd, 0x1000) == MAP_FAILED && errno == EINVAL);
    EXPECT(!munmap(Address, Map.size));
    errno = 0;
    EXPECT(munmap(Address, Map.size) == -1 && errno == EINVAL);
    EXPECT(mmap(NULL, Map.size, PROT_READ, MAP_SHARED, Fd, (long long)Map.addr_ptr) == MAP_FAILED);

    /* No virtual memory: the winsys must see GEM_VA refused. */
    Va.handle = Create.handle;
    EXPECT(drmCommandWriteRead(Fd, DRM_RADEON_GEM_VA, &Va, sizeof(Va)) == -EINVAL);

    /* GEM_CLOSE goes through drmIoctl: -1 and errno, Linux numbers mapped. */
    Close.handle = Create.handle;
    EXPECT(!drmIoctl(Fd, DRM_IOCTL_GEM_CLOSE, &Close));
    errno = 0;
    EXPECT(drmIoctl(Fd, DRM_IOCTL_GEM_CLOSE, &Close) == -1 && errno == ENOENT);
    errno = 0;
    EXPECT(drmIoctl(Fd, DRM_IOCTL_VERSION, &Close) == -1 && errno == EINVAL);

    EXPECT(sysconf(_SC_PAGESIZE) == 4096 && sysconf(_SC_NPROCESSORS_ONLN) >= 1);
    if (Fd >= 0)
        close(Fd);
    printf("test_rosdrm: %s\n", Failed ? "FAIL" : "PASS");
    return Failed != 0;
}
