/* SPDX-License-Identifier: MIT
 * Mesa's radeon_noop drm-shim (src/amd/drm-shim/radeon_noop_drm_shim.c,
 * Mesa 25.0.7) changed to answer as radeonfb does on the ASUS X550DP and
 * to write every command stream to $RADEON_CAPTURE/cs-NNN.txt with its
 * relocations and the size and tiling of each buffer. The capture
 * script builds it in place of the original.
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common/amd_family.h"
#include "drm-shim/drm_shim.h"
#include "util/log.h"
#include <util/u_math.h>
#include <radeon_drm.h>

int capture_info(unsigned Request, unsigned long long *Value, unsigned *Size);
unsigned long long capture_heap(void);

bool drm_shim_driver_prefers_first_render_node = true;

/* What GEM_CREATE and SET_TILING told the kernel, per handle. */
#define CAPTURE_HANDLES 65536
static struct {
   uint64_t size;
   uint32_t domain, flags, tiling, pitch;
} buffers[CAPTURE_HANDLES];
static unsigned captured;

static int
radeon_ioctl_noop(int fd, unsigned long request, void *arg)
{
   return 0;
}

static int
radeon_ioctl_info(int fd, unsigned long request, void *arg)
{
   struct drm_radeon_info *info = arg;
   unsigned long long value = 0;
   unsigned size = 4;
   int r;

   if (info->request == RADEON_INFO_RING_WORKING ||
       info->request == RADEON_INFO_WANT_HYPERZ ||
       info->request == RADEON_INFO_WANT_CMASK)
      value = *(uint32_t *)(uintptr_t)info->value;
   r = capture_info(info->request, &value, &size);
   if (r)
      return r;
   memcpy((void *)(uintptr_t)info->value, &value, size);
   return 0;
}

static int
radeon_ioctl_gem_info(int fd, unsigned long request, void *arg)
{
   struct drm_radeon_gem_info *info = arg;

   info->vram_size = info->vram_visible = info->gart_size = capture_heap();
   return 0;
}

static int
radeon_ioctl_gem_create(int fd, unsigned long request, void *arg)
{
   struct drm_radeon_gem_create *create = arg;

   struct shim_fd *shim_fd = drm_shim_fd_lookup(fd);
   struct shim_bo *bo = calloc(1, sizeof(*bo));
   size_t size = (size_t)align64(create->size, 4096);

   drm_shim_bo_init(bo, size);

   create->handle = drm_shim_bo_get_handle(shim_fd, bo);
   if (create->handle < CAPTURE_HANDLES) {
      buffers[create->handle].size = size;
      buffers[create->handle].domain = create->initial_domain;
      buffers[create->handle].flags = create->flags;
      buffers[create->handle].tiling = 0;
      buffers[create->handle].pitch = 0;
   }

   drm_shim_bo_put(bo);

   return 0;
}

static int
radeon_ioctl_gem_set_tiling(int fd, unsigned long request, void *arg)
{
   struct drm_radeon_gem_set_tiling *t = arg;

   if (t->handle < CAPTURE_HANDLES) {
      buffers[t->handle].tiling = t->tiling_flags;
      buffers[t->handle].pitch = t->pitch;
   }
   return 0;
}

static int
radeon_ioctl_gem_mmap(int fd, unsigned long request, void *arg)
{
   struct drm_radeon_gem_mmap *mmap_bo = arg;

   struct shim_fd *shim_fd = drm_shim_fd_lookup(fd);
   struct shim_bo *bo = drm_shim_bo_lookup(shim_fd, mmap_bo->handle);

   mmap_bo->addr_ptr = drm_shim_bo_get_mmap_offset(shim_fd, bo);

   return 0;
}

static int
radeon_ioctl_gem_userptr(int fd, unsigned long request, void *arg)
{
   /* probed at winsys init, just return no support. */
   return -EINVAL;
}

static int
radeon_ioctl_cs(int fd, unsigned long request, void *arg)
{
   struct drm_radeon_cs *cs = arg;
   const uint64_t *chunks = (const uint64_t *)(uintptr_t)cs->chunks;
   const char *dir = getenv("RADEON_CAPTURE");
   char path[PATH_MAX];
   FILE *f;

   if (!dir)
      return 0;
   snprintf(path, sizeof(path), "%s/cs-%03u.txt", dir, captured++);
   f = fopen(path, "w");
   if (!f)
      return -EIO;
   for (unsigned c = 0; c < cs->num_chunks; c++) {
      const struct drm_radeon_cs_chunk *k = (const void *)(uintptr_t)chunks[c];
      const uint32_t *d = (const uint32_t *)(uintptr_t)k->chunk_data;

      if (k->chunk_id == RADEON_CHUNK_ID_RELOCS) {
         const struct drm_radeon_cs_reloc *r = (const void *)d;

         for (unsigned i = 0; i < k->length_dw / 4; i++) {
            unsigned h = r[i].handle < CAPTURE_HANDLES ? r[i].handle : 0;
            fprintf(f, "reloc %u handle %u read 0x%x write 0x%x flags 0x%x "
                    "size %llu domain 0x%x tiling 0x%x pitch %u\n", i,
                    r[i].handle, r[i].read_domains, r[i].write_domain, r[i].flags,
                    (unsigned long long)buffers[h].size, buffers[h].domain,
                    buffers[h].tiling, buffers[h].pitch);
         }
      } else {
         fprintf(f, "chunk %u dwords %u\n", k->chunk_id, k->length_dw);
         for (unsigned i = 0; i < k->length_dw; i++)
            fprintf(f, "%08x%c", d[i], i % 8 == 7 || i + 1 == k->length_dw ? '\n' : ' ');
      }
   }
   fclose(f);
   return 0;
}

static ioctl_fn_t driver_ioctls[] = {
   [DRM_RADEON_CS] = radeon_ioctl_cs,
   [DRM_RADEON_INFO] = radeon_ioctl_info,
   [DRM_RADEON_GEM_SET_DOMAIN] = radeon_ioctl_noop,
   [DRM_RADEON_GEM_SET_TILING] = radeon_ioctl_gem_set_tiling,
   [DRM_RADEON_GEM_WAIT_IDLE] = radeon_ioctl_noop,
   [DRM_RADEON_GEM_INFO] = radeon_ioctl_gem_info,
   [DRM_RADEON_GEM_CREATE] = radeon_ioctl_gem_create,
   [DRM_RADEON_GEM_MMAP] = radeon_ioctl_gem_mmap,
   [DRM_RADEON_GEM_USERPTR] = radeon_ioctl_gem_userptr,
};

void
drm_shim_driver_init(void)
{
   shim_device.bus_type = DRM_BUS_PCI;
   shim_device.driver_name = "radeon";
   shim_device.driver_ioctls = driver_ioctls;
   shim_device.driver_ioctl_count = ARRAY_SIZE(driver_ioctls);

   shim_device.version_major = 2;
   shim_device.version_minor = 50;
   shim_device.version_patchlevel = 0;

   static const char uevent_content[] =
      "DRIVER=radeon\n"
      "PCI_CLASS=30000\n"
      "PCI_ID=1002:990D\n"
      "PCI_SUBSYS_ID=1043:21AD\n"
      "PCI_SLOT_NAME=0000:00:01.0\n"
      "MODALIAS=pci:v00001002d0000990Dsv00001043sd000021ADbc03sc00i00\n";
   drm_shim_override_file(uevent_content,
                          "/sys/dev/char/%d:%d/device/uevent",
                          DRM_MAJOR, render_node_minor);
   drm_shim_override_file("0x0\n",
                          "/sys/dev/char/%d:%d/device/revision",
                          DRM_MAJOR, render_node_minor);
   drm_shim_override_file("0x1002",
                          "/sys/dev/char/%d:%d/device/vendor",
                          DRM_MAJOR, render_node_minor);
   drm_shim_override_file("0x1002",
                          "/sys/devices/pci0000:00/0000:00:01.0/vendor");
   drm_shim_override_file("0x990d",
                          "/sys/dev/char/%d:%d/device/device",
                          DRM_MAJOR, render_node_minor);
   drm_shim_override_file("0x990d",
                          "/sys/devices/pci0000:00/0000:00:01.0/device");
   drm_shim_override_file("0x1043",
                          "/sys/dev/char/%d:%d/device/subsystem_vendor",
                          DRM_MAJOR, render_node_minor);
   drm_shim_override_file("0x1043",
                          "/sys/devices/pci0000:00/0000:00:01.0/subsystem_vendor");
   drm_shim_override_file("0x21ad",
                          "/sys/dev/char/%d:%d/device/subsystem_device",
                          DRM_MAJOR, render_node_minor);
   drm_shim_override_file("0x21ad",
                          "/sys/devices/pci0000:00/0000:00:01.0/subsystem_device");
}
