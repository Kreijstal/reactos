/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for what protects read-only and open files on every file system
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <ndk/iofuncs.h>

static PCWSTR Fs;

static BOOL MakeFile(PCWSTR Path, DWORD Attributes)
{
    HANDLE File = CreateFileW(Path, GENERIC_WRITE, 0, NULL, CREATE_NEW, Attributes, NULL);
    DWORD Done;
    BOOL Ret;

    ok(File != INVALID_HANDLE_VALUE, "%S: %S: error %lu\n", Fs, Path, GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return FALSE;
    Ret = WriteFile(File, "data", 4, &Done, NULL);
    ok(Ret && Done == 4, "%S: %S: error %lu\n", Fs, Path, GetLastError());
    CloseHandle(File);
    return TRUE;
}

static VOID TestReadOnly(PCWSTR Dir)
{
    WCHAR Path[MAX_PATH], Other[MAX_PATH], SubDir[MAX_PATH];
    WIN32_FIND_DATAW Find;
    HANDLE File;
    DWORD Attributes;
    BOOL Ret;

    _swprintf(Path, L"%s\\readonly", Dir);
    _swprintf(Other, L"%s\\other", Dir);
    _swprintf(SubDir, L"%s\\sub", Dir);
    if (!MakeFile(Path, FILE_ATTRIBUTE_READONLY) || !MakeFile(Other, 0))
        return;

    Attributes = GetFileAttributesW(Path) & ~FILE_ATTRIBUTE_NOT_CONTENT_INDEXED;
    ok(Attributes == (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE), "%S: attributes 0x%lx\n", Fs, Attributes);
    Attributes = GetFileAttributesW(Other) & ~FILE_ATTRIBUTE_NOT_CONTENT_INDEXED;
    ok(Attributes == FILE_ATTRIBUTE_ARCHIVE, "%S: attributes 0x%lx\n", Fs, Attributes);
    File = FindFirstFileW(Path, &Find);
    ok(File != INVALID_HANDLE_VALUE, "%S: error %lu\n", Fs, GetLastError());
    if (File != INVALID_HANDLE_VALUE)
    {
        ok(Find.dwFileAttributes & FILE_ATTRIBUTE_READONLY, "%S: attributes 0x%lx\n", Fs, Find.dwFileAttributes);
        FindClose(File);
    }

    SetLastError(0xdeadbeef);
    File = CreateFileW(Path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(File == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED, "%S: open: %p, error %lu\n", Fs, File, GetLastError());
    if (File != INVALID_HANDLE_VALUE)
        CloseHandle(File);
    File = CreateFileW(Path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "%S: error %lu\n", Fs, GetLastError());
    CloseHandle(File);

    SetLastError(0xdeadbeef);
    Ret = MoveFileExW(Other, Path, MOVEFILE_REPLACE_EXISTING);
    /* FAT says that the name is taken */
    ok(!Ret && GetLastError() == (!_wcsnicmp(Fs, L"FAT", 3) ? ERROR_ALREADY_EXISTS : ERROR_ACCESS_DENIED),
       "%S: move: %d, error %lu\n", Fs, Ret, GetLastError());
    SetLastError(0xdeadbeef);
    Ret = DeleteFileW(Path);
    ok(!Ret && GetLastError() == ERROR_ACCESS_DENIED, "%S: delete: %d, error %lu\n", Fs, Ret, GetLastError());
    SetLastError(0xdeadbeef);
    File = CreateFileW(Path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    ok(File == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED, "%S: create: %p, error %lu\n", Fs, File, GetLastError());
    if (File != INVALID_HANDLE_VALUE)
        CloseHandle(File);

    Ret = SetFileAttributesW(Path, FILE_ATTRIBUTE_NORMAL);
    ok(Ret, "%S: error %lu\n", Fs, GetLastError());
    Attributes = GetFileAttributesW(Path) & ~FILE_ATTRIBUTE_NOT_CONTENT_INDEXED;
    ok(Attributes == FILE_ATTRIBUTE_NORMAL, "%S: attributes 0x%lx\n", Fs, Attributes);
    Ret = MoveFileExW(Other, Path, MOVEFILE_REPLACE_EXISTING);
    ok(Ret, "%S: error %lu\n", Fs, GetLastError());
    Ret = DeleteFileW(Path);
    ok(Ret, "%S: error %lu\n", Fs, GetLastError());
    DeleteFileW(Other);

    /* A read-only directory takes new files, which aren't read-only */
    Ret = CreateDirectoryW(SubDir, NULL);
    ok(Ret, "%S: error %lu\n", Fs, GetLastError());
    Ret = SetFileAttributesW(SubDir, FILE_ATTRIBUTE_READONLY);
    ok(Ret, "%S: error %lu\n", Fs, GetLastError());
    _swprintf(Path, L"%s\\file", SubDir);
    if (MakeFile(Path, 0))
    {
        Attributes = GetFileAttributesW(Path);
        ok(!(Attributes & FILE_ATTRIBUTE_READONLY), "%S: attributes 0x%lx\n", Fs, Attributes);
        Ret = DeleteFileW(Path);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
    }
    SetFileAttributesW(SubDir, FILE_ATTRIBUTE_NORMAL);
    Ret = RemoveDirectoryW(SubDir);
    ok(Ret, "%S: error %lu\n", Fs, GetLastError());
}

static VOID TestOpen(PCWSTR Dir)
{
    WCHAR Path[MAX_PATH], Other[MAX_PATH], SubDir[MAX_PATH], NewDir[MAX_PATH];
    HANDLE File, File2;
    BOOL Ret;

    _swprintf(Path, L"%s\\open", Dir);
    _swprintf(Other, L"%s\\other", Dir);
    _swprintf(SubDir, L"%s\\sub", Dir);
    _swprintf(NewDir, L"%s\\new", Dir);

    /* An open file isn't replaced, whatever its handle shares */
    if (!MakeFile(Path, 0) || !MakeFile(Other, 0))
        return;
    File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "%S: error %lu\n", Fs, GetLastError());
    SetLastError(0xdeadbeef);
    Ret = MoveFileExW(Other, Path, MOVEFILE_REPLACE_EXISTING);
    ok(!Ret && GetLastError() == ERROR_ACCESS_DENIED, "%S: move: %d, error %lu\n", Fs, Ret, GetLastError());
    ok(GetFileAttributesW(Other) != INVALID_FILE_ATTRIBUTES, "%S: error %lu\n", Fs, GetLastError());
    CloseHandle(File);

    /* A deleted file can't be opened while its last handle is still there */
    File = CreateFileW(Path, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                       FILE_FLAG_DELETE_ON_CLOSE, NULL);
    File2 = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE && File2 != INVALID_HANDLE_VALUE, "%S: error %lu\n", Fs, GetLastError());
    CloseHandle(File);
    SetLastError(0xdeadbeef);
    File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    ok(File == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED, "%S: open: %p, error %lu\n", Fs, File, GetLastError());
    if (File != INVALID_HANDLE_VALUE)
        CloseHandle(File);
    CloseHandle(File2);
    ok(GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES, "%S: still there\n", Fs);

    /* A directory stays where it is as long as something in it is open */
    Ret = CreateDirectoryW(SubDir, NULL);
    ok(Ret, "%S: error %lu\n", Fs, GetLastError());
    _swprintf(Path, L"%s\\file", SubDir);
    File = CreateFileW(Path, GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "%S: error %lu\n", Fs, GetLastError());
    SetLastError(0xdeadbeef);
    Ret = MoveFileW(SubDir, NewDir);
    ok(!Ret && GetLastError() == ERROR_ACCESS_DENIED, "%S: move: %d, error %lu\n", Fs, Ret, GetLastError());
    CloseHandle(File);
    if (!Ret)
    {
        Ret = MoveFileW(SubDir, NewDir);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
    }
    _swprintf(Path, L"%s\\file", NewDir);
    Ret = DeleteFileW(Path);
    ok(Ret, "%S: error %lu\n", Fs, GetLastError());
    Ret = RemoveDirectoryW(NewDir);
    ok(Ret, "%S: error %lu\n", Fs, GetLastError());
    DeleteFileW(Other);
}

/* Somebody else's attempt to open a file that was overwritten with a size to come */
static VOID TestFailedOpen(PCWSTR Dir)
{
    static BYTE Data[65536], Back[65536];
    WCHAR Path[MAX_PATH];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Iosb;
    LARGE_INTEGER Size;
    HANDLE File, File2;
    NTSTATUS Status;
    DWORD Done, i;
    BOOL Ret;

    _swprintf(Path, L"%s\\failed", Dir);
    if (!MakeFile(Path, 0))
        return;
    for (i = 0; i < sizeof(Data); i++)
        Data[i] = (BYTE)(i * 7 + i / 256);

    _swprintf(Path, L"\\??\\%s\\failed", Dir);
    RtlInitUnicodeString(&Name, Path);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Size.QuadPart = sizeof(Data);
    Status = NtCreateFile(&File, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &Attributes, &Iosb, &Size, 0, 0,
                          FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    ok(Status == STATUS_SUCCESS, "%S: status 0x%lx\n", Fs, Status);
    if (!NT_SUCCESS(Status))
        return;
    Ret = WriteFile(File, Data, sizeof(Data), &Done, NULL);
    ok(Ret && Done == sizeof(Data), "%S: error %lu\n", Fs, GetLastError());
    Ret = FlushFileBuffers(File);
    ok(Ret, "%S: error %lu\n", Fs, GetLastError());

    _swprintf(Path, L"%s\\failed", Dir);
    SetLastError(0xdeadbeef);
    File2 = CreateFileW(Path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(File2 == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION, "%S: %p, error %lu\n", Fs, File2, GetLastError());
    CloseHandle(File);

    /* Not through the cache, which still has the data */
    File = CreateFileW(Path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
    ok(File != INVALID_HANDLE_VALUE, "%S: error %lu\n", Fs, GetLastError());
    if (File != INVALID_HANDLE_VALUE)
    {
        PVOID Buffer = VirtualAlloc(NULL, sizeof(Back), MEM_COMMIT, PAGE_READWRITE);
        ok(GetFileSize(File, NULL) == sizeof(Data), "%S: size %lu\n", Fs, GetFileSize(File, NULL));
        Done = 0;
        Ret = ReadFile(File, Buffer, sizeof(Back), &Done, NULL);
        ok(Ret && Done == sizeof(Data), "%S: %lu bytes, error %lu\n", Fs, Done, GetLastError());
        ok(memcmp(Buffer, Data, sizeof(Data)) == 0, "%S: the data is gone\n", Fs);
        VirtualFree(Buffer, 0, MEM_RELEASE);
        CloseHandle(File);
    }
    Ret = DeleteFileW(Path);
    ok(Ret, "%S: error %lu\n", Fs, GetLastError());
}

START_TEST(FileInUse)
{
    WCHAR Root[] = L"?:\\", FileSystem[32], Dir[MAX_PATH];
    WCHAR Letter;

    for (Letter = L'C'; Letter <= L'Z'; Letter++)
    {
        Root[0] = Letter;
        if (GetDriveTypeW(Root) == DRIVE_CDROM ||
            !GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FileSystem, RTL_NUMBER_OF(FileSystem)))
        {
            continue;
        }
        _swprintf(Dir, L"%sinuse.tmp", Root);
        if (!CreateDirectoryW(Dir, NULL))
        {
            skip("%S: error %lu\n", Dir, GetLastError());
            continue;
        }
        trace("Testing %S on %S\n", FileSystem, Root);
        Fs = FileSystem;
        TestReadOnly(Dir);
        TestOpen(Dir);
        TestFailedOpen(Dir);
        ok(RemoveDirectoryW(Dir), "%S: error %lu\n", FileSystem, GetLastError());
    }
}
