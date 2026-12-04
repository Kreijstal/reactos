/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for the name FileNameInformation reports for an open
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <ndk/iofuncs.h>

/* The name of an open, without the drive: what GetFileInformationByHandleEx(FileNameInfo) returns */
static BOOL QueryName(HANDLE hFile, PWSTR Name, SIZE_T cchName)
{
    BYTE Buffer[sizeof(FILE_NAME_INFORMATION) + MAX_PATH * sizeof(WCHAR)];
    PFILE_NAME_INFORMATION Info = (PFILE_NAME_INFORMATION)Buffer;
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status;

    Status = NtQueryInformationFile(hFile, &IoStatus, Info, sizeof(Buffer), FileNameInformation);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }
    if (Info->FileNameLength / sizeof(WCHAR) >= cchName)
        return FALSE;
    RtlCopyMemory(Name, Info->FileName, Info->FileNameLength);
    Name[Info->FileNameLength / sizeof(WCHAR)] = UNICODE_NULL;
    return TRUE;
}

/* Renames through the handle, like SetFileInformationByHandle(FileRenameInfo) */
static BOOL RenameByHandle(HANDLE hFile, PCWSTR NewPath)
{
    BYTE Buffer[sizeof(FILE_RENAME_INFORMATION) + (MAX_PATH + 4) * sizeof(WCHAR)];
    PFILE_RENAME_INFORMATION Rename = (PFILE_RENAME_INFORMATION)Buffer;
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status;

    ZeroMemory(Buffer, sizeof(Buffer));
    StringCchPrintfW(Rename->FileName, MAX_PATH + 4, L"\\??\\%s", NewPath);
    Rename->FileNameLength = wcslen(Rename->FileName) * sizeof(WCHAR);
    Status = NtSetInformationFile(hFile, &IoStatus, Rename, sizeof(Buffer), FileRenameInformation);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }
    return TRUE;
}

static void CheckName(int Line, PCWSTR OpenPath, PCWSTR Expected, DWORD Flags)
{
    WCHAR Name[MAX_PATH];
    HANDLE hFile;

    hFile = CreateFileW(OpenPath, GENERIC_READ | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        NULL, OPEN_EXISTING, Flags, NULL);
    ok_(__FILE__, Line)(hFile != INVALID_HANDLE_VALUE, "CreateFileW(%S) failed: %lu\n", OpenPath, GetLastError());
    if (hFile == INVALID_HANDLE_VALUE)
        return;

    Name[0] = UNICODE_NULL;
    ok_(__FILE__, Line)(QueryName(hFile, Name, _countof(Name)), "FileNameInfo failed: %lu\n", GetLastError());
    ok_(__FILE__, Line)(!wcscmp(Name, Expected), "Opened as %S: got '%S', expected '%S'\n", OpenPath, Name, Expected);
    CloseHandle(hFile);
}

START_TEST(FileNameInfo)
{
    WCHAR TempPath[MAX_PATH], LongTemp[MAX_PATH], Dir[MAX_PATH], File[MAX_PATH];
    WCHAR ShortDir[MAX_PATH], ShortFile[MAX_PATH], Open[MAX_PATH], Expected[MAX_PATH], Name[MAX_PATH];
    WCHAR Root[4], FsName[MAX_PATH];
    WCHAR Target[MAX_PATH];
    HANDLE hFile;
    BOOL Ret;

    GetTempPathW(_countof(TempPath), TempPath);
    ok(GetLongPathNameW(TempPath, LongTemp, _countof(LongTemp)) != 0, "GetLongPathNameW failed: %lu\n", GetLastError());

    StringCchCopyNW(Root, _countof(Root), LongTemp, 3);
    if (!GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FsName, _countof(FsName)) || wcscmp(FsName, L"NTFS"))
    {
        skip("%S is not NTFS\n", Root);
        return;
    }

    StringCchPrintfW(Dir, _countof(Dir), L"%sFnInfo Long Directory Name", LongTemp);
    StringCchPrintfW(File, _countof(File), L"%s\\Mixed Case File.Txt", Dir);
    RemoveDirectoryW(Dir);
    ok(CreateDirectoryW(Dir, NULL), "CreateDirectoryW failed: %lu\n", GetLastError());
    hFile = CreateFileW(File, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    ok(hFile != INVALID_HANDLE_VALUE, "CreateFileW failed: %lu\n", GetLastError());
    CloseHandle(hFile);

    /* Long names come back as they are on the disk, whatever case they were given in */
    StringCchCopyW(Open, _countof(Open), File);
    _wcslwr(Open);
    CheckName(__LINE__, Open, File + 2, 0);
    _wcsupr(Open);
    CheckName(__LINE__, Open, File + 2, 0);
    StringCchCopyW(Open, _countof(Open), Dir);
    _wcsupr(Open);
    CheckName(__LINE__, Open, Dir + 2, FILE_FLAG_BACKUP_SEMANTICS);

    /* A component given by its DOS name comes back as the DOS name */
    if (GetShortPathNameW(Dir, ShortDir, _countof(ShortDir)) && wcscmp(ShortDir, Dir) &&
        GetShortPathNameW(File, ShortFile, _countof(ShortFile)))
    {
        /* \<short directory>\Mixed Case File.Txt */
        StringCchPrintfW(Open, _countof(Open), L"%s\\mixed case file.txt", ShortDir);
        StringCchPrintfW(Expected, _countof(Expected), L"%s\\Mixed Case File.Txt", ShortDir + 2);
        CheckName(__LINE__, Open, Expected, 0);

        /* Given in lower case, the DOS names come back as they are on the disk */
        StringCchCopyW(Open, _countof(Open), ShortFile);
        _wcslwr(Open);
        CheckName(__LINE__, Open, ShortFile + 2, 0);
        CheckName(__LINE__, ShortDir, ShortDir + 2, FILE_FLAG_BACKUP_SEMANTICS);

        /* A rename through the handle names the file by its new long name */
        hFile = CreateFileW(ShortFile, GENERIC_READ | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, OPEN_EXISTING, 0, NULL);
        ok(hFile != INVALID_HANDLE_VALUE, "CreateFileW failed: %lu\n", GetLastError());
        StringCchPrintfW(Target, _countof(Target), L"%s\\Renamed File.Txt", Dir);
        Ret = RenameByHandle(hFile, Target);
        ok(Ret, "Rename failed: %lu\n", GetLastError());
        Name[0] = UNICODE_NULL;
        ok(QueryName(hFile, Name, _countof(Name)), "FileNameInfo failed: %lu\n", GetLastError());
        StringCchPrintfW(Expected, _countof(Expected), L"%s\\Renamed File.Txt", ShortDir + 2);
        ok(!wcscmp(Name, Expected), "got '%S', expected '%S'\n", Name, Expected);

        /* Moved to another directory, by the name of the target */
        StringCchPrintfW(Target, _countof(Target), L"%sFnInfo Moved File.Txt", LongTemp);
        Ret = RenameByHandle(hFile, Target);
        ok(Ret, "Rename failed: %lu\n", GetLastError());
        Name[0] = UNICODE_NULL;
        ok(QueryName(hFile, Name, _countof(Name)), "FileNameInfo failed: %lu\n", GetLastError());
        ok(!wcscmp(Name, Target + 2), "got '%S', expected '%S'\n", Name, Target + 2);
        CloseHandle(hFile);
        StringCchCopyW(File, _countof(File), Target);
    }
    else
    {
        skip("No DOS name for %S\n", Dir);
    }

    ok(DeleteFileW(File), "DeleteFileW failed: %lu\n", GetLastError());
    ok(RemoveDirectoryW(Dir), "RemoveDirectoryW failed: %lu\n", GetLastError());
}
