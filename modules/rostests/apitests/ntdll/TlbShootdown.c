/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Stress unmapping views while other processors use them
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Once UnmapViewOfFile returns, no processor may still reach the view's
 * pages: a reader running on another processor must fault, not read a page
 * that went back to the free list. And data read through the cache must
 * stay right while the cache maps and unmaps its views.
 */

#include "precomp.h"

#define VIEW_SIZE (256 * 1024)

static volatile PULONG SharedView;
/* Epoch goes up before each view is mapped; UnmappedEpoch tells which
 * epoch's view is gone */
static volatile LONG Epoch, UnmappedEpoch;
static volatile LONG StopReader;
static volatile LONG StaleReads;
static volatile LONG Faults;
static volatile LONG Reads;

/* Read the view over and over; a read that starts after the unmap returned
 * must fault */
static DWORD WINAPI Reader(PVOID Parameter)
{
    ULONG i, Value;
    LONG Start;
    BOOL After;
    PULONG View;

    while (!StopReader)
    {
        Start = Epoch;
        MemoryBarrier();
        View = SharedView;
        if (!View)
        {
            YieldProcessor();
            continue;
        }
        for (i = 0; i < VIEW_SIZE / sizeof(ULONG); i += PAGE_SIZE / sizeof(ULONG))
        {
            After = (UnmappedEpoch == Start);
            MemoryBarrier();
            _SEH2_TRY
            {
                Value = ((volatile ULONG *)View)[i];
                MemoryBarrier();
                InterlockedIncrement(&Reads);
                /* The view was unmapped before this read began, and nothing
                 * was mapped since that could have been read instead */
                if (After && (Epoch == Start))
                    InterlockedIncrement(&StaleReads);
                (void)Value;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                InterlockedIncrement(&Faults);
                break;
            }
            _SEH2_END;
        }
    }
    return 0;
}

static void TestUnmapWhileReading(BOOL FileBacked)
{
    HANDLE Thread, Mapping, File = INVALID_HANDLE_VALUE;
    WCHAR Path[MAX_PATH];
    PULONG View, Other;
    ULONG Round, i, Rounds = 200;
    SYSTEM_INFO SystemInfo;
    DWORD Written;

    GetSystemInfo(&SystemInfo);
    if (SystemInfo.dwNumberOfProcessors < 2)
    {
        skip("Needs two processors\n");
        return;
    }

    if (FileBacked)
    {
        GetTempPathW(MAX_PATH, Path);
        wcscat(Path, L"tlbshoot.bin");
        File = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
        ok(File != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
        if (File == INVALID_HANDLE_VALUE)
            return;
        Other = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, VIEW_SIZE);
        WriteFile(File, Other, VIEW_SIZE, &Written, NULL);
        HeapFree(GetProcessHeap(), 0, Other);
    }

    StopReader = 0;
    StaleReads = Faults = Reads = 0;
    SharedView = NULL;
    Epoch = 0;
    UnmappedEpoch = -1;
    Thread = CreateThread(NULL, 0, Reader, NULL, CREATE_SUSPENDED, NULL);
    SetThreadAffinityMask(Thread, 2);
    SetThreadAffinityMask(GetCurrentThread(), 1);
    ResumeThread(Thread);

    for (Round = 0; Round < Rounds; Round++)
    {
        InterlockedIncrement(&Epoch);
        Mapping = CreateFileMappingW(File, NULL, PAGE_READWRITE, 0, VIEW_SIZE, NULL);
        View = MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, VIEW_SIZE);
        ok(View != NULL, "MapViewOfFile failed: %lu\n", GetLastError());
        if (!View)
            break;
        for (i = 0; i < VIEW_SIZE / sizeof(ULONG); i += PAGE_SIZE / sizeof(ULONG))
            View[i] = Round;

        /* Let the reader warm up its TLB on the view */
        SharedView = View;
        Sleep(1);

        UnmapViewOfFile(View);
        UnmappedEpoch = Epoch;
        MemoryBarrier();
        CloseHandle(Mapping);

        /* Reuse the freed pages right away, at other addresses */
        Other = VirtualAlloc(NULL, VIEW_SIZE, MEM_COMMIT | MEM_RESERVE | MEM_TOP_DOWN, PAGE_READWRITE);
        if (Other)
        {
            memset(Other, 0xEE, VIEW_SIZE);
            VirtualFree(Other, 0, MEM_RELEASE);
        }
        SharedView = NULL;
    }

    StopReader = 1;
    WaitForSingleObject(Thread, INFINITE);
    CloseHandle(Thread);
    SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)-1 >> (sizeof(DWORD_PTR) * 8 - SystemInfo.dwNumberOfProcessors));
    if (File != INVALID_HANDLE_VALUE)
        CloseHandle(File);

    ok_long(StaleReads, 0);
    ok(Reads > 0, "The reader never read\n");
    trace("%s: %ld reads, %ld faults, %ld stale\n", FileBacked ? "File view" : "Pagefile view", Reads, Faults, StaleReads);
}

/* Readers on every processor check file data read through the cache while
 * another thread churns memory, so that the cache maps and trims views */
#define FILE_SIZE (48 * 1024 * 1024)

static HANDLE CacheFile;
static WCHAR CachePath[MAX_PATH];
static volatile LONG CacheErrors, CacheReads;
static volatile LONG StopCache;

static DWORD WINAPI CacheReader(PVOID Parameter)
{
    ULONG Seed = (ULONG)(ULONG_PTR)Parameter * 7919 + GetTickCount(), Chunk[1024], Offset, i;
    OVERLAPPED Overlapped;
    DWORD Read;
    HANDLE File;

    File = CreateFileW(CachePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (File == INVALID_HANDLE_VALUE)
        return 0;
    while (!StopCache)
    {
        Seed = Seed * 1103515245 + 12345;
        Offset = (Seed % (FILE_SIZE / sizeof(Chunk))) * sizeof(Chunk);
        ZeroMemory(&Overlapped, sizeof(Overlapped));
        Overlapped.Offset = Offset;
        if (!ReadFile(File, Chunk, sizeof(Chunk), &Read, &Overlapped) || Read != sizeof(Chunk))
        {
            InterlockedIncrement(&CacheErrors);
            continue;
        }
        for (i = 0; i < RTL_NUMBER_OF(Chunk); i++)
        {
            if (Chunk[i] != Offset / sizeof(ULONG) + i)
            {
                InterlockedIncrement(&CacheErrors);
                break;
            }
        }
        InterlockedIncrement(&CacheReads);
    }
    CloseHandle(File);
    return 0;
}

static void TestCacheUnderLoad(void)
{
    PULONG Buffer;
    ULONG i, j, Start;
    DWORD Written;
    HANDLE Threads[8];
    ULONG ThreadCount;
    SYSTEM_INFO SystemInfo;
    PVOID Churn;

    GetSystemInfo(&SystemInfo);
    ThreadCount = min(SystemInfo.dwNumberOfProcessors * 2, RTL_NUMBER_OF(Threads));

    GetTempPathW(MAX_PATH, CachePath);
    wcscat(CachePath, L"tlbcache.bin");
    CacheFile = CreateFileW(CachePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS,
                            FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(CacheFile != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
    if (CacheFile == INVALID_HANDLE_VALUE)
        return;

    Buffer = HeapAlloc(GetProcessHeap(), 0, 1024 * 1024);
    for (i = 0; i < FILE_SIZE / (1024 * 1024); i++)
    {
        for (j = 0; j < 1024 * 1024 / sizeof(ULONG); j++)
            Buffer[j] = i * (1024 * 1024 / sizeof(ULONG)) + j;
        WriteFile(CacheFile, Buffer, 1024 * 1024, &Written, NULL);
    }
    HeapFree(GetProcessHeap(), 0, Buffer);

    StopCache = 0;
    CacheErrors = CacheReads = 0;
    for (i = 0; i < ThreadCount; i++)
    {
        Threads[i] = CreateThread(NULL, 0, CacheReader, (PVOID)(ULONG_PTR)i, CREATE_SUSPENDED, NULL);
        SetThreadAffinityMask(Threads[i], (DWORD_PTR)1 << (i % SystemInfo.dwNumberOfProcessors));
        ResumeThread(Threads[i]);
    }

    /* Churn memory meanwhile */
    Start = GetTickCount();
    while (GetTickCount() - Start < 4000)
    {
        Churn = VirtualAlloc(NULL, 32 * 1024 * 1024, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (Churn)
        {
            for (i = 0; i < 32 * 1024 * 1024; i += PAGE_SIZE)
                ((volatile UCHAR *)Churn)[i] = (UCHAR)i;
            VirtualFree(Churn, 0, MEM_RELEASE);
        }
    }

    StopCache = 1;
    WaitForMultipleObjects(ThreadCount, Threads, TRUE, INFINITE);
    for (i = 0; i < ThreadCount; i++)
        CloseHandle(Threads[i]);
    CloseHandle(CacheFile);

    ok_long(CacheErrors, 0);
    ok(CacheReads > 0, "No reads\n");
    trace("%ld cached reads checked\n", CacheReads);
}

START_TEST(TlbShootdown)
{
    TestUnmapWhileReading(FALSE);
    TestUnmapWhileReading(TRUE);
    TestCacheUnderLoad();
}
