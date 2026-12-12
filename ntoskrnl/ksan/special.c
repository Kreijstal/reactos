/*
 * PROJECT: ReactOS
 * LICENSE: MIT
 * PURPOSE: Outlined kernel address checks for ARM3 Special Pool.
 */
#include <ntoskrnl.h>
#include "special.h"

/* Each allocation owns a data page followed by a guard page. Publish both
 * offsets with one aligned store. There are no allocations or locks on the
 * access path, including during early initialization and high-IRQL calls. */
C_ASSERT(PAGE_SIZE <= 0x8000);
#define KASAN_FREED 0xffffffffUL
#define KASAN_ILLEGAL_ACCESS_CODE 0x1f2 /* Microsoft bug check 0x1F2 */
static volatile ULONG KasanBounds[KASAN_MAX_SPECIAL_PTES / 2];
static ULONG_PTR KasanBase;
static ULONG KasanSlots;

VOID
KasanSpecialPoolInitialize(PVOID Base, ULONG Ptes)
{
    ASSERT(Ptes <= KASAN_MAX_SPECIAL_PTES);
    KasanBase = (ULONG_PTR)Base;
    KasanSlots = Ptes / 2;
}

static __inline ULONG_PTR
KasanSlot(ULONG_PTR Address)
{
    return (Address - KasanBase) >> (PAGE_SHIFT + 1);
}

VOID
KasanSpecialPoolAllocate(PVOID Address, SIZE_T Length)
{
    ULONG Offset = BYTE_OFFSET(Address);
    ULONG_PTR Index = KasanSlot((ULONG_PTR)Address);

    ASSERT(Index < KasanSlots && Length <= PAGE_SIZE - Offset);
    KasanBounds[Index] = (Offset << 16) | (ULONG)(Offset + Length);
}

VOID
KasanSpecialPoolFree(PVOID Address)
{
    ULONG_PTR Index = KasanSlot((ULONG_PTR)Address);

    ASSERT(Index < KasanSlots);
    KasanBounds[Index] = KASAN_FREED;
}

static __inline VOID
KasanCheck(ULONG_PTR Address, SIZE_T Length, ULONG Write, ULONG_PTR Caller)
{
    ULONG_PTR Index = KasanSlot(Address);
    ULONG Offset, Bounds, Start, End;

    if (Index >= KasanSlots || !Length)
        return;

    Bounds = KasanBounds[Index];
    if (!Bounds)
        return; /* No allocation has ever occupied this slot. */

    Start = Bounds >> 16;
    End = Bounds & 0xffff;
    Offset = (ULONG)((Address - KasanBase) & (2 * PAGE_SIZE - 1));
    if (Bounds != KASAN_FREED && Offset >= Start && Offset < End && Length <= End - Offset)
        return;

    if (Bounds != KASAN_FREED && Offset >= Start && Offset < End)
        Address += End - Offset;
    KeBugCheckEx(KASAN_ILLEGAL_ACCESS_CODE, Address, Length, Caller,
                 (Write << 8) | (Bounds == KASAN_FREED ? 0xfd : 0xfa));
}

#define KASAN_CHECK(Address, Size, Write) \
    KasanCheck((ULONG_PTR)(Address), (Size), (Write), (ULONG_PTR)__builtin_return_address(0))

#define KASAN_WIDTH(Size) \
    VOID __cdecl __asan_load##Size##_noabort(PVOID Address) { KASAN_CHECK(Address, Size, 0); } \
    VOID __cdecl __asan_store##Size##_noabort(PVOID Address) { KASAN_CHECK(Address, Size, 1); }

KASAN_WIDTH(1)
KASAN_WIDTH(2)
KASAN_WIDTH(4)
KASAN_WIDTH(8)
KASAN_WIDTH(16)

VOID __cdecl __asan_loadN_noabort(PVOID Address, SIZE_T Length)
{
    KASAN_CHECK(Address, Length, 0);
}

VOID __cdecl __asan_storeN_noabort(PVOID Address, SIZE_T Length)
{
    KASAN_CHECK(Address, Length, 1);
}

/* GCC emits this hook before noreturn calls even with asan-stack=0.
 * There is no stack shadow to unwind. Pool tracking is global and must
 * remain live across thread exits and exception transfers. */
VOID __cdecl __asan_handle_no_return(VOID)
{
}
