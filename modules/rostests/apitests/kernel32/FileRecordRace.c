/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Open and query files while other threads change them
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Changing a file's attributes, times or size rewrites its file record on
 * NTFS while other threads open the file and read the record. Neither may
 * ever see a record that is half written: every open and query succeeds.
 */

#include "precomp.h"

#define FILES 8
#define SECONDS 6

static WCHAR Dir[MAX_PATH];
static WCHAR Names[FILES][MAX_PATH];
static volatile LONG Stop;
static volatile LONG Opens, OpenFailures, Changes, ChangeFailures;
static volatile DWORD LastOpenError, LastChangeError;

static DWORD WINAPI Changer(PVOID Parameter)
{
    ULONG Seed = (ULONG)(ULONG_PTR)Parameter, i;
    FILETIME Time;
    HANDLE File;

    while (!Stop)
    {
        Seed = Seed * 1103515245 + 12345;
        i = (Seed >> 16) % FILES;
        switch ((Seed >> 8) % 3)
        {
        case 0:
            if (!SetFileAttributesW(Names[i], (Seed & 0x100) ? FILE_ATTRIBUTE_ARCHIVE : FILE_ATTRIBUTE_NORMAL))
            {
                InterlockedIncrement(&ChangeFailures);
                LastChangeError = GetLastError();
            }
            break;
        default:
            File = CreateFileW(Names[i], GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, 0, NULL);
            if (File == INVALID_HANDLE_VALUE)
            {
                InterlockedIncrement(&ChangeFailures);
                LastChangeError = GetLastError();
                break;
            }
            GetSystemTimeAsFileTime(&Time);
            Time.dwLowDateTime ^= Seed;
            SetFileTime(File, NULL, NULL, &Time);
            SetFilePointer(File, (Seed >> 4) % 70000, NULL, FILE_BEGIN);
            SetEndOfFile(File);
            CloseHandle(File);
            break;
        }
        InterlockedIncrement(&Changes);
    }
    return 0;
}

static DWORD WINAPI Opener(PVOID Parameter)
{
    ULONG Seed = (ULONG)(ULONG_PTR)Parameter, i;
    BY_HANDLE_FILE_INFORMATION Info;
    WIN32_FILE_ATTRIBUTE_DATA Data;
    HANDLE File;

    while (!Stop)
    {
        Seed = Seed * 1103515245 + 12345;
        i = (Seed >> 16) % FILES;
        File = CreateFileW(Names[i], FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
        if (File == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(File, &Info) ||
            !GetFileAttributesExW(Names[(i + 1) % FILES], GetFileExInfoStandard, &Data))
        {
            InterlockedIncrement(&OpenFailures);
            LastOpenError = GetLastError();
        }
        if (File != INVALID_HANDLE_VALUE)
            CloseHandle(File);
        InterlockedIncrement(&Opens);
    }
    return 0;
}

START_TEST(FileRecordRace)
{
    HANDLE Threads[4];
    ULONG i;
    DWORD Length;

    Length = GetTempPathW(MAX_PATH, Dir);
    ok(Length != 0 && Length < MAX_PATH - 40, "GetTempPathW failed: %lu\n", GetLastError());
    StringCchPrintfW(Dir + Length, MAX_PATH - Length, L"frr%lu", GetCurrentProcessId());
    ok(CreateDirectoryW(Dir, NULL), "CreateDirectoryW failed: %lu\n", GetLastError());
    for (i = 0; i < FILES; i++)
    {
        HANDLE File;

        StringCchPrintfW(Names[i], MAX_PATH, L"%s\\file%lu.txt", Dir, i);
        File = CreateFileW(Names[i], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        ok(File != INVALID_HANDLE_VALUE, "CreateFileW failed: %lu\n", GetLastError());
        if (File != INVALID_HANDLE_VALUE)
            CloseHandle(File);
    }

    Stop = 0;
    Threads[0] = CreateThread(NULL, 0, Changer, (PVOID)1, 0, NULL);
    Threads[1] = CreateThread(NULL, 0, Changer, (PVOID)2, 0, NULL);
    Threads[2] = CreateThread(NULL, 0, Opener, (PVOID)3, 0, NULL);
    Threads[3] = CreateThread(NULL, 0, Opener, (PVOID)4, 0, NULL);
    Sleep(SECONDS * 1000);
    Stop = 1;
    WaitForMultipleObjects(4, Threads, TRUE, 30000);

    ok(OpenFailures == 0, "%ld of %ld opens or queries failed, last error %lu\n", OpenFailures, Opens, LastOpenError);
    ok(ChangeFailures == 0, "%ld of %ld changes failed, last error %lu\n", ChangeFailures, Changes, LastChangeError);
    ok(Opens > 100 && Changes > 100, "Only %ld opens and %ld changes\n", Opens, Changes);
    trace("%ld opens, %ld changes\n", Opens, Changes);

    for (i = 0; i < 4; i++)
        CloseHandle(Threads[i]);
    for (i = 0; i < FILES; i++)
        DeleteFileW(Names[i]);
    RemoveDirectoryW(Dir);
}
