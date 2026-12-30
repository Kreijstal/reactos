/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for freeing heap blocks when no memory can be committed
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#define BLOCK_COUNT 400
#define BLOCK_SIZE  0x18000
#define FILL_SIZE   0x4000000

static PVOID Blocks[BLOCK_COUNT];
static PVOID Separators[BLOCK_COUNT];

static
BOOL
SetMemoryLimit(HANDLE Job, SIZE_T Limit)
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION Info;

    ZeroMemory(&Info, sizeof(Info));
    if (Limit)
    {
        Info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        Info.ProcessMemoryLimit = Limit;
    }
    return SetInformationJobObject(Job, JobObjectExtendedLimitInformation, &Info, sizeof(Info));
}

START_TEST(HeapLowMemory)
{
    HANDLE Job, Heap;
    PCHAR Fill;
    SIZE_T Filled = 0;
    ULONG i, Invalid = 0, FirstInvalid = 0, Failed = 0, Reused = 0;
    BOOL Ret, Valid;

    Job = CreateJobObjectW(NULL, NULL);
    ok(Job != NULL, "CreateJobObjectW failed with %lu\n", GetLastError());
    if (!AssignProcessToJobObject(Job, GetCurrentProcess()))
    {
        skip("AssignProcessToJobObject failed with %lu\n", GetLastError());
        return;
    }

    Heap = HeapCreate(0, 0, 0);
    ok(Heap != NULL, "HeapCreate failed with %lu\n", GetLastError());
    Fill = VirtualAlloc(NULL, FILL_SIZE, MEM_RESERVE, PAGE_READWRITE);
    ok(Fill != NULL, "VirtualAlloc failed with %lu\n", GetLastError());
    if (!Heap || !Fill)
        return;

    for (i = 0; i < BLOCK_COUNT; i++)
    {
        Blocks[i] = HeapAlloc(Heap, 0, BLOCK_SIZE);
        Separators[i] = HeapAlloc(Heap, 0, 0x2000);
        if (!Blocks[i] || !Separators[i])
        {
            skip("Not enough memory\n");
            return;
        }
    }
    ok(HeapValidate(Heap, 0, NULL), "The heap is damaged before the test\n");

    /* From here on nothing more can be committed. Every block that is freed gives
       some memory back, which is used up again before the next one. */
    Ret = SetMemoryLimit(Job, 0x1000000);
    ok(Ret, "SetInformationJobObject failed with %lu\n", GetLastError());

    for (i = 0; i < BLOCK_COUNT; i++)
    {
        while (Filled < FILL_SIZE && VirtualAlloc(Fill + Filled, 0x1000, MEM_COMMIT, PAGE_READWRITE))
            Filled += 0x1000;
        if (Filled == FILL_SIZE)
            break;

        if (!HeapFree(Heap, 0, Blocks[i]))
            Failed++;
        Valid = HeapValidate(Heap, 0, NULL);
        if (!Valid && !Invalid++)
            FirstInvalid = i;
        if (Invalid)
            break;
    }

    SetMemoryLimit(Job, 0);

    ok(Filled < FILL_SIZE, "The memory limit does not work\n");
    ok(Failed == 0, "%lu blocks were not freed\n", Failed);
    ok(Invalid == 0, "The heap was damaged by freeing block %lu\n", FirstInvalid);
    trace("%lu blocks freed, %lu KB filled\n", i, (ULONG)(Filled / 1024));

    if (!Invalid)
    {
        for (i = 0; i < BLOCK_COUNT; i++)
        {
            Blocks[i] = HeapAlloc(Heap, HEAP_ZERO_MEMORY, BLOCK_SIZE);
            if (Blocks[i])
                Reused++;
        }
        ok(Reused == BLOCK_COUNT, "Only %lu blocks could be allocated again\n", Reused);
        ok(HeapValidate(Heap, 0, NULL), "The heap is damaged\n");
        ok(HeapDestroy(Heap), "HeapDestroy failed with %lu\n", GetLastError());
    }

    VirtualFree(Fill, 0, MEM_RELEASE);
}
