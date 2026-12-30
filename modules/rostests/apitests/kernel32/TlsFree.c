/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     TlsFree clears the value of every thread
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <ndk/psfuncs.h>

#define MAX_INDEXES (TLS_MINIMUM_AVAILABLE + TLS_EXPANSION_SLOTS)

static DWORD Indexes[MAX_INDEXES + 1];
static DWORD Count;
static HANDLE ValuesSet, Reused, HighFreed, LowChecked;

static DWORD WINAPI ThreadProc(PVOID Parameter)
{
    DWORD i, Stale = 0, First = 0;

    for (i = 0; i < Count; i++)
        TlsSetValue(Indexes[i], (PVOID)0x1234);
    SetEvent(ValuesSet);

    /* Only the expansion indexes are free now */
    WaitForSingleObject(HighFreed, 30000);
    for (i = 0; i < Count; i++)
    {
        if (Indexes[i] < TLS_MINIMUM_AVAILABLE && TlsGetValue(Indexes[i]) != (PVOID)0x1234 && Stale++ == 0)
            First = Indexes[i];
    }
    ok(Stale == 0, "%lu values of used indexes are lost, the first at index %lu\n", Stale, First);
    Stale = First = 0;
    SetEvent(LowChecked);

    WaitForSingleObject(Reused, 30000);
    for (i = 0; i < Count; i++)
    {
        if (TlsGetValue(Indexes[i]) != NULL && Stale++ == 0)
            First = Indexes[i];
    }
    ok(Stale == 0, "%lu of %lu values survived TlsFree, the first at index %lu\n", Stale, Count, First);
    return 0;
}

static VOID TestOtherThread(VOID)
{
    HANDLE Thread;
    DWORD i, Highest = 0, New = 0;

    ValuesSet = CreateEventW(NULL, FALSE, FALSE, NULL);
    Reused = CreateEventW(NULL, FALSE, FALSE, NULL);
    HighFreed = CreateEventW(NULL, FALSE, FALSE, NULL);
    LowChecked = CreateEventW(NULL, FALSE, FALSE, NULL);

    for (Count = 0; Count < _countof(Indexes); Count++)
    {
        Indexes[Count] = TlsAlloc();
        if (Indexes[Count] == TLS_OUT_OF_INDEXES)
            break;
        Highest = max(Highest, Indexes[Count]);
    }
    ok(Highest == MAX_INDEXES - 1, "The highest index is %lu\n", Highest);

    Thread = CreateThread(NULL, 0, ThreadProc, NULL, 0, NULL);
    ok(Thread != NULL, "No thread, error %lu\n", GetLastError());
    WaitForSingleObject(ValuesSet, 30000);

    for (i = 0; i < Count; i++)
    {
        if (Indexes[i] >= TLS_MINIMUM_AVAILABLE)
            ok(TlsFree(Indexes[i]), "TlsFree(%lu) failed, error %lu\n", Indexes[i], GetLastError());
    }
    SetEvent(HighFreed);
    WaitForSingleObject(LowChecked, 30000);
    for (i = 0; i < Count; i++)
    {
        if (Indexes[i] < TLS_MINIMUM_AVAILABLE)
            ok(TlsFree(Indexes[i]), "TlsFree(%lu) failed, error %lu\n", Indexes[i], GetLastError());
    }
    for (i = 0; i < Count; i++)
    {
        if (TlsAlloc() != TLS_OUT_OF_INDEXES)
            New++;
    }
    ok(New == Count, "Got %lu indexes again, expected %lu\n", New, Count);

    SetEvent(Reused);
    ok(WaitForSingleObject(Thread, 30000) == WAIT_OBJECT_0, "The thread did not end\n");
    CloseHandle(Thread);
    for (i = 0; i < Count; i++)
        TlsFree(Indexes[i]);
    CloseHandle(ValuesSet);
    CloseHandle(Reused);
    CloseHandle(HighFreed);
    CloseHandle(LowChecked);
}

static VOID TestBadExpansionSlots(VOID)
{
    PTEB Teb = NtCurrentTeb();
    PVOID Saved = Teb->TlsExpansionSlots;
    ULONG Index = TLS_MINIMUM_AVAILABLE + 5;

    /* The system must survive any address here */
    Teb->TlsExpansionSlots = (PVOID)(ULONG_PTR)0x1000;
    NtSetInformationThread(NtCurrentThread(), ThreadZeroTlsCell, &Index, sizeof(Index));
    Teb->TlsExpansionSlots = (PVOID)((ULONG_PTR)-1 & ~(ULONG_PTR)0xFFFF);
    NtSetInformationThread(NtCurrentThread(), ThreadZeroTlsCell, &Index, sizeof(Index));
    Teb->TlsExpansionSlots = Saved;
}

START_TEST(TlsFree)
{
    /* Exceptions must work before and after: a 32-bit program shares its
       thread with 64-bit code that has values of its own */
    ok(lstrlenA((LPCSTR)(ULONG_PTR)0x10) == 0, "Unexpected length\n");
    TestOtherThread();
    ok(lstrlenA((LPCSTR)(ULONG_PTR)0x10) == 0, "Unexpected length\n");
    TestBadExpansionSlots();
}
