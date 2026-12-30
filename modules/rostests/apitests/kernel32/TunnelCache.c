/*
 * PROJECT:         ReactOS api tests
 * LICENSE:         GPLv2+ - See COPYING in the top level directory
 * PURPOSE:         Tests for Tunnel Cache
 * PROGRAMMER:      Pierre Schweitzer <pierre.schweitzer@reactos.org>
 */

#include "precomp.h"

static
void
Test_VeryLongTests(void)
{
    UCHAR i = 0;
    HANDLE hFile;
    CHAR TestDir[] = "XTestDirTunnelCache";
    CHAR OldDir[MAX_PATH];
    FILETIME FileTime, File1Time;

    win_skip("Too long, see: ROSTESTS-177\n");
    return;

    /* Create a blank test directory */
    if (GetCurrentDirectory(MAX_PATH, OldDir) == 0)
    {
        win_skip("No test directory available\n");
        return;
    }

    /* Create a blank test directory */
    for (; i < 10; ++i)
    {
        TestDir[0] = '0' + i;
        if (CreateDirectory(TestDir, NULL))
        {
            if (SetCurrentDirectory(TestDir) == 0)
            {
                RemoveDirectory(TestDir);
                win_skip("No test directory available\n");
                return;
            }

            break;
        }
    }

    if (i == 10)
    {
        win_skip("No test directory available\n");
        return;
    }

    hFile = CreateFile("file1",
                       GENERIC_READ | GENERIC_WRITE,
                       0, NULL,
                       CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL,
                       NULL);
    ok(hFile != INVALID_HANDLE_VALUE, "CreateFile() failed\n");
    ok(GetFileTime(hFile, &FileTime, NULL, NULL) != FALSE, "GetFileTime() failed\n");
    CloseHandle(hFile);

    /* Wait a least 10ms (resolution of FAT) */
    /* XXX: Increased to 1s for ReactOS... */
    Sleep(1000);

    hFile = CreateFile("file2",
                       GENERIC_READ | GENERIC_WRITE,
                       0, NULL,
                       CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL,
                       NULL);
    ok(hFile != INVALID_HANDLE_VALUE, "CreateFile() failed\n");
    CloseHandle(hFile);

    ok(MoveFile("file1", "file") != FALSE, "MoveFile() failed\n");
    /* Sleep over cache expiry */
    /* FIXME: Query correct value from registry if it exists:
     * \HKLM\System\CurrentControlSet\Control\FileSystem\MaximumTunnelEntryAgeInSeconds */
    Sleep(16000);
    ok(MoveFile("file2", "file1") != FALSE, "MoveFile() failed\n");

    hFile = CreateFile("file1",
                       GENERIC_READ,
                       0, NULL,
                       OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL,
                       NULL);
    ok(hFile != INVALID_HANDLE_VALUE, "CreateFile() failed\n");
    ok(GetFileTime(hFile, &File1Time, NULL, NULL) != FALSE, "GetFileTime() failed\n");
    CloseHandle(hFile);

    ok(RtlCompareMemory(&FileTime, &File1Time, sizeof(FILETIME)) != sizeof(FILETIME), "Tunnel cache still in action?\n");

    DeleteFile("file2");
    DeleteFile("file1");
    DeleteFile("file");

    SetCurrentDirectory(OldDir);
    RemoveDirectory(TestDir);
}

static
void
Test_LongTests(void)
{
    UCHAR i = 0;
    HANDLE hFile;
    CHAR TestDir[] = "XTestDirTunnelCache";
    CHAR OldDir[MAX_PATH];
    FILETIME FileTime, File1Time;

    /* Create a blank test directory */
    if (GetCurrentDirectory(MAX_PATH, OldDir) == 0)
    {
        win_skip("No test directory available\n");
        return;
    }

    /* Create a blank test directory */
    for (; i < 10; ++i)
    {
        TestDir[0] = '0' + i;
        if (CreateDirectory(TestDir, NULL))
        {
            if (SetCurrentDirectory(TestDir) == 0)
            {
                RemoveDirectory(TestDir);
                win_skip("No test directory available\n");
                return;
            }

            break;
        }
    }

    if (i == 10)
    {
        win_skip("No test directory available\n");
        return;
    }

    hFile = CreateFile("file1",
                       GENERIC_READ | GENERIC_WRITE,
                       0, NULL,
                       CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL,
                       NULL);
    ok(hFile != INVALID_HANDLE_VALUE, "CreateFile() failed\n");
    ok(GetFileTime(hFile, &FileTime, NULL, NULL) != FALSE, "GetFileTime() failed\n");
    CloseHandle(hFile);

    /* Wait a least 10ms (resolution of FAT) */
    /* XXX: Increased to 1s for ReactOS... */
    Sleep(1000);

    hFile = CreateFile("file2",
                       GENERIC_READ | GENERIC_WRITE,
                       0, NULL,
                       CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL,
                       NULL);
    ok(hFile != INVALID_HANDLE_VALUE, "CreateFile() failed\n");
    CloseHandle(hFile);

    ok(MoveFile("file1", "file") != FALSE, "MoveFile() failed\n");
    ok(MoveFile("file2", "file1") != FALSE, "MoveFile() failed\n");

    hFile = CreateFile("file1",
                       GENERIC_READ,
                       0, NULL,
                       OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL,
                       NULL);
    ok(hFile != INVALID_HANDLE_VALUE, "CreateFile() failed\n");
    ok(GetFileTime(hFile, &File1Time, NULL, NULL) != FALSE, "GetFileTime() failed\n");
    CloseHandle(hFile);

    ok(RtlCompareMemory(&FileTime, &File1Time, sizeof(FILETIME)) == sizeof(FILETIME), "Tunnel cache failed\n");

    DeleteFile("file2");
    DeleteFile("file1");
    DeleteFile("file");

    SetCurrentDirectory(OldDir);
    RemoveDirectory(TestDir);
}

static
void
Test_ShortTests(void)
{
    UCHAR i = 0;
    CHAR ShortName[14];
    HANDLE hFile, hFind;
    WIN32_FIND_DATA FileInfo;
    CHAR TestDir[] = "XTestDirTunnelCache";
    CHAR OldDir[MAX_PATH];

    /* Create a blank test directory */
    if (GetCurrentDirectory(MAX_PATH, OldDir) == 0)
    {
        win_skip("No test directory available\n");
        return;
    }

    /* Create a blank test directory */
    for (; i < 10; ++i)
    {
        TestDir[0] = '0' + i;
        if (CreateDirectory(TestDir, NULL))
        {
            if (SetCurrentDirectory(TestDir) == 0)
            {
                RemoveDirectory(TestDir);
                win_skip("No test directory available\n");
                return;
            }

            break;
        }
    }

    if (i == 10)
    {
        win_skip("No test directory available\n");
        return;
    }

    hFile = CreateFile("verylongfilename",
                       GENERIC_READ | GENERIC_WRITE,
                       0, NULL,
                       CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL,
                       NULL);
    ok(hFile != INVALID_HANDLE_VALUE, "CreateFile() failed\n");
    CloseHandle(hFile);

    hFind = FindFirstFile("verylongfilename", &FileInfo);
    ok(hFind != INVALID_HANDLE_VALUE, "FindFirstFile() failed\n");
    FindClose(hFind);
    RtlCopyMemory(ShortName, FileInfo.cAlternateFileName, sizeof(ShortName));

    ok(MoveFile("verylongfilename", "verylongfilename2") != FALSE, "MoveFile() failed\n");
    hFind = FindFirstFile("verylongfilename2", &FileInfo);
    ok(hFind != INVALID_HANDLE_VALUE, "FindFirstFile() failed\n");
    FindClose(hFind);
    ok(strcmp(FileInfo.cAlternateFileName, ShortName) == 0, "strcmp() failed\n");

    hFile = CreateFile("randomfilename",
                       GENERIC_READ | GENERIC_WRITE,
                       0, NULL,
                       CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL,
                       NULL);
    ok(hFile != INVALID_HANDLE_VALUE, "CreateFile() failed\n");
    CloseHandle(hFile);

    ok(MoveFileEx("randomfilename", "verylongfilename2", MOVEFILE_REPLACE_EXISTING) != FALSE, "MoveFile() failed\n");
    hFind = FindFirstFile("verylongfilename2", &FileInfo);
    ok(hFind != INVALID_HANDLE_VALUE, "FindFirstFile() failed\n");
    FindClose(hFind);
    ok(strcmp(FileInfo.cAlternateFileName, ShortName) == 0, "strcmp() failed\n");

    DeleteFile("randomfilename");
    DeleteFile("verylongfilename");
    DeleteFile("verylongfilename2");

    SetCurrentDirectory(OldDir);
    RemoveDirectory(TestDir);
}

/* 2001-01-01, so that a new file can't have it by chance */
static const FILETIME OldTime = { 0x30DC4000, 0x01C07385 };

static
void
CreateOldFile(const char *Name, BOOL SetTime)
{
    HANDLE hFile = CreateFileA(Name, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);

    ok(hFile != INVALID_HANDLE_VALUE, "%s: CreateFile() failed with %lu\n", Name, GetLastError());
    if (SetTime)
        ok(SetFileTime(hFile, &OldTime, NULL, NULL), "%s: SetFileTime() failed with %lu\n", Name, GetLastError());
    CloseHandle(hFile);
}

static
void
CheckFile(int Line, const char *Name, const char *LongName, const char *ShortName, BOOL IsOld)
{
    WIN32_FIND_DATAA Data;
    FILETIME Time;
    HANDLE hFind, hFile;

    hFind = FindFirstFileA(Name, &Data);
    ok_(__FILE__, Line)(hFind != INVALID_HANDLE_VALUE, "%s: not found\n", Name);
    if (hFind == INVALID_HANDLE_VALUE)
        return;
    FindClose(hFind);
    ok_(__FILE__, Line)(!strcmp(Data.cFileName, LongName), "%s: long name %s\n", Name, Data.cFileName);
    ok_(__FILE__, Line)(!strcmp(Data.cAlternateFileName, ShortName),
                        "%s: short name %s, expected %s\n", Name, Data.cAlternateFileName, ShortName);
    ok_(__FILE__, Line)((CompareFileTime(&Data.ftCreationTime, &OldTime) == 0) == IsOld,
                        "%s: creation time in the directory %08lx%08lx\n", Name,
                        Data.ftCreationTime.dwHighDateTime, Data.ftCreationTime.dwLowDateTime);

    hFile = CreateFileA(Name, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    ok_(__FILE__, Line)(hFile != INVALID_HANDLE_VALUE, "%s: can't be opened: %lu\n", Name, GetLastError());
    if (hFile == INVALID_HANDLE_VALUE)
        return;
    ok_(__FILE__, Line)(GetFileTime(hFile, &Time, NULL, NULL), "%s: GetFileTime() failed\n", Name);
    ok_(__FILE__, Line)((CompareFileTime(&Time, &OldTime) == 0) == IsOld, "%s: creation time %08lx%08lx\n",
                        Name, Time.dwHighDateTime, Time.dwLowDateTime);
    CloseHandle(hFile);
}

static
void
Test_Ntfs(void)
{
    CHAR OldDir[MAX_PATH], Root[4], FileSystem[16], ShortName[14];
    CHAR TestDir[] = "NtfsTunnelCache";
    WIN32_FIND_DATAA Data;
    HANDLE hFind;

    GetCurrentDirectoryA(sizeof(OldDir), OldDir);
    lstrcpynA(Root, OldDir, sizeof(Root));
    if (!GetVolumeInformationA(Root, NULL, 0, NULL, NULL, NULL, FileSystem, sizeof(FileSystem)) ||
        strcmp(FileSystem, "NTFS"))
    {
        skip("Not on NTFS\n");
        return;
    }
    if (!CreateDirectoryA(TestDir, NULL) || !SetCurrentDirectoryA(TestDir))
    {
        skip("No test directory available\n");
        return;
    }

    /* Another file has the ~1, so that a name generated afresh would differ */
    CreateOldFile("tunneled first.txt", FALSE);
    CreateOldFile("tunneled second.txt", TRUE);
    hFind = FindFirstFileA("tunneled second.txt", &Data);
    ok(hFind != INVALID_HANDLE_VALUE, "FindFirstFile() failed\n");
    FindClose(hFind);
    if (!Data.cAlternateFileName[0])
    {
        skip("No 8.3 names on this volume\n");
        DeleteFileA("tunneled first.txt");
        DeleteFileA("tunneled second.txt");
        goto Quit;
    }
    lstrcpynA(ShortName, Data.cAlternateFileName, sizeof(ShortName));
    ok(DeleteFileA("tunneled first.txt"), "DeleteFile() failed\n");

    /* Deleted and created again */
    ok(DeleteFileA("tunneled second.txt"), "DeleteFile() failed\n");
    CreateOldFile("tunneled second.txt", FALSE);
    CheckFile(__LINE__, "tunneled second.txt", "tunneled second.txt", ShortName, TRUE);

    /* The way programs save: the old file steps aside for the new one */
    CreateOldFile("new.tmp", FALSE);
    ok(MoveFileA("tunneled second.txt", "backup"), "MoveFile() failed\n");
    ok(MoveFileA("new.tmp", "tunneled second.txt"), "MoveFile() failed\n");
    CheckFile(__LINE__, "tunneled second.txt", "tunneled second.txt", ShortName, TRUE);
    CheckFile(__LINE__, "backup", "backup", "", TRUE);
    ok(DeleteFileA("backup"), "DeleteFile() failed\n");

    /* When another file has taken the 8.3 name, a new one is made */
    ok(DeleteFileA("tunneled second.txt"), "DeleteFile() failed\n");
    CreateOldFile(ShortName, FALSE);
    CreateOldFile("tunneled second.txt", FALSE);
    hFind = FindFirstFileA("tunneled second.txt", &Data);
    ok(hFind != INVALID_HANDLE_VALUE, "FindFirstFile() failed\n");
    FindClose(hFind);
    ok(Data.cAlternateFileName[0] && strcmp(Data.cAlternateFileName, ShortName),
       "Short name '%s'\n", Data.cAlternateFileName);
    ok(!CompareFileTime(&Data.ftCreationTime, &OldTime), "Creation time not tunneled\n");
    ok(DeleteFileA(ShortName), "DeleteFile() failed\n");
    lstrcpynA(ShortName, Data.cAlternateFileName, sizeof(ShortName));

    /* A program that only knows the 8.3 name gets the long one back */
    ok(DeleteFileA(ShortName), "DeleteFile() failed\n");
    CreateOldFile(ShortName, FALSE);
    CheckFile(__LINE__, ShortName, "tunneled second.txt", ShortName, TRUE);

    /* Only the name that was used finds it, and only in the same directory */
    ok(DeleteFileA("tunneled second.txt"), "DeleteFile() failed\n");
    ok(CreateDirectoryA("sub", NULL), "CreateDirectory() failed\n");
    CreateOldFile("sub\\tunneled second.txt", FALSE);
    hFind = FindFirstFileA("sub\\tunneled second.txt", &Data);
    ok(hFind != INVALID_HANDLE_VALUE, "FindFirstFile() failed\n");
    FindClose(hFind);
    ok(CompareFileTime(&Data.ftCreationTime, &OldTime) != 0, "Tunneled into another directory\n");
    ok(DeleteFileA("sub\\tunneled second.txt"), "DeleteFile() failed\n");
    ok(RemoveDirectoryA("sub"), "RemoveDirectory() failed\n");

Quit:
    SetCurrentDirectoryA(OldDir);
    ok(RemoveDirectoryA(TestDir), "RemoveDirectory() failed with %lu\n", GetLastError());
}

START_TEST(TunnelCache)
{
    Test_Ntfs();
    Test_ShortTests();
    Test_LongTests();
    Test_VeryLongTests();
}
