/* SPDX-License-Identifier: GPL-2.0-or-later
 * RADEON_INFO as Linux v6.6 radeon_info_ioctl (radeon_kms.c) answers it
 * for a Cayman-family device whose state cayman_gpu_init (ni.c) set up.
 * Deviations, all of them answers an older or differently configured
 * Linux kernel also gives:
 *  - VA_START and IB_VM_MAX_SIZE fail: no GPU VM, so Mesa sends
 *    relocations and the kernel checks every address.
 *  - RING_WORKING reports no DMA, UVD or VCE ring.
 *  - WANT_HYPERZ and WANT_CMASK are always held by someone else.
 *  - TIMESTAMP and READ_REG fail.
 * The host capture shim answers with this file too, so captured streams
 * are what Mesa sends to radeonfb.
 */
#include "rdrm.h"

u32
RdrmTileConfig(const RDRM_CONFIG *C)
{
    /* cayman_gpu_init: bits 3:0 pipes, 7:4 banks, 11:8 group size,
     * 15:12 row size. Every fusion ASIC has eight banks. */
    u32 Config = 0, Pipes = 1u << (C->GbAddrConfig & 7);
    switch (Pipes)
    {
    case 2: Config |= 1; break;
    case 4: Config |= 2; break;
    case 8: Config |= 3; break;
    default: break;
    }
    Config |= (C->Igp ? 1u : 2u) << 4;
    Config |= ((C->GbAddrConfig >> 4) & 7) << 8;
    Config |= ((C->GbAddrConfig >> 28) & 3) << 12;
    return Config;
}

int
RdrmInfo(const RDRM_DEVICE *D, u32 Request, u64 *Value, u32 *Size)
{
    const RDRM_CONFIG *C = &D->Config;
    u64 In = *Value;
    *Size = 4;
    switch (Request)
    {
    case RADEON_INFO_DEVICE_ID: *Value = C->DeviceId; break;
    case RADEON_INFO_NUM_GB_PIPES: /* r300 only; zero on r600+ */
    case RADEON_INFO_NUM_Z_PIPES: *Value = 0; break;
    case RADEON_INFO_ACCEL_WORKING:
    case RADEON_INFO_ACCEL_WORKING2: *Value = D->Ready && !D->Lost; break;
    case RADEON_INFO_TILING_CONFIG: *Value = RdrmTileConfig(C); break;
    case RADEON_INFO_WANT_HYPERZ:
    case RADEON_INFO_WANT_CMASK:
        if ((u32)In >= 2)
            return -RDRM_EINVAL;
        *Value = 0;
        break;
    case RADEON_INFO_CLOCK_CRYSTAL_FREQ: *Value = C->CrystalKHz; break;
    case RADEON_INFO_NUM_BACKENDS: *Value = C->Backends; break;
    case RADEON_INFO_NUM_TILE_PIPES: *Value = C->TilePipes; break;
    case RADEON_INFO_FUSION_GART_WORKING: *Value = 1; break;
    case RADEON_INFO_BACKEND_MAP: *Value = C->BackendMap; break;
    case RADEON_INFO_MAX_PIPES: *Value = C->PipesPerSimd; break;
    case RADEON_INFO_MAX_SE: *Value = C->ShaderEngines; break;
    case RADEON_INFO_FASTFB_WORKING: *Value = 0; break;
    case RADEON_INFO_RING_WORKING:
        switch ((u32)In)
        {
        case RADEON_CS_RING_GFX:
        case RADEON_CS_RING_COMPUTE: *Value = D->Ready && !D->Lost; break;
        case RADEON_CS_RING_DMA:
        case RADEON_CS_RING_UVD:
        case RADEON_CS_RING_VCE: *Value = 0; break;
        default: return -RDRM_EINVAL;
        }
        break;
    case RADEON_INFO_SI_CP_DMA_COMPUTE: *Value = 1; break;
    case RADEON_INFO_MAX_SCLK: *Value = C->MaxSclkKHz; break;
    case RADEON_INFO_VCE_FW_VERSION:
    case RADEON_INFO_VCE_FB_VERSION: *Value = 0; break;
    case RADEON_INFO_NUM_BYTES_MOVED: *Value = 0; *Size = 8; break;
    case RADEON_INFO_GTT_USAGE: *Value = D->GttUsed; *Size = 8; break;
    case RADEON_INFO_VRAM_USAGE: *Value = D->Used; *Size = 8; break;
    case RADEON_INFO_ACTIVE_CU_COUNT: *Value = C->Simds; break;
    case RADEON_INFO_CURRENT_GPU_TEMP: *Value = 0; break;
    case RADEON_INFO_CURRENT_GPU_SCLK: *Value = C->MaxSclkKHz / 1000; break;
    case RADEON_INFO_CURRENT_GPU_MCLK: *Value = 0; break;
    case RADEON_INFO_VA_UNMAP_WORKING: *Value = 1; break;
    case RADEON_INFO_GPU_RESET_COUNTER: *Value = D->ResetCounter; break;
    default:
        /* CRTC_FROM_ID, VA_START, IB_VM_MAX_SIZE, TIMESTAMP, MAX_SH_PER_SE,
         * the SI/CIK tables and masks, READ_REG */
        return -RDRM_EINVAL;
    }
    return 0;
}
