/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     The memory manager leaves the processors alone while there is free memory
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define MEASURE_MS  12000

typedef struct _THREAD_SAMPLE
{
    HANDLE Id;
    ULONGLONG Time;
} THREAD_SAMPLE;

static THREAD_SAMPLE Before[512], After[512];

/* The processor time of each thread of the System process */
static ULONG SampleSystemThreads(THREAD_SAMPLE *Samples, ULONG Max)
{
    PSYSTEM_PROCESS_INFORMATION Info;
    PVOID Buffer = NULL;
    ULONG Size = 0x40000, Count = 0, i;
    NTSTATUS Status;

    do
    {
        if (Buffer) HeapFree(GetProcessHeap(), 0, Buffer);
        Size *= 2;
        Buffer = HeapAlloc(GetProcessHeap(), 0, Size);
        if (!Buffer) return 0;
        Status = NtQuerySystemInformation(SystemProcessInformation, Buffer, Size, NULL);
    } while (Status == STATUS_INFO_LENGTH_MISMATCH);

    Info = Buffer;
    while (NT_SUCCESS(Status))
    {
        if (Info->UniqueProcessId == (HANDLE)4)
        {
            PSYSTEM_THREAD_INFORMATION Thread = (PSYSTEM_THREAD_INFORMATION)(Info + 1);

            for (i = 0; i < Info->NumberOfThreads && Count < Max; i++, Count++)
            {
                Samples[Count].Id = Thread[i].ClientId.UniqueThread;
                Samples[Count].Time = Thread[i].KernelTime.QuadPart;
            }
            break;
        }
        if (!Info->NextEntryOffset) break;
        Info = (PSYSTEM_PROCESS_INFORMATION)((PUCHAR)Info + Info->NextEntryOffset);
    }

    HeapFree(GetProcessHeap(), 0, Buffer);
    return Count;
}

/* Reads one byte of each page. Returns the offset of the first one that is not zero, or Size */
static SIZE_T ReadPages(const volatile UCHAR *View, SIZE_T Size)
{
    SIZE_T Offset;

    for (Offset = 0; Offset < Size; Offset += 4096)
    {
        if (View[Offset] != 0)
            break;
    }
    return min(Offset, Size);
}

/* Uses the pages for a while. Returns how long the busiest system thread ran meanwhile */
static ULONG MeasureBusiest(const volatile UCHAR *View, SIZE_T Size, PULONG Elapsed)
{
    ULONG CountBefore, CountAfter, i, j;
    ULONGLONG Longest = 0;
    SIZE_T Offset;
    DWORD Start;

    CountBefore = SampleSystemThreads(Before, _countof(Before));
    Start = GetTickCount();
    do
    {
        Offset = ReadPages(View, Size);
        ok(Offset == Size, "Wrong contents at %Ix\n", Offset);
        Sleep(250);
        *Elapsed = GetTickCount() - Start;
    } while (*Elapsed < MEASURE_MS);
    CountAfter = SampleSystemThreads(After, _countof(After));
    ok(CountBefore != 0 && CountAfter != 0, "No system threads: %lu %lu\n", CountBefore, CountAfter);

    for (i = 0; i < CountAfter; i++)
    {
        for (j = 0; j < CountBefore; j++)
        {
            if (Before[j].Id == After[i].Id && After[i].Time - Before[j].Time > Longest)
                Longest = After[i].Time - Before[j].Time;
        }
    }
    return (ULONG)(Longest / 10000);
}

START_TEST(PagerIdle)
{
    WCHAR Path[MAX_PATH], Name[MAX_PATH];
    MEMORYSTATUSEX Memory;
    LARGE_INTEGER Size;
    HANDLE File, Section = NULL;
    PUCHAR View = NULL;
    ULONG Busy, Elapsed;

    Memory.dwLength = sizeof(Memory);
    ok(GlobalMemoryStatusEx(&Memory), "GlobalMemoryStatusEx failed: %lu\n", GetLastError());

    /* Most of the memory, but some of it is left free */
    Size.QuadPart = Memory.ullTotalPhys / 100 * 72;
    Size.QuadPart &= ~0xFFFFLL;
    if (Memory.ullAvailPhys < Size.QuadPart + Memory.ullTotalPhys / 10 ||
        Size.QuadPart > (LONGLONG)(((ULONGLONG)1 << (sizeof(PVOID) * 8 - 2)) - 1))
    {
        skip("Not enough free memory: %I64u of %I64u\n", Memory.ullAvailPhys, Memory.ullTotalPhys);
        return;
    }

    GetTempPathW(_countof(Path), Path);
    GetTempFileNameW(Path, L"pgi", 0, Name);
    File = CreateFileW(Name, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, CREATE_ALWAYS,
                       FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFileW failed: %lu\n", GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;

    /* Nothing has been written to the file, so its pages need no disk */
    if (!SetFilePointerEx(File, Size, NULL, FILE_BEGIN) || !SetEndOfFile(File))
    {
        skip("No file of %I64d bytes: %lu\n", Size.QuadPart, GetLastError());
        CloseHandle(File);
        return;
    }

    Section = CreateFileMappingW(File, NULL, PAGE_READONLY, 0, 0, NULL);
    ok(Section != NULL, "CreateFileMappingW failed: %lu\n", GetLastError());
    if (Section)
        View = MapViewOfFile(Section, FILE_MAP_READ, 0, 0, 0);
    ok(View != NULL, "MapViewOfFile failed: %lu\n", GetLastError());
    if (View)
    {
        ok(ReadPages(View, (SIZE_T)Size.QuadPart) == (SIZE_T)Size.QuadPart, "Wrong contents\n");
        ok(GlobalMemoryStatusEx(&Memory), "GlobalMemoryStatusEx failed: %lu\n", GetLastError());
        trace("%I64d MB mapped, %I64u of %I64u MB available\n", Size.QuadPart >> 20,
              Memory.ullAvailPhys >> 20, Memory.ullTotalPhys >> 20);

        /* Nobody needs more memory now, so nobody has to look for some */
        Busy = MeasureBusiest(View, (SIZE_T)Size.QuadPart, &Elapsed);
        trace("Busiest system thread: %lu of %lu ms\n", Busy, Elapsed);
        ok(Busy < Elapsed / 20, "A system thread ran for %lu of %lu ms\n", Busy, Elapsed);
        UnmapViewOfFile(View);
    }
    if (Section)
        CloseHandle(Section);
    CloseHandle(File);
}
