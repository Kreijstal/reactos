/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for overlapped reads past the end of a file on every file system
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"

#define ROUNDS 50

static VOID TestDrive(PCWSTR Root, PCWSTR FileSystem, DWORD Flags)
{
    static BYTE Data[8192];
    PVOID Buffer = (PVOID)(((ULONG_PTR)Data + 4095) & ~(ULONG_PTR)4095);
    ULONG Round, Running = 0, Wrong = 0;
    WCHAR Path[MAX_PATH];
    OVERLAPPED Overlapped;
    HANDLE File;
    DWORD Done;
    BOOL Ret;

    for (Round = 0; Round < ROUNDS; Round++)
    {
        /* A new file, which nothing has read through the cache yet */
        _swprintf(Path, L"%spastend%lu.tmp", Root, Round);
        File = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_FLAG_OVERLAPPED | FILE_FLAG_DELETE_ON_CLOSE | Flags, NULL);
        if (File == INVALID_HANDLE_VALUE)
        {
            skip("%S: error %lu\n", Path, GetLastError());
            return;
        }
        ZeroMemory(&Overlapped, sizeof(Overlapped));
        Ret = WriteFile(File, Buffer, 4096, NULL, &Overlapped);
        ok(Ret || GetLastError() == ERROR_IO_PENDING, "%S: error %lu\n", FileSystem, GetLastError());
        Ret = GetOverlappedResult(File, &Overlapped, &Done, TRUE);
        ok(Ret && Done == 4096, "%S: %lu bytes, error %lu\n", FileSystem, Done, GetLastError());

        ZeroMemory(&Overlapped, sizeof(Overlapped));
        Overlapped.Offset = 4096;
        Ret = ReadFile(File, Buffer, 4096, NULL, &Overlapped);
        ok(!Ret, "%S: read past the end\n", FileSystem);
        if (!Ret && GetLastError() == ERROR_IO_PENDING)
        {
            if (Overlapped.Internal == STATUS_PENDING)
                Running++;

            /* This signals the handle */
            SetFilePointer(File, 0, NULL, FILE_CURRENT);
            Done = 0xdeadbeef;
            SetLastError(0xdeadbeef);
            Ret = GetOverlappedResult(File, &Overlapped, &Done, TRUE);
            if (Ret || GetLastError() != ERROR_HANDLE_EOF || Done != 0)
                Wrong++;
            while (*(volatile ULONG_PTR *)&Overlapped.Internal == STATUS_PENDING)
                Sleep(1);
        }
        else
        {
            ok(GetLastError() == ERROR_HANDLE_EOF, "%S: error %lu\n", FileSystem, GetLastError());
        }
        CloseHandle(File);
    }

    ok(Running == 0, "%S, flags 0x%lx: %lu of %u reads were still running\n", FileSystem, Flags, Running, ROUNDS);
    ok(Wrong == 0, "%S, flags 0x%lx: %lu of %u wrong results\n", FileSystem, Flags, Wrong, ROUNDS);
}

START_TEST(ReadPastEnd)
{
    WCHAR Root[] = L"?:\\", FileSystem[32];
    WCHAR Letter;

    for (Letter = L'C'; Letter <= L'Z'; Letter++)
    {
        Root[0] = Letter;
        if (GetDriveTypeW(Root) != DRIVE_CDROM &&
            GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FileSystem, RTL_NUMBER_OF(FileSystem)))
        {
            trace("Testing %S on %S\n", FileSystem, Root);
            TestDrive(Root, FileSystem, 0);
            TestDrive(Root, FileSystem, FILE_FLAG_NO_BUFFERING);
        }
    }
}
