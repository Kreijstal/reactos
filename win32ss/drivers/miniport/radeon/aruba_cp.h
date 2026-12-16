/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* Ring dwords per submission: MODE_CONTROL, INDIRECT_BUFFER, two
 * SURFACE_SYNCs and EVENT_WRITE_EOP, padded with PACKET2. */
#define ARUBA_CP_SUBMIT_DWORDS 32u

typedef struct
{
    volatile ULONG *Regs;
    volatile ULONG *Ring;   /* CPU view of ring 0 */
    volatile ULONG *Fence;  /* CPU view of the fence dword */
    volatile ULONG *Ib;     /* CPU view of the IB slots, back to back */
    ULONGLONG RingVa, FenceVa, IbVa;
    ULONG Size;             /* ring dwords, a power of two */
    ULONG Slots, SlotDwords;
    ULONG Wptr;
    int Running;
} ARUBA_CP;

/* Copies Ib to Slot and queues it with a fence that writes Sequence.
 * Nonzero if the CP was given the work. */
int RadeonArubaCpSubmit(ARUBA_CP *Cp, ULONG Slot, const ULONG *Ib, ULONG Dwords, ULONG Sequence);
ULONG RadeonArubaCpFence(ARUBA_CP *Cp);
void RadeonArubaCpFlush(ARUBA_CP *Cp);
/* Nonzero if the CP is halted and the graphics blocks idle. */
int RadeonArubaCpHalt(ARUBA_CP *Cp);
