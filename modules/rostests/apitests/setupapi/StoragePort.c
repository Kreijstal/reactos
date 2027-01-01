/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that storage adapters can be found by their interface class
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include <apitest.h>
#include <winuser.h>
#include <winreg.h>
#include <winioctl.h>
#include <ntddstor.h>
#include <setupapi.h>
#include <strsafe.h>

static const GUID StoragePortInterface =
    { 0x2ACCFE60, 0xC130, 0x11D2, { 0xB0, 0x82, 0x00, 0xA0, 0xC9, 0x1E, 0xFB, 0x8B } };

static
BOOL
QueryAdapter(
    _In_ HANDLE Device,
    _Out_ STORAGE_ADAPTER_DESCRIPTOR *Adapter)
{
    STORAGE_PROPERTY_QUERY Query = { StorageAdapterProperty, PropertyStandardQuery };
    DWORD Returned;

    ZeroMemory(Adapter, sizeof(*Adapter));
    return DeviceIoControl(Device, IOCTL_STORAGE_QUERY_PROPERTY, &Query, sizeof(Query),
                           Adapter, sizeof(*Adapter), &Returned, NULL);
}

START_TEST(StoragePort)
{
    SP_DEVICE_INTERFACE_DATA Interface = { sizeof(Interface) };
    union
    {
        SP_DEVICE_INTERFACE_DETAIL_DATA_W Data;
        BYTE Buffer[1024];
    } Detail;
    STORAGE_ADAPTER_DESCRIPTOR Adapter;
    DWORD Index, Ports = 0, Interfaces = 0;
    HANDLE Device;
    HDEVINFO Set;
    WCHAR Name[32];
    BOOL Ret;

    /* The adapters with a name from DOS times, apart from those of the IDE port driver */
    for (Index = 0; Index < 32; Index++)
    {
        StringCchPrintfW(Name, _countof(Name), L"\\\\.\\Scsi%lu:", Index);
        Device = CreateFileW(Name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             NULL, OPEN_EXISTING, 0, NULL);
        if (Device == INVALID_HANDLE_VALUE)
            continue;

        if (QueryAdapter(Device, &Adapter) && Adapter.BusType != BusTypeAta && Adapter.BusType != BusTypeAtapi)
            Ports++;
        CloseHandle(Device);
    }

    if (!Ports)
    {
        skip("No storage adapter\n");
        return;
    }

    Set = SetupDiGetClassDevsW(&StoragePortInterface, NULL, NULL, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    ok(Set != INVALID_HANDLE_VALUE, "SetupDiGetClassDevsW failed with %lu\n", GetLastError());
    if (Set == INVALID_HANDLE_VALUE)
        return;

    for (Index = 0; SetupDiEnumDeviceInterfaces(Set, NULL, &StoragePortInterface, Index, &Interface); Index++)
    {
        Detail.Data.cbSize = sizeof(Detail.Data);
        Ret = SetupDiGetDeviceInterfaceDetailW(Set, &Interface, &Detail.Data, sizeof(Detail), NULL, NULL);
        ok(Ret, "SetupDiGetDeviceInterfaceDetailW failed with %lu\n", GetLastError());
        if (!Ret)
            continue;

        Device = CreateFileW(Detail.Data.DevicePath, GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        ok(Device != INVALID_HANDLE_VALUE, "%S: error %lu\n", Detail.Data.DevicePath, GetLastError());
        if (Device == INVALID_HANDLE_VALUE)
            continue;

        ok(QueryAdapter(Device, &Adapter), "%S: error %lu\n", Detail.Data.DevicePath, GetLastError());
        if (Adapter.BusType != BusTypeAta && Adapter.BusType != BusTypeAtapi)
            Interfaces++;
        CloseHandle(Device);
    }

    ok(Interfaces >= Ports, "%lu interfaces for %lu adapters\n", Interfaces, Ports);
    SetupDiDestroyDeviceInfoList(Set);
}
