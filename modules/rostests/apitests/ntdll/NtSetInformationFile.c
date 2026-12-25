/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for NtSetInformationFile
 * COPYRIGHT:   Copyright 2019 Thomas Faber (thomas.faber@reactos.org)
 */

#include "precomp.h"

static
ULONG
GetMode(HANDLE File)
{
    FILE_MODE_INFORMATION Info = { 0xdeadbeef };
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;

    Status = NtQueryInformationFile(File, &Iosb, &Info, sizeof(Info), FileModeInformation);
    ok_ntstatus(Status, STATUS_SUCCESS);
    return Info.Mode;
}

static
void
TestMode(DWORD OpenFlags)
{
    static const struct
    {
        ULONG Mode;
        BOOLEAN Sync;
        BOOLEAN Async;
    } Tests[] =
    {
        { FILE_SEQUENTIAL_ONLY | FILE_SYNCHRONOUS_IO_NONALERT, TRUE, FALSE },
        { FILE_WRITE_THROUGH | FILE_SYNCHRONOUS_IO_NONALERT, TRUE, FALSE },
        { FILE_SYNCHRONOUS_IO_ALERT, TRUE, FALSE },
        { FILE_SYNCHRONOUS_IO_NONALERT, TRUE, FALSE },
        { FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT, FALSE, FALSE },
        { FILE_WRITE_THROUGH | FILE_SEQUENTIAL_ONLY, FALSE, TRUE },
        { 0, FALSE, TRUE },
        { FILE_NO_INTERMEDIATE_BUFFERING | FILE_SYNCHRONOUS_IO_NONALERT, FALSE, FALSE },
        { FILE_NO_INTERMEDIATE_BUFFERING, FALSE, FALSE },
        { FILE_DELETE_ON_CLOSE | FILE_SYNCHRONOUS_IO_NONALERT, FALSE, FALSE },
        { FILE_DIRECTORY_FILE, FALSE, FALSE },
    };
    const BOOLEAN Async = (OpenFlags & FILE_FLAG_OVERLAPPED) != 0;
    WCHAR Path[MAX_PATH], Name[MAX_PATH];
    FILE_MODE_INFORMATION Info;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status, Expected;
    ULONG Mode, i;
    HANDLE File;

    GetTempPathW(_countof(Path), Path);
    GetTempFileNameW(Path, L"mod", 0, Name);
    File = CreateFileW(Name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, OpenFlags, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFile failed with %lu\n", GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;

    Mode = GetMode(File);
    ok_hex(Mode, Async ? 0 : FILE_SYNCHRONOUS_IO_NONALERT);

    for (i = 0; i < _countof(Tests); i++)
    {
        BOOLEAN Valid = Async ? Tests[i].Async : Tests[i].Sync;

        Expected = Valid ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
        Info.Mode = Tests[i].Mode;
        Status = NtSetInformationFile(File, &Iosb, &Info, sizeof(Info), FileModeInformation);
        ok(Status == Expected, "[%lx, %lu] Status = %lx, expected %lx\n", OpenFlags, i, Status, Expected);

        /* A refused mode changes nothing */
        if (Valid)
            Mode = Tests[i].Mode;
        ok(GetMode(File) == Mode, "[%lx, %lu] Mode is not %lx\n", OpenFlags, i, Mode);
    }

    Status = NtSetInformationFile(File, &Iosb, &Info, sizeof(Info) - 1, FileModeInformation);
    ok_ntstatus(Status, STATUS_INFO_LENGTH_MISMATCH);

    CloseHandle(File);
    DeleteFileW(Name);
}

/* A file system without POSIX deletes says so with STATUS_INVALID_PARAMETER.
 * Programs that would like one then fall back to a normal delete. */
static
void
TestDispositionEx(void)
{
    WCHAR Path[MAX_PATH], Name[MAX_PATH], FileSystem[32] = L"";
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    ULONG Flags = 1; /* FILE_DISPOSITION_DELETE */
    HANDLE File;

    if (GetNTVersion() < _WIN32_WINNT_WIN10)
    {
        skip("FileDispositionInformationEx is new in Windows 10\n");
        return;
    }

    GetTempPathW(_countof(Path), Path);
    GetTempFileNameW(Path, L"dsp", 0, Name);
    File = CreateFileW(Name, DELETE | SYNCHRONIZE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFile failed with %lu\n", GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;

    Path[3] = UNICODE_NULL;
    GetVolumeInformationW(Path, NULL, 0, NULL, NULL, NULL, FileSystem, _countof(FileSystem));
    Status = NtSetInformationFile(File, &Iosb, &Flags, sizeof(Flags), 64 /* FileDispositionInformationEx */);
    trace("%ls: %lx\n", FileSystem, Status);
    if (!_wcsnicmp(FileSystem, L"FAT", 3))
        ok_ntstatus(Status, STATUS_INVALID_PARAMETER);
    else if (!_wcsicmp(FileSystem, L"NTFS"))
        ok_ntstatus(Status, STATUS_SUCCESS);

    CloseHandle(File);
    DeleteFileW(Name);
}

START_TEST(NtSetInformationFile)
{
    NTSTATUS Status;

    Status = NtSetInformationFile(NULL, NULL, NULL, 0, 0);
    ok(Status == STATUS_INVALID_INFO_CLASS, "Status = %lx\n", Status);

    Status = NtSetInformationFile(NULL, NULL, NULL, 0, 0x80000000);
    ok(Status == STATUS_INVALID_INFO_CLASS, "Status = %lx\n", Status);

    TestMode(0);
    TestMode(FILE_FLAG_OVERLAPPED);
    TestDispositionEx();
}
