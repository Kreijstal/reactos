/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a thread keeps its own TEB
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#include <tlhelp32.h>

#define THREADS  32
#define DURATION 5000

typedef struct _TEB_TEST
{
    HANDLE Thread;
    HANDLE Process;
    PTEB Teb;
    DWORD ThreadId;
    DWORD Queries;
    DWORD WrongTeb;
    DWORD WrongId;
} TEB_TEST, *PTEB_TEST;

static HANDLE StartEvent;

/*
 * A query of the memory of another process attaches the thread to that process, and
 * with many threads doing this it often waits there. A 32-bit thread that was switched
 * to while it was attached to a 64-bit process came back with the TEB of another thread.
 */
static
DWORD
WINAPI
QueryThread(
    _In_ PVOID Parameter)
{
    PTEB_TEST Test = Parameter;
    MEMORY_BASIC_INFORMATION Info;
    PCHAR Address = NULL;
    DWORD Start;
    PTEB Teb;

    Test->Teb = NtCurrentTeb();
    WaitForSingleObject(StartEvent, INFINITE);

    Start = GetTickCount();
    while (GetTickCount() - Start < DURATION)
    {
        if (VirtualQueryEx(Test->Process, Address, &Info, sizeof(Info)))
        {
            Test->Queries++;
            Address = (PCHAR)Info.BaseAddress + Info.RegionSize;
        }
        else
        {
            Address = NULL;
        }

        /* Nothing that depends on the TEB before both were looked at */
        Teb = NtCurrentTeb();
        if (Teb != Test->Teb)
            Test->WrongTeb++;
        if (GetCurrentThreadId() != Test->ThreadId)
            Test->WrongId++;
    }

    return 0;
}

/* Finds a process that is not a WOW64 one */
static
HANDLE
OpenNativeProcess(VOID)
{
    MEMORY_BASIC_INFORMATION Info;
    PROCESSENTRY32W Entry;
    HANDLE Snapshot, Process = NULL;
    BOOL IsWow64, Found;

    Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (Snapshot == INVALID_HANDLE_VALUE)
        return NULL;

    Entry.dwSize = sizeof(Entry);
    for (Found = Process32FirstW(Snapshot, &Entry); Found; Found = Process32NextW(Snapshot, &Entry))
    {
        if (Entry.th32ProcessID <= 4 || Entry.th32ProcessID == GetCurrentProcessId())
            continue;

        Process = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, Entry.th32ProcessID);
        if (!Process)
            continue;

        if (IsWow64Process(Process, &IsWow64) && !IsWow64 &&
            VirtualQueryEx(Process, NULL, &Info, sizeof(Info)))
        {
            trace("Using process %lu\n", Entry.th32ProcessID);
            break;
        }

        CloseHandle(Process);
        Process = NULL;
    }

    CloseHandle(Snapshot);
    return Process;
}

START_TEST(ThreadTeb)
{
    TEB_TEST Tests[THREADS];
    DWORD Queries = 0, WrongTeb = 0, WrongId = 0;
    HANDLE Process;
    ULONG i;

    Process = OpenNativeProcess();
    if (!Process)
    {
        skip("No other process to query\n");
        return;
    }

    StartEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    ok(StartEvent != NULL, "CreateEventW failed: %lu\n", GetLastError());

    ZeroMemory(Tests, sizeof(Tests));
    for (i = 0; i < THREADS; i++)
    {
        Tests[i].Process = Process;
        Tests[i].Thread = CreateThread(NULL, 0, QueryThread, &Tests[i], 0, &Tests[i].ThreadId);
        ok(Tests[i].Thread != NULL, "CreateThread %lu failed: %lu\n", i, GetLastError());
    }

    SetEvent(StartEvent);

    for (i = 0; i < THREADS; i++)
    {
        if (!Tests[i].Thread)
            continue;

        ok(WaitForSingleObject(Tests[i].Thread, 60000) == WAIT_OBJECT_0, "Thread %lu does not end\n", i);
        CloseHandle(Tests[i].Thread);
        Queries += Tests[i].Queries;
        WrongTeb += Tests[i].WrongTeb;
        WrongId += Tests[i].WrongId;
    }

    trace("%lu queries\n", Queries);
    ok(Queries != 0, "No query succeeded\n");
    ok(WrongTeb == 0, "%lu times the TEB of another thread\n", WrongTeb);
    ok(WrongId == 0, "%lu times the ID of another thread\n", WrongId);

    CloseHandle(StartEvent);
    CloseHandle(Process);
}
