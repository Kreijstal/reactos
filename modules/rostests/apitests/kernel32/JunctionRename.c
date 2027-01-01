/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for renaming, replacing and linking files through a junction
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <winioctl.h>

typedef struct
{
    ULONG ReparseTag;
    USHORT ReparseDataLength;
    USHORT Reserved;
    USHORT SubstituteNameOffset;
    USHORT SubstituteNameLength;
    USHORT PrintNameOffset;
    USHORT PrintNameLength;
    WCHAR PathBuffer[MAX_PATH * 2];
} JUNCTION_DATA;

static WCHAR Base[MAX_PATH];

static PCWSTR Name(PCWSTR File)
{
    static WCHAR Buffers[4][MAX_PATH];
    static ULONG Next;
    PWSTR Path = Buffers[Next++ % 4];

    _swprintf(Path, L"%s\\%s", Base, File);
    return Path;
}

static BOOL MakeJunction(PCWSTR Junction, PCWSTR Target)
{
    JUNCTION_DATA Data = { 0 };
    DWORD Got;
    HANDLE Dir;
    BOOL Ret;

    if (!CreateDirectoryW(Junction, NULL))
        return FALSE;
    Dir = CreateFileW(Junction, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (Dir == INVALID_HANDLE_VALUE)
        return FALSE;
    Data.ReparseTag = IO_REPARSE_TAG_MOUNT_POINT;
    Data.SubstituteNameLength = (USHORT)(_swprintf(Data.PathBuffer, L"\\??\\%s", Target) * sizeof(WCHAR));
    Data.PrintNameOffset = Data.SubstituteNameLength + sizeof(WCHAR);
    Data.ReparseDataLength = (USHORT)(FIELD_OFFSET(JUNCTION_DATA, PathBuffer) - 8 +
                                      Data.SubstituteNameLength + 2 * sizeof(WCHAR));
    Ret = DeviceIoControl(Dir, FSCTL_SET_REPARSE_POINT, &Data, 8 + Data.ReparseDataLength, NULL, 0, &Got, NULL);
    CloseHandle(Dir);
    return Ret;
}

static VOID Put(PCWSTR File, PCSTR Text)
{
    DWORD Written;
    HANDLE Handle = CreateFileW(File, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);

    ok(Handle != INVALID_HANDLE_VALUE, "%S: error %lu\n", File, GetLastError());
    WriteFile(Handle, Text, (DWORD)strlen(Text), &Written, NULL);
    CloseHandle(Handle);
}

#define Check(File, Text) Check_(__LINE__, File, Text)
static VOID Check_(ULONG Line, PCWSTR File, PCSTR Text)
{
    CHAR Buffer[32] = "";
    DWORD Got = 0;
    HANDLE Handle = CreateFileW(File, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);

    ok_(__FILE__, Line)(Handle != INVALID_HANDLE_VALUE, "%S: error %lu\n", File, GetLastError());
    if (Handle == INVALID_HANDLE_VALUE)
        return;
    ReadFile(Handle, Buffer, sizeof(Buffer) - 1, &Got, NULL);
    CloseHandle(Handle);
    ok_(__FILE__, Line)(!strcmp(Buffer, Text), "%S: '%s' instead of '%s'\n", File, Buffer, Text);
}

static VOID TestSymbolicLink(VOID)
{
    BOOLEAN (WINAPI *pCreateSymbolicLinkW)(PCWSTR, PCWSTR, DWORD);
    DWORD Attributes;
    BOOL Ret, Followed;
    HANDLE File;

    pCreateSymbolicLinkW = (PVOID)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateSymbolicLinkW");
    if (!pCreateSymbolicLinkW || !pCreateSymbolicLinkW(Name(L"sym.txt"), Name(L"real\\save.txt"), 0))
    {
        skip("No symbolic links, error %lu\n", GetLastError());
        return;
    }

    File = CreateFileW(Name(L"sym.txt"), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    Followed = File != INVALID_HANDLE_VALUE;
    if (Followed)
        CloseHandle(File);
    else
        skip("Links are not followed, error %lu\n", GetLastError());

    /* The link gets the new name, not the file */
    Ret = MoveFileW(Name(L"sym.txt"), Name(L"sym2.txt"));
    ok(Ret, "error %lu\n", GetLastError());
    Check(Name(L"real\\save.txt"), "other");
    if (Followed)
        Check(Name(L"sym2.txt"), "other");
    Attributes = GetFileAttributesW(Name(L"sym2.txt"));
    ok(Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_REPARSE_POINT),
       "Attributes 0x%lx\n", Attributes);
    DeleteFileW(Name(L"sym.txt"));
    DeleteFileW(Name(L"sym2.txt"));
    Check(Name(L"real\\save.txt"), "other");
}

static VOID TestVolume(PCWSTR Root)
{
    DWORD Attributes;
    BOOL Ret;

    _swprintf(Base, L"%sjrename.tmp", Root);
    if (!CreateDirectoryW(Base, NULL))
    {
        skip("%S: error %lu\n", Base, GetLastError());
        return;
    }
    CreateDirectoryW(Name(L"real"), NULL);
    CreateDirectoryW(Name(L"real\\sub"), NULL);
    if (!MakeJunction(Name(L"link"), Name(L"real")))
    {
        trace("%S: no junctions, error %lu\n", Root, GetLastError());
        goto Clean;
    }
    trace("Testing %S\n", Root);

    /* What programs do to save a file: write another one, then rename it */
    Put(Name(L"link\\save.tmp"), "first");
    Check(Name(L"real\\save.tmp"), "first");
    Ret = MoveFileExW(Name(L"link\\save.tmp"), Name(L"link\\save.txt"), MOVEFILE_REPLACE_EXISTING);
    ok(Ret, "error %lu\n", GetLastError());
    Check(Name(L"link\\save.txt"), "first");
    Check(Name(L"real\\save.txt"), "first");

    /* Over the existing one */
    Put(Name(L"link\\save.tmp"), "second");
    Ret = MoveFileExW(Name(L"link\\save.tmp"), Name(L"link\\save.txt"), MOVEFILE_REPLACE_EXISTING);
    ok(Ret, "error %lu\n", GetLastError());
    Check(Name(L"real\\save.txt"), "second");

    Put(Name(L"link\\save.tmp"), "other");
    SetLastError(0xdeadbeef);
    Ret = MoveFileW(Name(L"link\\save.tmp"), Name(L"link\\save.txt"));
    ok(!Ret && GetLastError() == ERROR_ALREADY_EXISTS, "%d, error %lu\n", Ret, GetLastError());
    Check(Name(L"real\\save.txt"), "second");

    Ret = ReplaceFileW(Name(L"link\\save.txt"), Name(L"link\\save.tmp"), Name(L"link\\save.bak"), 0, NULL, NULL);
    ok(Ret, "error %lu\n", GetLastError());
    Check(Name(L"real\\save.txt"), "other");
    Check(Name(L"real\\save.bak"), "second");

    /* From outside, into a folder behind the junction, and a folder */
    Put(Name(L"outside.txt"), "outside");
    Ret = MoveFileW(Name(L"outside.txt"), Name(L"link\\sub\\inside.txt"));
    ok(Ret, "error %lu\n", GetLastError());
    Check(Name(L"real\\sub\\inside.txt"), "outside");
    Ret = MoveFileW(Name(L"link\\sub"), Name(L"link\\moved"));
    ok(Ret, "error %lu\n", GetLastError());
    Check(Name(L"real\\moved\\inside.txt"), "outside");

    /* A hard link */
    Ret = CreateHardLinkW(Name(L"link\\hard.txt"), Name(L"link\\save.txt"), NULL);
    ok(Ret, "error %lu\n", GetLastError());
    Check(Name(L"real\\hard.txt"), "other");

    /* The junction can be renamed itself, and nothing was left inside of it */
    Ret = MoveFileW(Name(L"link"), Name(L"link2"));
    ok(Ret, "error %lu\n", GetLastError());
    Check(Name(L"real\\save.txt"), "other");
    Check(Name(L"link2\\save.txt"), "other");
    Attributes = GetFileAttributesW(Name(L"link2"));
    ok(Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_REPARSE_POINT),
       "Attributes 0x%lx\n", Attributes);
    Ret = RemoveDirectoryW(Name(L"link2"));
    ok(Ret, "error %lu\n", GetLastError());
    Check(Name(L"real\\save.txt"), "other");

    TestSymbolicLink();

Clean:
    DeleteFileW(Name(L"real\\save.txt"));
    DeleteFileW(Name(L"real\\save.tmp"));
    DeleteFileW(Name(L"real\\save.bak"));
    DeleteFileW(Name(L"real\\hard.txt"));
    DeleteFileW(Name(L"real\\moved\\inside.txt"));
    DeleteFileW(Name(L"outside.txt"));
    RemoveDirectoryW(Name(L"real\\moved"));
    RemoveDirectoryW(Name(L"real\\sub"));
    RemoveDirectoryW(Name(L"real"));
    RemoveDirectoryW(Name(L"link"));
    RemoveDirectoryW(Name(L"link2"));
    RemoveDirectoryW(Base);
}

START_TEST(JunctionRename)
{
    DWORD Drives = GetLogicalDrives(), Flags;
    WCHAR Root[] = L"A:\\";
    UINT Type;

    for (; Root[0] <= L'Z'; Root[0]++)
    {
        if (!(Drives & (1 << (Root[0] - L'A'))))
            continue;
        Type = GetDriveTypeW(Root);
        if ((Type == DRIVE_FIXED || Type == DRIVE_RAMDISK || (Type == DRIVE_REMOVABLE && Root[0] > L'B')) &&
            GetVolumeInformationW(Root, NULL, 0, NULL, NULL, &Flags, NULL, 0) &&
            (Flags & FILE_SUPPORTS_REPARSE_POINTS))
        {
            TestVolume(Root);
        }
    }
}
