/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for links and renames onto names of the file itself and read-only files
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <ndk/iofuncs.h>
#include <ndk/rtlfuncs.h>

/* Our headers hide the extended requests from older target versions */
#define ClassLink       ((FILE_INFORMATION_CLASS)11)
#define ClassRenameEx   ((FILE_INFORMATION_CLASS)65)
#define ClassLinkEx     ((FILE_INFORMATION_CLASS)72)

#define REPLACE         0x01
#define HINTS           0x38
#define IGNORE_READONLY 0x40

typedef struct
{
    ULONG Flags;
    HANDLE RootDirectory;
    ULONG FileNameLength;
    WCHAR FileName[MAX_PATH];
} NAME_INFO;

static WCHAR Dir[MAX_PATH];

static PCWSTR Name(PCWSTR File)
{
    static WCHAR Names[4][MAX_PATH];
    static ULONG Next;
    PWSTR Result = Names[Next++ % 4];

    _swprintf(Result, L"%s\\%s", Dir, File);
    return Result;
}

static VOID Put(PCWSTR File, DWORD Attributes)
{
    HANDLE Handle = CreateFileW(Name(File), GENERIC_WRITE, 0, NULL, CREATE_NEW, Attributes, NULL);

    ok(Handle != INVALID_HANDLE_VALUE, "%S: error %lu\n", File, GetLastError());
    CloseHandle(Handle);
}

static NTSTATUS Set(PCWSTR File, PCWSTR NewName, FILE_INFORMATION_CLASS Class, ULONG Flags)
{
    UNICODE_STRING NtName;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    HANDLE Handle;
    NAME_INFO Info;

    Handle = CreateFileW(Name(File), FILE_WRITE_ATTRIBUTES | DELETE | SYNCHRONIZE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    ok(Handle != INVALID_HANDLE_VALUE, "%S: error %lu\n", File, GetLastError());
    if (Handle == INVALID_HANDLE_VALUE)
        return STATUS_INVALID_HANDLE;
    RtlDosPathNameToNtPathName_U(Name(NewName), &NtName, NULL, NULL);
    Info.Flags = Flags;
    Info.RootDirectory = NULL;
    Info.FileNameLength = NtName.Length;
    memcpy(Info.FileName, NtName.Buffer, NtName.Length);
    Status = NtSetInformationFile(Handle, &Io, &Info, FIELD_OFFSET(NAME_INFO, FileName) + NtName.Length, Class);
    RtlFreeUnicodeString(&NtName);
    CloseHandle(Handle);
    return Status;
}

/* The directory lists File in exactly this case; the file has that many links */
static VOID Check(ULONG Line, PCWSTR File, DWORD Links)
{
    BY_HANDLE_FILE_INFORMATION Info;
    WIN32_FIND_DATAW Data;
    HANDLE Handle;
    ULONG Count = 0;

    Handle = FindFirstFileW(Name(L"*"), &Data);
    ok_(__FILE__, Line)(Handle != INVALID_HANDLE_VALUE, "error %lu\n", GetLastError());
    if (Handle != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (_wcsicmp(Data.cFileName, File))
                continue;
            Count++;
            ok_(__FILE__, Line)(!wcscmp(Data.cFileName, File), "%S instead of %S\n", Data.cFileName, File);
        } while (FindNextFileW(Handle, &Data));
        FindClose(Handle);
    }
    ok_(__FILE__, Line)(Count == 1, "%S is there %lu times\n", File, Count);

    Handle = CreateFileW(Name(File), FILE_READ_ATTRIBUTES, 7, NULL, OPEN_EXISTING, 0, NULL);
    ok_(__FILE__, Line)(Handle != INVALID_HANDLE_VALUE, "%S: error %lu\n", File, GetLastError());
    if (Handle == INVALID_HANDLE_VALUE)
        return;
    ok_(__FILE__, Line)(GetFileInformationByHandle(Handle, &Info), "%S: error %lu\n", File, GetLastError());
    ok_(__FILE__, Line)(Info.nNumberOfLinks == Links, "%S: %lu links instead of %lu\n", File, Info.nNumberOfLinks, Links);
    CloseHandle(Handle);
}

static VOID TestOwnName(FILE_INFORMATION_CLASS Class)
{
    WCHAR Short[14];
    WIN32_FIND_DATAW Data;
    NTSTATUS Status;
    HANDLE Find;

    /* The only name of the file */
    Put(L"A long file name.txt", 0);
    Status = Set(L"A long file name.txt", L"A long file name.txt", Class, 0);
    ok_hex(Status, STATUS_OBJECT_NAME_COLLISION);
    Status = Set(L"A long file name.txt", L"A long file name.txt", Class, REPLACE);
    ok_hex(Status, STATUS_SUCCESS);
    Check(__LINE__, L"A long file name.txt", 1);
    Status = Set(L"A long file name.txt", L"a LONG file name.txt", Class, 0);
    ok_hex(Status, STATUS_OBJECT_NAME_COLLISION);
    Check(__LINE__, L"A long file name.txt", 1);
    Status = Set(L"A long file name.txt", L"a LONG file name.txt", Class, REPLACE);
    ok_hex(Status, STATUS_SUCCESS);
    Check(__LINE__, L"a LONG file name.txt", 1);

    /* Its 8.3 name still works */
    Short[0] = UNICODE_NULL;
    Find = FindFirstFileW(Name(L"a LONG file name.txt"), &Data);
    if (Find != INVALID_HANDLE_VALUE)
    {
        wcscpy(Short, Data.cAlternateFileName);
        FindClose(Find);
    }
    if (Short[0])
        ok(GetFileAttributesW(Name(Short)) != INVALID_FILE_ATTRIBUTES, "%S: error %lu\n", Short, GetLastError());
    else
        skip("No 8.3 names\n");

    /* Another name of the file */
    Status = Set(L"a LONG file name.txt", L"second", Class, 0);
    ok_hex(Status, STATUS_SUCCESS);
    Check(__LINE__, L"second", 2);
    Status = Set(L"a LONG file name.txt", L"second", Class, REPLACE);
    ok_hex(Status, STATUS_SUCCESS);
    Check(__LINE__, L"second", 2);
    Status = Set(L"a LONG file name.txt", L"SECOND", Class, REPLACE);
    ok_hex(Status, STATUS_SUCCESS);
    Check(__LINE__, L"SECOND", 2);
    Check(__LINE__, L"a LONG file name.txt", 2);

    /* The name it is open by, while it has another one */
    Status = Set(L"SECOND", L"Second", Class, REPLACE);
    ok_hex(Status, STATUS_SUCCESS);
    Check(__LINE__, L"Second", 2);
    Check(__LINE__, L"a LONG file name.txt", 2);

    ok(DeleteFileW(Name(L"Second")), "error %lu\n", GetLastError());
    Check(__LINE__, L"a LONG file name.txt", 1);
    ok(DeleteFileW(Name(L"a LONG file name.txt")), "error %lu\n", GetLastError());
}

static VOID TestReadOnly(FILE_INFORMATION_CLASS Class)
{
    DWORD Links = (Class == ClassLinkEx) ? 2 : 1;
    NTSTATUS Status;

    Put(L"file", 0);
    Put(L"readonly", FILE_ATTRIBUTE_READONLY);
    Status = Set(L"file", L"readonly", Class, IGNORE_READONLY);
    ok_hex(Status, STATUS_OBJECT_NAME_COLLISION);
    Status = Set(L"file", L"readonly", Class, REPLACE | HINTS);
    ok_hex(Status, STATUS_ACCESS_DENIED);
    Check(__LINE__, L"file", 1);
    Check(__LINE__, L"readonly", 1);
    Status = Set(L"file", L"readonly", Class, REPLACE | IGNORE_READONLY | HINTS);
    ok_hex(Status, STATUS_SUCCESS);
    Check(__LINE__, L"readonly", Links);
    ok(!(GetFileAttributesW(Name(L"readonly")) & FILE_ATTRIBUTE_READONLY), "The old file is still there\n");

    SetFileAttributesW(Name(L"readonly"), FILE_ATTRIBUTE_NORMAL);
    ok(DeleteFileW(Name(L"readonly")), "error %lu\n", GetLastError());
    DeleteFileW(Name(L"file"));
}

static VOID TestDrive(PCWSTR Root)
{
    _swprintf(Dir, L"%slink.tmp", Root);
    if (!CreateDirectoryW(Dir, NULL))
    {
        skip("%S: error %lu\n", Dir, GetLastError());
        return;
    }
    trace("Testing %S\n", Root);

    TestOwnName(ClassLink);
    if (GetNTVersion() >= _WIN32_WINNT_WIN10)
    {
        TestOwnName(ClassLinkEx);
        TestReadOnly(ClassLinkEx);
        TestReadOnly(ClassRenameEx);
    }
    ok(RemoveDirectoryW(Dir), "error %lu\n", GetLastError());
}

START_TEST(ReplaceLink)
{
    WCHAR Root[] = L"?:\\", FileSystem[32];
    WCHAR Letter;
    BOOL Found = FALSE;

    for (Letter = L'C'; Letter <= L'Z'; Letter++)
    {
        Root[0] = Letter;
        if (GetDriveTypeW(Root) != DRIVE_CDROM &&
            GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FileSystem, RTL_NUMBER_OF(FileSystem)) &&
            !wcscmp(FileSystem, L"NTFS"))
        {
            TestDrive(Root);
            Found = TRUE;
        }
    }
    if (!Found)
        skip("No NTFS drive\n");
}
