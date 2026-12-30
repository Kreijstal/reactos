/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the 8.3 names of renamed files
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

static WCHAR TestDir[MAX_PATH];

/* NTFS frees the old 8.3 name before it makes the new one. FAT may still find it
 * in use, which gives a higher number. */
static BOOL IsNtfs;

static PCWSTR FullPath(PCWSTR Name)
{
    static WCHAR Paths[4][MAX_PATH];
    static ULONG Index;
    PWSTR Path = Paths[Index++ % 4];

    _snwprintf(Path, MAX_PATH, L"%s\\%s", TestDir, Name);
    Path[MAX_PATH - 1] = UNICODE_NULL;
    return Path;
}

static BOOL Create(PCWSTR Name)
{
    HANDLE File = CreateFileW(FullPath(Name), GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);

    if (File == INVALID_HANDLE_VALUE)
        return FALSE;
    CloseHandle(File);
    return TRUE;
}

/* Gets the 8.3 name the directory lists beside Name */
static void GetShort(PCWSTR Name, PWSTR Short)
{
    WIN32_FIND_DATAW Data;
    HANDLE Find;

    Short[0] = UNICODE_NULL;
    Find = FindFirstFileW(FullPath(Name), &Data);
    ok(Find != INVALID_HANDLE_VALUE, "%S not found: %lu\n", Name, GetLastError());
    if (Find == INVALID_HANDLE_VALUE)
        return;
    ok(!wcscmp(Data.cFileName, Name), "Found %S, expected %S\n", Data.cFileName, Name);
    wcscpy(Short, Data.cAlternateFileName);
    FindClose(Find);
}

static void CheckShort_(ULONG Line, PCWSTR Name, PCWSTR Dir, PCWSTR Expected)
{
    WCHAR Short[14], Path[MAX_PATH], Long[MAX_PATH];
    DWORD Length;

    GetShort(Name, Short);
    if (!IsNtfs && Expected[0] && Short[0])
        Expected = Short;
    ok_(__FILE__, Line)(!wcscmp(Short, Expected), "8.3 name of %S is '%S', expected '%S'\n", Name, Short, Expected);
    if (!Expected[0])
        return;

    /* It names the file */
    _snwprintf(Path, MAX_PATH, L"%s%s", Dir, Expected);
    ok_(__FILE__, Line)(GetFileAttributesW(FullPath(Path)) != INVALID_FILE_ATTRIBUTES,
                        "%S can't be opened: %lu\n", Path, GetLastError());
    Length = GetLongPathNameW(FullPath(Path), Long, MAX_PATH);
    ok_(__FILE__, Line)(Length != 0 && Length < MAX_PATH && Length >= wcslen(Name) &&
                        !wcscmp(Long + Length - wcslen(Name), Name),
                        "The long name of %S is %S (%lu)\n", Path, Length ? Long : L"", Length);
}
#define CheckShort(Name, Dir, Expected) CheckShort_(__LINE__, Name, Dir, Expected)

static void CheckLinks(PCWSTR Name, DWORD Expected)
{
    BY_HANDLE_FILE_INFORMATION Info;
    HANDLE File = CreateFileW(FullPath(Name), GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);

    ok(File != INVALID_HANDLE_VALUE, "%S: %lu\n", Name, GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;
    ok(GetFileInformationByHandle(File, &Info), "%S: %lu\n", Name, GetLastError());
    ok(Info.nNumberOfLinks == Expected, "%S has %lu links, expected %lu\n", Name, Info.nNumberOfLinks, Expected);
    CloseHandle(File);
}

#define Rename(From, To, Flags) \
    ok(MoveFileExW(FullPath(From), FullPath(To), Flags), "%S to %S: %lu\n", From, To, GetLastError())

START_TEST(RenameShortName)
{
    WCHAR Temp[MAX_PATH], Short[14], Name[32], Path[MAX_PATH], FileSystem[16];
    ULONG i;

    GetTempPathW(_countof(Temp), Temp);
    _snwprintf(TestDir, MAX_PATH, L"%srn83_%lu", Temp, GetCurrentProcessId());
    ok(CreateDirectoryW(TestDir, NULL), "%S: %lu\n", TestDir, GetLastError());

    Path[0] = Temp[0];
    wcscpy(Path + 1, L":\\");
    IsNtfs = GetVolumeInformationW(Path, NULL, 0, NULL, NULL, NULL, FileSystem, _countof(FileSystem)) &&
             !wcscmp(FileSystem, L"NTFS");

    ok(Create(L"first long name.txt"), "%lu\n", GetLastError());
    GetShort(L"first long name.txt", Short);
    if (!Short[0])
    {
        skip("The volume has no 8.3 names\n");
        DeleteFileW(FullPath(L"first long name.txt"));
        RemoveDirectoryW(TestDir);
        return;
    }
    CheckShort(L"first long name.txt", L"", L"FIRSTL~1.TXT");

    /* Long to long */
    Rename(L"first long name.txt", L"other long name.txt", 0);
    CheckShort(L"other long name.txt", L"", L"OTHERL~1.TXT");
    CheckLinks(L"other long name.txt", 1);
    ok(GetFileAttributesW(FullPath(L"FIRSTL~1.TXT")) == INVALID_FILE_ATTRIBUTES, "The old 8.3 name is left\n");

    /* The case only */
    Rename(L"other long name.txt", L"Other LONG name.txt", 0);
    CheckShort(L"Other LONG name.txt", L"", L"OTHERL~1.TXT");

    /* To an 8.3 name, which has no other one, and back */
    Rename(L"Other LONG name.txt", L"PLAIN.TXT", 0);
    CheckShort(L"PLAIN.TXT", L"", L"");
    ok(GetFileAttributesW(FullPath(L"OTHERL~1.TXT")) == INVALID_FILE_ATTRIBUTES, "The old 8.3 name is left\n");
    Rename(L"PLAIN.TXT", L"from a short name.txt", 0);
    CheckShort(L"from a short name.txt", L"", L"FROMAS~1.TXT");

    /* The next free number */
    ok(Create(L"second.long.txt"), "%lu\n", GetLastError());
    Rename(L"second.long.txt", L"from a short other.txt", 0);
    CheckShort(L"from a short other.txt", L"", L"FROMAS~2.TXT");

    /* Over an existing file */
    Rename(L"from a short other.txt", L"from a short name.txt", MOVEFILE_REPLACE_EXISTING);
    GetShort(L"from a short name.txt", Short);
    ok(!wcscmp(Short, L"FROMAS~1.TXT") || !wcscmp(Short, L"FROMAS~2.TXT"), "The 8.3 name is '%S'\n", Short);
    CheckShort(L"from a short name.txt", L"", Short);
    CheckLinks(L"from a short name.txt", 1);

    /* A directory, and a file moved into it */
    ok(CreateDirectoryW(FullPath(L"a long directory"), NULL), "%lu\n", GetLastError());
    Rename(L"a long directory", L"directory renamed", 0);
    CheckShort(L"directory renamed", L"", L"DIRECT~1");
    GetShort(L"directory renamed", Short);
    _snwprintf(Path, MAX_PATH, L"%s\\moved long name.txt", Short);
    Rename(L"from a short name.txt", Path, 0);
    _snwprintf(Temp, MAX_PATH, L"%s", TestDir);
    wcscat(TestDir, L"\\directory renamed");
    CheckShort(L"moved long name.txt", L"", L"MOVEDL~1.TXT");
    CheckLinks(L"moved long name.txt", 1);

    /* Often: every name has to leave the directory and the record again */
    for (i = 0; i < 300; i++)
    {
        WCHAR Next[32];

        _snwprintf(Name, 32, i ? L"renamed file %lu.txt" : L"moved long name.txt", i);
        _snwprintf(Next, 32, L"renamed file %lu.txt", i + 1);
        if (!MoveFileW(FullPath(Name), FullPath(Next)))
            break;
    }
    ok(i == 300, "Rename %lu failed with %lu\n", i, GetLastError());
    CheckShort(L"renamed file 300.txt", L"", L"RENAME~1.TXT");
    CheckLinks(L"renamed file 300.txt", 1);

    /* The directory is empty in the end */
    GetShort(L"renamed file 300.txt", Short);
    ok(DeleteFileW(FullPath(Short)), "%lu\n", GetLastError());
    ok(RemoveDirectoryW(TestDir), "%S: %lu\n", TestDir, GetLastError());
    wcscpy(TestDir, Temp);
    ok(RemoveDirectoryW(TestDir), "%S: %lu\n", TestDir, GetLastError());
}
