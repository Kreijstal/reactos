/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test HeapValidate with a block whose memory is gone
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "precomp.h"

START_TEST(HeapValidate)
{
    HANDLE Heap;
    PVOID Block, Memory;

    Heap = HeapCreate(0, 0, 0);
    ok(Heap != NULL, "HeapCreate failed: %lu\n", GetLastError());
    Block = HeapAlloc(Heap, 0, 100);
    ok(Block != NULL, "No block\n");
    ok(HeapValidate(Heap, 0, Block), "The block is not valid\n");

    /* Not readable, like a freed block that the heap has decommitted */
    Memory = VirtualAlloc(NULL, 0x10000, MEM_RESERVE, PAGE_NOACCESS);
    ok(Memory != NULL, "VirtualAlloc failed: %lu\n", GetLastError());
    StartSeh()
        ok(!HeapValidate(Heap, 0, (PCHAR)Memory + 0x1000), "The block is valid\n");
    EndSeh(STATUS_SUCCESS);
    VirtualFree(Memory, 0, MEM_RELEASE);

    /* The heap is not left locked */
    ok(HeapFree(Heap, 0, Block), "HeapFree failed: %lu\n", GetLastError());
    ok(HeapValidate(Heap, 0, NULL), "The heap is not valid\n");
    HeapDestroy(Heap);
}
