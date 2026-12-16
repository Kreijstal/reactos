/* SPDX-License-Identifier: GPL-2.0-or-later
 * The RADEON_INFO answers radeonfb gives on the ASUS X550DP (ARUBA 990D
 * after cayman_gpu_init, no render backend disabled), for the capture
 * shim. Kept apart from the shim: Mesa and Linux number CHIP_* differently.
 */
#include "../../drm/rdrm.h"

#define CAPTURE_HEAP (224ull << 20)

int capture_info(unsigned Request, unsigned long long *Value, unsigned *Size);
unsigned long long capture_heap(void);

static const RDRM_CONFIG Aruba = {
    .DeviceId = 0x990d, .Family = CHIP_ARUBA,
    .GbAddrConfig = 0x12010001, .BackendMap = 0x10,
    .Backends = 2, .TilePipes = 2, .Simds = 4, .PipesPerSimd = 4, .ShaderEngines = 1,
    .CrystalKHz = 100000, .MaxSclkKHz = 497000, .Igp = 1,
};

int
capture_info(unsigned Request, unsigned long long *Value, unsigned *Size)
{
    static RDRM_DEVICE Device;
    Device.Config = Aruba;
    Device.Ready = 1;
    return RdrmInfo(&Device, Request, Value, Size);
}

unsigned long long
capture_heap(void)
{
    return CAPTURE_HEAP;
}
