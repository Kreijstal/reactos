/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that the hard links of a file are one file
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <ndk/iofuncs.h>

static PCWSTR Fs;

static VOID WriteData(HANDLE File, DWORD Offset, BYTE Fill, DWORD Size)
{
    static BYTE Data[20000];
    DWORD Done = 0;
    BOOL Ret;

    FillMemory(Data, Size, Fill);
    SetFilePointer(File, Offset, NULL, FILE_BEGIN);
    Ret = WriteFile(File, Data, Size, &Done, NULL);
    ok(Ret && Done == Size, "%S: %lu bytes, error %lu\n", Fs, Done, GetLastError());
}

static VOID CheckData(HANDLE File, DWORD Offset, BYTE Fill, DWORD Size, DWORD FileSize, int Line)
{
    static BYTE Data[20000];
    DWORD Done = 0, i;
    BOOL Ret;

    ok(GetFileSize(File, NULL) == FileSize, "%S, line %d: size %lu, expected %lu\n", Fs, Line, GetFileSize(File, NULL), FileSize);
    SetFilePointer(File, Offset, NULL, FILE_BEGIN);
    Ret = ReadFile(File, Data, Size, &Done, NULL);
    for (i = 0; i < Done && Data[i] == Fill; i++);
    ok(Ret && Done == Size && i == Size, "%S, line %d: %lu of %lu bytes right, error %lu\n", Fs, Line, i, Done, GetLastError());
}

static DWORD LinkCount(HANDLE File)
{
    BY_HANDLE_FILE_INFORMATION Info;
    return GetFileInformationByHandle(File, &Info) ? Info.nNumberOfLinks : ~0u;
}

/* Whether the name that a handle was opened by ends with Name */
static BOOL HasName(HANDLE File, PCWSTR Name)
{
    struct { FILE_NAME_INFORMATION Info; WCHAR Rest[MAX_PATH]; } Buffer;
    IO_STATUS_BLOCK IoStatus;
    ULONG Length = (ULONG)wcslen(Name);
    NTSTATUS Status;

    Status = NtQueryInformationFile(File, &IoStatus, &Buffer, sizeof(Buffer), FileNameInformation);
    return NT_SUCCESS(Status) && Buffer.Info.FileNameLength / sizeof(WCHAR) > Length &&
           !_wcsnicmp(Buffer.Info.FileName + Buffer.Info.FileNameLength / sizeof(WCHAR) - Length, Name, Length);
}

static HANDLE OpenLink(PCWSTR Path)
{
    HANDLE File = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "%S: %S: error %lu\n", Fs, Path, GetLastError());
    return File;
}

static volatile LONG Stop;

static DWORD WINAPI OpenAndClose(PVOID Path)
{
    while (!Stop)
        CloseHandle(OpenLink(Path));
    return 0;
}

/* Closing the last handle of one name doesn't touch what is written by another one */
static VOID WriteDuringCloses(PWSTR PathA, PCWSTR PathB)
{
    static BYTE Data[100], Read[sizeof(Data)];
    HANDLE File, Threads[2];
    DWORD i, k, Done, Start, Count, Lap = 0, Wrong = 0;

    File = OpenLink(PathB);
    Stop = 0;
    for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
        Threads[i] = CreateThread(NULL, 0, OpenAndClose, PathA, 0, NULL);

    for (Count = 0, Start = GetTickCount(); GetTickCount() - Start < 3000; Count++)
    {
        /* In a part of the file: it stays small */
        k = Count % 5000;
        if (k == 0)
            Lap++;
        FillMemory(Data, sizeof(Data), (BYTE)(k * 7 + Lap));
        SetFilePointer(File, k * sizeof(Data), NULL, FILE_BEGIN);
        if (!WriteFile(File, Data, sizeof(Data), &Done, NULL) || Done != sizeof(Data))
            break;

        /* Look at what was written some time ago */
        if (k >= 50)
            k -= 50;
        FillMemory(Data, sizeof(Data), (BYTE)(k * 7 + Lap));
        SetFilePointer(File, k * sizeof(Data), NULL, FILE_BEGIN);
        if (!ReadFile(File, Read, sizeof(Read), &Done, NULL) || Done != sizeof(Read) || memcmp(Data, Read, sizeof(Read)))
            Wrong++;
    }

    Stop = 1;
    WaitForMultipleObjects(RTL_NUMBER_OF(Threads), Threads, TRUE, INFINITE);
    for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
        CloseHandle(Threads[i]);
    ok(Count > 100, "%S: only %lu writes, error %lu\n", Fs, Count, GetLastError());
    ok(Wrong == 0, "%S: %lu of %lu pieces lost\n", Fs, Wrong, Count);
    CloseHandle(File);
}

START_TEST(HardLinkData)
{
    WCHAR Root[] = L"?:\\", FileSystem[32], A[MAX_PATH], B[MAX_PATH], C[MAX_PATH];
    HANDLE FileA, FileB, FileC, File;
    WCHAR Letter;
    BOOL Ret;

    for (Letter = L'C'; Letter <= L'Z'; Letter++)
    {
        Root[0] = Letter;
        if (GetDriveTypeW(Root) == DRIVE_CDROM ||
            !GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FileSystem, RTL_NUMBER_OF(FileSystem)))
        {
            continue;
        }
        Fs = FileSystem;
        _swprintf(A, L"%slinka.tmp", Root);
        _swprintf(B, L"%slinkb.tmp", Root);
        _swprintf(C, L"%slinkc.tmp", Root);
        FileA = CreateFileW(A, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, CREATE_ALWAYS, 0, NULL);
        if (FileA == INVALID_HANDLE_VALUE)
        {
            skip("%S: error %lu\n", A, GetLastError());
            continue;
        }
        WriteData(FileA, 0, 'a', 3000);
        if (!CreateHardLinkW(B, A, NULL))
        {
            skip("%S has no hard links: error %lu\n", FileSystem, GetLastError());
            CloseHandle(FileA);
            DeleteFileW(A);
            continue;
        }
        trace("Testing %S on %S\n", FileSystem, Root);

        /* Both names open at the same time */
        FileB = OpenLink(B);
        ok(LinkCount(FileA) == 2, "%S: %lu links\n", Fs, LinkCount(FileA));
        ok(LinkCount(FileB) == 2, "%S: %lu links\n", Fs, LinkCount(FileB));
        CheckData(FileB, 0, 'a', 3000, 3000, __LINE__);
        WriteData(FileB, 3000, 'b', 20000);
        CheckData(FileA, 3000, 'b', 20000, 23000, __LINE__);
        WriteData(FileA, 23000, 'c', 20000);
        CheckData(FileB, 23000, 'c', 20000, 43000, __LINE__);
        CheckData(FileB, 3000, 'b', 20000, 43000, __LINE__);
        WriteData(FileA, 0, 'd', 3000);
        CheckData(FileB, 0, 'd', 3000, 43000, __LINE__);
        CloseHandle(FileA);
        CloseHandle(FileB);

        /* One after the other */
        FileB = OpenLink(B);
        WriteData(FileB, 43000, 'e', 1000);
        CloseHandle(FileB);
        FileA = OpenLink(A);
        CheckData(FileA, 43000, 'e', 1000, 44000, __LINE__);
        CheckData(FileA, 23000, 'c', 20000, 44000, __LINE__);
        CheckData(FileA, 3000, 'b', 20000, 44000, __LINE__);
        CloseHandle(FileA);

        /* The attributes belong to the file as well */
        Ret = SetFileAttributesW(A, FILE_ATTRIBUTE_READONLY);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
        ok(GetFileAttributesW(B) & FILE_ATTRIBUTE_READONLY, "%S: attributes 0x%lx\n", Fs, GetFileAttributesW(B));
        SetFileAttributesW(B, FILE_ATTRIBUTE_NORMAL);
        SetFileAttributesW(A, FILE_ATTRIBUTE_NORMAL);

        /* The file is there as long as it has a name */
        Ret = CreateHardLinkW(C, B, NULL);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
        FileA = OpenLink(A);
        ok(LinkCount(FileA) == 3, "%S: %lu links\n", Fs, LinkCount(FileA));
        CloseHandle(FileA);
        Ret = DeleteFileW(A);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
        FileB = OpenLink(B);
        ok(LinkCount(FileB) == 2, "%S: %lu links\n", Fs, LinkCount(FileB));
        CheckData(FileB, 23000, 'c', 20000, 44000, __LINE__);
        CloseHandle(FileB);
        Ret = DeleteFileW(C);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
        FileB = OpenLink(B);
        ok(LinkCount(FileB) == 1, "%S: %lu links\n", Fs, LinkCount(FileB));
        CheckData(FileB, 3000, 'b', 20000, 44000, __LINE__);

        /* One name goes, while the file is open by the others */
        Ret = CreateHardLinkW(A, B, NULL) && CreateHardLinkW(C, B, NULL);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
        FileA = OpenLink(A);
        ok(HasName(FileA, L"linka.tmp"), "%S: wrong name\n", Fs);
        ok(HasName(FileB, L"linkb.tmp"), "%S: wrong name\n", Fs);
        Ret = DeleteFileW(B);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
        File = CreateFileW(B, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        ok(File == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED, "%S: error %lu\n", Fs, GetLastError());
        if (File != INVALID_HANDLE_VALUE)
            CloseHandle(File);
        FileC = OpenLink(C);
        ok(HasName(FileC, L"linkc.tmp"), "%S: wrong name\n", Fs);
        WriteData(FileB, 44000, 'f', 1000);
        CloseHandle(FileB);
        ok(GetFileAttributesW(B) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND,
           "%S: error %lu\n", Fs, GetLastError());
        ok(LinkCount(FileA) == 2, "%S: %lu links\n", Fs, LinkCount(FileA));
        CheckData(FileA, 44000, 'f', 1000, 45000, __LINE__);
        CheckData(FileC, 3000, 'b', 20000, 45000, __LINE__);
        WriteData(FileC, 45000, 'g', 20000);
        CheckData(FileA, 45000, 'g', 20000, 65000, __LINE__);

        /* The free name can be used for something else */
        File = CreateFileW(B, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, NULL);
        ok(File != INVALID_HANDLE_VALUE, "%S: error %lu\n", Fs, GetLastError());
        WriteData(File, 0, 'h', 500);
        CheckData(FileA, 0, 'd', 3000, 65000, __LINE__);
        CloseHandle(File);

        /* Another name is renamed and replaces the last other one */
        CloseHandle(FileC);
        Ret = MoveFileW(C, B);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
        FileB = OpenLink(B);
        ok(HasName(FileB, L"linkb.tmp"), "%S: wrong name\n", Fs);
        CheckData(FileB, 45000, 'g', 20000, 65000, __LINE__);
        CloseHandle(FileB);
        CloseHandle(FileA);
        Ret = MoveFileExW(B, A, MOVEFILE_REPLACE_EXISTING);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
        FileA = OpenLink(A);
        ok(LinkCount(FileA) == 1, "%S: %lu links\n", Fs, LinkCount(FileA));
        CheckData(FileA, 45000, 'g', 20000, 65000, __LINE__);
        CloseHandle(FileA);

        Ret = CreateHardLinkW(C, A, NULL);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
        WriteDuringCloses(C, A);
        Ret = DeleteFileW(C);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());

        /* The last name goes, and the file with it */
        Ret = DeleteFileW(A);
        ok(Ret, "%S: error %lu\n", Fs, GetLastError());
        ok(GetFileAttributesW(A) == INVALID_FILE_ATTRIBUTES, "%S: still there\n", Fs);
    }
}
