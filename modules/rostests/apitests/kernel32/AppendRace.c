/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that appends through several handles don't overwrite each other
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"

#define THREADS 4
#define RECORDS 400
#define RECORD_SIZE 100

static WCHAR Paths[2][MAX_PATH];
static ULONG PathCount;
static HANDLE StartEvent;

static DWORD WINAPI AppendThread(PVOID Parameter)
{
    ULONG Number = PtrToUlong(Parameter), i, Errors = 0;
    BYTE Record[RECORD_SIZE];
    HANDLE File;
    DWORD Done;

    File = CreateFileW(Paths[Number % PathCount], FILE_APPEND_DATA | SYNCHRONIZE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (File == INVALID_HANDLE_VALUE)
        return RECORDS;
    WaitForSingleObject(StartEvent, INFINITE);
    FillMemory(Record, sizeof(Record), (BYTE)('A' + Number));
    for (i = 0; i < RECORDS; i++)
    {
        if (!WriteFile(File, Record, sizeof(Record), &Done, NULL) || Done != sizeof(Record))
            Errors++;
    }
    CloseHandle(File);
    return Errors;
}

static VOID RunAppends(PCWSTR FileSystem)
{
    static BYTE Data[THREADS * RECORDS * RECORD_SIZE];
    ULONG Counts[THREADS] = { 0 }, i, j, Torn = 0;
    HANDLE Threads[THREADS], File;
    DWORD Errors, Done = 0;
    BOOL Ret;

    StartEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < THREADS; i++)
    {
        Threads[i] = CreateThread(NULL, 0, AppendThread, UlongToPtr(i), 0, NULL);
        ok(Threads[i] != NULL, "error %lu\n", GetLastError());
    }
    Sleep(100);
    SetEvent(StartEvent);
    for (i = 0; i < THREADS; i++)
    {
        WaitForSingleObject(Threads[i], INFINITE);
        Errors = ~0u;
        GetExitCodeThread(Threads[i], &Errors);
        ok(Errors == 0, "%S: thread %lu: %lu writes failed\n", FileSystem, i, Errors);
        CloseHandle(Threads[i]);
    }
    CloseHandle(StartEvent);

    File = CreateFileW(Paths[0], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "%S: error %lu\n", FileSystem, GetLastError());
    ok(GetFileSize(File, NULL) == sizeof(Data), "%S, %lu names: size %lu, expected %lu\n",
       FileSystem, PathCount, GetFileSize(File, NULL), (ULONG)sizeof(Data));
    Ret = ReadFile(File, Data, sizeof(Data), &Done, NULL);
    ok(Ret, "%S: error %lu\n", FileSystem, GetLastError());
    CloseHandle(File);
    for (i = 0; i + RECORD_SIZE <= Done; i += RECORD_SIZE)
    {
        for (j = 1; j < RECORD_SIZE && Data[i + j] == Data[i]; j++);
        if (j < RECORD_SIZE || Data[i] < 'A' || Data[i] >= 'A' + THREADS)
            Torn++;
        else
            Counts[Data[i] - 'A']++;
    }
    ok(Torn == 0, "%S, %lu names: %lu broken records\n", FileSystem, PathCount, Torn);
    for (i = 0; i < THREADS; i++)
        ok(Counts[i] == RECORDS, "%S, %lu names: %lu of %u records of thread %lu\n", FileSystem, PathCount, Counts[i], RECORDS, i);
}

START_TEST(AppendRace)
{
    WCHAR Root[] = L"?:\\", FileSystem[32];
    WCHAR Letter;
    HANDLE File;

    for (Letter = L'C'; Letter <= L'Z'; Letter++)
    {
        Root[0] = Letter;
        if (GetDriveTypeW(Root) == DRIVE_CDROM ||
            !GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FileSystem, RTL_NUMBER_OF(FileSystem)))
        {
            continue;
        }
        _swprintf(Paths[0], L"%sappenda.tmp", Root);
        _swprintf(Paths[1], L"%sappendb.tmp", Root);
        for (PathCount = 1; PathCount <= 2; PathCount++)
        {
            File = CreateFileW(Paths[0], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
            if (File == INVALID_HANDLE_VALUE)
            {
                skip("%S: error %lu\n", Root, GetLastError());
                break;
            }
            CloseHandle(File);
            if (PathCount == 2 && !CreateHardLinkW(Paths[1], Paths[0], NULL))
            {
                skip("%S has no hard links: error %lu\n", FileSystem, GetLastError());
            }
            else
            {
                trace("Testing %S on %S with %lu names\n", FileSystem, Root, PathCount);
                RunAppends(FileSystem);
                if (PathCount == 2)
                    ok(DeleteFileW(Paths[1]), "%S: error %lu\n", FileSystem, GetLastError());
            }
            ok(DeleteFileW(Paths[0]), "%S: error %lu\n", FileSystem, GetLastError());
        }
    }
}
