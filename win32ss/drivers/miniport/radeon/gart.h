/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* The PCIE GART of Cayman/ARUBA (Linux ni.c cayman_pcie_gart_enable):
 * VM context 0 translates one flat range of GPU addresses through a table
 * of 64-bit entries in VRAM; VRAM itself stays in the system aperture and
 * passes through. */
#define RADEON_GART_BYTES (1024u << 20) /* radeon_gart_size_auto */
#define RADEON_GART_PAGES (RADEON_GART_BYTES >> 12)
#define RADEON_GART_TABLE_BYTES (RADEON_GART_PAGES * 8u)
/* The VRAM the GART takes: the table, then the page that faults and
 * system-aperture misses go to. */
#define RADEON_GART_VRAM_BYTES (RADEON_GART_TABLE_BYTES + 4096u)

/* R600_PTE_*: an entry for a snooped, cached system page. */
#define RADEON_PTE_VALID 1u
#define RADEON_PTE_SYSTEM 2u
#define RADEON_PTE_SNOOPED 4u
#define RADEON_PTE_READABLE 0x20u
#define RADEON_PTE_WRITEABLE 0x40u
#define RADEON_PTE_PAGE (RADEON_PTE_VALID | RADEON_PTE_SYSTEM | RADEON_PTE_SNOOPED | \
                         RADEON_PTE_READABLE | RADEON_PTE_WRITEABLE)

#define RADEON_GART_SAVED 16u

typedef struct
{
    volatile ULONG *Regs;
    volatile ULONGLONG *Table;  /* CPU view of the table, followed by the scratch page */
    ULONGLONG TableVa;          /* GPU address of the table; the scratch page follows */
    ULONGLONG Base;             /* GPU address of GTT page 0 */
    ULONGLONG VramStart, VramEnd; /* the system aperture, inclusive */
    ULONGLONG Dummy;            /* system page unbound entries name */
    ULONG Saved[RADEON_GART_SAVED];
    int Enabled;
} RADEON_GART;

/* Where the GTT goes: right below VRAM as Linux radeon_gtt_location puts
 * it if there is room, else above. From MC_VM_FB_LOCATION. Zero if
 * neither fits under the 40-bit MC address space. */
ULONGLONG RadeonGartPlace(ULONG FbLocation, ULONGLONG *VramStart, ULONGLONG *VramEnd);
/* Fills the table with the dummy page and turns on the system aperture,
 * the L1 TLB, the L2 and context 0. Remembers what it changed. */
void RadeonGartEnable(RADEON_GART *G);
/* Context 0 off and the saved registers back. */
void RadeonGartDisable(RADEON_GART *G);
/* Page Index of the GTT: a system page, or the dummy page. Flush after. */
void RadeonGartSet(RADEON_GART *G, ULONG Index, ULONGLONG Physical);
void RadeonGartClear(RADEON_GART *G, ULONG Index);
/* The GPU sees the entries written since the last flush. */
void RadeonGartFlush(RADEON_GART *G);
