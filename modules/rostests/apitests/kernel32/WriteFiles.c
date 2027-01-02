/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test writing to several files, and to one file in two ways, at the same time
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"

#define THREADS 4
#define ROUNDS  10
#define RECORDS 400
#define RECORD_SIZE 100

static HANDLE StartEvent;
static WCHAR Drive[] = L"?:\\";

/* The files are made one after the other, so that their records on the disk are neighbours */
static DWORD WINAPI WriteThread(PVOID Parameter)
{
    BYTE Record[RECORD_SIZE];
    ULONG i, Errors = 0;
    DWORD Done;

    WaitForSingleObject(StartEvent, INFINITE);
    FillMemory(Record, sizeof(Record), 'x');
    for (i = 0; i < RECORDS; i++)
    {
        if (!WriteFile(Parameter, Record, sizeof(Record), &Done, NULL) || Done != sizeof(Record))
            Errors++;
    }
    return Errors;
}

static BOOL RunRound(PCWSTR FileSystem)
{
    HANDLE Files[THREADS], Threads[THREADS];
    WCHAR Path[MAX_PATH];
    DWORD Errors, Wait;
    ULONG i;

    StartEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < THREADS; i++)
    {
        _swprintf(Path, L"%sgrow%lu.tmp", Drive, i);
        Files[i] = CreateFileW(Path, GENERIC_WRITE | DELETE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
        ok(Files[i] != INVALID_HANDLE_VALUE, "%S: error %lu\n", FileSystem, GetLastError());
        Threads[i] = CreateThread(NULL, 0, WriteThread, Files[i], 0, NULL);
        ok(Threads[i] != NULL, "error %lu\n", GetLastError());
    }
    SetEvent(StartEvent);
    Wait = WaitForMultipleObjects(THREADS, Threads, TRUE, 30000);
    ok(Wait == WAIT_OBJECT_0, "%S: the writers hang\n", FileSystem);
    if (Wait != WAIT_OBJECT_0)
        return FALSE;
    for (i = 0; i < THREADS; i++)
    {
        Errors = ~0u;
        GetExitCodeThread(Threads[i], &Errors);
        ok(Errors == 0, "%S: file %lu: %lu writes failed\n", FileSystem, i, Errors);
        ok(GetFileSize(Files[i], NULL) == RECORDS * RECORD_SIZE, "%S: file %lu: size %lu\n",
           FileSystem, i, GetFileSize(Files[i], NULL));
        CloseHandle(Threads[i]);
        CloseHandle(Files[i]);
    }
    CloseHandle(StartEvent);
    return TRUE;
}

#define MIX_TIME  3000

static LONG StopMixing;

/* Writes the first half of a page past the cache */
static DWORD WINAPI NoBufferThread(PVOID Parameter)
{
    PBYTE Buffer = VirtualAlloc(NULL, PAGE_SIZE, MEM_COMMIT, PAGE_READWRITE);
    ULONG Errors = 0;
    DWORD Done;

    FillMemory(Buffer, PAGE_SIZE, 'n');
    while (!StopMixing)
    {
        SetFilePointer(Parameter, 0, NULL, FILE_BEGIN);
        if (!WriteFile(Parameter, Buffer, PAGE_SIZE / 2, &Done, NULL) || Done != PAGE_SIZE / 2)
            Errors++;
    }
    VirtualFree(Buffer, 0, MEM_RELEASE);
    return Errors;
}

/* Cached writes to the second half of the page must all survive that */
static void MixWrites(PCWSTR FileSystem)
{
    static BYTE Zero[PAGE_SIZE];
    HANDLE Cached, NoBuffer, Thread;
    ULONG Value, Back, Lost = 0, Written = 0;
    const ULONG Offset = PAGE_SIZE / 2 + 100;
    WCHAR Path[MAX_PATH];
    DWORD Done, Errors, Start;

    _swprintf(Path, L"%smix.tmp", Drive);
    Cached = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                         CREATE_ALWAYS, 0, NULL);
    ok(Cached != INVALID_HANDLE_VALUE, "%S: error %lu\n", FileSystem, GetLastError());
    ok(WriteFile(Cached, Zero, sizeof(Zero), &Done, NULL), "%S: error %lu\n", FileSystem, GetLastError());
    NoBuffer = CreateFileW(Path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
    ok(NoBuffer != INVALID_HANDLE_VALUE, "%S: error %lu\n", FileSystem, GetLastError());

    StopMixing = FALSE;
    Thread = CreateThread(NULL, 0, NoBufferThread, NoBuffer, 0, NULL);
    Start = GetTickCount();
    for (Value = 1; GetTickCount() - Start < MIX_TIME; Value++)
    {
        SetFilePointer(Cached, Offset, NULL, FILE_BEGIN);
        Back = ~0u;
        if (!ReadFile(Cached, &Back, sizeof(Back), &Done, NULL) || Back != Written)
            Lost++;
        SetFilePointer(Cached, Offset, NULL, FILE_BEGIN);
        if (WriteFile(Cached, &Value, sizeof(Value), &Done, NULL))
            Written = Value;
    }
    InterlockedExchange(&StopMixing, TRUE);
    Done = WaitForSingleObject(Thread, 30000);
    ok(Done == WAIT_OBJECT_0, "%S: the writer hangs\n", FileSystem);
    Errors = ~0u;
    GetExitCodeThread(Thread, &Errors);
    ok(Errors == 0, "%S: %lu writes failed\n", FileSystem, Errors);
    ok(Lost == 0, "%S: %lu of %lu cached writes lost\n", FileSystem, Lost, Value - 1);

    CloseHandle(Thread);
    CloseHandle(NoBuffer);
    CloseHandle(Cached);
    DeleteFileW(Path);
}

START_TEST(WriteFiles)
{
    WCHAR FileSystem[32], Letter;
    ULONG i;

    for (Letter = L'C'; Letter <= L'Z'; Letter++)
    {
        Drive[0] = Letter;
        if (GetDriveTypeW(Drive) == DRIVE_CDROM ||
            !GetVolumeInformationW(Drive, NULL, 0, NULL, NULL, NULL, FileSystem, RTL_NUMBER_OF(FileSystem)))
        {
            continue;
        }
        trace("Testing %S on %S\n", FileSystem, Drive);
        for (i = 0; i < ROUNDS; i++)
        {
            if (!RunRound(FileSystem))
                return;
        }
        MixWrites(FileSystem);
    }
}
