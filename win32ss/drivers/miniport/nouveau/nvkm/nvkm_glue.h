/* SPDX-License-Identifier: MIT */
#pragma once
#include "nvkm.h"

void nvkm_device_setup(struct nvkm_device *, const struct nvkm_hw *, void *ctx,
		       u32 chipset);
u32 nvkm_bios_shadow_prom(struct nvkm_device *, u8 *data, u32 max);
int nvkm_bios_parse(struct nvkm_device *, struct nvkm_bios *, u8 *data, u32 size);
u32 nvkm_bios_images(struct nvkm_bios *, u8 *types, u32 max);
bool nvkm_devinit_needs_post(struct nvkm_device *);
int nvkm_devinit_run(struct nvkm_device *);

#include "include/dcb.h"

/* Surfaces live from 32 MiB of VRAM; BAR1 offset 0 maps there. */
#define NV_SURFACE_VRAM 0x02000000ull

struct nv_mode {
	u32 clock; /* kHz */
	u32 hactive, hfront, hsync, hblank;
	u32 vactive, vfront, vsync, vblank;
	bool nhsync, nvsync;
};

struct nv_head_cfg {
	int head;
	struct dcb_output outp;
	struct nv_mode mode;
	u64 offset; /* BAR1 offset of the surface on input, VRAM after bring-up */
	u32 pitch;
};

struct nv_disp {
	struct nvkm_device *device;
	struct {
		u64 disp_inst, push, bar1_inst, surface;
	} layout;
	u64 vram_size;
	u32 pramin;
	u32 cur;
	u32 sor_mask;
	struct nv_head_cfg cfg[2];
	int nhead;
	u32 errors;
	u32 ied_scripts;
	u32 vpll_sets;
};

struct nv_connector {
	u8 index;
	u8 i2c;
	bool has_tmds, has_dac;
	struct dcb_output tmds, dac;
};

int nv50_disp_bringup(struct nv_disp *, struct nvkm_device *,
		      const struct nv_head_cfg *, int count, u32 bar1_size);
int nv_edid_read(struct nvkm_device *, u8 ccb, u8 *edid, u32 size);
int nv_connectors(struct nvkm_device *, struct nv_connector *, int max);
