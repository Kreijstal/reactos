/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for FSCTL_DELETE_REPARSE_POINT on symbolic links
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <winioctl.h>

static WCHAR Link[MAX_PATH], Target[MAX_PATH];

static HANDLE OpenLink(DWORD Access)
{
    return CreateFileW(Link, Access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                       FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
}

static DWORD DeletePoint(HANDLE File, ULONG Tag, DWORD Length)
{
    ULONG Header[6] = { 0 };
    DWORD Got;

    Header[0] = Tag;
    if (DeviceIoControl(File, FSCTL_DELETE_REPARSE_POINT, Header, Length, NULL, 0, &Got, NULL))
        return ERROR_SUCCESS;
    return GetLastError();
}

static VOID TestLink(PCWSTR To, BOOL Exists)
{
    BOOLEAN (WINAPI *pCreateSymbolicLinkW)(PCWSTR, PCWSTR, DWORD);
    CHAR Buffer[16] = "";
    DWORD Attributes, Error, Got;
    HANDLE File;
    BOOL Ret;

    pCreateSymbolicLinkW = (PVOID)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateSymbolicLinkW");
    if (!pCreateSymbolicLinkW || !pCreateSymbolicLinkW(Link, To, 0))
    {
        skip("No symbolic links, error %lu\n", GetLastError());
        return;
    }
    trace("Link to %S\n", To);

    File = OpenLink(GENERIC_READ | GENERIC_WRITE);
    ok(File != INVALID_HANDLE_VALUE, "error %lu\n", GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;

    /* The request has to be right */
    Error = DeletePoint(File, IO_REPARSE_TAG_SYMLINK, 4);
    ok(Error == ERROR_INVALID_REPARSE_DATA, "error %lu\n", Error);
    Error = DeletePoint(File, IO_REPARSE_TAG_MOUNT_POINT, 8);
    ok(Error == ERROR_REPARSE_TAG_MISMATCH, "error %lu\n", Error);

    Error = DeletePoint(File, IO_REPARSE_TAG_SYMLINK, 8);
    ok(Error == ERROR_SUCCESS, "error %lu\n", Error);
    Error = DeletePoint(File, IO_REPARSE_TAG_SYMLINK, 8);
    ok(Error == ERROR_NOT_A_REPARSE_POINT, "error %lu\n", Error);
    CloseHandle(File);

    /* The file is still there, as an ordinary and empty one */
    Attributes = GetFileAttributesW(Link);
    ok(Attributes != INVALID_FILE_ATTRIBUTES, "error %lu\n", GetLastError());
    ok(!(Attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)), "Attributes 0x%lx\n", Attributes);
    File = CreateFileW(Link, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "error %lu\n", GetLastError());
    if (File != INVALID_HANDLE_VALUE)
    {
        ok(GetFileSize(File, NULL) == 0, "Size %lu\n", GetFileSize(File, NULL));
        Ret = WriteFile(File, "own data", 8, &Got, NULL);
        ok(Ret && Got == 8, "error %lu, %lu bytes\n", GetLastError(), Got);
        SetFilePointer(File, 0, NULL, FILE_BEGIN);
        Ret = ReadFile(File, Buffer, sizeof(Buffer) - 1, &Got, NULL);
        ok(Ret && !strcmp(Buffer, "own data"), "error %lu, '%s'\n", GetLastError(), Buffer);
        CloseHandle(File);
    }

    /* The target has not changed */
    ok((GetFileAttributesW(Target) != INVALID_FILE_ATTRIBUTES), "error %lu\n", GetLastError());
    if (Exists)
    {
        File = CreateFileW(Target, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        ok(GetFileSize(File, NULL) == 6, "Size %lu\n", GetFileSize(File, NULL));
        CloseHandle(File);
    }

    Ret = DeleteFileW(Link);
    ok(Ret, "error %lu\n", GetLastError());
}

/* A file without a reparse point keeps its data */
static VOID TestFile(VOID)
{
    HANDLE File = CreateFileW(Target, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHAR Buffer[16] = "";
    DWORD Error, Got;

    ok(File != INVALID_HANDLE_VALUE, "error %lu\n", GetLastError());
    Error = DeletePoint(File, IO_REPARSE_TAG_SYMLINK, 8);
    ok(Error == ERROR_NOT_A_REPARSE_POINT || Error == ERROR_INVALID_FUNCTION /* FAT */, "error %lu\n", Error);
    CloseHandle(File);

    File = CreateFileW(Target, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    ReadFile(File, Buffer, sizeof(Buffer) - 1, &Got, NULL);
    ok(!strcmp(Buffer, "target"), "'%s'\n", Buffer);
    CloseHandle(File);
}

static VOID TestVolume(PCWSTR Root)
{
    WCHAR LongName[100];
    DWORD Written;
    HANDLE File;
    ULONG i;

    _swprintf(Link, L"%sdelrp.lnk", Root);
    _swprintf(Target, L"%sdelrp.txt", Root);
    File = CreateFileW(Target, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (File == INVALID_HANDLE_VALUE)
    {
        skip("%S: error %lu\n", Target, GetLastError());
        return;
    }
    WriteFile(File, "target", 6, &Written, NULL);
    CloseHandle(File);
    trace("Testing %S\n", Root);

    TestFile();
    TestLink(L"delrp.txt", TRUE);
    TestLink(L"missing.txt", FALSE);

    /* ext2 has no room for this one in the inode */
    for (i = 0; i < RTL_NUMBER_OF(LongName) - 1; i++)
        LongName[i] = L'a' + i % 26;
    LongName[i] = UNICODE_NULL;
    TestLink(LongName, FALSE);

    DeleteFileW(Link);
    DeleteFileW(Target);
}

START_TEST(DeleteReparsePoint)
{
    WCHAR Root[] = L"C:\\", Temp[MAX_PATH];
    DWORD Drives = GetLogicalDrives();
    ULONG i;

    for (i = 2; i < 26; i++)
    {
        Root[0] = L'A' + (WCHAR)i;
        if ((Drives & (1 << i)) && GetDriveTypeW(Root) != DRIVE_CDROM)
            TestVolume(Root);
    }
    GetTempPathW(RTL_NUMBER_OF(Temp), Temp);
    TestVolume(Temp);
}
