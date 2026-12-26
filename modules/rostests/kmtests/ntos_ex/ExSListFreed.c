/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Free the entries of an interlocked list while others pop them
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>

/*
 * A pop reads the first entry without owning it. When another processor pops it
 * and frees its memory, the read faults at DISPATCH_LEVEL, and the system has to
 * restart the operation instead of stopping.
 */

#define THREADS     4
#define ENTRIES     8
#define TEST_TIME   (4 * 1000 * 1000 * 10LL)

static DECLSPEC_ALIGN(16) SLIST_HEADER ListHead;
static volatile LONG Popped;

static
PSLIST_ENTRY
AllocateEntry(VOID)
{
    PHYSICAL_ADDRESS Low, High, Boundary;

    /* Memory that is not cached has its own mapping, which goes away with it */
    Low.QuadPart = 0;
    High.QuadPart = 0xFFFFFFFF;
    Boundary.QuadPart = 0;
    return MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, Low, High, Boundary, MmNonCached);
}

static
VOID
NTAPI
PopThread(
    _In_ PVOID Context)
{
    LARGE_INTEGER Start, Now;
    PSLIST_ENTRY Entry;
    KIRQL OldIrql;

    KeQuerySystemTime(&Start);
    do
    {
        KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
        Entry = ExInterlockedPopEntrySList(&ListHead, NULL);
        if (Entry != NULL)
            MmFreeContiguousMemorySpecifyCache(Entry, PAGE_SIZE, MmNonCached);
        KeLowerIrql(OldIrql);
        if (Entry != NULL)
        {
            InterlockedIncrement(&Popped);
            Entry = AllocateEntry();
            if (Entry != NULL)
                ExInterlockedPushEntrySList(&ListHead, Entry, NULL);
        }
        KeQuerySystemTime(&Now);
    } while (Now.QuadPart - Start.QuadPart < TEST_TIME);
}

START_TEST(ExSListFreed)
{
    PKTHREAD Threads[THREADS];
    PSLIST_ENTRY Entry;
    ULONG i;

    if (skip(KeNumberProcessors > 1, "Only one processor\n"))
        return;

    InitializeSListHead(&ListHead);
    Popped = 0;
    for (i = 0; i < ENTRIES; i++)
    {
        Entry = AllocateEntry();
        ok(Entry != NULL, "No entry %lu\n", i);
        if (Entry != NULL)
            ExInterlockedPushEntrySList(&ListHead, Entry, NULL);
    }

    for (i = 0; i < THREADS; i++)
        Threads[i] = KmtStartThread(PopThread, NULL);
    for (i = 0; i < THREADS; i++)
        KmtFinishThread(Threads[i], NULL);

    while ((Entry = ExInterlockedPopEntrySList(&ListHead, NULL)) != NULL)
        MmFreeContiguousMemorySpecifyCache(Entry, PAGE_SIZE, MmNonCached);
    trace("%ld entries popped and freed\n", Popped);
    ok(Popped != 0, "Nothing was popped\n");
}
