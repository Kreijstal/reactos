/* SPDX-License-Identifier: GPL-2.0-or-later
 * Native host tests for the PCI/GOP checks and armed head register layouts.
 */
#include <assert.h>
#include <stdint.h>
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
#include "scanout.h"

static ULONG Regs[NV_MMIO_SIZE / 4];

static ULONG
Read(void *Base, ULONG Offset)
{
    assert(Offset < NV_MMIO_SIZE && Offset % 4 == 0);
    return ((ULONG *)Base)[Offset / 4];
}

#define REG(Address) Regs[(Address) / 4]
#define XY(X,Y) ((ULONG)(Y) << 16 | (X))

int main(void)
{
    ULONGLONG Bar = 0x120000000ULL;
    ULONG Length = 2048 * 4 * 1080;
    assert(NvIdentify(0x1200, 0x0ce000a1) == NV_GF114);
    assert(NvIdentify(0x1c03, 0x136000a1) == NV_GP106);
    assert(!NvIdentify(0x1c03, 0x0ce000a1));
    assert(!NvIdentify(0x1200, 0xffffffff));
    assert(!NvIdentify(0x1234, 0x136000a1));
    assert(NvSurfaceSize(Bar, Length + 4096, Bar + 4096, Length,
                         1920, 1080, 2048, 32) == Length);
    assert(!NvSurfaceSize(Bar, Length, Bar + 1, Length, 1920, 1080, 2048, 32));
    assert(!NvSurfaceSize(Bar, Length, Bar - 1, Length, 1920, 1080, 2048, 32));
    assert(!NvSurfaceSize(Bar, Length, Bar, Length - 1, 1920, 1080, 2048, 32));
    assert(!NvSurfaceSize(Bar, Length, Bar, Length, 1920, 1080, 1919, 32));
    assert(!NvSurfaceSize(Bar, Length, Bar, Length, 1920, 1080, 2048, 16));
    assert(!NvSurfaceSize(Bar, Length, Bar, Length, 1, UINT32_MAX, UINT32_MAX, 32));

    /* GF114, second head, armed registers. */
    REG(0x610afc + 0x540) = XY(2200, 1125);
    REG(0x610af4 + 0x540) = XY(2111, 1120);
    REG(0x610aec + 0x540) = XY(191, 40);
    REG(0x610ad4 + 0x540) = 148352;
    assert(NvRefresh(Regs, Read, NV_GF114, 1920, 1080) == 60);
    assert(!NvRefresh(Regs, Read, NV_GF114, 1280, 720));

    /* GP106, fourth head. A masked head is ignored. */
    REG(0x640414 + 0x900) = XY(2200, 1125);
    REG(0x640420 + 0x900) = XY(2111, 1120);
    REG(0x64041c + 0x900) = XY(191, 40);
    REG(0x640450 + 0x900) = 297000000;
    assert(!NvRefresh(Regs, Read, NV_GP106, 1920, 1080));
    REG(0x612004) = 8;
    assert(NvRefresh(Regs, Read, NV_GP106, 1920, 1080) == 120);
    REG(0x612004) = 9;
    REG(0x640414) = XY(2200, 1125);
    REG(0x640420) = XY(2111, 1120);
    REG(0x64041c) = XY(191, 40);
    REG(0x640450) = 148500000;
    assert(!NvRefresh(Regs, Read, NV_GP106, 1920, 1080));
    REG(0x612004) = 1;
    REG(0x640414) = 0;
    assert(!NvRefresh(Regs, Read, NV_GP106, 1920, 1080));
    assert(!NvRefresh(0, 0, 0, 1920, 1080));
    return 0;
}
