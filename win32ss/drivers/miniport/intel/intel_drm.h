/*
 * PROJECT:     ReactOS Intel HD Graphics miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The kernel half of Mesa's iris driver
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */
#pragma once

#include "intel.h"

typedef struct _INTEL_DRM INTEL_DRM;

typedef struct
{
    PINTEL_GPU Gpu;
    ULONG Generation;                   /* 8 or 12 */
    USHORT DeviceId;
    UCHAR Revision;
    BOOLEAN Gt3;
    ULONGLONG ApertureBytes;
} INTEL_DRM_SETUP;

/* Starts the engines. NULL if there is no 3D; only one adapter has it. */
INTEL_DRM *IntelDrmCreate(const INTEL_DRM_SETUP *Setup);
/* IOCTL_INTEL_DRM, in the caller's process */
VP_STATUS IntelDrmRequest(INTEL_DRM *Drm, PVIDEO_REQUEST_PACKET Packet);
