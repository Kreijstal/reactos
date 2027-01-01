/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for FSCTL_GET_RETRIEVAL_POINTERS on every file system
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <winioctl.h>

#define CHUNK 65536

static BOOL Query(HANDLE File, LONGLONG Vcn, PVOID Out, DWORD OutSize, PDWORD Got)
{
    STARTING_VCN_INPUT_BUFFER In;

    In.StartingVcn.QuadPart = Vcn;
    *Got = 0;
    SetLastError(0xdeadbeef);
    return DeviceIoControl(File, FSCTL_GET_RETRIEVAL_POINTERS, &In, sizeof(In), Out, OutSize, Got, NULL);
}

/* Asks for the whole list with room for Entries extents at a time. Returns the clusters covered, -1 on errors. */
static LONGLONG Walk(HANDLE File, PCSTR Name, ULONG Entries, LONGLONG *Holes, LONGLONG *Sum)
{
    UCHAR Space[sizeof(RETRIEVAL_POINTERS_BUFFER) + 64 * 16 + 16];
    PRETRIEVAL_POINTERS_BUFFER Out = (PVOID)Space;
    DWORD Size = FIELD_OFFSET(RETRIEVAL_POINTERS_BUFFER, Extents) + Entries * sizeof(Out->Extents[0]);
    LONGLONG Vcn = 0;
    DWORD Got, Error, i;
    ULONG Calls;
    BOOL Ret;

    *Holes = *Sum = 0;
    for (Calls = 0; Calls < 20000; Calls++)
    {
        memset(Space, 0xAB, sizeof(Space));
        Ret = Query(File, Vcn, Out, Size, &Got);
        Error = GetLastError();
        if (!Ret && Error != ERROR_MORE_DATA)
        {
            ok(0, "%s, %lu at a time: error %lu at cluster %I64d\n", Name, Entries, Error, Vcn);
            return -1;
        }
        for (i = Size; i < sizeof(Space) && Space[i] == 0xAB; i++);
        ok(i == sizeof(Space), "%s: byte %lu behind the buffer was changed\n", Name, i - Size);
        if (Out->ExtentCount == 0 || Out->ExtentCount > Entries)
        {
            ok(0, "%s, %lu at a time: %lu extents at cluster %I64d\n", Name, Entries, Out->ExtentCount, Vcn);
            return -1;
        }
        if (!Ret)
            ok(Out->ExtentCount == Entries, "%s: only %lu of %lu extents filled\n", Name, Out->ExtentCount, Entries);
        ok(Got == FIELD_OFFSET(RETRIEVAL_POINTERS_BUFFER, Extents) + Out->ExtentCount * sizeof(Out->Extents[0]),
           "%s: %lu bytes for %lu extents\n", Name, Got, Out->ExtentCount);
        if (Out->StartingVcn.QuadPart != Vcn)
        {
            ok(0, "%s, %lu at a time: starts at %I64d instead of %I64d\n", Name, Entries, Out->StartingVcn.QuadPart, Vcn);
            return -1;
        }
        for (i = 0; i < Out->ExtentCount; i++)
        {
            LONGLONG Next = Out->Extents[i].NextVcn.QuadPart;
            LONGLONG Lcn = Out->Extents[i].Lcn.QuadPart;

            if (Next <= Vcn)
            {
                ok(0, "%s: extent %lu ends at %I64d, before %I64d\n", Name, i, Next, Vcn);
                return -1;
            }
            if (Lcn == -1)
                *Holes += Next - Vcn;
            else
                for (; Vcn < Next; Vcn++, Lcn++)
                    *Sum += Lcn * (Vcn + 1);
            Vcn = Next;
        }
        if (Ret)
            return Vcn;
    }
    ok(0, "%s: no end after %lu calls\n", Name, Calls);
    return -1;
}

static void CheckFile(HANDLE File, PCSTR Name, ULONG Cluster)
{
    static const ULONG Steps[] = { 64, 1, 2, 3 };
    LONGLONG Holes, Sum, First = 0, FirstSum = 0, FirstHoles = 0, Covered, Size;
    LARGE_INTEGER FileSize;
    ULONG i;

    GetFileSizeEx(File, &FileSize);
    Size = (FileSize.QuadPart + Cluster - 1) / Cluster;
    for (i = 0; i < _countof(Steps); i++)
    {
        Covered = Walk(File, Name, Steps[i], &Holes, &Sum);
        if (i == 0)
        {
            First = Covered;
            FirstSum = Sum;
            FirstHoles = Holes;
            trace("%s: %I64d clusters, %I64d in holes\n", Name, Covered, Holes);
            /* The allocation can be larger than the file */
            ok(Covered >= Size, "%s: %I64d of %I64d clusters\n", Name, Covered, Size);
            continue;
        }
        ok(Covered == First && Sum == FirstSum && Holes == FirstHoles,
           "%s, %lu at a time: %I64d clusters, %I64d in holes, instead of %I64d and %I64d%s\n", Name, Steps[i],
           Covered, Holes, First, FirstHoles, Sum == FirstSum ? "" : ", other places");
    }
}

static void CheckParameters(HANDLE File, PCSTR Name, ULONG Cluster)
{
    static const LONGLONG Starts[] = { -1, -2, -1000000, 0x8000000000000000LL, 0xFFF0000000000000LL,
                                       0x7FFFFFFFFFFFFFFFLL, 0x10000000000000LL, 0x100000000LL };
    RETRIEVAL_POINTERS_BUFFER Out;
    STARTING_VCN_INPUT_BUFFER In;
    DWORD Got, Old, Start;
    PUCHAR Page;
    BOOL Ret;
    ULONG i;

    for (i = 0; i < _countof(Starts); i++)
    {
        Start = GetTickCount();
        Ret = Query(File, Starts[i], &Out, sizeof(Out), &Got);
        ok(!Ret && (GetLastError() == ERROR_HANDLE_EOF || GetLastError() == ERROR_INVALID_PARAMETER),
           "%s: start %I64x returned %d, error %lu\n", Name, Starts[i], Ret, GetLastError());
        ok(GetTickCount() - Start < 3000, "%s: start %I64x took %lu ms\n", Name, Starts[i], GetTickCount() - Start);
    }

    Ret = Query(File, 0, &Out, sizeof(Out) - 1, &Got);
    ok(!Ret && GetLastError() != ERROR_MORE_DATA, "%s: small buffer: %d, error %lu\n", Name, Ret, GetLastError());

    /* Buffers that are not there */
    In.StartingVcn.QuadPart = 0;
    Page = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    VirtualProtect(Page, 4096, PAGE_NOACCESS, &Old);
    Ret = DeviceIoControl(File, FSCTL_GET_RETRIEVAL_POINTERS, Page, sizeof(In), &Out, sizeof(Out), &Got, NULL);
    ok(!Ret, "%s: unreadable input was accepted\n", Name);
    Ret = DeviceIoControl(File, FSCTL_GET_RETRIEVAL_POINTERS, &In, sizeof(In), Page, 4096, &Got, NULL);
    ok(!Ret, "%s: unwritable output was accepted\n", Name);
    VirtualFree(Page, 0, MEM_RELEASE);
}

/* The same through a handle that does not wait */
static void CheckOverlapped(PCSTR Path, LONGLONG Clusters)
{
    UCHAR Space[FIELD_OFFSET(RETRIEVAL_POINTERS_BUFFER, Extents) + 64 * 16];
    PRETRIEVAL_POINTERS_BUFFER Out = (PVOID)Space;
    STARTING_VCN_INPUT_BUFFER In;
    OVERLAPPED Ov = { 0 };
    HANDLE File;
    DWORD Got;
    BOOL Ret;

    File = CreateFileA(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                       FILE_FLAG_OVERLAPPED, NULL);
    ok(File != INVALID_HANDLE_VALUE, "%s: error %lu\n", Path, GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;
    Ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    In.StartingVcn.QuadPart = 0;
    memset(Space, 0, sizeof(Space));
    Ret = DeviceIoControl(File, FSCTL_GET_RETRIEVAL_POINTERS, &In, sizeof(In), Out, sizeof(Space), &Got, &Ov);
    if (!Ret && GetLastError() == ERROR_IO_PENDING)
        Ret = GetOverlappedResult(File, &Ov, &Got, TRUE);
    ok(Ret || GetLastError() == ERROR_MORE_DATA, "%s: overlapped: error %lu\n", Path, GetLastError());
    ok(Out->ExtentCount >= 1, "%s: overlapped: no extents\n", Path);
    if (Ret && Out->ExtentCount >= 1 && Out->ExtentCount <= 64)
        ok(Out->Extents[Out->ExtentCount - 1].NextVcn.QuadPart == Clusters, "%s: overlapped: ends at %I64d of %I64d\n",
           Path, Out->Extents[Out->ExtentCount - 1].NextVcn.QuadPart, Clusters);
    CloseHandle(Ov.hEvent);
    CloseHandle(File);
}

/* Each 64 KB of the file is either zero or has the number of its data block */
static void CheckData(HANDLE File, PCSTR Name, const UCHAR *Expected, ULONG Count)
{
    PUCHAR Data = VirtualAlloc(NULL, Count * CHUNK, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD Done;
    ULONG i, j;

    SetFilePointer(File, 0, NULL, FILE_BEGIN);
    for (i = 0; i < Count; i++)
    {
        memset(Data, 0xAB, CHUNK);
        ok(ReadFile(File, Data, CHUNK, &Done, NULL) && Done == CHUNK, "%s: error %lu\n", Name, GetLastError());
        for (j = 0; j < CHUNK && Data[j] == Expected[i]; j++);
        ok(j == CHUNK, "%s: has 0x%x instead of 0x%x at 0x%lx\n", Name, j < CHUNK ? Data[j] : 0, Expected[i],
           i * CHUNK + j);
    }

    /* All of it at once */
    SetFilePointer(File, 0, NULL, FILE_BEGIN);
    memset(Data, 0xAB, Count * CHUNK);
    ok(ReadFile(File, Data, Count * CHUNK, &Done, NULL) && Done == Count * CHUNK, "%s: error %lu\n", Name,
       GetLastError());
    for (i = 0; i < Count; i++)
    {
        for (j = i * CHUNK; j < (i + 1) * CHUNK && Data[j] == Expected[i]; j++);
        ok(j == (i + 1) * CHUNK, "%s, one read: has 0x%x instead of 0x%x at 0x%lx\n", Name,
           j < (i + 1) * CHUNK ? Data[j] : 0, Expected[i], j);
    }
    VirtualFree(Data, 0, MEM_RELEASE);
}

static void TestVolume(PCSTR Root)
{
    CHAR Path[MAX_PATH], Other[MAX_PATH], FileSystem[32] = "", Name[64];
    DWORD Flags = 0, Spc, Bps, Free, Total, Done, Returned;
    HANDLE File, Second;
    PUCHAR Data;
    ULONG i;
    LONGLONG Holes, Sum, Clusters;
    LARGE_INTEGER Pos;
    UCHAR Expected[30] = { 0 };

    if (!GetVolumeInformationA(Root, NULL, 0, NULL, NULL, &Flags, FileSystem, sizeof(FileSystem)) ||
        (Flags & FILE_READ_ONLY_VOLUME) || !GetDiskFreeSpaceA(Root, &Spc, &Bps, &Free, &Total) ||
        (ULONGLONG)Free * Spc * Bps < 16 * 1024 * 1024)
    {
        return;
    }
    StringCbPrintfA(Path, sizeof(Path), "%srptest.1", Root);
    StringCbPrintfA(Other, sizeof(Other), "%srptest.2", Root);
    File = CreateFileA(Path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS,
                       0, NULL);
    if (File == INVALID_HANDLE_VALUE)
    {
        trace("%s (%s): error %lu\n", Root, FileSystem, GetLastError());
        return;
    }
    Second = CreateFileA(Other, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    Data = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CHUNK);
    trace("%s: %s, %lu bytes per cluster\n", Root, FileSystem, Spc * Bps);

    /* Writing in turns makes files with many extents */
    for (i = 0; i < 24; i++)
    {
        ok(WriteFile(File, Data, CHUNK, &Done, NULL) && Done == CHUNK, "error %lu\n", GetLastError());
        FlushFileBuffers(File);
        WriteFile(Second, Data, CHUNK, &Done, NULL);
        FlushFileBuffers(Second);
    }
    StringCbPrintfA(Name, sizeof(Name), "%s in turns", FileSystem);
    CheckFile(File, Name, Spc * Bps);
    CheckParameters(File, Name, Spc * Bps);
    Clusters = Walk(File, Name, 64, &Holes, &Sum);
    CheckOverlapped(Path, Clusters);

    /* A file with holes, where the file system can do that */
    SetFilePointer(Second, 0, NULL, FILE_BEGIN);
    SetEndOfFile(Second);
    DeviceIoControl(Second, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &Returned, NULL);
    for (i = 1; i < 6; i++)
    {
        Pos.QuadPart = i * 4 * CHUNK;
        SetFilePointerEx(Second, Pos, NULL, FILE_BEGIN);
        Expected[i * 4] = (UCHAR)i;
        memset(Data, i, CHUNK);
        ok(WriteFile(Second, Data, CHUNK, &Done, NULL) && Done == CHUNK, "error %lu\n", GetLastError());
    }
    Pos.QuadPart = 30 * CHUNK;
    SetFilePointerEx(Second, Pos, NULL, FILE_BEGIN);
    SetEndOfFile(Second);
    FlushFileBuffers(Second);
    StringCbPrintfA(Name, sizeof(Name), "%s with holes", FileSystem);
    CheckFile(Second, Name, Spc * Bps);
    CloseHandle(Second);
    Second = CreateFileA(Other, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
    CheckData(Second, Name, Expected, _countof(Expected));

    HeapFree(GetProcessHeap(), 0, Data);
    CloseHandle(File);
    CloseHandle(Second);
    DeleteFileA(Path);
    DeleteFileA(Other);

    /* A file with holes that was made elsewhere: 64 KB of data at 0, 3, 4, 9 and 20 times 64 KB, next to
       each other on the disk */
    StringCbPrintfA(Path, sizeof(Path), "%sholes.bin", Root);
    File = CreateFileA(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                       FILE_FLAG_NO_BUFFERING, NULL);
    if (File != INVALID_HANDLE_VALUE)
    {
        StringCbPrintfA(Name, sizeof(Name), "%s holes.bin", FileSystem);
        CheckFile(File, Name, Spc * Bps);
        memset(Expected, 0, sizeof(Expected));
        Expected[0] = 1;
        Expected[3] = 4;
        Expected[4] = 5;
        Expected[9] = 10;
        Expected[20] = 21;
        CheckData(File, Name, Expected, _countof(Expected));
        CloseHandle(File);
    }
}

START_TEST(RetrievalPointers)
{
    CHAR Root[] = "A:\\";
    DWORD Drives = GetLogicalDrives();
    UINT Type;

    for (Root[0] = 'C'; Root[0] <= 'Z'; Root[0]++)
    {
        if (!(Drives & (1 << (Root[0] - 'A'))))
            continue;
        Type = GetDriveTypeA(Root);
        if (Type == DRIVE_FIXED || Type == DRIVE_REMOVABLE || Type == DRIVE_RAMDISK)
            TestVolume(Root);
    }
}
