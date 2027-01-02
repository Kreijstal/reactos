/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for ReplaceFile and the extended link request on every file system
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <ndk/iofuncs.h>
#include <ndk/rtlfuncs.h>

#define FileLinkInformationExClass  ((FILE_INFORMATION_CLASS)72)

/* FILE_LINK_INFORMATION with flags: 1 = replace, 2 = also if it is open */
typedef struct
{
    ULONG Flags;
    HANDLE RootDirectory;
    ULONG FileNameLength;
    WCHAR FileName[MAX_PATH];
} LINK_EX;

static WCHAR Dir[MAX_PATH];

static PCWSTR Name(PCWSTR File)
{
    static WCHAR Names[4][MAX_PATH];
    static ULONG Next;
    PWSTR Result = Names[Next++ % 4];

    _swprintf(Result, L"%s\\%s", Dir, File);
    return Result;
}

static VOID Put(PCWSTR File, PCSTR Text)
{
    HANDLE Handle;
    DWORD Done;

    Handle = CreateFileW(Name(File), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    ok(Handle != INVALID_HANDLE_VALUE, "%S: error %lu\n", Name(File), GetLastError());
    ok(WriteFile(Handle, Text, (DWORD)strlen(Text), &Done, NULL), "%S: error %lu\n", Name(File), GetLastError());
    CloseHandle(Handle);
}

static VOID CheckHandle(ULONG Line, HANDLE Handle, PCSTR Text)
{
    CHAR Buffer[32] = "";
    DWORD Done = 0;

    SetFilePointer(Handle, 0, NULL, FILE_BEGIN);
    ok_(__FILE__, Line)(ReadFile(Handle, Buffer, sizeof(Buffer) - 1, &Done, NULL), "%S: error %lu\n", Dir, GetLastError());
    ok_(__FILE__, Line)(!strcmp(Buffer, Text), "%S: '%s' instead of '%s'\n", Dir, Buffer, Text);
}

static VOID Check(ULONG Line, PCWSTR File, PCSTR Text)
{
    HANDLE Handle;

    Handle = CreateFileW(Name(File), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                         OPEN_EXISTING, 0, NULL);
    if (!Text)
    {
        ok_(__FILE__, Line)(Handle == INVALID_HANDLE_VALUE, "%S is still there\n", Name(File));
        if (Handle != INVALID_HANDLE_VALUE)
            CloseHandle(Handle);
        return;
    }
    ok_(__FILE__, Line)(Handle != INVALID_HANDLE_VALUE, "%S: error %lu\n", Name(File), GetLastError());
    if (Handle == INVALID_HANDLE_VALUE)
        return;
    CheckHandle(Line, Handle, Text);
    CloseHandle(Handle);
}

static NTSTATUS Link(PCWSTR File, PCWSTR NewName, ULONG Flags)
{
    UNICODE_STRING NtName;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    HANDLE Handle;
    LINK_EX Info;

    Handle = CreateFileW(Name(File), FILE_WRITE_ATTRIBUTES | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                         OPEN_EXISTING, 0, NULL);
    ok(Handle != INVALID_HANDLE_VALUE, "%S: error %lu\n", Name(File), GetLastError());
    RtlDosPathNameToNtPathName_U(Name(NewName), &NtName, NULL, NULL);
    Info.Flags = Flags;
    Info.RootDirectory = NULL;
    Info.FileNameLength = NtName.Length;
    memcpy(Info.FileName, NtName.Buffer, NtName.Length);
    Status = NtSetInformationFile(Handle, &Io, &Info, FIELD_OFFSET(LINK_EX, FileName) + NtName.Length,
                                  FileLinkInformationExClass);
    RtlFreeUnicodeString(&NtName);
    CloseHandle(Handle);
    return Status;
}

/* CopyFile reads without the cache, up to the end of the file */
static VOID TestCopy(PCWSTR FileSystem)
{
    static const DWORD Sizes[] = { 0, 1, 511, 512, 513, 4095, 4096, 4097, 65535, 65536, 65537, 200001 };
    static BYTE Data[200001], Read[200001 + 1];
    HANDLE Handle;
    DWORD Done;
    ULONG i;
    BOOL Ret;

    for (i = 0; i < sizeof(Data); i++)
        Data[i] = (BYTE)(i * 7 + (i >> 8));
    for (i = 0; i < RTL_NUMBER_OF(Sizes); i++)
    {
        Handle = CreateFileW(Name(L"new"), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        ok(WriteFile(Handle, Data, Sizes[i], &Done, NULL), "%S: error %lu\n", FileSystem, GetLastError());
        CloseHandle(Handle);
        Ret = CopyFileW(Name(L"new"), Name(L"copy"), FALSE);
        ok(Ret, "%S: copy of %lu bytes: error %lu\n", FileSystem, Sizes[i], GetLastError());
        Handle = CreateFileW(Name(L"copy"), GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (Handle == INVALID_HANDLE_VALUE)
            continue;
        ok(ReadFile(Handle, Read, sizeof(Read), &Done, NULL), "%S: error %lu\n", FileSystem, GetLastError());
        ok(Done == Sizes[i] && !memcmp(Read, Data, Done), "%S: wrong copy, %lu of %lu bytes\n", FileSystem, Done, Sizes[i]);
        CloseHandle(Handle);
    }
    DeleteFileW(Name(L"copy"));
}

static VOID TestDrive(PCWSTR Root, PCWSTR FileSystem)
{
    HANDLE Open;
    NTSTATUS Status;
    BOOL Ret;

    _swprintf(Dir, L"%sreplace.tmp", Root);
    if (!CreateDirectoryW(Dir, NULL))
    {
        skip("%S: error %lu\n", Dir, GetLastError());
        return;
    }
    trace("Testing %S on %S\n", FileSystem, Root);

    Put(L"file", "one");
    Put(L"new", "two");
    Ret = ReplaceFileW(Name(L"file"), Name(L"new"), NULL, 0, NULL, NULL);
    ok(Ret, "%S: error %lu\n", FileSystem, GetLastError());
    Check(__LINE__, L"file", "two");
    Check(__LINE__, L"new", NULL);

    Put(L"new", "three");
    Ret = ReplaceFileW(Name(L"file"), Name(L"new"), Name(L"backup"), 0, NULL, NULL);
    ok(Ret, "%S: error %lu\n", FileSystem, GetLastError());
    Check(__LINE__, L"file", "three");
    Check(__LINE__, L"backup", "two");
    Check(__LINE__, L"new", NULL);

    /* Somebody reads the old file */
    if (!wcscmp(FileSystem, L"NTFS") || !_wcsicmp(FileSystem, L"btrfs"))
    {
        Put(L"new", "four");
        Open = CreateFileW(Name(L"file"), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, 0, NULL);
        Ret = ReplaceFileW(Name(L"file"), Name(L"new"), NULL, 0, NULL, NULL);
        ok(Ret, "%S: error %lu\n", FileSystem, GetLastError());
        Check(__LINE__, L"file", "four");
        CheckHandle(__LINE__, Open, "three");
        CloseHandle(Open);
        Check(__LINE__, L"file", "four");
    }

    TestCopy(FileSystem);

    /* A link that replaces a file */
    Put(L"file", "one");
    Put(L"new", "two");
    Status = Link(L"new", L"link", 0);
    if (Status == STATUS_INVALID_INFO_CLASS || Status == STATUS_INVALID_PARAMETER ||
        Status == STATUS_INVALID_DEVICE_REQUEST || Status == STATUS_NOT_IMPLEMENTED || Status == STATUS_NOT_SUPPORTED)
    {
        trace("%S: no extended links, 0x%lx\n", FileSystem, Status);
    }
    else
    {
        ok(Status == STATUS_SUCCESS, "%S: 0x%lx\n", FileSystem, Status);
        Check(__LINE__, L"link", "two");
        Status = Link(L"new", L"file", 0);
        ok(Status == STATUS_OBJECT_NAME_COLLISION, "%S: 0x%lx\n", FileSystem, Status);
        Check(__LINE__, L"file", "one");
        Status = Link(L"new", L"file", 1);
        ok(Status == STATUS_SUCCESS, "%S: 0x%lx\n", FileSystem, Status);
        Check(__LINE__, L"file", "two");
        Check(__LINE__, L"new", "two");
    }

    DeleteFileW(Name(L"file"));
    DeleteFileW(Name(L"new"));
    DeleteFileW(Name(L"backup"));
    DeleteFileW(Name(L"link"));
    Ret = RemoveDirectoryW(Dir);
    ok(Ret, "%S: error %lu\n", FileSystem, GetLastError());
}

START_TEST(ReplaceFile)
{
    WCHAR Root[] = L"?:\\", FileSystem[32];
    WCHAR Letter;

    for (Letter = L'C'; Letter <= L'Z'; Letter++)
    {
        Root[0] = Letter;
        if (GetDriveTypeW(Root) != DRIVE_CDROM &&
            GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FileSystem, RTL_NUMBER_OF(FileSystem)))
        {
            TestDrive(Root, FileSystem);
        }
    }
}
