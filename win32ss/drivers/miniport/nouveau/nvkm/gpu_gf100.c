/* SPDX-License-Identifier: MIT
 *
 * GF100-family (GF114) GPU virtual memory, PFIFO and PGRAPH, polled, with
 * nouveau's own ctxsw firmware (fuc/, built from source in Linux).
 *
 * Ported from Linux v6.6 nouveau:
 *   nvkm/subdev/mmu/vmmgf100.c   page directory/table format, invalidate
 *   nvkm/subdev/fb/gf100.c       MMU debug buffers
 *   nvkm/subdev/ltc/{base,gf100}.c  LTC init and ZBC tables
 *   nvkm/subdev/mc/gf100.c       PMC reset bits, unk260
 *   nvkm/engine/fifo/{base,gf100,chan,runl,nv50}.c  PFIFO, channels, runlist
 *   nvkm/engine/gr/{gf100,gf104,ctxgf100,ctxgf104}.c  PGRAPH init, fuc load,
 *                                and golden context generation
 *   nvkm/falcon/v1.c             falcon IMEM/DMEM upload
 * The nvkm object model, memory objects and interrupt handling are replaced
 * by a VRAM page allocator, PRAMIN access and register polling.
 *
 * Copyright 2012 Red Hat Inc.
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
 * Authors: Ben Skeggs
 */
#include "nvkm.h"
#include "nvkm_glue.h"

struct gf100_gr_init {
	u32 addr;
	u8  count;
	u32 pitch;
	u64 data;
};

struct gf100_gr_pack {
	const struct gf100_gr_init *init;
	u32 type;
};

#define pack_for_each_init(init, pack, head)                                   \
	for (pack = head; pack && pack->init; pack++)                          \
		  for (init = pack->init; init && init->count; init++)

/* The tables are verbatim; their packs leave "type" implicitly zero. */
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#include "gr_gf100_tables.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#include "fuc/hubgf100.fuc3.h"
#include "fuc/gpcgf100.fuc3.h"

#define ROP_UNIT(u, r)    (0x410000 + (u) * 0x400 + (r))
#define GPC_BCAST(r)      (0x418000 + (r))
#define GPC_UNIT(t, r)    (0x500000 + (t) * 0x8000 + (r))
#define TPC_UNIT(t, m, r) (0x504000 + (t) * 0x8000 + (m) * 0x800 + (r))

/* ctxgf104.c gf104_grctx */
#define GF104_BUNDLE_SIZE   0x1800
#define GF104_PAGEPOOL_SIZE 0x8000
#define GF104_ATTRIB_NR_MAX 0x324
#define GF104_ATTRIB_NR     0x218
#define CB_RESERVED         0x80000

static u32
nv_hweight32(u32 v)
{
	u32 n = 0;
	for (; v; v &= v - 1)
		n++;
	return n;
}

/******************************************************************************
 * VRAM for kernel objects: a page bitmap, accessed through PRAMIN
 *****************************************************************************/

u64
nv_heap_alloc(struct nv_gpu *gpu, u32 size, u32 align)
{
	u32 pages = (size + 0xfff) >> 12, step = align > 0x1000 ? align >> 12 : 1;
	u32 i, j;

	if (!size || (step & (step - 1)))
		return 0;
	for (i = 0; i + pages <= NV_HEAP_PAGES; i += step) {
		for (j = 0; j < pages; j++)
			if (gpu->heap_map[(i + j) / 32] & BIT((i + j) % 32))
				break;
		if (j == pages) {
			for (j = 0; j < pages; j++)
				gpu->heap_map[(i + j) / 32] |= BIT((i + j) % 32);
			gpu->heap_used += pages;
			return gpu->heap_base + ((u64)i << 12);
		}
	}
	return 0;
}

void
nv_heap_free(struct nv_gpu *gpu, u64 addr, u32 size)
{
	u32 first, pages = (size + 0xfff) >> 12, j;

	if (!addr)
		return;
	first = (u32)((addr - gpu->heap_base) >> 12);
	for (j = 0; j < pages && first + j < NV_HEAP_PAGES; j++) {
		if (gpu->heap_map[(first + j) / 32] & BIT((first + j) % 32)) {
			gpu->heap_map[(first + j) / 32] &= ~BIT((first + j) % 32);
			gpu->heap_used--;
		}
	}
}

void
nv_vram_zero(struct nv_gpu *gpu, u64 addr, u32 size)
{
	u32 i;
	for (i = 0; i < size; i += 4)
		nv_vram_wr32(gpu->disp, addr + i, 0);
}

static void
nv_wo64(struct nv_gpu *gpu, u64 addr, u64 data)
{
	nv_vram_wr32(gpu->disp, addr + 0, (u32)data);
	nv_vram_wr32(gpu->disp, addr + 4, (u32)(data >> 32));
}

/******************************************************************************
 * GPU virtual memory (mmu/vmmgf100.c), 4 KiB pages only
 *****************************************************************************/

#define SPT_SIZE 0x40000 /* 2^15 PTEs of 8 bytes: 128 MiB per PDE */

int
nv_vmm_new(struct nv_gpu *gpu, struct nv_vmm *vmm)
{
	memset(vmm, 0, sizeof(*vmm));
	vmm->pd = nv_heap_alloc(gpu, 0x10000, 0x1000); /* 2^13 PDEs */
	if (!vmm->pd)
		return -ENOMEM;
	nv_vram_zero(gpu, vmm->pd, 0x10000);
	return 0;
}

void
nv_vmm_del(struct nv_gpu *gpu, struct nv_vmm *vmm)
{
	u32 i;
	for (i = 0; i < NV_VMM_PDES; i++)
		nv_heap_free(gpu, vmm->spt[i], SPT_SIZE);
	nv_heap_free(gpu, vmm->pd, 0x10000);
	memset(vmm, 0, sizeof(*vmm));
}

/* gf100_vmm_pgd_pde(): small-page table in VRAM, no big-page table. */
static int
nv_vmm_spt(struct nv_gpu *gpu, struct nv_vmm *vmm, u32 pdei)
{
	u64 pt;

	if (vmm->spt[pdei])
		return 0;
	pt = nv_heap_alloc(gpu, SPT_SIZE, 0x1000);
	if (!pt)
		return -ENOMEM;
	nv_vram_zero(gpu, pt, SPT_SIZE);
	vmm->spt[pdei] = pt;
	nv_wo64(gpu, vmm->pd + pdei * 8, (1ULL << 32) | (pt << 24));
	return 0;
}

/* gf100_mmu_kind(): each storage type, or the uncompressed type it falls
 * back to without compression tags; 0xff is invalid. */
static const u8
gf100_mmu_kind[256] = {
	0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0xff, 0x01, /* 0x00 */
	0x01, 0x01, 0x01, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0x11, 0xff, 0xff, 0xff, 0xff, 0xff, 0x11, /* 0x10 */
	0x11, 0x11, 0x11, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x26, 0x27, /* 0x20 */
	0x28, 0x29, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, /* 0x30 */
	0xff, 0xff, 0x26, 0x27, 0x28, 0x29, 0x26, 0x27,
	0x28, 0x29, 0xff, 0xff, 0xff, 0xff, 0x46, 0xff, /* 0x40 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0x46, 0x46, 0x46, 0x46, 0xff, 0xff, 0xff, /* 0x50 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, /* 0x60 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, /* 0x70 */
	0xff, 0xff, 0xff, 0x7b, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7b, 0x7b, /* 0x80 */
	0x7b, 0x7b, 0xff, 0x8b, 0x8c, 0x8d, 0x8e, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, /* 0x90 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0x8b, 0x8c, 0x8d, 0x8e, 0xa7, /* 0xa0 */
	0xa8, 0xa9, 0xaa, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, /* 0xb0 */
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xa7,
	0xa8, 0xa9, 0xaa, 0xc3, 0xff, 0xff, 0xff, 0xff, /* 0xc0 */
	0xff, 0xff, 0xff, 0xff, 0xfe, 0xfe, 0xc3, 0xc3,
	0xc3, 0xc3, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, /* 0xd0 */
	0xfe, 0xff, 0xff, 0xfe, 0xff, 0xfe, 0xff, 0xfe,
	0xfe, 0xff, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xff, /* 0xe0 */
	0xff, 0xfe, 0xff, 0xfe, 0xff, 0xfe, 0xfe, 0xff,
	0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, /* 0xf0 */
	0xfe, 0xfe, 0xfe, 0xfe, 0xff, 0xfd, 0xfe, 0xff
};

/* gf100_vmm_valid() for 4 KiB pages, which carry no compression tags:
 * the kind a mapping gets, or -1 if kind is not a GF100 storage type. */
int
nv_vmm_kind(u32 kind)
{
	if (kind > 0xff || gf100_mmu_kind[kind] == 0xff)
		return -1;
	return gf100_mmu_kind[kind];
}

/* gf100_vmm_valid() + gf100_vmm_pgt_pte(): kind 0 (pitch), uncompressed. */
int
nv_vmm_map(struct nv_gpu *gpu, struct nv_vmm *vmm, u64 va, u64 addr, u64 size,
	   enum nv_target target, bool priv)
{
	return nv_vmm_map_kind(gpu, vmm, va, addr, size, target, priv, 0);
}

int
nv_vmm_map_kind(struct nv_gpu *gpu, struct nv_vmm *vmm, u64 va, u64 addr, u64 size,
		enum nv_target target, bool priv, u32 kind)
{
	u64 type = BIT(0) | (u64)priv << 1, end = va + size;
	int ret;

	if ((va | addr | size) & 0xfff || !size || end < va || end > NV_VMM_LIMIT ||
	    nv_vmm_kind(kind) != (int)kind)
		return -EINVAL;
	type |= (u64)kind << 36;
	if (target == NV_MEM_HOST)
		type |= 1ULL << 32 /* VOL */ | 2ULL << 33 /* HOST */;
	for (; va < end; va += 0x1000, addr += 0x1000) {
		u32 pdei = (u32)(va >> 27), ptei = (u32)(va >> 12) & 0x7fff;
		ret = nv_vmm_spt(gpu, vmm, pdei);
		if (ret)
			return ret;
		nv_wo64(gpu, vmm->spt[pdei] + ptei * 8, (addr >> 8) | type);
	}
	return 0;
}

/* gf100_vmm_pgt_unmap() */
void
nv_vmm_unmap(struct nv_gpu *gpu, struct nv_vmm *vmm, u64 va, u64 size)
{
	u64 end = va + size;
	for (; va < end && va < NV_VMM_LIMIT; va += 0x1000) {
		u32 pdei = (u32)(va >> 27), ptei = (u32)(va >> 12) & 0x7fff;
		if (vmm->spt[pdei])
			nv_wo64(gpu, vmm->spt[pdei] + ptei * 8, 0);
	}
}

bool
nv_vmm_lookup(struct nv_gpu *gpu, struct nv_vmm *vmm, u64 va, u64 *addr)
{
	u32 pdei = (u32)(va >> 27), ptei = (u32)(va >> 12) & 0x7fff, lo, hi;

	if (va >= NV_VMM_LIMIT || !vmm->spt[pdei])
		return false;
	hi = nv_vram_rd32(gpu->disp, vmm->pd + pdei * 8 + 4);
	if ((hi & 3) != 1 || ((u64)(hi >> 4) << 12) != vmm->spt[pdei])
		return false;
	lo = nv_vram_rd32(gpu->disp, vmm->spt[pdei] + ptei * 8);
	if (!(lo & 1))
		return false;
	*addr = ((u64)(lo >> 4) << 12) + (va & 0xfff);
	return true;
}

/* gf100_vmm_invalidate(PAGE_ALL) for one page directory */
int
nv_vmm_flush(struct nv_gpu *gpu, struct nv_vmm *vmm)
{
	struct nvkm_device *device = gpu->device;

	u64 start;

	nv_flush(gpu->disp);
	/* Looks like maybe a "free flush slots" counter, the
	 * faster you write to 0x100cbc to more it decreases.
	 */
	start = device->hw->nsec(device->ctx);
	while (!(nvkm_rd32(device, 0x100c80) & 0x00ff0000)) {
		if (device->hw->nsec(device->ctx) - start > 2000000000ULL) {
			gpu->flush_timeouts++;
			break;
		}
		udelay_dev(device, 1);
	}
	nvkm_wr32(device, 0x100cb8, (u32)((vmm->pd >> 12) << 4));
	nvkm_wr32(device, 0x100cbc, 0x80000000 | 0x00000001);
	/* Wait for flush to be queued? As in Linux, a timeout is not fatal. */
	if (!nvkm_wait(device, 0x100c80, 0x00008000, 0x00008000, 2000 * 1000))
		gpu->flush_timeouts++;
	return 0;
}

/* gf100_vmm_join() */
static void
nv_vmm_join(struct nv_gpu *gpu, struct nv_vmm *vmm, u64 inst)
{
	nv_wo64(gpu, inst + 0x200, vmm->pd);
	nv_wo64(gpu, inst + 0x208, NV_VMM_LIMIT - 1);
}

/******************************************************************************
 * PMC, FB, LTC
 *****************************************************************************/

#define PMC_FIFO 0x00000100
#define PMC_GR   0x00001000

/* gf100_mc_unk260() */
static void
nv_mc_unk260(struct nv_gpu *gpu, u32 data)
{
	nvkm_wr32(gpu->device, 0x000260, data);
}

/* nvkm_mc_reset(): disable, then enable the units. */
static void
nv_mc_reset(struct nv_gpu *gpu, u32 mask)
{
	struct nvkm_device *device = gpu->device;
	nvkm_mask(device, 0x000200, mask, 0x00000000);
	nvkm_rd32(device, 0x000200);
	nvkm_mask(device, 0x000200, mask, mask);
	nvkm_rd32(device, 0x000200);
}

/* gf100_ltc_oneinit() without tag RAM (no compressed kinds are used),
 * nvkm_ltc_init() and gf100_ltc_init(). */
static void
nv_ltc_init(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	const u32 parts = nvkm_rd32(device, 0x022438);
	const u32 mask = nvkm_rd32(device, 0x022554);
	const u32 slice = nvkm_rd32(device, 0x17e8dc) >> 28;
	const u32 zero[4] = { 0, 0, 0, 0 };
	u32 lpg128, i;

	gpu->ltc_nr = 0;
	for (i = 0; i < parts && i < 32; i++) {
		if (!(mask & (1 << i)))
			gpu->ltc_nr++;
	}
	gpu->lts_nr = slice;

	/* gf100_ltc_zbc_clear_color/depth for entries 1..15 */
	for (i = 1; i <= 15; i++) {
		nvkm_mask(device, 0x17ea44, 0x0000000f, i);
		nvkm_wr32(device, 0x17ea48, zero[0]);
		nvkm_wr32(device, 0x17ea4c, zero[1]);
		nvkm_wr32(device, 0x17ea50, zero[2]);
		nvkm_wr32(device, 0x17ea54, zero[3]);
	}
	for (i = 1; i <= 15; i++) {
		nvkm_mask(device, 0x17ea44, 0x0000000f, i);
		nvkm_wr32(device, 0x17ea58, 0);
	}

	lpg128 = !(nvkm_rd32(device, 0x100c80) & 0x00000001);
	nvkm_mask(device, 0x17e820, 0x00100000, 0x00000000); /* INTR_EN &= ~0x10 */
	nvkm_wr32(device, 0x17e8d8, gpu->ltc_nr);
	nvkm_wr32(device, 0x17e8d4, 0); /* tag_base: no tag RAM */
	nvkm_mask(device, 0x17e8c0, 0x00000002, lpg128 ? 0x00000002 : 0x00000000);
}

/******************************************************************************
 * PFIFO (engine/fifo/gf100.c)
 *****************************************************************************/

/* gf100_fifo_runq_nr(): number of PBDMAs from the valid enable bits. */
static u32
nv_fifo_runq_mask(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	u32 save;

	save = nvkm_mask(device, 0x000204, 0xffffffff, 0xffffffff);
	save = nvkm_mask(device, 0x000204, 0xffffffff, save);
	return save;
}

static int
nv_fifo_init(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	u32 nr = nv_hweight32(nv_fifo_runq_mask(gpu)), mask, i;

	if (!nr || nr > 3)
		return -ENODEV;
	mask = (1 << nr) - 1;
	gpu->pbdma_mask = mask;

	/* nvkm_fifo_oneinit(): USERD for every channel, mapped through BAR1. */
	gpu->userd = nv_heap_alloc(gpu, NV_GPU_CHIDS * 0x1000, 0x1000);
	gpu->runl[0] = nv_heap_alloc(gpu, 0x1000, 0x1000);
	gpu->runl[1] = nv_heap_alloc(gpu, 0x1000, 0x1000);
	if (!gpu->userd || !gpu->runl[0] || !gpu->runl[1])
		return -ENOMEM;
	nv_vram_zero(gpu, gpu->userd, NV_GPU_CHIDS * 0x1000);
	if (nv_bar1_map(gpu->disp, gpu->userd_bar1, gpu->userd, NV_GPU_CHIDS * 0x1000))
		return -ENOSPC;

	/* gf100_fifo_init_pbdmas() */
	nvkm_wr32(device, 0x000204, mask);
	nvkm_wr32(device, 0x002204, mask);
	if ((mask & 7) == 7) {
		nvkm_wr32(device, 0x002208, ~(1 << 0)); /* PGRAPH */
		nvkm_wr32(device, 0x00220c, ~(1 << 1)); /* PVP */
		nvkm_wr32(device, 0x002210, ~(1 << 1)); /* PMSPP */
		nvkm_wr32(device, 0x002214, ~(1 << 1)); /* PMSVLD */
		nvkm_wr32(device, 0x002218, ~(1 << 2)); /* PCE0 */
		nvkm_wr32(device, 0x00221c, ~(1 << 1)); /* PCE1 */
	}
	nvkm_mask(device, 0x002a04, 0xbfffffff, 0xbfffffff);

	/* gf100_runq_init() */
	for (i = 0; i < nr; i++) {
		nvkm_mask(device, 0x04013c + (i * 0x2000), 0x10000100, 0x00000000);
		nvkm_wr32(device, 0x040108 + (i * 0x2000), 0xffffffff); /* INTR */
		nvkm_wr32(device, 0x04010c + (i * 0x2000), 0xfffffeff); /* INTREN */
	}

	/* gf100_fifo_init(). PMC 0x000140 stays 0: nothing reaches the CPU. */
	nvkm_mask(device, 0x002200, 0x00000001, 0x00000001);
	nvkm_wr32(device, 0x002254, 0x10000000 | gpu->userd_bar1 >> 12);
	nvkm_wr32(device, 0x002100, 0xffffffff);
	nvkm_wr32(device, 0x002140, 0x7fffffff);
	nvkm_wr32(device, 0x002628, 0x00000001); /* ENGINE_INTR_EN */
	return 0;
}

/* nv50_runl_update() + gf100_runl_insert_chan/commit + nv50_runl_wait */
static int
nv_runl_update(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	u64 mem;
	u32 count = 0, i;

	gpu->runl_cur ^= 1;
	mem = gpu->runl[gpu->runl_cur];
	for (i = 0; i < NV_GPU_CHIDS; i++) {
		struct nv_chan *chan = gpu->chans[i];
		if (!chan || !chan->listed)
			continue;
		nv_vram_wr32(gpu->disp, mem + count * 8 + 0, chan->id);
		nv_vram_wr32(gpu->disp, mem + count * 8 + 4, 0x00000004);
		count++;
	}
	nv_flush(gpu->disp);
	nvkm_wr32(device, 0x002270, (0 << 28) | (u32)(mem >> 12));
	nvkm_wr32(device, 0x002274, 0x01f00000 | count);
	if (!nvkm_wait(device, 0x00227c, 0x00100000, 0x00000000, 2000 * 1000))
		return -ETIMEDOUT;
	return 0;
}

/* gf100_chan_ramfc_write(), devm 0xfff, priv false */
static void
nv_chan_ramfc(struct nv_gpu *gpu, struct nv_chan *chan)
{
	const u64 userd = gpu->userd + chan->id * 0x1000;
	struct nv_disp *disp = gpu->disp;
	u64 inst = chan->inst;
	u32 limit2 = 0, n;

	for (n = chan->gpfifo_nr; n > 1; n >>= 1)
		limit2++;
	nv_vram_wr32(disp, inst + 0x08, (u32)userd);
	nv_vram_wr32(disp, inst + 0x0c, (u32)(userd >> 32));
	nv_vram_wr32(disp, inst + 0x10, 0x0000face);
	nv_vram_wr32(disp, inst + 0x30, 0xfffff902);
	nv_vram_wr32(disp, inst + 0x48, (u32)chan->gpfifo_va);
	nv_vram_wr32(disp, inst + 0x4c, (u32)(chan->gpfifo_va >> 32) | (limit2 << 16));
	nv_vram_wr32(disp, inst + 0x54, 0x00000002);
	nv_vram_wr32(disp, inst + 0x84, 0x20400000);
	nv_vram_wr32(disp, inst + 0x94, 0x30000000 | 0xfff);
	nv_vram_wr32(disp, inst + 0x9c, 0x00000100);
	nv_vram_wr32(disp, inst + 0xa4, 0x1f1f1f1f);
	nv_vram_wr32(disp, inst + 0xa8, 0x1f1f1f1f);
	nv_vram_wr32(disp, inst + 0xac, 0x0000001f);
	nv_vram_wr32(disp, inst + 0xb8, 0xf8000000);
	nv_vram_wr32(disp, inst + 0xf8, 0x10003080); /* 0x002310 */
	nv_vram_wr32(disp, inst + 0xfc, 0x10000010); /* 0x002350 */
}

/* gf100_chan_userd_clear() */
static void
nv_chan_userd_clear(struct nv_gpu *gpu, struct nv_chan *chan)
{
	static const u16 regs[] = { 0x40, 0x44, 0x48, 0x4c, 0x50, 0x58, 0x5c, 0x60, 0x88, 0x8c };
	const u64 userd = gpu->userd + chan->id * 0x1000;
	u32 i;
	for (i = 0; i < ARRAY_SIZE(regs); i++)
		nv_vram_wr32(gpu->disp, userd + regs[i], 0);
}

int
nv_chan_new(struct nv_gpu *gpu, struct nv_chan *chan, u64 gpfifo_va, u32 gpfifo_nr)
{
	int id, ret;

	memset(chan, 0, sizeof(*chan));
	chan->id = -1;
	if (!gpfifo_nr || (gpfifo_nr & (gpfifo_nr - 1)) || (gpfifo_va & 0xfff))
		return -EINVAL;
	for (id = 0; id < NV_GPU_CHIDS && gpu->chans[id]; id++)
		;
	if (id == NV_GPU_CHIDS)
		return -ENOSPC;
	ret = nv_vmm_new(gpu, &chan->vmm);
	if (ret)
		return ret;
	chan->inst = nv_heap_alloc(gpu, 0x1000, 0x1000);
	if (!chan->inst) {
		nv_vmm_del(gpu, &chan->vmm);
		return -ENOMEM;
	}
	chan->id = id;
	chan->gpfifo_va = gpfifo_va;
	chan->gpfifo_nr = gpfifo_nr;
	gpu->chans[id] = chan;

	/* gf100_chan_inst: zeroed, joined to the VM */
	nv_vram_zero(gpu, chan->inst, 0x1000);
	nv_vmm_join(gpu, &chan->vmm, chan->inst);
	nv_chan_userd_clear(gpu, chan);
	nv_chan_ramfc(gpu, chan);
	nv_flush(gpu->disp);
	return 0;
}

/* nvkm_uchan_init(): bind, allow (start), insert in the runlist */
int
nv_chan_start(struct nv_gpu *gpu, struct nv_chan *chan)
{
	struct nvkm_device *device = gpu->device;

	nv_flush(gpu->disp);
	nvkm_wr32(device, 0x003000 + (chan->id * 8), 0xc0000000 | (u32)(chan->inst >> 12));
	chan->bound = true;
	nvkm_wr32(device, 0x003004 + (chan->id * 8), 0x001f0001);
	chan->started = true;
	chan->listed = true;
	return nv_runl_update(gpu);
}

/* gf100_fifo_intr_engine(), as gf100_chan_unbind() calls it */
static void
nv_fifo_intr_engine(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	u32 mask = nvkm_rd32(device, 0x0025a4), unit;

	for (unit = 0; unit < 32; unit++) {
		if (mask & BIT(unit)) {
			u32 intr = nvkm_rd32(device, 0x0025a8 + (unit * 0x04));
			nvkm_wr32(device, 0x0025a8 + (unit * 0x04), intr);
		}
	}
}

/* nvkm_uchan_fini(): block (stop), remove with preempt, unbind */
int
nv_chan_stop(struct nv_gpu *gpu, struct nv_chan *chan)
{
	struct nvkm_device *device = gpu->device;
	int ret = 0;

	if (chan->id < 0)
		return 0;
	if (chan->started) {
		nvkm_mask(device, 0x003004 + (chan->id * 8), 0x00000001, 0x00000000);
		chan->started = false;
	}
	if (chan->listed) {
		nvkm_wr32(device, 0x002634, chan->id);
		if (!nvkm_wait(device, 0x002634, 0x00100000, 0x00000000, 2000 * 1000))
			ret = -ETIMEDOUT;
		chan->listed = false;
		if (nv_runl_update(gpu))
			ret = -ETIMEDOUT;
	}
	if (chan->bound) {
		nv_fifo_intr_engine(gpu);
		nvkm_wr32(device, 0x003000 + (chan->id * 8), 0x00000000);
		chan->bound = false;
	}
	return ret;
}

void
nv_chan_del(struct nv_gpu *gpu, struct nv_chan *chan)
{
	if (chan->id < 0)
		return;
	nv_heap_free(gpu, chan->mmio, 0x1000);
	nv_heap_free(gpu, chan->grctx, gpu->size);
	nv_heap_free(gpu, chan->inst, 0x1000);
	nv_vmm_del(gpu, &chan->vmm);
	gpu->chans[chan->id] = NULL;
	chan->id = -1;
}

void
nv_chan_kick(struct nv_gpu *gpu, struct nv_chan *chan, u32 put)
{
	nv_flush(gpu->disp);
	gpu->device->hw->bar1_wr32(gpu->device->ctx,
				   gpu->userd_bar1 + chan->id * 0x1000 + 0x8c, put);
}

u32
nv_chan_get(struct nv_gpu *gpu, struct nv_chan *chan)
{
	return gpu->device->hw->bar1_rd32(gpu->device->ctx,
					  gpu->userd_bar1 + chan->id * 0x1000 + 0x88);
}

bool
nv_gpu_faulted(struct nv_gpu *gpu, struct nv_gpu_fault *f)
{
	struct nvkm_device *device = gpu->device;
	u32 i;

	memset(f, 0, sizeof(*f));
	f->fifo_intr = nvkm_rd32(device, 0x002100);
	f->mmu_units = nvkm_rd32(device, 0x00259c);
	f->pbdma_intr = nvkm_rd32(device, 0x0025a0);
	f->gr_intr = nvkm_rd32(device, 0x400100);
	f->gr_status = nvkm_rd32(device, 0x400700);
	f->engine_status = nvkm_rd32(device, 0x002640);
	for (i = 0; i < 32; i++) {
		if (f->mmu_units & BIT(i)) {
			f->unit = i;
			f->inst = nvkm_rd32(device, 0x002800 + i * 0x10);
			f->addr = nvkm_rd32(device, 0x002804 + i * 0x10) |
				  (u64)nvkm_rd32(device, 0x002808 + i * 0x10) << 32;
			f->type = nvkm_rd32(device, 0x00280c + i * 0x10);
			break;
		}
	}
	for (i = 0; i < 3; i++) {
		if (f->pbdma_intr & BIT(i)) {
			f->pbdma_stat = nvkm_rd32(device, 0x040108 + i * 0x2000);
			f->pbdma_addr = nvkm_rd32(device, 0x0400c0 + i * 0x2000);
			f->pbdma_data = nvkm_rd32(device, 0x0400c4 + i * 0x2000);
			break;
		}
	}
	/* Bit 0x80000000 is the non-stall engine interrupt (fences). */
	return (f->fifo_intr & 0x7fffffff) || f->mmu_units || f->pbdma_intr || f->gr_intr;
}

/*
 * gf100_fifo_intr_pbdma(), polled. A method on a subchannel with no engine
 * (EMPTY_SUBC) is a software method: sw() decides whether the channel's
 * software object takes it, as nvkm_sw_mthd() does. Taken or not, the
 * method is skipped (0x80600008) so the channel moves on; the return value
 * is the number of PBDMA errors no one handled, and *chid the channel of
 * the last of them.
 */
u32
nv_fifo_pbdma_intr(struct nv_gpu *gpu, bool (*sw)(void *ctx, int chid, u32 subc, u32 mthd,
						  u32 data), void *ctx, int *chid)
{
	struct nvkm_device *device = gpu->device;
	u32 mask = nvkm_rd32(device, 0x0025a0), unit, bad = 0;

	for (unit = 0; unit < 32; unit++) {
		u32 stat, addr, data, subc, mthd, show;
		int id;

		if (!(mask & BIT(unit)))
			continue;
		stat = nvkm_rd32(device, 0x040108 + (unit * 0x2000));
		addr = nvkm_rd32(device, 0x0400c0 + (unit * 0x2000));
		data = nvkm_rd32(device, 0x0400c4 + (unit * 0x2000));
		id = (int)(nvkm_rd32(device, 0x040120 + (unit * 0x2000)) & 0x7f);
		subc = (addr & 0x00070000) >> 16;
		mthd = (addr & 0x00003ffc);
		show = stat;
		if ((stat & 0x00800000) && sw && sw(ctx, id, subc, mthd, data))
			show &= ~0x00800000;
		if (show) {
			nvkm_error(&device->subdev, "PBDMA%u: %08x ch %d subc %u mthd %04x data %08x\n",
				   unit, show, id, subc, mthd, data);
			bad++;
			if (chid)
				*chid = id;
		}
		nvkm_wr32(device, 0x0400c0 + (unit * 0x2000), 0x80600008);
		nvkm_wr32(device, 0x040108 + (unit * 0x2000), stat);
	}
	if (mask) {
		nvkm_wr32(device, 0x0025a0, mask);
		nvkm_wr32(device, 0x002100, 0x20000000);
	}
	return bad;
}

/******************************************************************************
 * PGRAPH (engine/gr/gf100.c, gf104.c)
 *****************************************************************************/

static void
gf100_gr_mmio(struct nv_gpu *gpu, const struct gf100_gr_pack *p)
{
	struct nvkm_device *device = gpu->device;
	const struct gf100_gr_pack *pack;
	const struct gf100_gr_init *init;

	pack_for_each_init(init, pack, p) {
		u32 next = init->addr + init->count * init->pitch;
		u32 addr = init->addr;
		while (addr < next) {
			nvkm_wr32(device, addr, (u32)init->data);
			addr += init->pitch;
		}
	}
}

/* Wait until GR goes idle: disabled in PMC, or neither busy nor in a
 * context switch (gf100_engn_chsw on engine 0). */
static int
gf100_gr_wait_idle(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	u64 start = device->hw->nsec(device->ctx);
	bool gr_enabled, ctxsw_active, gr_busy;

	do {
		u32 stat;
		/* required to make sure FIFO_ENGINE_STATUS (0x2640) is up-to-date */
		nvkm_rd32(device, 0x400700);
		gr_enabled = nvkm_rd32(device, 0x200) & 0x1000;
		stat = nvkm_rd32(device, 0x002640);
		ctxsw_active = (stat & 0x10000000) && (stat & 0x00005000);
		gr_busy = nvkm_rd32(device, 0x40060c) & 0x1;
		if (!gr_enabled || (!gr_busy && !ctxsw_active))
			return 0;
		udelay_dev(device, 1);
	} while (device->hw->nsec(device->ctx) - start < 2000000000ULL);

	nvkm_error(&device->subdev, "wait for idle timeout (en: %d, ctxsw: %d, busy: %d)\n",
		   gr_enabled, ctxsw_active, gr_busy);
	return -EAGAIN;
}

static void
gf100_gr_icmd(struct nv_gpu *gpu, const struct gf100_gr_pack *p)
{
	struct nvkm_device *device = gpu->device;
	const struct gf100_gr_pack *pack;
	const struct gf100_gr_init *init;
	u64 data = 0;

	nvkm_wr32(device, 0x400208, 0x80000000);

	pack_for_each_init(init, pack, p) {
		u32 next = init->addr + init->count * init->pitch;
		u32 addr = init->addr;

		if ((pack == p && init == p->init) || data != init->data) {
			nvkm_wr32(device, 0x400204, (u32)init->data);
			if (pack->type == 64)
				nvkm_wr32(device, 0x40020c, (u32)(init->data >> 32));
			data = init->data;
		}

		while (addr < next) {
			nvkm_wr32(device, 0x400200, addr);
			/**
			 * Wait for GR to go idle after submitting a
			 * GO_IDLE bundle
			 */
			if ((addr & 0xffff) == 0xe100)
				gf100_gr_wait_idle(gpu);
			nvkm_wait(device, 0x400700, 0x00000004, 0x00000000, 2000 * 1000);
			addr += init->pitch;
		}
	}

	nvkm_wr32(device, 0x400208, 0x00000000);
}

static void
gf100_gr_mthd(struct nv_gpu *gpu, const struct gf100_gr_pack *p)
{
	struct nvkm_device *device = gpu->device;
	const struct gf100_gr_pack *pack;
	const struct gf100_gr_init *init;
	u32 data = 0;

	pack_for_each_init(init, pack, p) {
		u32 ctrl = 0x80000000 | pack->type;
		u32 next = init->addr + init->count * init->pitch;
		u32 addr = init->addr;

		if ((pack == p && init == p->init) || data != init->data) {
			nvkm_wr32(device, 0x40448c, (u32)init->data);
			data = (u32)init->data;
		}

		while (addr < next) {
			nvkm_wr32(device, 0x404488, ctrl | (addr << 14));
			addr += init->pitch;
		}
	}
}

/* gf100_gr_oneinit() + gf100_gr_oneinit_tiles() + gf100_gr_oneinit_sm_id() */
static int
gf100_gr_oneinit(struct nv_gpu *gpu)
{
	static const u8 primes[] = {
		3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61
	};
	struct nvkm_device *device = gpu->device;
	int init_frac[NV_GPU_GPCS], init_err[NV_GPU_GPCS], run_err[NV_GPU_GPCS], i, j;
	u32 mul_factor, comm_denom, gpc, tpc;
	u8 gpc_map[NV_GPU_GPCS];
	bool sorted;

	gpu->rop_nr = (nvkm_rd32(device, 0x409604) & 0x001f0000) >> 16;
	gpu->gpc_nr = nvkm_rd32(device, 0x409604) & 0x0000001f;
	if (!gpu->gpc_nr || gpu->gpc_nr > NV_GPU_GPCS)
		return -ENODEV;
	gpu->tpc_max = gpu->tpc_total = 0;
	for (i = 0; i < (int)gpu->gpc_nr; i++) {
		u32 n = nvkm_rd32(device, GPC_UNIT(i, 0x2608));
		if (!n || n > NV_GPU_TPCS)
			return -ENODEV;
		gpu->tpc_nr[i] = (u8)n;
		gpu->tpc_max = max(gpu->tpc_max, n);
		gpu->tpc_total += n;
	}
	/* gf100_grctx_alpha_beta_map has rows up to 16 TPCs. */
	if (gpu->tpc_total > 16)
		return -ENODEV;

	switch (gpu->tpc_total) {
	case 15: gpu->screen_tile_row_offset = 0x06; break;
	case 14: gpu->screen_tile_row_offset = 0x05; break;
	case 13: gpu->screen_tile_row_offset = 0x02; break;
	case 11: gpu->screen_tile_row_offset = 0x07; break;
	case 10: gpu->screen_tile_row_offset = 0x06; break;
	case  7:
	case  5: gpu->screen_tile_row_offset = 0x01; break;
	case  3: gpu->screen_tile_row_offset = 0x02; break;
	case  2:
	case  1: gpu->screen_tile_row_offset = 0x01; break;
	default: gpu->screen_tile_row_offset = 0x03;
		for (i = 0; i < (int)ARRAY_SIZE(primes); i++) {
			if (gpu->tpc_total % primes[i]) {
				gpu->screen_tile_row_offset = primes[i];
				break;
			}
		}
		break;
	}

	/* Sort GPCs by TPC count, highest-to-lowest. */
	for (i = 0; i < (int)gpu->gpc_nr; i++)
		gpc_map[i] = (u8)i;
	sorted = false;
	while (!sorted) {
		for (sorted = true, i = 0; i < (int)gpu->gpc_nr - 1; i++) {
			if (gpu->tpc_nr[gpc_map[i + 1]] > gpu->tpc_nr[gpc_map[i + 0]]) {
				u8 swap = gpc_map[i];
				gpc_map[i + 0] = gpc_map[i + 1];
				gpc_map[i + 1] = swap;
				sorted = false;
			}
		}
	}

	/* Determine tile->GPC mapping */
	memset(gpu->tile, 0xff, sizeof(gpu->tile));
	mul_factor = gpu->gpc_nr * gpu->tpc_max;
	if (mul_factor & 1)
		mul_factor = 2;
	else
		mul_factor = 1;
	comm_denom = gpu->gpc_nr * gpu->tpc_max * mul_factor;
	for (i = 0; i < (int)gpu->gpc_nr; i++) {
		init_frac[i] = gpu->tpc_nr[gpc_map[i]] * gpu->gpc_nr * mul_factor;
		init_err[i] = i * gpu->tpc_max * mul_factor - comm_denom/2;
		run_err[i] = init_frac[i] + init_err[i];
	}
	for (i = 0; i < (int)gpu->tpc_total;) {
		for (j = 0; j < (int)gpu->gpc_nr; j++) {
			if ((run_err[j] * 2) >= (int)comm_denom) {
				gpu->tile[i++] = gpc_map[j];
				run_err[j] += init_frac[j] - comm_denom;
			} else {
				run_err[j] += init_frac[j];
			}
		}
	}

	gpu->sm_nr = 0;
	for (tpc = 0; tpc < gpu->tpc_max; tpc++) {
		for (gpc = 0; gpc < gpu->gpc_nr; gpc++) {
			if (tpc < gpu->tpc_nr[gpc]) {
				gpu->sm[gpu->sm_nr].gpc = (u8)gpc;
				gpu->sm[gpu->sm_nr].tpc = (u8)tpc;
				gpu->sm_nr++;
			}
		}
	}

	/* Global context buffers */
	gpu->pagepool = nv_heap_alloc(gpu, GF104_PAGEPOOL_SIZE, 0x100);
	gpu->bundle_cb = nv_heap_alloc(gpu, GF104_BUNDLE_SIZE, 0x100);
	gpu->attrib_cb = nv_heap_alloc(gpu, 0x20 * GF104_ATTRIB_NR_MAX * gpu->tpc_total, 0x1000);
	if (!gpu->pagepool || !gpu->bundle_cb || !gpu->attrib_cb)
		return -ENOMEM;
	return 0;
}

/* nvkm_falcon_v1_load_dmem/imem, port 0 */
static void
nv_falcon_load_dmem(struct nv_gpu *gpu, u32 falcon, const u32 *data, u32 size)
{
	u32 i;
	nvkm_wr32(gpu->device, falcon + 0x1c0, 0 | (0x1 << 24));
	for (i = 0; i < size / 4; i++)
		nvkm_wr32(gpu->device, falcon + 0x1c4, data[i]);
}

static void
nv_falcon_load_imem(struct nv_gpu *gpu, u32 falcon, const u32 *data, u32 size)
{
	u32 i, tag = 0;
	nvkm_wr32(gpu->device, falcon + 0x180, 0 | BIT(24));
	for (i = 0; i < size / 4; i++) {
		/* write new tag every 256B */
		if ((i & 0x3f) == 0)
			nvkm_wr32(gpu->device, falcon + 0x188, tag++);
		nvkm_wr32(gpu->device, falcon + 0x184, data[i]);
	}
	/* code must be padded to 0x40 words */
	for (; i & 0x3f; i++)
		nvkm_wr32(gpu->device, falcon + 0x184, 0);
}

static void
gf100_gr_init_csdata(struct nv_gpu *gpu, const struct gf100_gr_pack *pack,
		     u32 falcon, u32 starstar, u32 base)
{
	struct nvkm_device *device = gpu->device;
	const struct gf100_gr_pack *iter;
	const struct gf100_gr_init *init;
	u32 addr = ~0, prev = ~0, xfer = 0;
	u32 star, temp;

	nvkm_wr32(device, falcon + 0x01c0, 0x02000000 + starstar);
	star = nvkm_rd32(device, falcon + 0x01c4);
	temp = nvkm_rd32(device, falcon + 0x01c4);
	if (temp > star)
		star = temp;
	nvkm_wr32(device, falcon + 0x01c0, 0x01000000 + star);

	pack_for_each_init(init, iter, pack) {
		u32 head = init->addr - base;
		u32 tail = head + init->count * init->pitch;
		while (head < tail) {
			if (head != prev + 4 || xfer >= 32) {
				if (xfer) {
					u32 data = ((--xfer << 26) | addr);
					nvkm_wr32(device, falcon + 0x01c4, data);
					star += 4;
				}
				addr = head;
				xfer = 0;
			}
			prev = head;
			xfer = xfer + 1;
			head = head + init->pitch;
		}
	}

	nvkm_wr32(device, falcon + 0x01c4, (--xfer << 26) | addr);
	nvkm_wr32(device, falcon + 0x01c0, 0x01000004 + starstar);
	nvkm_wr32(device, falcon + 0x01c4, star + 4);
}

/* gf100_gr_init_ctxctl_int(): nouveau's own HUB and GPC microcode */
static int
gf100_gr_init_ctxctl_int(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;

	/* load HUB microcode */
	nv_mc_unk260(gpu, 0);
	nv_falcon_load_dmem(gpu, 0x409000, gf100_grhub_data, sizeof(gf100_grhub_data));
	nv_falcon_load_imem(gpu, 0x409000, gf100_grhub_code, sizeof(gf100_grhub_code));

	/* load GPC microcode */
	nv_falcon_load_dmem(gpu, 0x41a000, gf100_grgpc_data, sizeof(gf100_grgpc_data));
	nv_falcon_load_imem(gpu, 0x41a000, gf100_grgpc_code, sizeof(gf100_grgpc_code));
	nv_mc_unk260(gpu, 1);

	/* load register lists */
	gf100_gr_init_csdata(gpu, gf100_grctx_pack_hub, 0x409000, 0x000, 0x000000);
	gf100_gr_init_csdata(gpu, gf100_grctx_pack_gpc_0, 0x41a000, 0x000, 0x418000);
	gf100_gr_init_csdata(gpu, gf100_grctx_pack_gpc_1, 0x41a000, 0x000, 0x418000);
	gf100_gr_init_csdata(gpu, gf104_grctx_pack_tpc, 0x41a000, 0x004, 0x419800);
	gf100_gr_init_csdata(gpu, NULL, 0x41a000, 0x008, 0x41be00);

	/* start HUB ucode running, it'll init the GPCs */
	nvkm_wr32(device, 0x40910c, 0x00000000);
	nvkm_wr32(device, 0x409100, 0x00000002);
	if (!nvkm_wait(device, 0x409800, 0x80000000, 0x80000000, 2000 * 1000)) {
		nvkm_error(&device->subdev, "fuc HUB did not start: 0x409800 %08x "
			   "0x409100 %08x 0x41a100 %08x\n", nvkm_rd32(device, 0x409800),
			   nvkm_rd32(device, 0x409100), nvkm_rd32(device, 0x41a100));
		return -EBUSY;
	}

	gpu->size = nvkm_rd32(device, 0x409804);
	if (!gpu->size || gpu->size > 0x100000 || (gpu->size & 0xff))
		return -EIO;
	return 0;
}

/* gf100_gr_zbc_init() with gf100_gr_zbc_color_get/depth_get */
static void
gf100_gr_zbc_init(struct nv_gpu *gpu)
{
	static const u32 zero[] = { 0x00000000, 0x00000000, 0x00000000, 0x00000000,
				    0x00000000, 0x00000000, 0x00000000, 0x00000000 };
	static const u32 one[] = { 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000,
				   0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };
	static const u32 f32_1[] = { 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000,
				     0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000 };
	static const struct { u32 format; const u32 *v; } colors[] = {
		{ 1, zero }, { 2, one }, { 4, zero }, { 4, f32_1 },
	};
	static const u32 depths[] = { 0x00000000, 0x3f800000 };
	struct nvkm_device *device = gpu->device;
	u32 i, zbc;

	/* Entries 1..4: colours, 1..2: depths; the rest stay cleared. */
	for (zbc = 1; zbc <= 15; zbc++) {
		const u32 *ds = NULL, *l2 = NULL;
		u32 format = 0;
		if (zbc <= ARRAY_SIZE(colors)) {
			format = colors[zbc - 1].format;
			ds = &colors[zbc - 1].v[0];
			l2 = &colors[zbc - 1].v[4];
			/* nvkm_ltc_zbc_color_get() */
			nvkm_mask(device, 0x17ea44, 0x0000000f, zbc);
			for (i = 0; i < 4; i++)
				nvkm_wr32(device, 0x17ea48 + i * 4, l2[i]);
		}
		gpu->zbc_color_fmt[zbc] = format;
		if (format) {
			nvkm_wr32(device, 0x405804, ds[0]);
			nvkm_wr32(device, 0x405808, ds[1]);
			nvkm_wr32(device, 0x40580c, ds[2]);
			nvkm_wr32(device, 0x405810, ds[3]);
		}
		nvkm_wr32(device, 0x405814, format);
		nvkm_wr32(device, 0x405820, zbc);
		nvkm_wr32(device, 0x405824, 0x00000004); /* TRIGGER | WRITE | COLOR */
	}
	for (zbc = 1; zbc <= 15; zbc++) {
		u32 format = zbc <= ARRAY_SIZE(depths) ? 1 : 0;
		if (format) {
			nvkm_mask(device, 0x17ea44, 0x0000000f, zbc);
			nvkm_wr32(device, 0x17ea58, depths[zbc - 1]);
			nvkm_wr32(device, 0x405818, depths[zbc - 1]);
		}
		gpu->zbc_depth_fmt[zbc] = format;
		nvkm_wr32(device, 0x40581c, format);
		nvkm_wr32(device, 0x405820, zbc);
		nvkm_wr32(device, 0x405824, 0x00000005); /* TRIGGER | WRITE | DEPTH */
	}
}

static void
gf100_gr_init_num_tpc_per_gpc(struct nv_gpu *gpu, bool pd, bool ds)
{
	struct nvkm_device *device = gpu->device;
	u32 gpc, i, j, data;

	for (gpc = 0, i = 0; i < 4; i++) {
		for (data = 0, j = 0; j < 8 && gpc < gpu->gpc_nr; j++, gpc++)
			data |= gpu->tpc_nr[gpc] << (j * 4);
		if (pd)
			nvkm_wr32(device, 0x406028 + (i * 4), data);
		if (ds)
			nvkm_wr32(device, 0x405870 + (i * 4), data);
	}
}

/* gf100_gr_init() with the gf104_gr hooks */
static int
gf100_gr_init(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	const u32 magicgpc918 = (0x00800000 + gpu->tpc_total - 1) / gpu->tpc_total;
	const u8 tile_nr = (u8)((gpu->tpc_total + 31) & ~31u);
	u8 bank[NV_GPU_GPCS] = { 0 };
	u32 gpc, tpc, rop, i, j, data;

	nvkm_mask(device, 0x400500, 0x00010001, 0x00000000);

	/* gf100_gr_init_gpc_mmu() */
	nvkm_wr32(device, 0x418880, nvkm_rd32(device, 0x100c80) & 0x00000001);
	nvkm_wr32(device, 0x4188a4, 0x03000000);
	nvkm_wr32(device, 0x418888, 0x00000000);
	nvkm_wr32(device, 0x41888c, 0x00000000);
	nvkm_wr32(device, 0x418890, 0x00000000);
	nvkm_wr32(device, 0x418894, 0x00000000);
	nvkm_wr32(device, 0x4188b4, (u32)(gpu->mmu_wr >> 8));
	nvkm_wr32(device, 0x4188b8, (u32)(gpu->mmu_rd >> 8));

	gf100_gr_mmio(gpu, gf104_gr_pack_mmio);
	gf100_gr_wait_idle(gpu);

	/* gf100_gr_init_vsc_stream_master() */
	nvkm_mask(device, TPC_UNIT(0, 0, 0x05c), 0x00000001, 0x00000001);

	/* gf100_gr_init_zcull() */
	for (i = 0; i < tile_nr; i += 8) {
		for (data = 0, j = 0; j < 8 && i + j < gpu->tpc_total; j++) {
			data |= bank[gpu->tile[i + j]] << (j * 4);
			bank[gpu->tile[i + j]]++;
		}
		nvkm_wr32(device, GPC_BCAST(0x0980 + ((i / 8) * 4)), data);
	}
	for (gpc = 0; gpc < gpu->gpc_nr; gpc++) {
		nvkm_wr32(device, GPC_UNIT(gpc, 0x0914),
			  gpu->screen_tile_row_offset << 8 | gpu->tpc_nr[gpc]);
		nvkm_wr32(device, GPC_UNIT(gpc, 0x0910), 0x00040000 | gpu->tpc_total);
		nvkm_wr32(device, GPC_UNIT(gpc, 0x0918), magicgpc918);
	}
	nvkm_wr32(device, GPC_BCAST(0x1bd4), magicgpc918);

	/* gf100_gr_init_num_active_ltcs() */
	nvkm_wr32(device, GPC_BCAST(0x08ac), nvkm_rd32(device, 0x100800));

	nvkm_wr32(device, 0x400500, 0x00010001);

	nvkm_wr32(device, 0x400100, 0xffffffff);
	nvkm_wr32(device, 0x40013c, 0xffffffff);
	nvkm_wr32(device, 0x400124, 0x00000002);

	/* gf100_gr_init_fecs_exceptions(), built-in firmware */
	nvkm_wr32(device, 0x409c24, 0x000e0001);

	nvkm_wr32(device, 0x404000, 0xc0000000);
	nvkm_wr32(device, 0x404600, 0xc0000000);
	nvkm_wr32(device, 0x408030, 0xc0000000);
	nvkm_wr32(device, 0x40601c, 0xc0000000);
	nvkm_wr32(device, 0x406018, 0xc0000000);
	nvkm_wr32(device, 0x404490, 0xc0000000);
	nvkm_wr32(device, 0x405840, 0xc0000000);
	nvkm_wr32(device, 0x405844, 0x00ffffff);

	/* gf100_gr_init_419cc0(), gf100_gr_init_419eb4() */
	nvkm_mask(device, 0x419cc0, 0x00000008, 0x00000008);
	for (gpc = 0; gpc < gpu->gpc_nr; gpc++) {
		for (tpc = 0; tpc < gpu->tpc_nr[gpc]; tpc++)
			nvkm_wr32(device, TPC_UNIT(gpc, tpc, 0x48c), 0xc0000000);
	}
	nvkm_mask(device, 0x419eb4, 0x00001000, 0x00001000);

	for (gpc = 0; gpc < gpu->gpc_nr; gpc++) {
		nvkm_wr32(device, GPC_UNIT(gpc, 0x0420), 0xc0000000);
		nvkm_wr32(device, GPC_UNIT(gpc, 0x0900), 0xc0000000);
		nvkm_wr32(device, GPC_UNIT(gpc, 0x1028), 0xc0000000);
		nvkm_wr32(device, GPC_UNIT(gpc, 0x0824), 0xc0000000);
		for (tpc = 0; tpc < gpu->tpc_nr[gpc]; tpc++) {
			nvkm_wr32(device, TPC_UNIT(gpc, tpc, 0x508), 0xffffffff);
			nvkm_wr32(device, TPC_UNIT(gpc, tpc, 0x50c), 0xffffffff);
			nvkm_wr32(device, TPC_UNIT(gpc, tpc, 0x224), 0xc0000000);
			nvkm_wr32(device, TPC_UNIT(gpc, tpc, 0x084), 0xc0000000);
			nvkm_wr32(device, TPC_UNIT(gpc, tpc, 0x644), 0x001ffffe);
			nvkm_wr32(device, TPC_UNIT(gpc, tpc, 0x64c), 0x0000000f);
		}
		nvkm_wr32(device, GPC_UNIT(gpc, 0x2c90), 0xffffffff);
		nvkm_wr32(device, GPC_UNIT(gpc, 0x2c94), 0xffffffff);
	}

	/* gf100_gr_init_rop_exceptions() */
	for (rop = 0; rop < gpu->rop_nr; rop++) {
		nvkm_wr32(device, ROP_UNIT(rop, 0x144), 0x40000000);
		nvkm_wr32(device, ROP_UNIT(rop, 0x070), 0x40000000);
		nvkm_wr32(device, ROP_UNIT(rop, 0x204), 0xffffffff);
		nvkm_wr32(device, ROP_UNIT(rop, 0x208), 0xffffffff);
	}

	nvkm_wr32(device, 0x400108, 0xffffffff);
	nvkm_wr32(device, 0x400138, 0xffffffff);
	nvkm_wr32(device, 0x400118, 0xffffffff);
	nvkm_wr32(device, 0x400130, 0xffffffff);
	/* gf100_gr_init_exception2(), gf100_gr_init_400054() */
	nvkm_wr32(device, 0x40011c, 0xffffffff);
	nvkm_wr32(device, 0x400134, 0xffffffff);
	nvkm_wr32(device, 0x400054, 0x34ce3464);

	gf100_gr_zbc_init(gpu);

	return gf100_gr_init_ctxctl_int(gpu);
}

/******************************************************************************
 * PGRAPH context (engine/gr/ctxgf100.c, ctxgf104.c)
 *****************************************************************************/

static void
gf100_grctx_patch_wr32(struct nv_gpu *gpu, struct nv_chan *chan, u32 addr, u32 data)
{
	if (unlikely(!chan->mmio)) {
		nvkm_wr32(gpu->device, addr, data);
		return;
	}
	nv_vram_wr32(gpu->disp, chan->mmio + chan->mmio_nr++ * 4, addr);
	nv_vram_wr32(gpu->disp, chan->mmio + chan->mmio_nr++ * 4, data);
}

static void
gf100_grctx_generate_bundle(struct nv_gpu *gpu, struct nv_chan *chan, u64 addr, u32 size)
{
	gf100_grctx_patch_wr32(gpu, chan, 0x408004, (u32)(addr >> 8));
	gf100_grctx_patch_wr32(gpu, chan, 0x408008, 0x80000000 | (size >> 8));
	gf100_grctx_patch_wr32(gpu, chan, 0x418808, (u32)(addr >> 8));
	gf100_grctx_patch_wr32(gpu, chan, 0x41880c, 0x80000000 | (size >> 8));
}

static void
gf100_grctx_generate_pagepool(struct nv_gpu *gpu, struct nv_chan *chan, u64 addr)
{
	gf100_grctx_patch_wr32(gpu, chan, 0x40800c, (u32)(addr >> 8));
	gf100_grctx_patch_wr32(gpu, chan, 0x408010, 0x80000000);
	gf100_grctx_patch_wr32(gpu, chan, 0x419004, (u32)(addr >> 8));
	gf100_grctx_patch_wr32(gpu, chan, 0x419008, 0x00000000);
}

static void
gf100_grctx_generate_attrib(struct nv_gpu *gpu, struct nv_chan *chan)
{
	const u32 attrib = GF104_ATTRIB_NR;
	u32 gpc, tpc, bo = 0;

	gf100_grctx_patch_wr32(gpu, chan, 0x405830, (attrib << 16));
	for (gpc = 0; gpc < gpu->gpc_nr; gpc++) {
		for (tpc = 0; tpc < gpu->tpc_nr[gpc]; tpc++) {
			const u32 o = TPC_UNIT(gpc, tpc, 0x0520);
			gf100_grctx_patch_wr32(gpu, chan, o, (attrib << 16) | bo);
			bo += GF104_ATTRIB_NR_MAX;
		}
	}
}

static void
gf100_grctx_generate_attrib_cb(struct nv_gpu *gpu, struct nv_chan *chan, u64 addr)
{
	gf100_grctx_patch_wr32(gpu, chan, 0x418810, 0x80000000 | (u32)(addr >> 12));
	gf100_grctx_patch_wr32(gpu, chan, 0x419848, 0x10000000 | (u32)(addr >> 12));
}

static void
gf100_grctx_buffers(struct nv_gpu *gpu, struct nv_chan *chan)
{
	gf100_grctx_generate_pagepool(gpu, chan, chan->pagepool_va);
	gf100_grctx_generate_bundle(gpu, chan, chan->bundle_va, GF104_BUNDLE_SIZE);
	gf100_grctx_generate_attrib_cb(gpu, chan, chan->attrib_va);
	gf100_grctx_generate_attrib(gpu, chan);
}

static void
gf100_grctx_generate_r4060a8(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	const u8 gpcmax = (u8)nvkm_rd32(device, 0x022430);
	const u8 tpcmax = (u8)(nvkm_rd32(device, 0x022434) * gpcmax);
	u32 i, j, sm = 0, data;

	for (i = 0; i < (u32)(tpcmax + 3) / 4; i++) {
		for (data = 0, j = 0; j < 4; j++) {
			if (sm < gpu->sm_nr)
				data |= gpu->sm[sm++].gpc << (j * 8);
			else
				data |= 0x1f << (j * 8);
		}
		nvkm_wr32(device, 0x4060a8 + (i * 4), data);
	}
}

static void
gf100_grctx_generate_rop_mapping(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	u32 data[6] = { 0 }, data2[2] = { 0 };
	u8 shift, ntpcv;
	int i;

	/* Pack tile map into register format. */
	for (i = 0; i < 32; i++)
		data[i / 6] |= (gpu->tile[i] & 0x07) << ((i % 6) * 5);

	/* Magic. */
	shift = 0;
	ntpcv = (u8)gpu->tpc_total;
	while (!(ntpcv & (1 << 4))) {
		ntpcv <<= 1;
		shift++;
	}

	data2[0]  = (ntpcv << 16);
	data2[0] |= (shift << 21);
	data2[0] |= (((1 << (0 + 5)) % ntpcv) << 24);
	for (i = 1; i < 7; i++)
		data2[1] |= ((1 << (i + 5)) % ntpcv) << ((i - 1) * 5);

	/* GPC_BROADCAST */
	nvkm_wr32(device, 0x418bb8, (gpu->tpc_total << 8) | gpu->screen_tile_row_offset);
	for (i = 0; i < 6; i++)
		nvkm_wr32(device, 0x418b08 + (i * 4), data[i]);

	/* GPC_BROADCAST.TP_BROADCAST */
	nvkm_wr32(device, 0x419bd0, (gpu->tpc_total << 8) |
				     gpu->screen_tile_row_offset | data2[0]);
	nvkm_wr32(device, 0x419be4, data2[1]);
	for (i = 0; i < 6; i++)
		nvkm_wr32(device, 0x419b00 + (i * 4), data[i]);

	/* UNK78xx */
	nvkm_wr32(device, 0x4078bc, (gpu->tpc_total << 8) | gpu->screen_tile_row_offset);
	for (i = 0; i < 6; i++)
		nvkm_wr32(device, 0x40780c + (i * 4), data[i]);
}

static void
gf100_grctx_generate_max_ways_evict(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	u32 fbps = nvkm_rd32(device, 0x121c74);
	if (fbps == 1)
		nvkm_mask(device, 0x17e91c, 0x001f0000, 0x00090000);
}

static const u8
gf100_grctx_alpha_beta_map[17][32] = {
	[1] = {
		1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
		1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	},
	[2] = {
		1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
		1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	},
	//XXX: 3
	[4] = {
		1, 1, 1, 1, 1, 1, 1, 1,
		2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
		3, 3, 3, 3, 3, 3, 3, 3,
	},
	//XXX: 5
	//XXX: 6
	[7] = {
		1, 1, 1, 1,
		2, 2, 2, 2, 2, 2,
		3, 3, 3, 3, 3, 3,
		4, 4, 4, 4, 4, 4,
		5, 5, 5, 5, 5, 5,
		6, 6, 6, 6,
	},
	[8] = {
		1, 1, 1,
		2, 2, 2, 2, 2,
		3, 3, 3, 3, 3,
		4, 4, 4, 4, 4, 4,
		5, 5, 5, 5, 5,
		6, 6, 6, 6, 6,
		7, 7, 7,
	},
	//XXX: 9
	//XXX: 10
	[11] = {
		1, 1,
		2, 2, 2, 2,
		3, 3, 3,
		4, 4, 4, 4,
		5, 5, 5,
		6, 6, 6,
		7, 7, 7, 7,
		8, 8, 8,
		9, 9, 9, 9,
		10, 10,
	},
	//XXX: 12
	//XXX: 13
	[14] = {
		1, 1,
		2, 2,
		3, 3, 3,
		4, 4, 4,
		5, 5,
		6, 6, 6,
		7, 7,
		8, 8, 8,
		9, 9,
		10, 10, 10,
		11, 11, 11,
		12, 12,
		13, 13,
	},
	[15] = {
		1, 1,
		2, 2,
		3, 3,
		4, 4, 4,
		5, 5,
		6, 6, 6,
		7, 7,
		8, 8,
		9, 9, 9,
		10, 10,
		11, 11, 11,
		12, 12,
		13, 13,
		14, 14,
	},
	[16] = {
		1, 1,
		2, 2,
		3, 3,
		4, 4,
		5, 5,
		6, 6, 6,
		7, 7,
		8, 8,
		9, 9,
		10, 10, 10,
		11, 11,
		12, 12,
		13, 13,
		14, 14,
		15, 15,
	},
};

static void
gf100_grctx_generate_alpha_beta_tables(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	u32 i, gpc;

	for (i = 0; i < 32; i++) {
		u32 atarget = gf100_grctx_alpha_beta_map[gpu->tpc_total][i];
		u32 abits[NV_GPU_GPCS] = { 0 }, amask = 0, bmask = 0;

		if (!atarget) {
			nvkm_warn(&device->subdev, "missing alpha/beta mapping table\n");
			atarget = max_t(u32, gpu->tpc_total * i / 32, 1);
		}

		while (atarget) {
			for (gpc = 0; atarget && gpc < gpu->gpc_nr; gpc++) {
				if (abits[gpc] < gpu->tpc_nr[gpc]) {
					abits[gpc]++;
					atarget--;
				}
			}
		}

		for (gpc = 0; gpc < gpu->gpc_nr; gpc++) {
			u32 bbits = gpu->tpc_nr[gpc] - abits[gpc];
			amask |= ((1 << abits[gpc]) - 1) << (gpc * 8);
			bmask |= ((1 << bbits) - 1) << abits[gpc] << (gpc * 8);
		}

		nvkm_wr32(device, 0x406800 + (i * 0x20), amask);
		nvkm_wr32(device, 0x406c00 + (i * 0x20), bmask);
	}
}

/* gf100_grctx_generate_floorsweep() with sm_id and tpc_nr */
static void
gf100_grctx_generate_floorsweep(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	u32 sm;

	for (sm = 0; sm < gpu->sm_nr; sm++) {
		u32 gpc = gpu->sm[sm].gpc, tpc = gpu->sm[sm].tpc;
		nvkm_wr32(device, TPC_UNIT(gpc, tpc, 0x698), sm);
		nvkm_wr32(device, TPC_UNIT(gpc, tpc, 0x4e8), sm);
		nvkm_wr32(device, GPC_UNIT(gpc, 0x0c10 + tpc * 4), sm);
		nvkm_wr32(device, TPC_UNIT(gpc, tpc, 0x088), sm);
		nvkm_wr32(device, GPC_UNIT(gpc, 0x0c08), gpu->tpc_nr[gpc]);
		nvkm_wr32(device, GPC_UNIT(gpc, 0x0c8c), gpu->tpc_nr[gpc]);
	}

	gf100_gr_init_num_tpc_per_gpc(gpu, false, true);
	gf100_gr_init_num_tpc_per_gpc(gpu, true, false);
	gf100_grctx_generate_r4060a8(gpu);
	gf100_grctx_generate_rop_mapping(gpu);
	gf100_grctx_generate_alpha_beta_tables(gpu);
	gf100_grctx_generate_max_ways_evict(gpu);
}

static void
gf100_grctx_generate_main(struct nv_gpu *gpu, struct nv_chan *chan)
{
	struct nvkm_device *device = gpu->device;
	u32 idle_timeout;

	nv_mc_unk260(gpu, 0);

	gf100_gr_mmio(gpu, gf100_grctx_pack_hub);
	gf100_gr_mmio(gpu, gf100_grctx_pack_gpc_0);
	gf100_gr_mmio(gpu, gf100_grctx_pack_zcull);
	gf100_gr_mmio(gpu, gf100_grctx_pack_gpc_1);
	gf100_gr_mmio(gpu, gf104_grctx_pack_tpc);

	gf100_gr_wait_idle(gpu);

	idle_timeout = nvkm_mask(device, 0x404154, 0xffffffff, 0x00000000);

	gf100_grctx_buffers(gpu, chan);

	gf100_grctx_generate_floorsweep(gpu);

	gf100_gr_wait_idle(gpu);

	gf100_gr_icmd(gpu, gf100_grctx_pack_icmd);

	nvkm_wr32(device, 0x404154, idle_timeout);

	gf100_gr_mthd(gpu, gf100_grctx_pack_mthd);
	nv_mc_unk260(gpu, 1);

	/* gf100_grctx_generate_r419cb8() */
	nvkm_mask(device, 0x419cb8, 0x00007c00, 0x00000000);

	gf100_gr_wait_idle(gpu);
}

/* gf100_grctx_generate(), built-in firmware path. The image stays in VRAM
 * (golden_buf + CB_RESERVED) and every channel context is copied from it. */
static int
gf100_grctx_generate(struct nv_gpu *gpu, struct nv_chan *chan, u64 va)
{
	struct nvkm_device *device = gpu->device;
	u32 size = CB_RESERVED + ((gpu->size + 0xfff) & ~0xfffu);
	u64 data, addr;
	int ret = 0;

	/* NV_PGRAPH_FE_PWR_MODE_FORCE_ON. */
	nvkm_wr32(device, 0x404170, 0x00000012);
	nvkm_wait(device, 0x404170, 0x00000010, 0x00000000, 2000 * 1000);

	/* Reset FECS (gf100_gr_fecs_reset). */
	nvkm_wr32(device, 0x409614, 0x00000070);
	udelay_dev(device, 10);
	nvkm_mask(device, 0x409614, 0x00000700, 0x00000700);
	udelay_dev(device, 10);
	nvkm_rd32(device, 0x409614);

	/* NV_PGRAPH_FE_PWR_MODE_AUTO. */
	nvkm_wr32(device, 0x404170, 0x00000010);
	nvkm_wait(device, 0x404170, 0x00000010, 0x00000000, 2000 * 1000);

	/* Init SCC RAM. */
	nvkm_wr32(device, 0x40802c, 0x00000001);

	/* Allocate memory to store context, and dummy global context buffers. */
	data = nv_heap_alloc(gpu, size, 0x1000);
	if (!data)
		return -ENOMEM;
	nv_vram_zero(gpu, data, size);
	ret = nv_vmm_map(gpu, &chan->vmm, va, data, size, NV_MEM_VRAM, false);
	if (!ret)
		ret = nv_vmm_flush(gpu, &chan->vmm);
	if (ret)
		goto done;

	/* Setup context pointer. */
	nv_vram_wr32(gpu->disp, chan->inst + 0x0210, (u32)(va + CB_RESERVED) | 4);
	nv_vram_wr32(gpu->disp, chan->inst + 0x0214, (u32)((va + CB_RESERVED) >> 32));
	nv_flush(gpu->disp);

	/* Make channel current. */
	addr = chan->inst >> 12;
	nvkm_wr32(device, 0x409840, 0x80000000);
	nvkm_wr32(device, 0x409500, 0x80000000 | (u32)addr);
	nvkm_wr32(device, 0x409504, 0x00000001);
	nvkm_wait(device, 0x409800, 0x80000000, 0x80000000, 2000 * 1000);

	gf100_grctx_generate_main(gpu, chan);

	/* Trigger a context unload by unsetting the "next channel valid" bit
	 * and faking a context switch interrupt.
	 */
	nvkm_mask(device, 0x409b04, 0x80000000, 0x00000000);
	nvkm_wr32(device, 0x409000, 0x00000100);
	if (!nvkm_wait(device, 0x409b00, 0x80000000, 0x00000000, 2000 * 1000)) {
		ret = -EBUSY;
		goto done_inst;
	}
	gpu->golden_buf = data;
	gpu->golden_buf_size = size;
	gpu->golden = data + CB_RESERVED;

done_inst:
	nv_vram_wr32(gpu->disp, chan->inst + 0x0210, 0);
	nv_vram_wr32(gpu->disp, chan->inst + 0x0214, 0);
	nv_flush(gpu->disp);
	nv_vmm_unmap(gpu, &chan->vmm, va, size);
	nv_vmm_flush(gpu, &chan->vmm);
done:
	if (!gpu->golden)
		nv_heap_free(gpu, data, size);
	return ret;
}

/*
 * gf100_gr_chan_new() + gf100_gr_chan_bind() + gf100_ectx_bind(): map the
 * global buffers, build the mmio list, copy the golden image and point the
 * instance block at it. Called before nv_chan_start, so no preemption.
 * va: start of a free GPU VA range of at least 2 MiB + the golden buffer.
 */
int
nv_chan_gr(struct nv_gpu *gpu, struct nv_chan *chan, u64 va)
{
	u32 attrib_size = 0x20 * GF104_ATTRIB_NR_MAX * gpu->tpc_total, i;
	u32 buf[64];
	int ret;

	if (chan->grctx || (va & 0xfff))
		return -EINVAL;
	chan->pagepool_va = va;
	chan->bundle_va = va + GF104_PAGEPOOL_SIZE;
	chan->attrib_va = chan->bundle_va + 0x2000;
	chan->mmio_va = chan->attrib_va + ((attrib_size + 0xfff) & ~0xfffu);
	chan->grctx_va = chan->mmio_va + 0x1000;
	ret = nv_vmm_map(gpu, &chan->vmm, chan->pagepool_va, gpu->pagepool,
			 GF104_PAGEPOOL_SIZE, NV_MEM_VRAM, true);
	if (!ret)
		ret = nv_vmm_map(gpu, &chan->vmm, chan->bundle_va, gpu->bundle_cb,
				 0x2000, NV_MEM_VRAM, true);
	if (!ret)
		ret = nv_vmm_map(gpu, &chan->vmm, chan->attrib_va, gpu->attrib_cb,
				 (attrib_size + 0xfff) & ~0xfffu, NV_MEM_VRAM, false);
	if (!ret)
		ret = nv_vmm_flush(gpu, &chan->vmm);
	if (ret)
		return ret;

	/* Generate golden context image. */
	if (!gpu->golden) {
		ret = gf100_grctx_generate(gpu, chan, chan->grctx_va + ((gpu->size + 0xfff) & ~0xfffu));
		if (ret) {
			nvkm_error(&gpu->device->subdev, "failed to construct context: %d (FECS %08x, CHAN_ADDR %08x)\n", ret,
				   nvkm_rd32(gpu->device, 0x409800), nvkm_rd32(gpu->device, 0x409b00));
			return ret;
		}
	}

	/* allocate memory for a "mmio list" buffer that's used by the HUB
	 * fuc to modify some per-context register settings on first load
	 * of the context.
	 */
	chan->mmio = nv_heap_alloc(gpu, 0x1000, 0x1000);
	chan->grctx = nv_heap_alloc(gpu, gpu->size, 0x1000);
	if (!chan->mmio || !chan->grctx)
		return -ENOMEM;
	chan->mmio_nr = 0;
	gf100_grctx_buffers(gpu, chan);

	/* Copy the golden image through a bounce buffer: one PRAMIN window
	 * move per 256 bytes rather than per word. */
	for (i = 0; i < gpu->size; i += sizeof(buf)) {
		u32 j, n = min_t(u32, sizeof(buf), gpu->size - i);
		for (j = 0; j < n; j += 4)
			buf[j / 4] = nv_vram_rd32(gpu->disp, gpu->golden + i + j);
		for (j = 0; j < n; j += 4)
			nv_vram_wr32(gpu->disp, chan->grctx + i + j, buf[j / 4]);
	}
	nv_vram_wr32(gpu->disp, chan->grctx + 0x00, chan->mmio_nr / 2);
	nv_vram_wr32(gpu->disp, chan->grctx + 0x04, (u32)(chan->mmio_va >> 8));

	ret = nv_vmm_map(gpu, &chan->vmm, chan->mmio_va, chan->mmio, 0x1000, NV_MEM_VRAM, true);
	if (!ret)
		ret = nv_vmm_map(gpu, &chan->vmm, chan->grctx_va, chan->grctx,
				 (gpu->size + 0xfff) & ~0xfffu, NV_MEM_VRAM, false);
	if (!ret)
		ret = nv_vmm_flush(gpu, &chan->vmm);
	if (ret)
		return ret;

	nv_vram_wr32(gpu->disp, chan->inst + 0x0210, (u32)chan->grctx_va | 4);
	nv_vram_wr32(gpu->disp, chan->inst + 0x0214, (u32)(chan->grctx_va >> 32));
	nv_flush(gpu->disp);
	return 0;
}

/******************************************************************************
 * Bring-up and teardown
 *****************************************************************************/

int
nv_gpu_init(struct nv_gpu *gpu, struct nvkm_device *device, struct nv_disp *disp,
	    u64 heap_base, u32 userd_bar1)
{
	struct nvkm_subdev *subdev = &device->subdev;
	int ret;

	memset(gpu, 0, sizeof(*gpu));
	gpu->device = device;
	gpu->disp = disp;
	gpu->heap_base = heap_base;
	gpu->userd_bar1 = userd_bar1;
	if (!device->hw->bar1_wr32 || !device->hw->bar1_rd32 || (heap_base & 0xffff) ||
	    (userd_bar1 & 0xfff) ||
	    heap_base + (NV_HEAP_PAGES << 12) + 0x100000 > disp->vram_size)
		return -EINVAL;

	gpu->pmc = nvkm_rd32(device, 0x000200);
	gpu->pmc_saved = true;
	nv_mc_reset(gpu, PMC_FIFO | PMC_GR);

	/* gf100_fb_oneinit(): MMU debug buffers, one big page each */
	gpu->mmu_rd = nv_heap_alloc(gpu, 0x20000, 0x1000);
	gpu->mmu_wr = nv_heap_alloc(gpu, 0x20000, 0x1000);
	if (!gpu->mmu_rd || !gpu->mmu_wr)
		return -ENOMEM;
	nv_vram_zero(gpu, gpu->mmu_rd, 0x20000);
	nv_vram_zero(gpu, gpu->mmu_wr, 0x20000);

	nv_ltc_init(gpu);

	ret = nv_fifo_init(gpu);
	if (ret) {
		nvkm_error(subdev, "PFIFO init %d\n", ret);
		return ret;
	}
	ret = gf100_gr_oneinit(gpu);
	if (ret) {
		nvkm_error(subdev, "PGRAPH units %d (0x409604 %08x)\n", ret,
			   nvkm_rd32(device, 0x409604));
		return ret;
	}
	ret = gf100_gr_init(gpu);
	if (ret)
		return ret;
	nvkm_info(subdev, "gpu: %u GPC, %u TPC, %u ROP, %u LTC, %u PBDMA, ctx %u bytes\n",
		  gpu->gpc_nr, gpu->tpc_total, gpu->rop_nr, gpu->ltc_nr,
		  nv_hweight32(gpu->pbdma_mask), gpu->size);
	return 0;
}

void
nv_gpu_fini(struct nv_gpu *gpu)
{
	struct nvkm_device *device = gpu->device;
	u32 i;

	if (!gpu->pmc_saved)
		return;
	for (i = 0; i < NV_GPU_CHIDS; i++) {
		if (gpu->chans[i]) {
			gpu->chans[i]->started = gpu->chans[i]->listed = false;
			gpu->chans[i]->bound = false;
			gpu->chans[i] = NULL;
		}
	}
	/* PFIFO and PGRAPH lose all state; the display does not use either. */
	nvkm_mask(device, 0x000200, PMC_FIFO | PMC_GR, 0);
	nvkm_rd32(device, 0x000200);
	nvkm_mask(device, 0x000200, PMC_FIFO | PMC_GR, gpu->pmc & (PMC_FIFO | PMC_GR));
	nvkm_rd32(device, 0x000200);
	gpu->pmc_saved = false;
}
