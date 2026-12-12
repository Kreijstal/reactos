/* Private hooks for the checked Special Pool build. */
#pragma once

#define KASAN_MAX_SPECIAL_PTES 0x6000

VOID KasanSpecialPoolInitialize(PVOID Base, ULONG Ptes);
VOID KasanSpecialPoolAllocate(PVOID Address, SIZE_T Length);
VOID KasanSpecialPoolFree(PVOID Address);
