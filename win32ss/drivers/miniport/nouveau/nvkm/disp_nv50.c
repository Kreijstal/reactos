/* SPDX-License-Identifier: MIT
 *
 * NV50-class (GT215 display, as used by GF100-GF116) modeset without an
 * interrupt: core EVO channel in VRAM, both heads driven from pitch-linear
 * surfaces, supervisor handled by polling, BAR1 mapped through a GF100 VM.
 *
 * Ported from Linux nouveau: nvkm/engine/disp/{nv50,g94,gt215}.c,
 * nvkm/engine/dma/usernv50.c, nvkm/core/ramht.c, nvkm/subdev/mmu/vmmgf100.c,
 * nvkm/subdev/bar/gf100.c and dispnv50/{core507d,head507d,sor507d,head}.c.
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
#include "include/conn.h"
#include "include/dcb.h"
#include "include/disp.h"
#include "include/init.h"
#include "include/pll.h"

/* EVO class 507d methods (nvhw/class/cl507d.h, cl837d.h). */
#define EVO_UPDATE                     0x0080
#define EVO_SOR_SET_CONTROL(a)         (0x0600 + (a) * 0x40)
#define EVO_HEAD(a, m)                 ((m) + (a) * 0x400)
#define EVO_HEAD_PIXEL_CLOCK           0x0804
#define EVO_HEAD_CONTROL               0x0808
#define EVO_HEAD_OVERSCAN_COLOR        0x0810
#define EVO_HEAD_RASTER_SIZE           0x0814
#define EVO_HEAD_RASTER_SYNC_END       0x0818
#define EVO_HEAD_RASTER_BLANK_END      0x081c
#define EVO_HEAD_RASTER_BLANK_START    0x0820
#define EVO_HEAD_RASTER_VERT_BLANK2    0x0824
#define EVO_HEAD_RASTER_VERT_BLANK_DMI 0x0828
#define EVO_HEAD_DEFAULT_BASE_COLOR    0x082c
#define EVO_HEAD_BASE_LUT_LO           0x0840
#define EVO_HEAD_OFFSET                0x0860
#define EVO_HEAD_SIZE                  0x0868
#define EVO_HEAD_STORAGE               0x086c
#define EVO_HEAD_PARAMS                0x0870
#define EVO_HEAD_CONTEXT_DMA_ISO       0x0874
#define EVO_HEAD_CONTROL_CURSOR        0x0880
#define EVO_HEAD_DITHER_CONTROL        0x08a0
#define EVO_HEAD_CONTROL_OUTPUT_SCALER 0x08a4
#define EVO_HEAD_PROCAMP               0x08a8
#define EVO_HEAD_VIEWPORT_POINT_IN     0x08c0
#define EVO_HEAD_VIEWPORT_SIZE_IN      0x08c8
#define EVO_HEAD_VIEWPORT_SIZE_OUT     0x08d8
#define EVO_HEAD_VIEWPORT_SIZE_OUT_MIN 0x08dc
#define EVO_HEAD_BASE_USAGE_BOUNDS     0x0900
#define EVO_HEAD_OVERLAY_USAGE_BOUNDS  0x0904

#define NV_DISP_HANDLE_VRAM 0xf0000001

/******************************************************************************
 * VRAM access through the PRAMIN window (BAR0 + 0x700000, 1 MiB)
 *****************************************************************************/

void
nv_vram_wr32(struct nv_disp *disp, u64 addr, u32 data)
{
	struct nvkm_device *device = disp->device;
	u32 base = (u32)(addr >> 16) & ~0xfu;

	if (disp->pramin != base) {
		nvkm_wr32(device, 0x001700, base);
		disp->pramin = base;
	}
	nvkm_wr32(device, 0x700000 + (u32)(addr & 0xfffff), data);
}

u32
nv_vram_rd32(struct nv_disp *disp, u64 addr)
{
	struct nvkm_device *device = disp->device;
	u32 base = (u32)(addr >> 16) & ~0xfu;

	if (disp->pramin != base) {
		nvkm_wr32(device, 0x001700, base);
		disp->pramin = base;
	}
	return nvkm_rd32(device, 0x700000 + (u32)(addr & 0xfffff));
}

/* nvkm_bar_flush(): make host writes visible to the GPU. */
void
nv_flush(struct nv_disp *disp)
{
	nvkm_wr32(disp->device, 0x070000, 0x00000001);
	if (!nvkm_wait(disp->device, 0x070000, 0x00000002, 0x00000000, 2000))
		nvkm_warn(&disp->device->subdev, "flush timeout\n");
}

/******************************************************************************
 * BAR1 through a GF100 VM with 4 KiB pages (mmu/vmmgf100.c, bar/gf100.c)
 *****************************************************************************/

static int
nv_bar1_init(struct nv_disp *disp, u64 vram, u32 size)
{
	struct nvkm_device *device = disp->device;
	const u64 inst = disp->layout.bar1_inst;
	const u64 pd = inst + 0x1000;
	const u64 pt = pd + 0x10000; /* 2^13 PDEs of 8 bytes */
	u32 i, ptes = (size + 0xfff) >> 12;

	if (ptes > 0x8000)
		return -EINVAL; /* one small page table covers 128 MiB */

	/* gf100_fb_init_page(): 128 KiB big pages, so a PDE spans 128 MiB. */
	nvkm_mask(device, 0x100c80, 0x00000001, 0x00000000);

	/* Instance block: page directory (VRAM target) and limit. */
	for (i = 0; i < 0x1000; i += 4)
		nv_vram_wr32(disp, inst + i, 0);
	nv_vram_wr32(disp, inst + 0x200, (u32)pd);
	nv_vram_wr32(disp, inst + 0x204, (u32)(pd >> 32));
	nv_vram_wr32(disp, inst + 0x208, size - 1);
	nv_vram_wr32(disp, inst + 0x20c, 0);

	/* PDE 0: no big-page table, small-page table in VRAM. */
	for (i = 0; i < 0x10000; i += 4)
		nv_vram_wr32(disp, pd + i, 0);
	nv_vram_wr32(disp, pd + 0, 0);
	nv_vram_wr32(disp, pd + 4, 0x00000001 | (u32)(pt >> 8));

	/* PTEs: (addr >> 8) | VALID, aperture VRAM, kind pitch. */
	for (i = 0; i < ptes; i++) {
		u64 addr = vram + ((u64)i << 12);
		nv_vram_wr32(disp, pt + i * 8 + 0, (u32)(addr >> 8) | 0x00000001);
		nv_vram_wr32(disp, pt + i * 8 + 4, 0);
	}
	nv_flush(disp);

	/* gf100_vmm_invalidate(PAGE_ALL | HUB_ONLY): wait for a free slot. */
	for (i = 0; i < 2000 && !(nvkm_rd32(device, 0x100c80) & 0x00ff0000); i++)
		udelay_dev(device, 1);
	nvkm_wr32(device, 0x100cb8, (u32)((pd >> 12) << 4));
	nvkm_wr32(device, 0x100cbc, 0x80000005);
	nvkm_wait(device, 0x100c80, 0x00008000, 0x00008000, 2000);

	/* gf100_bar_bar1_init() */
	nvkm_wr32(device, 0x001704, 0x80000000 | (u32)(inst >> 12));
	disp->bar1_size = disp->bar1_scanout = size;
	return 0;
}

/*
 * Map VRAM into BAR1 above the scanout surfaces (nvkm_vmm_get +
 * nvkm_memory_map on the BAR1 VM): PTEs for [offset, offset + size), the
 * PTEs of any new gap cleared, the VM limit raised if needed. The surface
 * PTEs are never touched; a range above them may be mapped again.
 */
int
nv_bar1_map(struct nv_disp *disp, u32 offset, u64 vram, u32 size)
{
	struct nvkm_device *device = disp->device;
	const u64 pt = disp->layout.bar1_inst + 0x1000 + 0x10000;
	u32 i, end = offset + size;

	if (!disp->bar1_size || (offset | size) & 0xfff || !size ||
	    end < offset || end > 0x8000u << 12 || offset < disp->bar1_scanout)
		return -EINVAL;
	for (i = disp->bar1_size >> 12; i < offset >> 12; i++) {
		nv_vram_wr32(disp, pt + i * 8 + 0, 0);
		nv_vram_wr32(disp, pt + i * 8 + 4, 0);
	}
	for (i = 0; i < size >> 12; i++) {
		u64 addr = vram + ((u64)i << 12);
		nv_vram_wr32(disp, pt + ((offset >> 12) + i) * 8 + 0,
			     (u32)(addr >> 8) | 0x00000001);
		nv_vram_wr32(disp, pt + ((offset >> 12) + i) * 8 + 4, 0);
	}
	if (end > disp->bar1_size) {
		nv_vram_wr32(disp, disp->layout.bar1_inst + 0x208, end - 1);
		disp->bar1_size = end;
	}
	nv_flush(disp);

	/* gf100_vmm_invalidate(PAGE_ALL | HUB_ONLY) */
	for (i = 0; i < 2000 && !(nvkm_rd32(device, 0x100c80) & 0x00ff0000); i++)
		udelay_dev(device, 1);
	nvkm_wr32(device, 0x100cb8, (u32)(((disp->layout.bar1_inst + 0x1000) >> 12) << 4));
	nvkm_wr32(device, 0x100cbc, 0x80000005);
	nvkm_wait(device, 0x100c80, 0x00008000, 0x00008000, 2000);
	return 0;
}

/* Take [offset, offset + size) out of BAR1 again; the surfaces stay. */
int
nv_bar1_unmap(struct nv_disp *disp, u32 offset, u32 size)
{
	struct nvkm_device *device = disp->device;
	const u64 pt = disp->layout.bar1_inst + 0x1000 + 0x10000;
	u32 i, end = offset + size;

	if ((offset | size) & 0xfff || !size || end < offset || end > disp->bar1_size ||
	    offset < disp->bar1_scanout)
		return -EINVAL;
	for (i = offset >> 12; i < end >> 12; i++) {
		nv_vram_wr32(disp, pt + i * 8 + 0, 0);
		nv_vram_wr32(disp, pt + i * 8 + 4, 0);
	}
	nv_flush(disp);
	for (i = 0; i < 2000 && !(nvkm_rd32(device, 0x100c80) & 0x00ff0000); i++)
		udelay_dev(device, 1);
	nvkm_wr32(device, 0x100cb8, (u32)(((disp->layout.bar1_inst + 0x1000) >> 12) << 4));
	nvkm_wr32(device, 0x100cbc, 0x80000005);
	nvkm_wait(device, 0x100c80, 0x00008000, 0x00008000, 2000);
	return 0;
}

/******************************************************************************
 * Display instance memory: RAMHT and context DMA objects
 *****************************************************************************/

static u32
nv_ramht_hash(u32 handle, u32 bits)
{
	u32 hash = 0;
	while (handle) {
		hash ^= handle & ((1u << bits) - 1);
		handle >>= bits;
	}
	return hash; /* channel 0 (core) adds nothing */
}

/* nv50_dmaobj_bind() + nvkm_ramht_insert() for the core channel. */
static void
nv_ctxdma(struct nv_disp *disp, u32 slot, u32 handle, u64 start, u64 limit)
{
	const u64 inst = disp->layout.disp_inst;
	const u32 obj = 0x1000 + slot * 0x20;
	const u32 bits = 9; /* 0x1000 bytes of 8-byte entries */
	u32 co = nv_ramht_hash(handle, bits);
	u32 flags0 = (0 << 29) | (0 << 22) | (1 << 20) | 0x3d | /* US, pitch */
		     0x00010000 | 0x00080000;                    /* VRAM, RW */

	nv_vram_wr32(disp, inst + obj + 0x00, flags0);
	nv_vram_wr32(disp, inst + obj + 0x04, (u32)limit);
	nv_vram_wr32(disp, inst + obj + 0x08, (u32)start);
	nv_vram_wr32(disp, inst + obj + 0x0c, (u32)(limit >> 32) << 24 |
					      (u32)(start >> 32));
	nv_vram_wr32(disp, inst + obj + 0x10, 0);
	nv_vram_wr32(disp, inst + obj + 0x14, 1 << 16); /* part 256 */

	while (nv_vram_rd32(disp, inst + co * 8))
		co = (co + 1) & ((1u << bits) - 1);
	nv_vram_wr32(disp, inst + co * 8 + 0, handle);
	nv_vram_wr32(disp, inst + co * 8 + 4, obj << 10);
}

/******************************************************************************
 * Core channel push buffer
 *****************************************************************************/

static void
evo_data(struct nv_disp *disp, u32 data)
{
	nv_vram_wr32(disp, disp->layout.push + disp->cur, data);
	disp->cur += 4;
}

static void
evo_mthd(struct nv_disp *disp, u32 mthd, u32 data)
{
	evo_data(disp, (1 << 18) | mthd);
	evo_data(disp, data);
}

static int
evo_kick(struct nv_disp *disp)
{
	struct nvkm_device *device = disp->device;

	nv_flush(disp);
	nvkm_wr32(device, 0x640000, disp->cur);
	if (!nvkm_wait(device, 0x640004, 0xffffffff, disp->cur, 2000000)) {
		nvkm_error(&device->subdev, "core channel stalled, GET %08x PUT %08x "
			   "status %08x intr %08x\n", nvkm_rd32(device, 0x640004),
			   disp->cur, nvkm_rd32(device, 0x610200),
			   nvkm_rd32(device, 0x610020));
		return -EBUSY;
	}
	return 0;
}

/******************************************************************************
 * Supervisor (nv50_disp_super*), polled
 *****************************************************************************/

static struct nv_head_cfg *
nv_head_cfg(struct nv_disp *disp, int head)
{
	int i;
	for (i = 0; i < disp->nhead; i++)
		if (disp->cfg[i].head == head)
			return &disp->cfg[i];
	return NULL;
}

/* g94_sor_state() for the assembly ("asy") state. */
static u32
nv_sor_asy(struct nv_disp *disp, int sor)
{
	return nvkm_rd32(disp->device, 0x610794 + sor * 8);
}

static void
nv_ied_on(struct nv_disp *disp, struct nv_head_cfg *cfg, int id, u32 khz)
{
	struct nvkm_device *device = disp->device;
	struct nvkm_bios *bios = device->bios;
	struct dcb_output *outp = &cfg->outp;
	const int sor = nv_ffs(outp->or) - 1;
	const u32 ctrl = nv_sor_asy(disp, sor);
	const u8 proto = (ctrl & 0x00000f00) >> 8;
	const u8 l = nv_ffs(outp->link);
	const u16 m = (0x0100 << cfg->head) | (l << 6) | outp->or;
	struct nvbios_outp iedt;
	struct nvbios_ocfg iedtrs;
	struct nvbios_init init;
	u8 ver, hdr, cnt, len, flags = 0;
	u32 data;

	data = nvbios_outp_match(bios, outp->hasht, m, &ver, &hdr, &cnt, &len, &iedt);
	if (!data) {
		nvkm_debug(&device->subdev, "head %d: no IEDT for %04x:%04x\n",
			   cfg->head, outp->hasht, m);
		return;
	}
	if (proto == 5)
		flags |= 0x01; /* dual link */
	data = nvbios_ocfg_match(bios, data, proto, flags, &ver, &hdr, &cnt, &len, &iedtrs);
	if (!data)
		return;
	data = nvbios_oclk_match(bios, iedtrs.clkcmp[id], khz);
	if (!data)
		return;

	nvbios_init_ctor(&init, &device->subdev, data);
	init.outp = outp;
	init.or = sor;
	init.link = proto == 5 ? 3 : proto == 2 ? 2 : 1;
	init.head = cfg->head;
	if (nvbios_exec(&init))
		disp->errors++;
	disp->ied_scripts++;
}

/* g94_sor_war_needed(): TMDS with the SOR clock source unset or on SPPLL1. */
static bool
nv_sor_war_needed(struct nv_disp *disp, int sor)
{
	u32 clk = nvkm_rd32(disp->device, 0x614300 + sor * 0x800) & 0x00030000;
	u32 proto = (nv_sor_asy(disp, sor) & 0x00000f00) >> 8;
	return (proto == 1 || proto == 2 || proto == 5) &&
	       (clk == 0x00000000 || clk == 0x00030000);
}

/* g94_sor_war_2() */
static void
nv_sor_war_2(struct nv_disp *disp, int sor)
{
	struct nvkm_device *device = disp->device;
	const u32 soff = sor * 0x800;

	if (!nv_sor_war_needed(disp, sor))
		return;
	nvkm_mask(device, 0x00e840, 0x80000000, 0x80000000);
	nvkm_mask(device, 0x614300 + soff, 0x03000000, 0x03000000);
	nvkm_mask(device, 0x61c10c + soff, 0x00000001, 0x00000001);
	nvkm_mask(device, 0x61c00c + soff, 0x0f000000, 0x00000000);
	nvkm_mask(device, 0x61c008 + soff, 0xff000000, 0x14000000);
	udelay_dev(device, 400);
	nvkm_mask(device, 0x61c008 + soff, 0xff000000, 0x00000000);
	nvkm_mask(device, 0x61c00c + soff, 0x0f000000, 0x01000000);
	if (nvkm_rd32(device, 0x61c004 + soff) & 0x00000001) {
		u32 pu_pc = nvkm_rd32(device, 0x61c030 + soff) & 0x0000000f;
		nvkm_wr32(device, 0x61c040 + soff + pu_pc * 4, 0x1f008000);
	}
}

/* g94_sor_war_3() + g94_sor_war_update_sppll1() */
static void
nv_sor_war_3(struct nv_disp *disp, int sor)
{
	struct nvkm_device *device = disp->device;
	const u32 soff = sor * 0x800;
	bool used = false;
	u32 sorpwr;
	int i;

	if (!nv_sor_war_needed(disp, sor))
		return;
	sorpwr = nvkm_rd32(device, 0x61c004 + soff);
	if (sorpwr & 0x00000001) {
		u32 seqctl = nvkm_rd32(device, 0x61c030 + soff);
		u32 pd_pc = (seqctl & 0x00000f00) >> 8;
		u32 pu_pc = seqctl & 0x0000000f;

		nvkm_wr32(device, 0x61c040 + soff + pd_pc * 4, 0x1f008000);
		nvkm_wait(device, 0x61c030 + soff, 0x10000000, 0, 2000000);
		nvkm_mask(device, 0x61c004 + soff, 0x80000001, 0x80000000);
		nvkm_wait(device, 0x61c030 + soff, 0x10000000, 0, 2000000);
		nvkm_wr32(device, 0x61c040 + soff + pd_pc * 4, 0x00002000);
		nvkm_wr32(device, 0x61c040 + soff + pu_pc * 4, 0x1f000000);
	}
	nvkm_mask(device, 0x61c10c + soff, 0x00000001, 0x00000000);
	nvkm_mask(device, 0x614300 + soff, 0x03000000, 0x00000000);
	if (sorpwr & 0x00000001)
		nvkm_mask(device, 0x61c004 + soff, 0x80000001, 0x80000001);

	for (i = 0; i < 4; i++) {
		if (!(disp->sor_mask & (1 << i)))
			continue;
		switch (nvkm_rd32(device, 0x614300 + i * 0x800) & 0x03000000) {
		case 0x02000000:
		case 0x03000000:
			used = true;
			break;
		}
	}
	if (!used)
		nvkm_mask(device, 0x00e840, 0x80000000, 0x00000000);
}

static void
nv_super(struct nv_disp *disp, u32 pending)
{
	struct nvkm_device *device = disp->device;
	u32 super = nvkm_rd32(device, 0x610030);
	int head;

	nvkm_debug(&device->subdev, "supervisor %08x %08x\n", pending, super);
	if (pending & 0x00000020) {
		/* 2.1: program the VPLL of each head changing clock. */
		for (head = 0; head < 2; head++) {
			u32 khz = nvkm_rd32(device, 0x610ad0 + head * 0x540) & 0x003fffff;
			if (!(super & (0x00000200 << head)) || !khz)
				continue;
			if (nvkm_devinit_pll_set(device, PLL_VPLL0 + head, khz))
				disp->errors++;
			disp->vpll_sets++;
		}
		/* 2.2: OnInt2 script, RG divider, SOR clock and war_2. */
		for (head = 0; head < 2; head++) {
			struct nv_head_cfg *cfg = nv_head_cfg(disp, head);
			u32 khz = nvkm_rd32(device, 0x610ad0 + head * 0x540) & 0x003fffff;
			int sor;
			if (!(super & (0x00000080 << head)) || !cfg)
				continue;
			sor = nv_ffs(cfg->outp.or) - 1;
			nv_ied_on(disp, cfg, 0, khz);
			nvkm_mask(device, 0x614200 + head * 0x800, 0x0000000f, 0);
			nvkm_mask(device, 0x614300 + sor * 0x800, 0x00000707,
				  ((nv_sor_asy(disp, sor) & 0xf00) == 0x500) ? 0x101 : 0);
			nv_sor_war_2(disp, sor);
		}
	} else if (pending & 0x00000040) {
		/* 3.0: OnInt3 script and war_3. */
		for (head = 0; head < 2; head++) {
			struct nv_head_cfg *cfg = nv_head_cfg(disp, head);
			u32 khz = nvkm_rd32(device, 0x610ad0 + head * 0x540) & 0x003fffff;
			if (!(super & (0x00000080 << head)) || !cfg)
				continue;
			nv_ied_on(disp, cfg, 1, khz);
			nv_sor_war_3(disp, nv_ffs(cfg->outp.or) - 1);
		}
	}
	/* 1.0 has nothing to detach: nothing was armed before us. */
	nvkm_wr32(device, 0x610030, 0x80000000);
}

/* Poll the three supervisor stages that follow an UPDATE. */
static int
nv_super_poll(struct nv_disp *disp)
{
	struct nvkm_device *device = disp->device;
	u32 seen = 0;
	u64 start = device->hw->nsec(device->ctx);

	while (seen != 0x70) {
		u32 intr0 = nvkm_rd32(device, 0x610020);
		u32 intr1 = nvkm_rd32(device, 0x610024);

		if (intr0 & 0x001f0000) {
			nvkm_error(&device->subdev, "channel error %08x: %08x %08x\n",
				   intr0, nvkm_rd32(device, 0x610080),
				   nvkm_rd32(device, 0x610084));
			nvkm_wr32(device, 0x610020, intr0 & 0x001f0000);
			return -EIO;
		}
		if (intr1 & 0x00000070) {
			u32 pending = intr1 & 0x00000070;
			nvkm_wr32(device, 0x610024, pending);
			nv_super(disp, pending);
			seen |= pending;
			continue;
		}
		if (device->hw->nsec(device->ctx) - start > 2000000000ull) {
			nvkm_error(&device->subdev, "supervisor timeout, seen %02x\n", seen);
			return -ETIMEDOUT;
		}
		udelay_dev(device, 10);
	}
	return 0;
}

/******************************************************************************
 * Display engine bring-up
 *****************************************************************************/

/* nv50_disp_init() */
static int
nv_disp_init(struct nv_disp *disp)
{
	struct nvkm_device *device = disp->device;
	u32 tmp;
	int i;

	nvkm_wr32(device, 0x000200, 0xffffffff); /* nv50_mc_init: units on */
	nvkm_wr32(device, 0x000140, 0x00000000); /* no PCI interrupt: polled */

	tmp = nvkm_rd32(device, 0x614004);
	nvkm_wr32(device, 0x610184, tmp);
	for (i = 0; i < 2; i++) {
		nvkm_wr32(device, 0x610190 + i * 0x10, nvkm_rd32(device, 0x616100 + i * 0x800));
		nvkm_wr32(device, 0x610194 + i * 0x10, nvkm_rd32(device, 0x616104 + i * 0x800));
		nvkm_wr32(device, 0x610198 + i * 0x10, nvkm_rd32(device, 0x616108 + i * 0x800));
		nvkm_wr32(device, 0x61019c + i * 0x10, nvkm_rd32(device, 0x61610c + i * 0x800));
	}
	for (i = 0; i < 3; i++)
		nvkm_wr32(device, 0x6101d0 + i * 4, nvkm_rd32(device, 0x61a000 + i * 0x800));
	for (i = 0; i < 4; i++)
		nvkm_wr32(device, 0x6101e0 + i * 4, nvkm_rd32(device, 0x61c000 + i * 0x800));
	for (i = 0; i < 3; i++)
		nvkm_wr32(device, 0x6101f0 + i * 4, nvkm_rd32(device, 0x61e000 + i * 0x800));
	disp->sor_mask = (nvkm_rd32(device, 0x610184) & 0x0f000000) >> 24;

	/* steal display away from vbios */
	if (nvkm_rd32(device, 0x610024) & 0x00000100) {
		nvkm_wr32(device, 0x610024, 0x00000100);
		nvkm_mask(device, 0x6194e8, 0x00000001, 0x00000000);
		if (!nvkm_wait(device, 0x6194e8, 0x00000002, 0x00000000, 2000000))
			return -EBUSY;
	}

	nvkm_wr32(device, 0x610010, (u32)(disp->layout.disp_inst >> 8) | 9);
	/* Supervisor status latches in 0x610024; PMC never raises INTx. */
	nvkm_wr32(device, 0x61002c, 0x00000370);
	nvkm_wr32(device, 0x610028, 0x00000000);

	/* nvkm_disp_init(): SOR normal state fully powered (nv50_sor_power). */
	for (i = 0; i < 4; i++) {
		const u32 soff = i * 0x800;
		if (!(disp->sor_mask & (1 << i)))
			continue;
		nvkm_wait(device, 0x61c004 + soff, 0x80000000, 0, 2000000);
		nvkm_mask(device, 0x61c004 + soff, 0x80000001, 0x80000001);
		nvkm_wait(device, 0x61c004 + soff, 0x80000000, 0, 2000000);
		nvkm_wait(device, 0x61c030 + soff, 0x10000000, 0, 2000000);
	}
	return 0;
}

/* nv50_disp_core_init() */
static int
nv_core_init(struct nv_disp *disp)
{
	struct nvkm_device *device = disp->device;

	if ((nvkm_rd32(device, 0x610200) & 0x009f0000) == 0x00020000)
		nvkm_mask(device, 0x610200, 0x00800000, 0x00800000);
	if ((nvkm_rd32(device, 0x610200) & 0x003f0000) == 0x00030000)
		nvkm_mask(device, 0x610200, 0x00600000, 0x00600000);

	nvkm_wr32(device, 0x610204, 0x00000001 | (u32)(disp->layout.push >> 8));
	nvkm_wr32(device, 0x610208, 0x00010000);
	nvkm_wr32(device, 0x61020c, 0x00000000);
	nvkm_mask(device, 0x610200, 0x00000010, 0x00000010);
	nvkm_wr32(device, 0x640000, 0x00000000);
	nvkm_wr32(device, 0x610200, 0x01000013);
	if (!nvkm_wait(device, 0x610200, 0x80000000, 0x00000000, 2000000)) {
		nvkm_error(&device->subdev, "core init: %08x\n",
			   nvkm_rd32(device, 0x610200));
		return -EBUSY;
	}
	disp->cur = 0;
	return 0;
}

/* nv50_head_atomic_check_mode() and head507d/sor507d methods. */
static void
nv_head_methods(struct nv_disp *disp, const struct nv_head_cfg *cfg)
{
	const struct nv_mode *m = &cfg->mode;
	const int i = cfg->head;
	const int sor = nv_ffs(cfg->outp.or) - 1;
	const u32 htotal = m->hactive + m->hblank, vtotal = m->vactive + m->vblank;
	const u32 hsyncs = m->hactive + m->hfront, vsyncs = m->vactive + m->vfront;
	const u32 hsynce = m->hsync - 1, vsynce = m->vsync - 1;
	const u32 hblanke = htotal - hsyncs - 1, vblanke = vtotal - vsyncs - 1;
	const u32 hblanks = hblanke + m->hactive, vblanks = vblanke + m->vactive;
	const u32 blankus = (vtotal - m->vactive - 2) * htotal * 1000 / m->clock;
	u32 proto;

	switch (cfg->outp.sorconf.link) {
	case 3: proto = 5; break;  /* DUAL_TMDS */
	case 2: proto = 2; break;  /* SINGLE_TMDS_B */
	default: proto = 1; break; /* SINGLE_TMDS_A */
	}
	evo_mthd(disp, EVO_SOR_SET_CONTROL(sor), (1 << i) | proto << 8 |
		 (u32)m->nhsync << 12 | (u32)m->nvsync << 13 | 5 << 16 /* 24_444 */);

	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_PIXEL_CLOCK), m->clock | 2 << 22);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_CONTROL), 0);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_OVERSCAN_COLOR), 0);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_RASTER_SIZE), vtotal << 16 | htotal);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_RASTER_SYNC_END), vsynce << 16 | hsynce);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_RASTER_BLANK_END), vblanke << 16 | hblanke);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_RASTER_BLANK_START), vblanks << 16 | hblanks);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_RASTER_VERT_BLANK2), 0 << 16 | 1);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_RASTER_VERT_BLANK_DMI), blankus);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_DEFAULT_BASE_COLOR), 0);

	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_BASE_LUT_LO), 0);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_CONTROL_CURSOR), 1 << 24 | 1 << 26);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_DITHER_CONTROL), 0);
	/* procamp: RGB, colour vibrance 150 and hue 90 (sat.cos 1024) */
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_PROCAMP), 1024 << 8);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_BASE_USAGE_BOUNDS), 0);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_OVERLAY_USAGE_BOUNDS), 1 << 8);

	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_CONTROL_OUTPUT_SCALER), 0);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_VIEWPORT_SIZE_IN), m->vactive << 16 | m->hactive);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_VIEWPORT_SIZE_OUT), m->vactive << 16 | m->hactive);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_VIEWPORT_SIZE_OUT_MIN), m->vactive << 16 | m->hactive);

	/* Core surface: pitch linear A8R8G8B8 in the VRAM context DMA. */
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_OFFSET), (u32)(cfg->offset >> 8));
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_SIZE), m->vactive << 16 | m->hactive);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_STORAGE), (cfg->pitch >> 8) << 8 | 1 << 20);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_PARAMS), 0xcf << 8);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_CONTEXT_DMA_ISO), NV_DISP_HANDLE_VRAM);
	evo_mthd(disp, EVO_HEAD(i, EVO_HEAD_VIEWPORT_POINT_IN), 0);
}

static u64
nv_vram_size(struct nvkm_device *device)
{
	/* gf100_ram_ctor(): sum the enabled framebuffer partitions, MiB each. */
	u32 fbps = nvkm_rd32(device, 0x022438), fbpao = nvkm_rd32(device, 0x022554);
	u32 fbp;
	u64 total = 0;
	for (fbp = 0; fbp < fbps && fbp < 16; fbp++) {
		if (!(fbpao & BIT(fbp)))
			total += (u64)nvkm_rd32(device, 0x11020c + fbp * 0x1000) << 20;
	}
	return total;
}

int
nv50_disp_bringup(struct nv_disp *disp, struct nvkm_device *device,
		  const struct nv_head_cfg *cfg, int count, u32 bar1_size)
{
	u32 map = 0;
	int ret, i;

	memset(disp, 0, sizeof(*disp));
	disp->device = device;
	disp->pramin = ~0u;
	disp->vram_size = nv_vram_size(device);
	if (count < 1 || count > 2)
		return -EINVAL;
	for (i = 0; i < count; i++)
		disp->cfg[i] = cfg[i];
	disp->nhead = count;

	/*
	 * VRAM layout: the first MiB and the top MiB stay reserved (VGA,
	 * VBIOS), as in ramgf100.c. Objects at 16 MiB, surfaces from 32 MiB.
	 */
	disp->layout.disp_inst = 0x01000000;
	disp->layout.push = 0x01010000;
	disp->layout.bar1_inst = 0x01020000;
	disp->layout.surface = NV_SURFACE_VRAM;
	for (i = 0; i < count; i++) {
		u64 end = disp->layout.surface + cfg[i].offset +
			  (u64)cfg[i].pitch * cfg[i].mode.vactive;
		if (end - disp->layout.surface > map)
			map = (u32)(end - disp->layout.surface + 0xffff) & ~0xffffu;
		if (cfg[i].pitch & 0xff || cfg[i].offset & 0xff ||
		    cfg[i].offset + (u64)cfg[i].pitch * cfg[i].mode.vactive > bar1_size ||
		    end + 0x100000 > disp->vram_size)
			return -ERANGE;
		disp->cfg[i].offset += disp->layout.surface;
	}
	nvkm_info(&device->subdev, "VRAM %u MiB, %d head(s)\n",
		  (u32)(disp->vram_size >> 20), count);

	ret = nv_bar1_init(disp, disp->layout.surface, map);
	if (ret)
		return ret;

	for (i = 0; i < 0x10000; i += 4)
		nv_vram_wr32(disp, disp->layout.disp_inst + i, 0);
	nv_ctxdma(disp, 0, NV_DISP_HANDLE_VRAM, 0, disp->vram_size - 1);
	nv_flush(disp);

	ret = nv_disp_init(disp);
	if (ret)
		return ret;
	for (i = 0; i < count; i++) {
		if (!(disp->sor_mask & disp->cfg[i].outp.or)) {
			nvkm_error(&device->subdev, "head %d: SOR mask %x lacks %x\n",
				   disp->cfg[i].head, disp->sor_mask, disp->cfg[i].outp.or);
			return -ENODEV;
		}
	}
	ret = nv_core_init(disp);
	if (ret)
		return ret;

	for (i = 0; i < count; i++)
		nv_head_methods(disp, &disp->cfg[i]);
	evo_mthd(disp, EVO_UPDATE, 0);
	ret = evo_kick(disp);
	if (ret)
		return ret;
	ret = nv_super_poll(disp);
	if (ret)
		return ret;

	/* Verify the armed raster matches (nv50_head_state, arm = +4). */
	for (i = 0; i < count; i++) {
		const struct nv_mode *m = &disp->cfg[i].mode;
		const u32 hoff = disp->cfg[i].head * 0x540 + 4;
		u32 total = nvkm_rd32(device, 0x610af8 + hoff);
		if (total != ((m->vactive + m->vblank) << 16 | (m->hactive + m->hblank))) {
			nvkm_error(&device->subdev, "head %d: armed total %08x\n",
				   disp->cfg[i].head, total);
			return -EIO;
		}
	}
	return disp->errors ? -EIO : 0;
}

/******************************************************************************
 * Outputs and EDID
 *****************************************************************************/

int
nv_edid_read(struct nvkm_device *device, u8 ccb, u8 *edid, u32 size)
{
	struct nvkm_i2c_bus *bus = nvkm_i2c_bus_find(device, ccb);
	int tries;

	if (!bus)
		return -ENODEV;
	for (tries = 0; tries < 3; tries++) {
		u8 offset = 0;
		struct i2c_msg msgs[] = {
			{ .addr = 0x50, .flags = 0, .len = 1, .buf = &offset },
			{ .addr = 0x50, .flags = I2C_M_RD, .len = (u16)size, .buf = edid },
		};
		int ret = nvkm_i2c_xfer(bus, msgs, 2);
		if (ret == 2)
			return 0;
		if (ret == -EIO)
			return -ENXIO; /* NAK: nothing on this connector */
		mdelay_dev(device, 2);
	}
	return -ETIMEDOUT;
}

/* DCB outputs of a type on one connector, first match. */
static bool
nv_dcb_find(struct nvkm_bios *bios, u8 connector, enum dcb_output_type type,
	    struct dcb_output *out)
{
	u8 ver, len, i;
	for (i = 0; dcb_outp_parse(bios, i, &ver, &len, out); i++) {
		if (out->type == DCB_OUTPUT_EOL)
			break;
		if (out->type == type && out->connector == connector)
			return true;
	}
	return false;
}

int
nv_connectors(struct nvkm_device *device, struct nv_connector *conn, int max)
{
	struct nvkm_bios *bios = device->bios;
	struct dcb_output outp;
	u8 ver, len, i;
	int n = 0, j;

	for (i = 0; n < max && dcb_outp_parse(bios, i, &ver, &len, &outp); i++) {
		if (outp.type == DCB_OUTPUT_EOL)
			break;
		if (outp.type != DCB_OUTPUT_TMDS && outp.type != DCB_OUTPUT_ANALOG)
			continue;
		for (j = 0; j < n; j++)
			if (conn[j].index == outp.connector)
				break;
		if (j < n)
			continue;
		memset(&conn[n], 0, sizeof(conn[n]));
		conn[n].index = outp.connector;
		conn[n].i2c = outp.i2c_index;
		conn[n].has_tmds = nv_dcb_find(bios, outp.connector, DCB_OUTPUT_TMDS,
					       &conn[n].tmds);
		conn[n].has_dac = nv_dcb_find(bios, outp.connector, DCB_OUTPUT_ANALOG,
					      &conn[n].dac);
		n++;
	}
	return n;
}
