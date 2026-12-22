/* SPDX-License-Identifier: MIT
 * Offline Gallium test for the Windows build of Mesa 25.0.7 R600.
 * This process owns all BOs. Synthetic addresses have no physical meaning.
 * There is no device handle and no path from this test to kernel submission.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_shader_tokens.h"
#include "util/u_inlines.h"
#include "util/u_draw_quad.h"
#include "util/u_simple_shaders.h"
#include "cso_cache/cso_context.h"
#include "winsys/radeon_winsys.h"
#include "r600/r600_public.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "trace line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define LIMIT (64 * 1024 * 1024)
#define MAX_BO 128
typedef struct radeon_winsys WS;
typedef struct pb_buffer_lean BO;
typedef struct radeon_cmdbuf CS;
struct bo {
   BO base;
   uint64_t va;
   enum radeon_bo_domain domain;
   enum radeon_bo_flag flags;
   unsigned char *data;
};
struct batch {
   BO *objects[MAX_BO];
   unsigned usage[MAX_BO], count;
};

static uint64_t next_va = 0x1230000000ULL;
static unsigned objects, draws;
static struct pipe_fence_handle *const captured = (struct pipe_fence_handle *)&draws;

static void info(WS *ws, struct radeon_info *i)
{
   *i = (struct radeon_info) {
      .name = "ARUBA", .family = CHIP_ARUBA, .gfx_level = CAYMAN, .pci_id = 0x990d,
      .num_se = 1, .max_se = 1, .max_sa_per_se = 1, .num_cu = 4, .num_cu_per_sh = 4,
      .num_rb = 2, .max_render_backends = 2, .enabled_rb_mask = 3,
      .num_tile_pipes = 2, .r600_num_banks = 8, .pipe_interleave_bytes = 256,
      .gb_addr_config = 0x12010001, .r600_gb_backend_map = 0x10,
      .r600_gb_backend_map_valid = true, .r600_has_virtual_memory = true,
      .gfx_ib_pad_with_type2 = true, .clock_crystal_freq = 100000,
      .gart_page_size = 4096, .pte_fragment_size = 4096, .min_alloc_size = 256,
      .gart_size_kb = LIMIT / 1024, .vram_size_kb = LIMIT / 1024,
      .vram_vis_size_kb = LIMIT / 1024, .max_heap_size_kb = LIMIT / 1024,
   };
   i->ip[AMD_IP_GFX].num_queues = 1;
}

static BO *alloc_bo(WS *ws, uint64_t size, unsigned align,
                    enum radeon_bo_domain domain, enum radeon_bo_flag flags)
{
   struct bo *b = calloc(1, sizeof(*b));
   CHECK(b && size && size <= LIMIT && !(align & (align - 1)) && align <= LIMIT);
   if (align < 256)
      align = 256;
   next_va = (next_va + align - 1) & ~((uint64_t)align - 1);
   CHECK(next_va + size <= 0x1230000000ULL + LIMIT);
   b->va = next_va;
   next_va += size;
   pipe_reference_init(&b->base.reference, 1);
   b->base.size = size;
   b->base.alignment_log2 = util_logbase2(align);
   b->domain = domain;
   b->flags = flags;
   b->data = _aligned_malloc(size, align);
   CHECK(b->data);
   memset(b->data, 0, size);
   objects++;
   return &b->base;
}

static void free_bo(WS *ws, BO *b)
{
   _aligned_free(((struct bo *)b)->data);
   free(b);
   objects--;
}

static void *map(WS *ws, BO *b, CS *cs, enum pipe_map_flags usage) { return ((struct bo *)b)->data; }
static void unmap(WS *ws, BO *b) {}
static bool wait_bo(WS *ws, BO *b, uint64_t timeout, unsigned usage) { return true; }
static bool no(BO *b) { return false; }
static uint64_t address(BO *b) { return ((struct bo *)b)->va; }
static unsigned offset(BO *b) { return 0; }
static enum radeon_bo_domain domain(BO *b) { return ((struct bo *)b)->domain; }
static enum radeon_bo_flag flags(BO *b) { return ((struct bo *)b)->flags; }

static int surface(WS *ws, const struct radeon_info *i, const struct pipe_resource *r,
                   uint64_t flags, unsigned bpe, enum radeon_surf_mode mode,
                   struct radeon_surf *s)
{
   CHECK(r->width0 == 64 && r->height0 == 64 && r->depth0 == 1 && r->array_size == 1);
   CHECK(r->nr_samples <= 1 && !r->last_level && bpe == 4);
   *s = (struct radeon_surf) {
      .flags = flags, .blk_w = 1, .blk_h = 1, .bpe = bpe,
      .is_linear = true, .surf_size = 16384, .surf_alignment_log2 = 12,
   };
   s->u.legacy.bankw = s->u.legacy.bankh = s->u.legacy.mtilea = 1;
   s->u.legacy.tile_split = 256;
   s->u.legacy.level[0].nblk_x = s->u.legacy.level[0].nblk_y = 64;
   s->u.legacy.level[0].slice_size_dw = 4096;
   s->u.legacy.level[0].mode = RADEON_SURF_MODE_LINEAR_ALIGNED;
   return 0;
}

static struct radeon_winsys_ctx *ctx_create(WS *ws, enum radeon_ctx_priority p, bool lost)
{
   return (struct radeon_winsys_ctx *)ws;
}
static void ctx_destroy(struct radeon_winsys_ctx *ctx) {}
static bool cs_create(CS *cs, struct radeon_winsys_ctx *ctx, enum amd_ip_type ip,
                      void (*flush)(void *, unsigned, struct pipe_fence_handle **), void *data)
{
   CHECK(ip == AMD_IP_GFX);
   cs->csc = ctx;
   cs->priv = calloc(1, sizeof(struct batch));
   cs->current.max_dw = 16384;
   cs->current.buf = calloc(cs->current.max_dw, sizeof(uint32_t));
   CHECK(cs->priv && cs->current.buf);
   return true;
}

static void release(CS *cs)
{
   struct batch *b = cs->priv;
   while (b->count)
      radeon_bo_reference(cs->csc, &b->objects[--b->count], NULL);
   cs->current.cdw = 0;
}
static void cs_destroy(CS *cs)
{
   if (cs->priv) {
      release(cs);
      free(cs->priv);
      free(cs->current.buf);
   }
}
static int lookup(CS *cs, BO *bo)
{
   struct batch *b = cs->priv;
   for (unsigned j = 0; j < b->count; ++j)
      if (b->objects[j] == bo)
         return j;
   return -1;
}
static unsigned add(CS *cs, BO *bo, unsigned usage, enum radeon_bo_domain domains)
{
   struct batch *b = cs->priv;
   int slot = lookup(cs, bo);
   if (slot < 0) {
      CHECK(bo && b->count < MAX_BO);
      slot = b->count++;
      radeon_bo_reference(cs->csc, &b->objects[slot], bo);
      b->usage[slot] = 0;
   }
   b->usage[slot] |= usage;
   return slot;
}
static bool referenced(CS *cs, BO *bo, unsigned usage)
{
   struct batch *b = cs->priv;
   int slot = lookup(cs, bo);
   return slot >= 0 && (b->usage[slot] & usage);
}
static bool space(CS *cs, unsigned dw)
{
   return cs->current.cdw <= cs->current.max_dw && dw <= cs->current.max_dw - cs->current.cdw;
}
static void sync_cs(CS *cs) {}
static bool wait_fence(WS *ws, struct pipe_fence_handle *f, uint64_t timeout) { return f == captured; }
static void ref_fence(WS *ws, struct pipe_fence_handle **dest, struct pipe_fence_handle *f)
{
   CHECK(!f || f == captured);
   *dest = f;
}
static bool unref(WS *ws) { return true; }
static void destroy(WS *ws) {}
static int get_fd(WS *ws) { return -1; }
static uint64_t query(WS *ws, enum radeon_value_id value) { return 0; }
/* Every address used by this particular draw has an accompanying R600
 * relocation NOP. The offset is measured in dwords of a four-dword record.
 * This is a regression oracle for a fixed workload, not a general parser. */
static void check_bo(struct batch *b, const uint32_t *reloc, uint64_t va,
                     uint64_t bytes, unsigned usage)
{
   CHECK(reloc[0] == 0xc0001000 && !(reloc[1] & 3));
   unsigned slot = reloc[1] / 4;
   CHECK(slot < b->count && (b->usage[slot] & usage) == usage);
   struct bo *bo = (struct bo *)b->objects[slot];
   CHECK(va >= bo->va && bytes <= bo->base.size && va - bo->va <= bo->base.size - bytes);
   if (usage & RADEON_PRIO_SHADER_BINARY) {
      const unsigned char *code = bo->data + (va - bo->va);
      unsigned nonzero = 0;
      for (unsigned j = 0; j < bytes; ++j)
         nonzero |= code[j];
      CHECK(nonzero);
   }
}

static int flush(CS *cs, unsigned flags, struct pipe_fence_handle **f)
{
   struct batch *b = cs->priv;
   unsigned program = 0, resources = 0, primitive = 0, instances = 0;
   CHECK(space(cs, 0) && !cs->prev_dw);
   printf("batch %u dwords, %u BOs\n", cs->current.cdw, b->count);
   for (unsigned j = 0; j < cs->current.cdw;) {
      uint32_t header = cs->current.buf[j++];
      if (header == 0x80000000)
         continue;
      unsigned op = (header >> 8) & 255;
      unsigned n = 1 + ((header >> 16) & 0x3fff);
      CHECK(header >> 30 == 3 && n <= cs->current.cdw - j);
      const uint32_t *p = cs->current.buf + j;
      j += n;
      if (op == 0x10) {
         CHECK(n == 1 && !(p[0] & 3) && p[0] / 4 < b->count);
      } else if (op == 0x69) {
         CHECK(n > 1);
         uint64_t va = (uint64_t)p[1] << 8;
         if (p[0] == 0x318) { /* CB_COLOR0_BASE */
            CHECK(n >= 6 && p[2] == 7 && p[3] == 63 && (p[5] & 0xffc) == 0x168);
            CHECK(cs->current.cdw - j >= 2);
            check_bo(b, p + n, va, 64 * 64 * 4, RADEON_PRIO_COLOR_BUFFER | RADEON_USAGE_WRITE);
            resources |= 1;
         } else if (p[0] == 0x25f) { /* ALU constant cache */
            CHECK(cs->current.cdw - j >= 2);
            check_bo(b, p + n, va, 16, RADEON_PRIO_CONST_BUFFER | RADEON_USAGE_READ);
            resources |= 2;
         } else if (p[0] == 0x210 || p[0] == 0x217 || p[0] == 0x229) {
            CHECK(cs->current.cdw - j >= 2);
            check_bo(b, p + n, va, 16, RADEON_PRIO_SHADER_BINARY | RADEON_USAGE_READ);
            program |= p[0] == 0x210 ? 1 : p[0] == 0x217 ? 2 : 4;
         }
      } else if (op == 0x6d) {
         CHECK(n == 9 && cs->current.cdw - j >= 2);
         uint64_t va = p[1] | ((uint64_t)(p[3] & 255) << 32);
         CHECK((p[8] >> 30) == 3 && p[4] == 0x3440);
         if (p[0] == 0x1f00) {
            CHECK(p[2] == 95 && ((p[3] >> 8) & 0x7ff) == 32);
            check_bo(b, p + n, va, 96, RADEON_PRIO_VERTEX_BUFFER | RADEON_USAGE_READ);
            resources |= 4;
         } else {
            CHECK(p[0] == 0x78);
            check_bo(b, p + n, va, (uint64_t)p[2] + 1, RADEON_PRIO_CONST_BUFFER | RADEON_USAGE_READ);
            resources |= 8;
         }
      } else if (op == 0x68 && p[0] == 0x256) {
         CHECK(n == 2);
         primitive = p[1];
      } else if (op == 0x2f) {
         CHECK(n == 1);
         instances = p[0];
      } else if (op == 0x2d) {
         CHECK(program == 7 && resources == 15 && primitive == 4 && instances == 1);
         CHECK(n == 2 && p[0] == 3 && p[1] == 2);
         puts("VS, PS, fetch shader, constants, vertices, RGBA8 target and DRAW_INDEX_AUTO verified");
         draws++;
      }
   }
   if (f)
      *f = captured;
   release(cs);
   return 0;
}

static WS trace = {
   .query_info = info, .get_fd = get_fd, .destroy = destroy, .unref = unref, .query_value = query,
   .buffer_create = alloc_bo, .buffer_destroy = free_bo, .buffer_map = map, .buffer_unmap = unmap,
   .buffer_wait = wait_bo, .buffer_is_user_ptr = no, .buffer_is_suballocated = no,
   .buffer_get_virtual_address = address, .buffer_get_reloc_offset = offset,
   .buffer_get_initial_domain = domain, .buffer_get_flags = flags, .surface_init = surface,
   .ctx_create = ctx_create, .ctx_destroy = ctx_destroy,
   .cs_create = cs_create, .cs_destroy = cs_destroy, .cs_add_buffer = add,
   .cs_lookup_buffer = lookup, .cs_is_buffer_referenced = referenced,
   .cs_check_space = space, .cs_flush = flush, .cs_sync_flush = sync_cs,
   .fence_wait = wait_fence, .fence_reference = ref_fence,
};

int main(void)
{
   static const float vertices[3][8] = {
      {-0.75f, -0.75f, 0, 1, 0, 1, 0, 1},
      {-0.75f,  0.75f, 0, 1, 0, 1, 0, 1},
      { 0.75f, -0.75f, 0, 1, 0, 1, 0, 1}
   };
   const enum tgsi_semantic names[] = {TGSI_SEMANTIC_POSITION, TGSI_SEMANTIC_COLOR};
   const unsigned indices[] = {0, 0};
   struct pipe_resource image = {
      .target = PIPE_TEXTURE_2D, .format = PIPE_FORMAT_R8G8B8A8_UNORM,
      .width0 = 64, .height0 = 64, .depth0 = 1, .array_size = 1,
      .bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_LINEAR,
   };
   struct pipe_surface view = {.format = image.format};
   struct pipe_framebuffer_state fb = {.width = 64, .height = 64, .nr_cbufs = 1};
   struct pipe_rasterizer_state rast = {
      .half_pixel_center = 1, .bottom_edge_rule = 1, .depth_clip_near = 1, .depth_clip_far = 1,
   };
   struct pipe_blend_state blend = {0};
   struct pipe_depth_stencil_alpha_state depth = {0};
   struct pipe_viewport_state vp = {
      .scale = {32, 32, 0.5f}, .translate = {32, 32, 0.5f},
      .swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X, .swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y,
      .swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z, .swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W,
   };
   struct cso_velems_state elements = {.count = 2};
   for (unsigned j = 0; j < 2; ++j) {
      elements.velems[j].src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
      elements.velems[j].src_stride = 32;
      elements.velems[j].src_offset = 16 * j;
   }
   blend.rt[0].colormask = PIPE_MASK_RGBA;
   setbuf(stdout, NULL);
   puts("Creating Aruba R600 screen (capture only)");
   struct pipe_screen *s = r600_screen_create(&trace, NULL);
   CHECK(s);
   trace.screen = s;
   puts(s->get_name(s));
   struct pipe_context *p = s->context_create(s, NULL, 0);
   CHECK(p);
   struct cso_context *c = cso_create_context(p, 0);
   CHECK(c);
   struct pipe_resource *vb = pipe_buffer_create(s, PIPE_BIND_VERTEX_BUFFER, PIPE_USAGE_DEFAULT, sizeof(vertices));
   CHECK(vb);
   pipe_buffer_write(p, vb, 0, sizeof(vertices), vertices);
   struct pipe_resource *target = s->resource_create(s, &image);
   CHECK(target);
   fb.cbufs[0] = p->create_surface(p, target, &view);
   CHECK(fb.cbufs[0]);
   void *vs = util_make_vertex_passthrough_shader(p, 2, names, indices, false);
   void *ps = util_make_fragment_passthrough_shader(p, TGSI_SEMANTIC_COLOR,
                                                   TGSI_INTERPOLATE_PERSPECTIVE, true);
   CHECK(vs && ps);
   cso_set_framebuffer(c, &fb);
   cso_set_blend(c, &blend);
   cso_set_depth_stencil_alpha(c, &depth);
   cso_set_rasterizer(c, &rast);
   cso_set_viewport(c, &vp);
   cso_set_vertex_shader_handle(c, vs);
   cso_set_fragment_shader_handle(c, ps);
   cso_set_vertex_elements(c, &elements);
   util_draw_vertex_buffer(p, c, vb, 0, false, MESA_PRIM_TRIANGLES, 3, 2);
   p->flush(p, NULL, 0);
   cso_destroy_context(c);
   p->delete_vs_state(p, vs);
   p->delete_fs_state(p, ps);
   pipe_surface_reference(&fb.cbufs[0], NULL);
   pipe_resource_reference(&target, NULL);
   pipe_resource_reference(&vb, NULL);
   p->destroy(p);
   s->destroy(s);
   CHECK(!objects && draws == 1);
   puts("Aruba R600 Gallium triangle capture PASS");
   return 0;
}
