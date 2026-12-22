/* SPDX-License-Identifier: GPL-2.0-or-later
 * The nouveau kernel ABI subset (drm/ndrm.c) behind IOCTL_NOUVEAU_DRM:
 * buffers mapped into processes through BAR1, released at process exit.
 */
#pragma once
#include "nvkm/nvkm_glue.h"

typedef struct _NV_DRM NV_DRM;

typedef struct
{
    PVOID HwDeviceExtension;
    struct nv_gpu *Gpu;          /* after a passing engine self-test */
    PHYSICAL_ADDRESS Bar1;       /* CPU address of BAR1 */
    ULONG Bar1Length;
    ULONG Bar1Start;             /* first free BAR1 offset (1 MiB aligned) */
    ULONG DeviceId;
    ULONGLONG HeapStart;         /* VRAM above the kernel heap */
} NV_DRM_SETUP;

/* NULL (and a log line saying why) if the subset cannot run. */
NV_DRM *NvDrmCreate(const NV_DRM_SETUP *Setup);
VP_STATUS NvDrmIoctl(NV_DRM *Drm, PVIDEO_REQUEST_PACKET Request);
