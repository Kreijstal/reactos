/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that several files can grow at the same time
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
    }
}
