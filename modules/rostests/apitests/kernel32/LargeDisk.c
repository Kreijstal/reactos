/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Read the sectors of large disks where block numbers need more bits
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 *
 * At 1 TB the number of a 512-byte sector has bit 31 set, at 2 TB it no longer
 * fits into the 10-byte SCSI commands. Nothing is written.
 */

#include "precomp.h"

#include <winioctl.h>
#include <strsafe.h>

#define BLOCK_SIZE 4096

static
void
Test_Read(
    _In_ HANDLE Device,
    _In_ PCWSTR Name,
    _In_ LONGLONG Length,
    _In_ LONGLONG Offset,
    _Out_ PUCHAR Buffer)
{
    LARGE_INTEGER Position;
    DWORD Size = 0;
    BOOL Ret;

    if (Offset < 0 || Offset + BLOCK_SIZE > Length)
        return;

    Position.QuadPart = Offset;
    Ret = SetFilePointerEx(Device, Position, NULL, FILE_BEGIN);
    ok(Ret, "%ls: SetFilePointerEx to 0x%I64x failed with %lu\n", Name, Offset, GetLastError());
    Ret = ReadFile(Device, Buffer, BLOCK_SIZE, &Size, NULL);
    ok(Ret && Size == BLOCK_SIZE, "%ls: reading at 0x%I64x of 0x%I64x: %lu bytes, error %lu\n",
       Name, Offset, Length, Size, Ret ? 0 : GetLastError());
}

START_TEST(LargeDisk)
{
    GET_LENGTH_INFORMATION Info;
    WCHAR Name[32];
    HANDLE Device;
    PUCHAR Buffer;
    LONGLONG Boundary;
    DWORD Size;
    int Number;
    BOOL Ret;

    Buffer = VirtualAlloc(NULL, BLOCK_SIZE, MEM_COMMIT, PAGE_READWRITE);
    ok(Buffer != NULL, "No memory\n");
    if (!Buffer)
        return;

    for (Number = 0; Number < 16; Number++)
    {
        StringCchPrintfW(Name, _countof(Name), L"\\\\.\\PhysicalDrive%d", Number);
        Device = CreateFileW(Name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             NULL, OPEN_EXISTING, 0, NULL);
        if (Device == INVALID_HANDLE_VALUE)
            continue;

        Ret = DeviceIoControl(Device, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &Info, sizeof(Info), &Size, NULL);
        if (Ret)
        {
            trace("%ls: 0x%I64x bytes\n", Name, Info.Length.QuadPart);
            Test_Read(Device, Name, Info.Length.QuadPart, 0, Buffer);
            for (Boundary = 1LL << 40; Boundary < Info.Length.QuadPart; Boundary <<= 1)
            {
                Test_Read(Device, Name, Info.Length.QuadPart, Boundary - BLOCK_SIZE, Buffer);
                Test_Read(Device, Name, Info.Length.QuadPart, Boundary, Buffer);
            }
            Test_Read(Device, Name, Info.Length.QuadPart, Info.Length.QuadPart - BLOCK_SIZE, Buffer);
        }
        else
        {
            /* A card reader without a card */
            skip("%ls: no length (%lu)\n", Name, GetLastError());
        }
        CloseHandle(Device);
    }

    VirtualFree(Buffer, 0, MEM_RELEASE);
}
