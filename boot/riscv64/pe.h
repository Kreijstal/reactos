/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdint.h>
#include <stddef.h>

#define RV_PE_PAGE 4096
#define RV_PE_CAPACITY (256 * 1024)
#define RV_PE_READ 1
#define RV_PE_WRITE 2
#define RV_PE_EXECUTE 4

typedef struct
{
    uint32_t EntryRva;
    uint8_t Pages[RV_PE_CAPACITY / RV_PE_PAGE];
} RV_PE_IMAGE;

/* Destination is a page-aligned RV_PE_CAPACITY-byte buffer. The runtime
 * virtual base may differ from the physical address used during loading. */
const char *RvLoadPe(const uint8_t *File, size_t Length, uint8_t *Destination,
                     uint64_t VirtualBase, RV_PE_IMAGE *Image);
