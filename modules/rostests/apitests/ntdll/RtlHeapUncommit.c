/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for heaps that give memory back to the system
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define BIG_SIZE 0x20000

/* Let the memory that is given back begin at every possible place of a page */
START_TEST(RtlHeapUncommit)
{
    PUCHAR Small, Big;
    HANDLE Heap;
    SIZE_T Size, i;

    for (Size = 1; Size <= 2 * PAGE_SIZE; Size += 2 * sizeof(PVOID))
    {
        /* Without a lock there is no low fragmentation heap for the small block */
        Heap = RtlCreateHeap(HEAP_GROWABLE | HEAP_NO_SERIALIZE, NULL, 0, 0, NULL, NULL);
        ok(Heap != NULL, "%lx: no heap\n", (ULONG)Size);
        if (!Heap)
            return;

        Small = RtlAllocateHeap(Heap, 0, Size);
        Big = RtlAllocateHeap(Heap, 0, BIG_SIZE);
        ok(Small != NULL && Big != NULL, "%lx: no blocks\n", (ULONG)Size);
        if (Small && Big)
        {
            RtlFillMemory(Small, Size, 0x55);
            ok(RtlFreeHeap(Heap, 0, Big), "%lx: RtlFreeHeap failed\n", (ULONG)Size);
            ok(RtlValidateHeap(Heap, 0, NULL), "%lx: not valid after the memory is given back\n", (ULONG)Size);

            /* Use the memory again */
            Small = RtlReAllocateHeap(Heap, 0, Small, Size + BIG_SIZE);
            ok(Small != NULL, "%lx: no larger block\n", (ULONG)Size);
            ok(RtlValidateHeap(Heap, 0, NULL), "%lx: not valid after the block grew\n", (ULONG)Size);
            if (Small)
            {
                for (i = 0; i < Size && Small[i] == 0x55; i++);
                ok(i == Size, "%lx: the contents changed at %lx\n", (ULONG)Size, (ULONG)i);
                ok(RtlFreeHeap(Heap, 0, Small), "%lx: RtlFreeHeap failed\n", (ULONG)Size);
            }
            ok(RtlValidateHeap(Heap, 0, NULL), "%lx: not valid at the end\n", (ULONG)Size);
        }
        ok(RtlDestroyHeap(Heap) == NULL, "%lx: RtlDestroyHeap failed\n", (ULONG)Size);
    }
}
