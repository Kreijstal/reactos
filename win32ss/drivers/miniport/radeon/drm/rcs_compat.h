/* SPDX-License-Identifier: MIT
 * The parts of the Linux radeon driver headers (radeon.h, radeon_reg.h,
 * radeon_object.h, r600.h) that the ported command stream checker uses,
 * for the miniport and for the host tests. Structures carry only the
 * fields the checker reads; struct radeon_bo is the miniport's buffer.
 */
/*
 * Copyright 2008 Advanced Micro Devices, Inc.
 * Copyright 2008 Red Hat Inc.
 * Copyright 2009 Jerome Glisse.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 *
 * Authors: Dave Airlie
 *          Alex Deucher
 *          Jerome Glisse
 */
#pragma once

#include "../radeon_family.h"
#include "radeon_drm_abi.h"
#include <stdint.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef int s32;
typedef unsigned long long u64;
typedef long long s64;
#ifndef __cplusplus
#if defined(_MSC_VER) && _MSC_VER < 1800
typedef unsigned char bool;
#define true 1
#define false 0
#else
#include <stdbool.h>
#endif
#endif
#ifndef EINVAL
#define ENOENT 2
#define ENOMEM 12
#define EINVAL 22
#endif

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define upper_32_bits(n) ((u32)(((u64)(n)) >> 32))
#define lower_32_bits(n) ((u32)(n))
#define likely(x) (x)
#define unlikely(x) (x)
#define BUILD_BUG_ON(c) ((void)sizeof(char[1 - 2 * !!(c)]))
#define GFP_KERNEL 0
#define ALIGN(x, a) (((x) + ((a) - 1)) & ~((u64)(a) - 1))
#define round_up(x, y) ((((x) - 1) | ((y) - 1)) + 1)
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#ifndef NULL
#define NULL ((void *)0)
#endif
#undef MAX
#undef MIN

/* Diagnostics go to one sink; the formats are Linux's. The sink is
 * vDbgPrintEx, whose formatter takes C99 %ll, so check them as such: GCC's
 * plain printf archetype means ms_printf on i386 MinGW, which rejects %ll. */
#if defined(__GNUC__) && !defined(__clang__)
void RcsLog(const char *Format, ...) __attribute__((format(gnu_printf, 1, 2)));
#elif defined(__GNUC__)
void RcsLog(const char *Format, ...) __attribute__((format(printf, 1, 2)));
#else
void RcsLog(const char *Format, ...);
#endif
#define DRM_ERROR(...) RcsLog(__VA_ARGS__)
#define DRM_DEBUG(...) ((void)0)
#define dev_warn(dev, ...) ((void)(dev), RcsLog(__VA_ARGS__))
#define dev_warn_ratelimited dev_warn
#define dev_err dev_warn
#define pr_err(...) RcsLog(__VA_ARGS__)
#define printk(...) RcsLog(__VA_ARGS__)

void *RcsZalloc(u64 Size);
void RcsFree(void *Pointer);
#define kzalloc(s, f) RcsZalloc(s)
#define kfree(p) RcsFree(p)

/* radeon_reg.h */
#define RADEON_CP_PACKET_GET_TYPE(h) (((h) >> 30) & 3)
#define RADEON_CP_PACKET_GET_COUNT(h) (((h) >> 16) & 0x3FFF)
#define RADEON_CP_PACKET0_GET_ONE_REG_WR(h) (((h) >> 15) & 1)
#define RADEON_CP_PACKET3_GET_OPCODE(h) (((h) >> 8) & 0xFF)
#define R100_CP_PACKET0_GET_REG(h) (((h) & 0x1FFF) << 2)
#define R600_CP_PACKET0_GET_REG(h) (((h) & 0xFFFF) << 2)
#define RADEON_PACKET_TYPE0 0
#define RADEON_PACKET_TYPE1 1
#define RADEON_PACKET_TYPE2 2
#define RADEON_PACKET_TYPE3 3
#define RADEON_PACKET3_NOP 0x10

/* evergreen_reg.h */
#define EVERGREEN_VLINE_START_END                       0x6b08
#define EVERGREEN_VLINE_STATUS                          0x6bb8
#define EVERGREEN_CRTC0_REGISTER_OFFSET                 (0x6df0 - 0x6df0)
#define EVERGREEN_CRTC1_REGISTER_OFFSET                 (0x79f0 - 0x6df0)
#define EVERGREEN_CRTC2_REGISTER_OFFSET                 (0x105f0 - 0x6df0)
#define EVERGREEN_CRTC3_REGISTER_OFFSET                 (0x111f0 - 0x6df0)
#define EVERGREEN_CRTC4_REGISTER_OFFSET                 (0x11df0 - 0x6df0)
#define EVERGREEN_CRTC5_REGISTER_OFFSET                 (0x129f0 - 0x6df0)
#       define EVERGREEN_ADDR_SURF_BANK_WIDTH_1         0
#       define EVERGREEN_ADDR_SURF_BANK_WIDTH_2         1
#       define EVERGREEN_ADDR_SURF_BANK_WIDTH_4         2
#       define EVERGREEN_ADDR_SURF_BANK_WIDTH_8         3
#       define EVERGREEN_ADDR_SURF_BANK_HEIGHT_1        0
#       define EVERGREEN_ADDR_SURF_BANK_HEIGHT_2        1
#       define EVERGREEN_ADDR_SURF_BANK_HEIGHT_4        2
#       define EVERGREEN_ADDR_SURF_BANK_HEIGHT_8        3
#       define EVERGREEN_ADDR_SURF_MACRO_TILE_ASPECT_1  0
#       define EVERGREEN_ADDR_SURF_MACRO_TILE_ASPECT_2  1
#       define EVERGREEN_ADDR_SURF_MACRO_TILE_ASPECT_4  2
#       define EVERGREEN_ADDR_SURF_MACRO_TILE_ASPECT_8  3

/* The miniport's buffer object (rdrm.h). */
struct radeon_bo;
u64 RcsBoSize(struct radeon_bo *Bo);
static inline u64 radeon_bo_size(struct radeon_bo *bo)
{
	return RcsBoSize(bo);
}

/* radeon.h */
struct radeon_device {
	enum radeon_family family;
	struct {
		struct {
			u32 tile_config;
		} cayman, evergreen;
	} config;
};

struct radeon_bo_list {
	struct radeon_bo *robj;
	u64 gpu_offset;
	unsigned preferred_domains;
	unsigned allowed_domains;
	u32 tiling_flags;
};

struct radeon_cs_chunk {
	u32 length_dw;
	u32 *kdata;
};

struct radeon_ib {
	u32 *ptr;
	u32 length_dw;
};

struct radeon_cs_parser {
	void *dev;
	struct radeon_device *rdev;
	unsigned idx;
	unsigned nrelocs;
	struct radeon_bo_list *relocs;
	struct radeon_cs_chunk *chunk_ib;
	struct radeon_cs_chunk *chunk_relocs;
	struct radeon_ib ib;
	void *track;
	unsigned family;
	u32 cs_flags;
};

static inline u32 radeon_get_ib_value(struct radeon_cs_parser *p, int idx)
{
	struct radeon_cs_chunk *ibc = p->chunk_ib;

	if (ibc->kdata)
		return ibc->kdata[idx];
	return p->ib.ptr[idx];
}

struct radeon_cs_packet {
	unsigned idx;
	unsigned type;
	unsigned reg;
	unsigned opcode;
	int count;
	unsigned one_reg_wr;
};

/* radeon_cs.c */
int radeon_cs_packet_parse(struct radeon_cs_parser *p,
			   struct radeon_cs_packet *pkt,
			   unsigned idx);
bool radeon_cs_packet_next_is_pkt3_nop(struct radeon_cs_parser *p);
void radeon_cs_dump_packet(struct radeon_cs_parser *p,
			   struct radeon_cs_packet *pkt);
int radeon_cs_packet_next_reloc(struct radeon_cs_parser *p,
				struct radeon_bo_list **cs_reloc,
				int nomm);

/* r600.h and r600_cs.c */
bool r600_fmt_is_valid_color(u32 format);
bool r600_fmt_is_valid_texture(u32 format, enum radeon_family family);
int r600_fmt_get_blocksize(u32 format);
int r600_fmt_get_nblocksx(u32 format, u32 w);
int r600_fmt_get_nblocksy(u32 format, u32 h);
unsigned r600_mip_minify(unsigned size, unsigned level);
int r600_cs_common_vline_parse(struct radeon_cs_parser *p,
			       uint32_t *vline_start_end,
			       uint32_t *vline_status);

/* evergreen_cs.c, and evergreen.c */
int evergreen_cs_parse(struct radeon_cs_parser *p);
void evergreen_tiling_fields(unsigned tiling_flags, unsigned *bankw,
			     unsigned *bankh, unsigned *mtaspect,
			     unsigned *tile_split);
