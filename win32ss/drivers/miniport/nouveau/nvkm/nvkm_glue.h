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
