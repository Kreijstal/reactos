/*
 * PROJECT:     ReactOS AMD Radeon ATOM-BIOS Framebuffer Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The miniport's side of the radeon KMS subset (radeon_drm.c).
 *              Kept apart from radeon.h: the Linux compatibility macros of
 *              atom_os.h and drm/rcs_compat.h do not mix.
 * COPYRIGHT:   Copyright 2026 Kreijstal <elektrischrainbow@gmail.com>
 */
#pragma once

#include "drm/rdrm_proto.h"

typedef struct _RADEON_DRM RADEON_DRM;

/* What the KMS subset needs from the adapter, once CP0 was kept running. */
typedef struct
{
    PVOID HwDeviceExtension;
    PHYSICAL_ADDRESS FbPhysical; /* BAR0 */
    ULONG FbBarLength;
    ULONG Window;                /* framebuffer window at the start of BAR0 */
    ULONGLONG VramBase;          /* GPU address of VRAM offset 0 */
    ULONGLONG Usable;            /* VRAM below the ATOM firmware reservation */
    ARUBA_CP *Cp;                /* ring 0, without IB slots yet */
    ULONG DeviceId, Family, GbAddrConfig, BackendMap;
    ULONG Gart;                  /* nonzero: try the GART for GTT buffers */
    /* Copy the rectangles from a finished linear buffer at GPU address
     * Source (pixel (0, 0) on screen pixel (X, Y)) to the visible primary
     * and wait. Returns 0 or -errno, in Linux numbers. */
    int (*Present)(PVOID HwDeviceExtension, ULONGLONG Source, ULONG Pitch, LONG X, LONG Y,
                   const RDRM_RECT *Rects, ULONG Count);
} RADEON_DRM_SETUP;

/* Adds the IB slots to Cp, opens the heap past the window and registers
 * the process-exit cleanup. NULL if the KMS subset cannot run. */
RADEON_DRM *RadeonDrmCreate(const RADEON_DRM_SETUP *Setup);
/* Nonzero if GTT buffers go through the GART: context 0 of the VM is on
 * and the DMA0 checks must expect it. */
int RadeonDrmGart(const RADEON_DRM *Drm);
/* IOCTL_RADEON_DRM, in the caller's process. */
VP_STATUS RadeonDrmIoctl(RADEON_DRM *Drm, PVIDEO_REQUEST_PACKET Request);
