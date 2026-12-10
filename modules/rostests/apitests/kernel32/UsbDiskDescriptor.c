/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the storage device descriptor of a USB disk when the
 *              caller's buffer holds only part of it
 * COPYRIGHT:   ReactOS Developers
 *
 * IOCTL_STORAGE_QUERY_PROPERTY(StorageDeviceProperty) returns as much of the
 * descriptor as the buffer holds: Version is always the size of the fixed
 * STORAGE_DEVICE_DESCRIPTOR and Size the length of the whole descriptor
 * (kernel32:volume checks the same of PhysicalDrive0). Disks that are not on
 * USB are skipped.
 */

#include "precomp.h"

#include <winioctl.h>
#include <ntddstor.h>

static
BOOL
QueryDescriptor(HANDLE Device, PVOID Buffer, DWORD Length, PDWORD Size)
{
    STORAGE_PROPERTY_QUERY Query;

    ZeroMemory(&Query, sizeof(Query));
    Query.PropertyId = StorageDeviceProperty;
    Query.QueryType = PropertyStandardQuery;
    *Size = 0xdeadbeef;
    return DeviceIoControl(Device, IOCTL_STORAGE_QUERY_PROPERTY, &Query, sizeof(Query),
                           Buffer, Length, Size, NULL);
}

static
void
TestDisk(PCWSTR Path, HANDLE Device, PSTORAGE_DEVICE_DESCRIPTOR Full, DWORD FullSize)
{
    STORAGE_DESCRIPTOR_HEADER Header;
    STORAGE_DEVICE_DESCRIPTOR Descriptor;
    DWORD Size;
    BOOL Ret;

    ok(FullSize == Full->Size, "%S: whole descriptor returned %lu bytes, Size %lu\n", Path, FullSize, Full->Size);
    ok(Full->Version == sizeof(STORAGE_DEVICE_DESCRIPTOR), "%S: Version %lu\n", Path, Full->Version);

    /* Only the header */
    FillMemory(&Header, sizeof(Header), 0x55);
    Ret = QueryDescriptor(Device, &Header, sizeof(Header), &Size);
    ok(Ret, "%S: header query failed with %lu\n", Path, GetLastError());
    ok(Size == sizeof(Header), "%S: header query returned %lu bytes\n", Path, Size);
    ok(Header.Version == sizeof(STORAGE_DEVICE_DESCRIPTOR), "%S: header Version %lu\n", Path, Header.Version);
    ok(Header.Size == Full->Size, "%S: header Size %lu, expected %lu\n", Path, Header.Size, Full->Size);

    /* The fixed part, without the strings that follow it */
    FillMemory(&Descriptor, sizeof(Descriptor), 0x55);
    Ret = QueryDescriptor(Device, &Descriptor, sizeof(Descriptor), &Size);
    ok(Ret, "%S: descriptor query failed with %lu\n", Path, GetLastError());
    ok(Size == sizeof(Descriptor), "%S: descriptor query returned %lu bytes\n", Path, Size);
    ok(Descriptor.Version == sizeof(STORAGE_DEVICE_DESCRIPTOR), "%S: descriptor Version %lu\n", Path, Descriptor.Version);
    ok(Descriptor.Size == Full->Size, "%S: descriptor Size %lu, expected %lu\n", Path, Descriptor.Size, Full->Size);
    ok(Descriptor.BusType == BusTypeUsb, "%S: descriptor BusType %d\n", Path, Descriptor.BusType);
    ok(Size == sizeof(Descriptor) && !memcmp(&Descriptor, Full, sizeof(Descriptor)),
       "%S: the fixed part differs from the whole descriptor's\n", Path);
}

START_TEST(UsbDiskDescriptor)
{
    UCHAR Buffer[1024];
    PSTORAGE_DEVICE_DESCRIPTOR Full = (PSTORAGE_DEVICE_DESCRIPTOR)Buffer;
    WCHAR Path[32];
    HANDLE Device;
    ULONG Number, Disks = 0;
    DWORD Size;

    for (Number = 0; Number < 16; Number++)
    {
        StringCchPrintfW(Path, _countof(Path), L"\\\\.\\PhysicalDrive%lu", Number);
        Device = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             NULL, OPEN_EXISTING, 0, NULL);
        if (Device == INVALID_HANDLE_VALUE)
            continue;

        ZeroMemory(Buffer, sizeof(Buffer));
        if (QueryDescriptor(Device, Buffer, sizeof(Buffer), &Size) &&
            Size >= sizeof(STORAGE_DEVICE_DESCRIPTOR) &&
            Full->BusType == BusTypeUsb)
        {
            TestDisk(Path, Device, Full, Size);
            Disks++;
        }
        CloseHandle(Device);
    }

    if (!Disks)
        skip("No USB disk\n");
}
