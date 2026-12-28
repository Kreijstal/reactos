/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for NtFlushVirtualMemory
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define PAGES 40

static volatile LONG Stop;

static DWORD WINAPI WriterThread(PVOID Parameter)
{
    volatile ULONG *Page = Parameter;
    ULONG Count = 0;

    while (!Stop)
        Page[1] = ++Count;
    return Count;
}

/* What the file itself has, not its mapping */
static ULONG ReadFilePage(HANDLE File, ULONG Page, PULONG Buffer)
{
    LARGE_INTEGER Offset;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;

    Offset.QuadPart = Page * 0x1000;
    memset(Buffer, 0xcc, 0x1000);
    Status = NtReadFile(File, NULL, NULL, NULL, &Iosb, Buffer, 0x1000, &Offset, NULL);
    ok(Status == STATUS_SUCCESS, "Reading page %lu: 0x%lx\n", Page, Status);
    return Buffer[0];
}

static NTSTATUS Flush(PVOID Address, SIZE_T Size, PVOID *Base)
{
    IO_STATUS_BLOCK Iosb;

    *Base = Address;
    return NtFlushVirtualMemory(NtCurrentProcess(), Base, &Size, &Iosb);
}

START_TEST(NtFlushVirtualMemory)
{
    WCHAR Path[MAX_PATH], Name[MAX_PATH];
    HANDLE File, Direct, Section, Thread;
    PUCHAR View, Copy, Memory;
    PULONG Buffer;
    PVOID Base;
    NTSTATUS Status;
    ULONG i, Value;
    DWORD Count;

    GetTempPathW(_countof(Path), Path);
    GetTempFileNameW(Path, L"flv", 0, Name);
    File = CreateFileW(Name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFile: %lu\n", GetLastError());
    SetFilePointer(File, PAGES * 0x1000, NULL, FILE_BEGIN);
    ok(SetEndOfFile(File), "SetEndOfFile: %lu\n", GetLastError());
    Direct = CreateFileW(Name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
    ok(Direct != INVALID_HANDLE_VALUE, "CreateFile: %lu\n", GetLastError());
    Section = CreateFileMappingW(File, NULL, PAGE_READWRITE, 0, 0, NULL);
    ok(Section != NULL, "CreateFileMapping: %lu\n", GetLastError());
    View = MapViewOfFile(Section, FILE_MAP_WRITE, 0, 0, 0);
    ok(View != NULL, "MapViewOfFile: %lu\n", GetLastError());
    Buffer = VirtualAlloc(NULL, 0x1000, MEM_COMMIT, PAGE_READWRITE);
    if (View == NULL || Buffer == NULL || Direct == INVALID_HANDLE_VALUE)
    {
        skip("No view\n");
        return;
    }

    /* The whole view, twice: the second time finds what changed since */
    for (Value = 1; Value <= 2; Value++)
    {
        for (i = 0; i < PAGES; i++)
            *(PULONG)(View + i * 0x1000) = Value * 1000 + i;
        Status = Flush(View, 0, &Base);
        ok(Status == STATUS_SUCCESS, "Status 0x%lx\n", Status);
        ok(Base == View, "Base %p, view %p\n", Base, View);
        for (i = 0; i < PAGES; i++)
        {
            Count = ReadFilePage(Direct, i, Buffer);
            ok(Count == Value * 1000 + i, "Pass %lu, page %lu: %lu\n", Value, i, Count);
        }
    }

    /* A few bytes of it */
    *(PULONG)(View + 0x5000) = 3000;
    Status = Flush(View + 0x5010, 4, &Base);
    ok(Status == STATUS_SUCCESS, "Status 0x%lx\n", Status);
    ok(Base == View + 0x5000, "Base %p, view %p\n", Base, View);
    Count = ReadFilePage(Direct, 5, Buffer);
    ok(Count == 3000, "Page 5: %lu\n", Count);

    /* A view that does not start with the file */
    Copy = MapViewOfFile(Section, FILE_MAP_WRITE, 0, 0x10000, 0x2000);
    ok(Copy != NULL, "MapViewOfFile: %lu\n", GetLastError());
    if (Copy != NULL)
    {
        *(PULONG)(Copy + 0x1000) = 4000;
        ok(FlushViewOfFile(Copy + 0x1000, 0), "FlushViewOfFile: %lu\n", GetLastError());
        Count = ReadFilePage(Direct, 0x11, Buffer);
        ok(Count == 4000, "Page 17: %lu\n", Count);
        UnmapViewOfFile(Copy);
    }

    /* Private copies of the pages stay private */
    Copy = MapViewOfFile(Section, FILE_MAP_COPY, 0, 0, 0);
    ok(Copy != NULL, "MapViewOfFile: %lu\n", GetLastError());
    if (Copy != NULL)
    {
        *(PULONG)(Copy + 0x6000) = 5000;
        Status = Flush(Copy, 0, &Base);
        ok(Status == STATUS_SUCCESS, "Status 0x%lx\n", Status);
        ok(*(PULONG)(Copy + 0x6000) == 5000, "Copy lost\n");
        Count = ReadFilePage(Direct, 6, Buffer);
        ok(Count == 2006, "Page 6: %lu\n", Count);
        UnmapViewOfFile(Copy);
    }

    /* No write may get lost while others flush */
    for (i = 0; i < 20; i++)
    {
        ULONG Loop;

        Stop = 0;
        *(volatile ULONG *)(View + 0x7004) = 0;
        Thread = CreateThread(NULL, 0, WriterThread, View + 0x7000, 0, NULL);
        ok(Thread != NULL, "CreateThread: %lu\n", GetLastError());
        if (Thread == NULL)
            break;
        while (*(volatile ULONG *)(View + 0x7004) == 0)
            Sleep(1);
        for (Loop = 0; Loop < 25; Loop++)
            Flush(View + 0x7000, 0x1000, &Base);
        Stop = 1;
        WaitForSingleObject(Thread, INFINITE);
        GetExitCodeThread(Thread, &Count);
        CloseHandle(Thread);

        Status = Flush(View + 0x7000, 0x1000, &Base);
        ok(Status == STATUS_SUCCESS, "Status 0x%lx\n", Status);
        ReadFilePage(Direct, 7, Buffer);
        ok(Buffer[1] == Count, "Round %lu: %lu in the file, %lu written\n", i, Buffer[1], Count);
    }

    /* There is nothing to flush in other memory */
    Memory = VirtualAlloc(NULL, 0x1000, MEM_COMMIT, PAGE_READWRITE);
    Status = Flush(Memory, 0x1000, &Base);
    ok(Status == STATUS_NOT_MAPPED_DATA, "Status 0x%lx\n", Status);
    ok(FlushViewOfFile(Memory, 0x1000), "FlushViewOfFile: %lu\n", GetLastError());
    VirtualFree(Memory, 0, MEM_RELEASE);
    Status = Flush(Memory, 0x1000, &Base);
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);

    UnmapViewOfFile(View);
    CloseHandle(Section);
    CloseHandle(Direct);
    CloseHandle(File);
    ok(DeleteFileW(Name), "DeleteFile: %lu\n", GetLastError());
}
