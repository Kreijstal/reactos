/* SPDX-License-Identifier: GPL-2.0-or-later
 * Native RV64 test image. Both addresses below must identify the same word:
 * the first comes from DIR64 and the second from PC-relative instructions.
 */
#include "halp.h"

static volatile uint64_t Storage;
static volatile uint64_t *volatile Pointer = &Storage;

uint64_t
PeEntry(const RV_BOOT_INFO *Info, uintptr_t Base)
{
    if (!Info->Timebase || !Info->HartCount || (Base >> 32) != 0xffffffff ||
        (uintptr_t)PeEntry != Base + 0x1000 || Pointer != &Storage || Storage)
        return 1;
    *Pointer = Info->HartCount;
    return Storage != Info->HartCount;
}
