/* SPDX-License-Identifier: MIT
 * The radeon KMS ABI subset radeonfb implements: command and constant
 * numbers from Linux v6.6 include/uapi/drm/radeon_drm.h, copied verbatim.
 * The structures are the KMS ones that header defines, with __u32/__u64
 * spelled as fixed-width types.
 */
/*
 * Copyright 2000 Precision Insight, Inc., Cedar Park, Texas.
 * Copyright 2000 VA Linux Systems, Inc., Fremont, California.
 * Copyright 2002 Tungsten Graphics, Inc., Cedar Park, Texas.
 * All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * PRECISION INSIGHT AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Authors:
 *    Kevin E. Martin <martin@valinux.com>
 *    Gareth Hughes <gareth@valinux.com>
 *    Keith Whitwell <keith@tungstengraphics.com>
 */
#pragma once

/* drm.h */
#define DRM_IOCTL_GEM_CLOSE_NR 0x09
#define DRM_COMMAND_BASE 0x40

#define DRM_RADEON_GEM_INFO		0x1c
#define DRM_RADEON_GEM_CREATE		0x1d
#define DRM_RADEON_GEM_MMAP		0x1e
#define DRM_RADEON_GEM_SET_DOMAIN	0x23
#define DRM_RADEON_GEM_WAIT_IDLE	0x24
#define DRM_RADEON_CS			0x26
#define DRM_RADEON_INFO			0x27
#define DRM_RADEON_GEM_SET_TILING	0x28
#define DRM_RADEON_GEM_GET_TILING	0x29
#define DRM_RADEON_GEM_BUSY		0x2a
#define DRM_RADEON_GEM_VA		0x2b
#define DRM_RADEON_GEM_OP		0x2c
#define DRM_RADEON_GEM_USERPTR		0x2d
#define RADEON_GEM_DOMAIN_CPU		0x1
#define RADEON_GEM_DOMAIN_GTT		0x2
#define RADEON_GEM_DOMAIN_VRAM		0x4
#define RADEON_GEM_GTT_UC		(1 << 1)
#define RADEON_GEM_GTT_WC		(1 << 2)
#define RADEON_GEM_CPU_ACCESS		(1 << 3)
#define RADEON_GEM_NO_CPU_ACCESS	(1 << 4)
#define RADEON_TILING_MACRO				0x1
#define RADEON_TILING_MICRO				0x2
#define RADEON_TILING_SWAP_16BIT			0x4
#define RADEON_TILING_SWAP_32BIT			0x8
#define RADEON_TILING_SURFACE				0x10
#define RADEON_TILING_MICRO_SQUARE			0x20
#define RADEON_TILING_EG_BANKW_SHIFT			8
#define RADEON_TILING_EG_BANKW_MASK			0xf
#define RADEON_TILING_EG_BANKH_SHIFT			12
#define RADEON_TILING_EG_BANKH_MASK			0xf
#define RADEON_TILING_EG_MACRO_TILE_ASPECT_SHIFT	16
#define RADEON_TILING_EG_MACRO_TILE_ASPECT_MASK		0xf
#define RADEON_TILING_EG_TILE_SPLIT_SHIFT		24
#define RADEON_TILING_EG_TILE_SPLIT_MASK		0xf
#define RADEON_TILING_EG_STENCIL_TILE_SPLIT_SHIFT	28
#define RADEON_TILING_EG_STENCIL_TILE_SPLIT_MASK	0xf
#define RADEON_GEM_OP_GET_INITIAL_DOMAIN	0
#define RADEON_GEM_OP_SET_INITIAL_DOMAIN	1
#define RADEON_CHUNK_ID_RELOCS	0x01
#define RADEON_CHUNK_ID_IB	0x02
#define RADEON_CHUNK_ID_FLAGS	0x03
#define RADEON_CHUNK_ID_CONST_IB	0x04
#define RADEON_CS_KEEP_TILING_FLAGS 0x01
#define RADEON_CS_USE_VM            0x02
#define RADEON_CS_END_OF_FRAME      0x04 /* a hint from userspace which CS is the last one */
#define RADEON_CS_RING_GFX          0
#define RADEON_CS_RING_COMPUTE      1
#define RADEON_CS_RING_DMA          2
#define RADEON_CS_RING_UVD          3
#define RADEON_CS_RING_VCE          4
#define RADEON_RELOC_PRIO_MASK		(0xf << 0)
#define RADEON_INFO_DEVICE_ID		0x00
#define RADEON_INFO_NUM_GB_PIPES	0x01
#define RADEON_INFO_NUM_Z_PIPES 	0x02
#define RADEON_INFO_ACCEL_WORKING	0x03
#define RADEON_INFO_CRTC_FROM_ID	0x04
#define RADEON_INFO_ACCEL_WORKING2	0x05
#define RADEON_INFO_TILING_CONFIG	0x06
#define RADEON_INFO_WANT_HYPERZ		0x07
#define RADEON_INFO_WANT_CMASK		0x08 /* get access to CMASK on r300 */
#define RADEON_INFO_CLOCK_CRYSTAL_FREQ	0x09 /* clock crystal frequency */
#define RADEON_INFO_NUM_BACKENDS	0x0a /* DB/backends for r600+ - need for OQ */
#define RADEON_INFO_NUM_TILE_PIPES	0x0b /* tile pipes for r600+ */
#define RADEON_INFO_FUSION_GART_WORKING	0x0c /* fusion writes to GTT were broken before this */
#define RADEON_INFO_BACKEND_MAP		0x0d /* pipe to backend map, needed by mesa */
#define RADEON_INFO_VA_START		0x0e
#define RADEON_INFO_IB_VM_MAX_SIZE	0x0f
#define RADEON_INFO_MAX_PIPES		0x10
#define RADEON_INFO_TIMESTAMP		0x11
#define RADEON_INFO_MAX_SE		0x12
#define RADEON_INFO_MAX_SH_PER_SE	0x13
#define RADEON_INFO_FASTFB_WORKING	0x14
#define RADEON_INFO_RING_WORKING	0x15
#define RADEON_INFO_SI_TILE_MODE_ARRAY	0x16
#define RADEON_INFO_SI_CP_DMA_COMPUTE	0x17
#define RADEON_INFO_CIK_MACROTILE_MODE_ARRAY	0x18
#define RADEON_INFO_SI_BACKEND_ENABLED_MASK	0x19
#define RADEON_INFO_MAX_SCLK		0x1a
#define RADEON_INFO_VCE_FW_VERSION	0x1b
#define RADEON_INFO_VCE_FB_VERSION	0x1c
#define RADEON_INFO_NUM_BYTES_MOVED	0x1d
#define RADEON_INFO_VRAM_USAGE		0x1e
#define RADEON_INFO_GTT_USAGE		0x1f
#define RADEON_INFO_ACTIVE_CU_COUNT	0x20
#define RADEON_INFO_CURRENT_GPU_TEMP	0x21
#define RADEON_INFO_CURRENT_GPU_SCLK	0x22
#define RADEON_INFO_CURRENT_GPU_MCLK	0x23
#define RADEON_INFO_READ_REG		0x24
#define RADEON_INFO_VA_UNMAP_WORKING	0x25
#define RADEON_INFO_GPU_RESET_COUNTER	0x26

typedef unsigned int rdrm_u32;
typedef unsigned long long rdrm_u64;

struct drm_radeon_gem_info {
	rdrm_u64 gart_size;
	rdrm_u64 vram_size;
	rdrm_u64 vram_visible;
};

struct drm_radeon_gem_create {
	rdrm_u64 size;
	rdrm_u64 alignment;
	rdrm_u32 handle;
	rdrm_u32 initial_domain;
	rdrm_u32 flags;
};

struct drm_radeon_gem_set_tiling {
	rdrm_u32 handle;
	rdrm_u32 tiling_flags;
	rdrm_u32 pitch;
};

struct drm_radeon_gem_get_tiling {
	rdrm_u32 handle;
	rdrm_u32 tiling_flags;
	rdrm_u32 pitch;
};

struct drm_radeon_gem_mmap {
	rdrm_u32 handle;
	rdrm_u32 pad;
	rdrm_u64 offset;
	rdrm_u64 size;
	rdrm_u64 addr_ptr;
};

struct drm_radeon_gem_set_domain {
	rdrm_u32 handle;
	rdrm_u32 read_domains;
	rdrm_u32 write_domain;
};

struct drm_radeon_gem_wait_idle {
	rdrm_u32 handle;
	rdrm_u32 pad;
};

struct drm_radeon_gem_busy {
	rdrm_u32 handle;
	rdrm_u32 domain;
};

struct drm_radeon_gem_op {
	rdrm_u32 handle;
	rdrm_u32 op;
	rdrm_u64 value;
};

struct drm_radeon_cs_reloc {
	rdrm_u32 handle;
	rdrm_u32 read_domains;
	rdrm_u32 write_domain;
	rdrm_u32 flags;
};
