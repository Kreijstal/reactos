/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test that resolving a section page fault does not wait
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

/*
 * Resolving a copy-on-write fault on a resident page of a mapped file takes a
 * free page and copies into it. With memory to spare, Windows never makes the
 * faulting thread wait for that: the only waits are for the I/O that brings a
 * page in. A thread that write-touches a whole copy-on-write view, after a
 * read pass has made the view resident, therefore switches out only when it
 * is preempted, not once per so many faults.
 */

#define TEST_PAGES 16384 /* 64 MB */

static
ULONG
GetThreadContextSwitches(VOID)
{
    PSYSTEM_PROCESS_INFORMATION Process;
    PVOID Buffer = NULL;
    ULONG Size = 0x40000, i, Result = MAXULONG;
    NTSTATUS Status;

    for (;;)
    {
        Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
        if (!Buffer)
            return MAXULONG;
        Status = NtQuerySystemInformation(SystemProcessInformation, Buffer, Size, NULL);
        if (Status != STATUS_INFO_LENGTH_MISMATCH)
            break;
        RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
        Size *= 2;
    }
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
        return MAXULONG;
    }

    Process = Buffer;
    for (;;)
    {
        if (Process->UniqueProcessId == NtCurrentTeb()->ClientId.UniqueProcess)
        {
            PSYSTEM_THREAD_INFORMATION Thread = (PSYSTEM_THREAD_INFORMATION)(Process + 1);

            for (i = 0; i < Process->NumberOfThreads; i++)
            {
                if (Thread[i].ClientId.UniqueThread == NtCurrentTeb()->ClientId.UniqueThread)
                    Result = Thread[i].ContextSwitches;
            }
            break;
        }
        if (!Process->NextEntryOffset)
            break;
        Process = (PSYSTEM_PROCESS_INFORMATION)((PUCHAR)Process + Process->NextEntryOffset);
    }

    RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
    return Result;
}

START_TEST(SectionFaultWait)
{
    WCHAR TempDir[MAX_PATH], FileName[MAX_PATH];
    HANDLE File, Mapping;
    volatile UCHAR *View;
    ULONG Before, After, i, Sum = 0;
    MEMORYSTATUSEX MemoryStatus = { sizeof(MemoryStatus) };

    /* The test only means something with memory to spare */
    ok(GlobalMemoryStatusEx(&MemoryStatus), "GlobalMemoryStatusEx failed: %lu\n", GetLastError());
    if (MemoryStatus.ullAvailPhys < 4ULL * TEST_PAGES * PAGE_SIZE)
    {
        skip("Only %I64u bytes available\n", MemoryStatus.ullAvailPhys);
        return;
    }

    GetTempPathW(RTL_NUMBER_OF(TempDir), TempDir);
    GetTempFileNameW(TempDir, L"sfw", 0, FileName);
    File = CreateFileW(FileName, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFileW failed: %lu\n", GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;

    ok(SetFilePointer(File, TEST_PAGES * PAGE_SIZE, NULL, FILE_BEGIN) == TEST_PAGES * PAGE_SIZE,
       "SetFilePointer failed: %lu\n", GetLastError());
    ok(SetEndOfFile(File), "SetEndOfFile failed: %lu\n", GetLastError());

    Mapping = CreateFileMappingW(File, NULL, PAGE_WRITECOPY, 0, 0, NULL);
    ok(Mapping != NULL, "CreateFileMappingW failed: %lu\n", GetLastError());
    if (!Mapping)
    {
        CloseHandle(File);
        return;
    }

    View = MapViewOfFile(Mapping, FILE_MAP_COPY, 0, 0, 0);
    ok(View != NULL, "MapViewOfFile failed: %lu\n", GetLastError());
    if (!View)
    {
        CloseHandle(Mapping);
        CloseHandle(File);
        return;
    }

    /* Bring the view in: this may wait for I/O */
    for (i = 0; i < TEST_PAGES; i++)
        Sum += View[i * PAGE_SIZE];
    ok_long(Sum, 0);

    /* Now every write is a copy-on-write fault on a resident page */
    Before = GetThreadContextSwitches();
    for (i = 0; i < TEST_PAGES; i++)
        View[i * PAGE_SIZE] = (UCHAR)i;
    After = GetThreadContextSwitches();

    ok(Before != MAXULONG && After != MAXULONG, "Couldn't query the context switches\n");
    ok(After - Before < TEST_PAGES / 400,
       "%lu context switches for %u copy-on-write faults\n", After - Before, TEST_PAGES);
    trace("%lu context switches for %u copy-on-write faults\n", After - Before, TEST_PAGES);

    for (i = 0; i < TEST_PAGES; i++)
        Sum += View[i * PAGE_SIZE] != (UCHAR)i;
    ok_long(Sum, 0);

    UnmapViewOfFile((PVOID)View);
    CloseHandle(Mapping);
    CloseHandle(File);
}
