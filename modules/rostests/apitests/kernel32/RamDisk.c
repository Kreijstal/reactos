/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that the RAM disk driver refuses requests it cannot answer
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <winioctl.h>
#include <reactos/drivers/ntddrdsk.h>

/* From mountmgr.h, which is only for drivers */
#define MY_MOUNTDEV_QUERY_STABLE_GUID CTL_CODE('M', 6, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* From ntifs.h */
#ifndef FSCTL_ALLOW_EXTENDED_DASD_IO
#define FSCTL_ALLOW_EXTENDED_DASD_IO CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 32, METHOD_NEITHER, FILE_ANY_ACCESS)
#endif

static const GUID UnusedGuid = { 0x5b0cf5a1, 0x3a5e, 0x4c52, { 0x9d, 0x11, 0x6e, 0x0a, 0x7c, 0x2f, 0x84, 0x3b } };

static
DWORD
CreateDisk(
    _In_ HANDLE Bus,
    _In_ ULONG Type,
    _In_ LONGLONG DiskLength,
    _In_ const GUID *Guid)
{
    UCHAR Space[sizeof(RAMDISK_CREATE_INPUT) + 64];
    PRAMDISK_CREATE_INPUT Input = (PRAMDISK_CREATE_INPUT)Space;
    DWORD Returned;

    /* The zeros behind the structure end the name of the file */
    memset(Space, 0, sizeof(Space));
    Input->Version = sizeof(*Input);
    Input->DiskGuid = *Guid;
    Input->DiskType = Type;
    Input->Options.NoDriveLetter = TRUE;
    Input->DiskLength.QuadPart = DiskLength;
    if (Type <= RAMDISK_MEMORY_MAPPED_DISK)
        Input->FileName[0] = L'x';

    if (DeviceIoControl(Bus, FSCTL_CREATE_RAM_DISK, Space, sizeof(Space), NULL, 0, &Returned, NULL))
        return ERROR_SUCCESS;
    return GetLastError();
}

static
void
Test_Bus(
    _In_ HANDLE Bus)
{
    ULONG Function, Method, Code, Accepted = 0;
    UCHAR Buffer[64];
    DWORD Returned, Error;

    for (Function = 0; Function < 0x1000; Function++)
    {
        for (Method = 0; Method < 4; Method++)
        {
            Code = CTL_CODE(FILE_DEVICE_VIRTUAL_DISK, Function, Method, FILE_ANY_ACCESS);
            if (Code == FSCTL_CREATE_RAM_DISK || Code == FSCTL_WAIT_RAM_DISK_SOURCE)
                continue;

            memset(Buffer, 0, sizeof(Buffer));
            if (DeviceIoControl(Bus, Code, Buffer, sizeof(Buffer), Buffer, sizeof(Buffer), &Returned, NULL))
                Accepted++;
        }
    }
    ok(Accepted == 0, "%lu unknown requests succeeded\n", Accepted);

    /* Only one kind of disk can be created while the system runs */
    for (Code = 0; Code <= RAMDISK_VOLATILE_DISK + 1; Code++)
    {
        if (Code == RAMDISK_VOLATILE_DISK)
            continue;
        Error = CreateDisk(Bus, Code, 0x100000, &UnusedGuid);
        ok(Error != ERROR_SUCCESS, "Type %lu: a disk was created\n", Code);
    }

    Error = CreateDisk(Bus, RAMDISK_VOLATILE_DISK, 0, &UnusedGuid);
    ok(Error == ERROR_INVALID_PARAMETER, "Error %lu\n", Error);
    Error = CreateDisk(Bus, RAMDISK_VOLATILE_DISK, -1, &UnusedGuid);
    ok(Error == ERROR_INVALID_PARAMETER, "Error %lu\n", Error);
    Error = CreateDisk(Bus, RAMDISK_VOLATILE_DISK, 0x100000000LL, &UnusedGuid);
    ok(Error == ERROR_INVALID_PARAMETER, "Error %lu\n", Error);
}

static
BOOL
ReadAt(
    _In_ HANDLE Volume,
    _In_ LONGLONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ DWORD Length,
    _Out_ PDWORD Returned)
{
    LARGE_INTEGER Position;

    Position.QuadPart = Offset;
    *Returned = 0;
    if (!SetFilePointerEx(Volume, Position, NULL, FILE_BEGIN))
        return FALSE;
    return ReadFile(Volume, Buffer, Length, Returned, NULL);
}

static
void
Test_Disk(
    _In_opt_ HANDLE Bus,
    _In_ WCHAR Letter)
{
    WCHAR Name[] = L"\\\\.\\?:";
    GET_LENGTH_INFORMATION Length;
    DWORD Returned, Error;
    HANDLE Volume;
    PVOID Buffer;
    GUID Guid;
    BOOL Ret;

    Name[4] = Letter;
    Volume = CreateFileW(Name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    ok(Volume != INVALID_HANDLE_VALUE, "%ls: error %lu\n", Name, GetLastError());
    if (Volume == INVALID_HANDLE_VALUE)
        return;

    Ret = DeviceIoControl(Volume, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &Length, sizeof(Length), &Returned, NULL);
    ok(Ret, "%ls: error %lu\n", Name, GetLastError());
    Buffer = VirtualAlloc(NULL, 0x10000, MEM_COMMIT, PAGE_READWRITE);
    if (Ret && Buffer)
    {
        trace("%ls: %I64d bytes\n", Name, Length.Length.QuadPart);

        /* Without this the file system limits the reads itself */
        Ret = DeviceIoControl(Volume, FSCTL_ALLOW_EXTENDED_DASD_IO, NULL, 0, NULL, 0, &Returned, NULL);
        ok(Ret, "%ls: error %lu\n", Name, GetLastError());

        Ret = ReadAt(Volume, Length.Length.QuadPart - 0x1000, Buffer, 0x1000, &Returned);
        ok(Ret && Returned == 0x1000, "%ls: the end: error %lu, %lu bytes\n", Name, GetLastError(), Returned);

        Ret = ReadAt(Volume, Length.Length.QuadPart, Buffer, 0x1000, &Returned);
        Error = GetLastError();
        ok(!Ret || Returned == 0, "%ls: read %lu bytes behind the end\n", Name, Returned);
        ok(Ret || Error == ERROR_INVALID_PARAMETER, "%ls: error %lu\n", Name, Error);

        Ret = ReadAt(Volume, Length.Length.QuadPart - 0x1000, Buffer, 0x10000, &Returned);
        Error = GetLastError();
        ok(!Ret || Returned <= 0x1000, "%ls: read %lu of 4096 bytes\n", Name, Returned);
        ok(Ret || Error == ERROR_INVALID_PARAMETER, "%ls: error %lu\n", Name, Error);
    }
    if (Buffer)
        VirtualFree(Buffer, 0, MEM_RELEASE);

    /* There cannot be a second disk with this name */
    Ret = DeviceIoControl(Volume, MY_MOUNTDEV_QUERY_STABLE_GUID, NULL, 0, &Guid, sizeof(Guid), &Returned, NULL);
    ok(Ret, "%ls: error %lu\n", Name, GetLastError());
    if (Ret && Bus)
    {
        Error = CreateDisk(Bus, RAMDISK_VOLATILE_DISK, 0x100000, &Guid);
        ok(Error == ERROR_ALREADY_EXISTS, "%ls: error %lu\n", Name, Error);
    }

    CloseHandle(Volume);
}

START_TEST(RamDisk)
{
    WCHAR Target[MAX_PATH], Drive[] = L"?:";
    BOOL Found = FALSE;
    HANDLE Bus;

    Bus = CreateFileW(L"\\\\?\\GLOBALROOT\\Device\\Ramdisk", GENERIC_READ,
                      FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (Bus == INVALID_HANDLE_VALUE)
    {
        skip("There is no RAM disk driver, error %lu\n", GetLastError());
        return;
    }

    Test_Bus(Bus);

    for (Drive[0] = L'A'; Drive[0] <= L'Z'; Drive[0]++)
    {
        if (QueryDosDeviceW(Drive, Target, _countof(Target)) &&
            !_wcsnicmp(Target, L"\\Device\\Ramdisk{", 16))
        {
            Found = TRUE;
            Test_Disk(Bus, Drive[0]);
        }
    }
    if (!Found)
        skip("There is no RAM disk\n");

    CloseHandle(Bus);
}
