/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test writing to a file from views of the same and of another file
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"

#define MEGABYTE (1024 * 1024)
#define FILE_SIZE (4 * MEGABYTE)
#define SOURCE_OFFSET (2 * MEGABYTE)
#define ROUNDS 15

typedef struct _COPY_DATA
{
    WCHAR Path[MAX_PATH];
    HANDLE File;
    PUCHAR View;
    PUCHAR Source;
    HANDLE Thread;
} COPY_DATA;

static COPY_DATA Copies[2];
static HANDLE StartEvent;

static UCHAR Pattern(ULONG File, ULONG Offset)
{
    return (UCHAR)(1 + File * 100 + (Offset / 4096) % 97);
}

/* The data is written without the cache, so that no page of it is in memory */
static BOOL MakeFile(ULONG Number, BOOL WithData)
{
    PUCHAR Buffer;
    HANDLE File;
    ULONG i;
    DWORD Done;
    BOOL Ret;

    File = CreateFileW(Copies[Number].Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                       FILE_FLAG_NO_BUFFERING, NULL);
    if (File == INVALID_HANDLE_VALUE)
        return FALSE;
    if (WithData)
    {
        Buffer = VirtualAlloc(NULL, FILE_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        for (i = 0; i < FILE_SIZE; i++)
            Buffer[i] = Pattern(Number, i);
        Ret = WriteFile(File, Buffer, FILE_SIZE, &Done, NULL) && Done == FILE_SIZE;
        VirtualFree(Buffer, 0, MEM_RELEASE);
    }
    else
    {
        Ret = SetFilePointer(File, FILE_SIZE, NULL, FILE_BEGIN) == FILE_SIZE && SetEndOfFile(File);
    }
    CloseHandle(File);
    return Ret;
}

static DWORD WINAPI CopyThread(PVOID Parameter)
{
    COPY_DATA *Copy = Parameter;
    DWORD Done = 0;

    WaitForSingleObject(StartEvent, INFINITE);
    if (!WriteFile(Copy->File, Copy->Source, MEGABYTE, &Done, NULL))
        return GetLastError();
    return Done == MEGABYTE ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
}

/* Returns FALSE if the writes don't end */
static BOOL RunRound(PCWSTR FileSystem, BOOL WithData, BOOL Cross)
{
    HANDLE Mapping, Threads[2];
    ULONG i, j, Wrong;
    DWORD Error, Wait;
    UCHAR Expected;

    for (i = 0; i < 2; i++)
    {
        if (!MakeFile(i, WithData))
        {
            skip("%S: cannot make the file, error %lu\n", FileSystem, GetLastError());
            return FALSE;
        }
    }
    StartEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < 2; i++)
    {
        Copies[i].File = CreateFileW(Copies[i].Path, GENERIC_READ | GENERIC_WRITE,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        ok(Copies[i].File != INVALID_HANDLE_VALUE, "%S: error %lu\n", FileSystem, GetLastError());
        Mapping = CreateFileMappingW(Copies[i].File, NULL, PAGE_READONLY, 0, 0, NULL);
        ok(Mapping != NULL, "%S: error %lu\n", FileSystem, GetLastError());
        Copies[i].View = MapViewOfFile(Mapping, FILE_MAP_READ, 0, 0, 0);
        ok(Copies[i].View != NULL, "%S: error %lu\n", FileSystem, GetLastError());
        CloseHandle(Mapping);
    }
    for (i = 0; i < 2; i++)
    {
        Copies[i].Source = Copies[Cross ? 1 - i : i].View + SOURCE_OFFSET;
        Threads[i] = Copies[i].Thread = CreateThread(NULL, 0, CopyThread, &Copies[i], 0, NULL);
        ok(Threads[i] != NULL, "error %lu\n", GetLastError());
    }
    SetEvent(StartEvent);
    Wait = WaitForMultipleObjects(2, Threads, TRUE, 20000);
    ok(Wait == WAIT_OBJECT_0, "%S, %s data, %s file: the writes don't end\n", FileSystem,
       WithData ? "with" : "without", Cross ? "other" : "same");
    if (Wait != WAIT_OBJECT_0)
        return FALSE;

    for (i = 0; i < 2; i++)
    {
        Error = ~0u;
        GetExitCodeThread(Threads[i], &Error);
        ok(Error == ERROR_SUCCESS, "%S: write %lu: error %lu\n", FileSystem, i, Error);
        CloseHandle(Threads[i]);
        for (j = Wrong = 0; j < FILE_SIZE; j++)
        {
            if (!WithData)
                Expected = 0;
            else if (j < MEGABYTE)
                Expected = Pattern(Cross ? 1 - i : i, j + SOURCE_OFFSET);
            else
                Expected = Pattern(i, j);
            if (Copies[i].View[j] != Expected)
                Wrong++;
        }
        ok(Wrong == 0, "%S, %s data, %s file: %lu wrong bytes in file %lu\n", FileSystem,
           WithData ? "with" : "without", Cross ? "other" : "same", Wrong, i);
    }
    for (i = 0; i < 2; i++)
    {
        UnmapViewOfFile(Copies[i].View);
        CloseHandle(Copies[i].File);
    }
    CloseHandle(StartEvent);
    return TRUE;
}

/* Page faults and flushes of a view use the same file object as the program's handle */
static VOID TestFilePointer(PCWSTR FileSystem)
{
    HANDLE File, Mapping;
    volatile UCHAR *View;
    UCHAR Byte = 0;
    DWORD Position, Done;
    BOOL Ret;

    if (!MakeFile(0, TRUE))
    {
        skip("%S: cannot make the file, error %lu\n", FileSystem, GetLastError());
        return;
    }
    File = CreateFileW(Copies[0].Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "%S: error %lu\n", FileSystem, GetLastError());
    Mapping = CreateFileMappingW(File, NULL, PAGE_READWRITE, 0, 0, NULL);
    ok(Mapping != NULL, "%S: error %lu\n", FileSystem, GetLastError());
    View = MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, 0);
    ok(View != NULL, "%S: error %lu\n", FileSystem, GetLastError());
    CloseHandle(Mapping);

    SetFilePointer(File, 1000, NULL, FILE_BEGIN);
    ok(View[SOURCE_OFFSET] == Pattern(0, SOURCE_OFFSET), "%S: got %u\n", FileSystem, View[SOURCE_OFFSET]);
    Position = SetFilePointer(File, 0, NULL, FILE_CURRENT);
    ok(Position == 1000, "%S: a page fault moved the file pointer to 0x%lx\n", FileSystem, Position);

    SetFilePointer(File, 1000, NULL, FILE_BEGIN);
    View[SOURCE_OFFSET] = 0xEE;
    ok(FlushViewOfFile((PVOID)View, 0), "%S: error %lu\n", FileSystem, GetLastError());
    Position = SetFilePointer(File, 0, NULL, FILE_CURRENT);
    ok(Position == 1000, "%S: a flush moved the file pointer to 0x%lx\n", FileSystem, Position);

    Ret = ReadFile(File, &Byte, 1, &Done, NULL);
    ok(Ret && Done == 1, "%S: error %lu, %lu bytes\n", FileSystem, GetLastError(), Done);
    ok(Byte == Pattern(0, 1000), "%S: got %u\n", FileSystem, Byte);
    Position = SetFilePointer(File, 0, NULL, FILE_CURRENT);
    ok(Position == 1001, "%S: position 0x%lx after a read\n", FileSystem, Position);

    UnmapViewOfFile((PVOID)View);
    CloseHandle(File);
}

START_TEST(WriteFromView)
{
    WCHAR Root[] = L"?:\\", FileSystem[32];
    ULONG Mode, Round;
    WCHAR Letter;
    BOOL Ended = TRUE;

    for (Letter = L'C'; Letter <= L'Z'; Letter++)
    {
        Root[0] = Letter;
        if (GetDriveTypeW(Root) == DRIVE_CDROM ||
            !GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FileSystem, RTL_NUMBER_OF(FileSystem)))
        {
            continue;
        }
        _swprintf(Copies[0].Path, L"%swfviewa.tmp", Root);
        _swprintf(Copies[1].Path, L"%swfviewb.tmp", Root);
        trace("Testing %S on %S\n", FileSystem, Root);
        TestFilePointer(FileSystem);
        for (Mode = 0; Mode < 4; Mode++)
        {
            for (Round = 0, Ended = TRUE; Round < ROUNDS && Ended; Round++)
                Ended = RunRound(FileSystem, Mode & 1, Mode >> 1);
            if (!Ended)
                break;
        }
        /* Files that are locked up cannot be deleted either */
        if (!Ended)
            continue;
        DeleteFileW(Copies[0].Path);
        DeleteFileW(Copies[1].Path);
    }
}
