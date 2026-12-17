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
	u32 bar1_size;  /* bytes of BAR1 the VM maps, see nv_bar1_map */
	u32 bar1_scanout; /* bytes of it holding the surfaces, never remapped */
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

/* Map more VRAM into BAR1 above what the display mapped (disp_nv50.c). */
int nv_bar1_map(struct nv_disp *, u32 offset, u64 vram, u32 size);
int nv_bar1_unmap(struct nv_disp *, u32 offset, u32 size);
u32 nv_vram_rd32(struct nv_disp *, u64 addr);
void nv_vram_wr32(struct nv_disp *, u64 addr, u32 data);
void nv_flush(struct nv_disp *);

/******************************************************************************
 * GF100 GPU virtual memory, PFIFO and PGRAPH (gpu_gf100.c)
 *****************************************************************************/

#define NV_VMM_PDES 32 /* 128 MiB each: 4 GiB of GPU VA per address space */
#define NV_VMM_LIMIT ((u64)NV_VMM_PDES << 27)
#define NV_GPU_CHIDS 128
#define NV_GPU_GPCS 8
#define NV_GPU_TPCS 8 /* per GPC */
#define NV_HEAP_PAGES 16384 /* 4 KiB pages: 64 MiB of VRAM for kernel objects */

enum nv_target { NV_MEM_VRAM, NV_MEM_HOST };

/* One GPU address space: a page directory and 4 KiB-page tables in VRAM. */
struct nv_vmm {
	u64 pd;
	u64 spt[NV_VMM_PDES];
};

struct nv_chan {
	int id; /* -1: none */
	u64 inst;
	struct nv_vmm vmm;
	u64 gpfifo_va;
	u32 gpfifo_nr;
	/* PGRAPH context and the buffers it points at */
	u64 grctx, grctx_va;
	u64 mmio, mmio_va;
	u32 mmio_nr;
	u64 pagepool_va, bundle_va, attrib_va;
	bool bound, started, listed;
};

struct nv_gpu {
	struct nvkm_device *device;
	struct nv_disp *disp;
	u64 heap_base;
	u32 heap_used;
	u32 heap_map[NV_HEAP_PAGES / 32];
	u32 pmc; /* 0x000200 before nv_gpu_init */
	bool pmc_saved;
	/* fb, ltc */
	u64 mmu_rd, mmu_wr;
	u32 ltc_nr, lts_nr;
	/* fifo */
	u32 pbdma_mask;
	u64 userd;
	u32 userd_bar1;
	u64 runl[2];
	int runl_cur;
	struct nv_chan *chans[NV_GPU_CHIDS];
	/* gr */
	u32 rop_nr, gpc_nr, tpc_total, tpc_max, sm_nr;
	u8 tpc_nr[NV_GPU_GPCS];
	struct { u8 gpc, tpc; } sm[NV_GPU_GPCS * NV_GPU_TPCS];
	u8 tile[NV_GPU_GPCS * NV_GPU_TPCS];
	u8 screen_tile_row_offset;
	u32 zbc_color_fmt[16], zbc_depth_fmt[16];
	u32 size; /* context image size reported by the HUB fuc */
	u64 pagepool, bundle_cb, attrib_cb;
	u64 golden_buf, golden; /* golden context image, 0 = not generated */
	u32 golden_buf_size;
	u32 flush_timeouts; /* VM invalidates that were never acknowledged */
};

/* Kernel-object VRAM: [base, base + NV_HEAP_PAGES * 4 KiB). */
u64 nv_heap_alloc(struct nv_gpu *, u32 size, u32 align);
void nv_heap_free(struct nv_gpu *, u64 addr, u32 size);
void nv_vram_zero(struct nv_gpu *, u64 addr, u32 size);

int nv_vmm_new(struct nv_gpu *, struct nv_vmm *);
void nv_vmm_del(struct nv_gpu *, struct nv_vmm *);
int nv_vmm_map(struct nv_gpu *, struct nv_vmm *, u64 va, u64 addr, u64 size,
	       enum nv_target, bool priv);
/* With a GF100 storage type (PTE kind); compressed kinds must already be
 * their uncompressed fallback (nv_vmm_kind). */
int nv_vmm_map_kind(struct nv_gpu *, struct nv_vmm *, u64 va, u64 addr, u64 size,
		    enum nv_target, bool priv, u32 kind);
int nv_vmm_kind(u32 kind);
void nv_vmm_unmap(struct nv_gpu *, struct nv_vmm *, u64 va, u64 size);
int nv_vmm_flush(struct nv_gpu *, struct nv_vmm *);
/* Walk the page tables as the GPU would; false when va is not mapped. */
bool nv_vmm_lookup(struct nv_gpu *, struct nv_vmm *, u64 va, u64 *addr);

/* Bring PFIFO and PGRAPH up: reset both through PMC, then LTC, PFIFO and
 * PGRAPH with nouveau's built-in ctxsw firmware. userd_bar1 is a free
 * 512 KiB BAR1 range for the channels' USERD pages. */
int nv_gpu_init(struct nv_gpu *, struct nvkm_device *, struct nv_disp *,
		u64 heap_base, u32 userd_bar1);
/* Put PMC_ENABLE back as nv_gpu_init found it: disables (and so resets)
 * PFIFO and PGRAPH unless they were already running. */
void nv_gpu_fini(struct nv_gpu *);

int nv_chan_new(struct nv_gpu *, struct nv_chan *, u64 gpfifo_va, u32 gpfifo_nr);
int nv_chan_gr(struct nv_gpu *, struct nv_chan *, u64 va);
int nv_chan_start(struct nv_gpu *, struct nv_chan *);
int nv_chan_stop(struct nv_gpu *, struct nv_chan *);
void nv_chan_del(struct nv_gpu *, struct nv_chan *);
void nv_chan_kick(struct nv_gpu *, struct nv_chan *, u32 put);
u32 nv_chan_get(struct nv_gpu *, struct nv_chan *);

/* PFIFO/PGRAPH error state, polled (there is no interrupt handler). */
struct nv_gpu_fault {
	u32 fifo_intr, mmu_units, pbdma_intr, gr_intr, gr_status, engine_status;
	u32 unit, inst, type;
	u64 addr;
	u32 pbdma_stat, pbdma_addr, pbdma_data;
};
bool nv_gpu_faulted(struct nv_gpu *, struct nv_gpu_fault *);
u32 nv_fifo_pbdma_intr(struct nv_gpu *, bool (*sw)(void *ctx, int chid, u32 subc, u32 mthd,
						   u32 data), void *ctx, int *chid);
