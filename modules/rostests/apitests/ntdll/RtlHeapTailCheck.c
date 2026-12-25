/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for heaps that check the end of their blocks
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

START_TEST(RtlHeapTailCheck)
{
    PUCHAR Blocks[64];
    SIZE_T Size;
    HANDLE Heap;
    ULONG i;
    UCHAR Saved;

    Heap = RtlCreateHeap(HEAP_GROWABLE | HEAP_TAIL_CHECKING_ENABLED, NULL, 0, 0, NULL, NULL);
    ok(Heap != NULL, "No heap\n");
    if (!Heap)
        return;

    for (i = 0; i < RTL_NUMBER_OF(Blocks); i++)
    {
        Size = i * 7 + 1;
        Blocks[i] = RtlAllocateHeap(Heap, 0, Size);
        ok(Blocks[i] != NULL, "%lu: no block\n", i);
        if (Blocks[i])
        {
            RtlFillMemory(Blocks[i], Size, 0x55);
            ok(RtlValidateHeap(Heap, 0, Blocks[i]), "%lu: a good block of %lu bytes is not valid\n",
               i, (ULONG)Size);
        }
    }
    ok(RtlValidateHeap(Heap, 0, NULL), "The heap is not valid\n");

    /* One byte behind the end */
    for (i = 0; i < RTL_NUMBER_OF(Blocks); i += 9)
    {
        if (!Blocks[i])
            continue;
        Size = i * 7 + 1;
        Saved = Blocks[i][Size];
        Blocks[i][Size] = 0x55;
        ok(!RtlValidateHeap(Heap, 0, Blocks[i]), "%lu: a write behind the block is not found\n", i);
        Blocks[i][Size] = Saved;
        ok(RtlValidateHeap(Heap, 0, Blocks[i]), "%lu: the block is not valid again\n", i);
    }

    for (i = 0; i < RTL_NUMBER_OF(Blocks); i++)
    {
        if (Blocks[i])
            ok(RtlFreeHeap(Heap, 0, Blocks[i]), "%lu: RtlFreeHeap failed\n", i);
    }
    ok(RtlDestroyHeap(Heap) == NULL, "RtlDestroyHeap failed\n");
}
