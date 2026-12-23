/*
 * PROJECT:     ReactOS Intel I225/I226 Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     What igc_hw.c needs to be built for the host
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#pragma once

#include <stdint.h>
#include <string.h>

#define VOID        void
#define TRUE        1
#define FALSE       0
#define UNREFERENCED_PARAMETER(x) (void)(x)

typedef uint8_t UCHAR, BOOLEAN;
typedef uint16_t USHORT, *PUSHORT;
typedef uint32_t ULONG, *PULONG;
typedef uint64_t ULONG64;
