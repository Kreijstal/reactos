/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the interface class of storage adapters, and their requests
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include <apitest.h>
#include <winuser.h>
#include <winreg.h>
#include <winioctl.h>
#include <ntddstor.h>
#include <ntddscsi.h>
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

/* Lengths that do not fit, and requests that the adapter does not know */
static
void
TestBadRequests(
    _In_ HANDLE Device)
{
    static const DWORD Codes[] =
    {
        IOCTL_STORAGE_QUERY_PROPERTY, IOCTL_SCSI_GET_CAPABILITIES, IOCTL_SCSI_GET_INQUIRY_DATA,
        IOCTL_SCSI_PASS_THROUGH, IOCTL_SCSI_PASS_THROUGH_DIRECT,
        CTL_CODE(FILE_DEVICE_CONTROLLER, 0x7F0, METHOD_BUFFERED, FILE_ANY_ACCESS)
    };
    STORAGE_PROPERTY_QUERY Query = { StorageAdapterProperty, PropertyStandardQuery };
    BYTE Buffer[16];
    DWORD Returned, i;
    BOOL Ret;

    for (i = 0; i < _countof(Codes); i++)
    {
        Ret = DeviceIoControl(Device, Codes[i], NULL, 0, NULL, 0, &Returned, NULL);
        ok(!Ret, "Request 0x%lx succeeded without a buffer\n", Codes[i]);
    }

    Ret = DeviceIoControl(Device, IOCTL_STORAGE_QUERY_PROPERTY, &Query, sizeof(DWORD),
                          Buffer, sizeof(Buffer), &Returned, NULL);
    ok(!Ret, "A query of 4 bytes succeeded\n");

    /* No room for the header of the descriptor */
    FillMemory(Buffer, sizeof(Buffer), 0x55);
    Ret = DeviceIoControl(Device, IOCTL_STORAGE_QUERY_PROPERTY, &Query, sizeof(Query),
                          Buffer, sizeof(DWORD), &Returned, NULL);
    ok(!Ret, "The descriptor fits into 4 bytes\n");
    ok(Buffer[4] == 0x55, "Written behind the buffer\n");

    /* Only the header tells the size */
    Ret = DeviceIoControl(Device, IOCTL_STORAGE_QUERY_PROPERTY, &Query, sizeof(Query),
                          Buffer, sizeof(STORAGE_DESCRIPTOR_HEADER), &Returned, NULL);
    ok(Ret, "Query of the size failed with %lu\n", GetLastError());
    ok(Returned == sizeof(STORAGE_DESCRIPTOR_HEADER), "%lu bytes returned\n", Returned);
    ok(((PSTORAGE_DESCRIPTOR_HEADER)Buffer)->Size > sizeof(STORAGE_DESCRIPTOR_HEADER),
       "Size is %lu\n", ((PSTORAGE_DESCRIPTOR_HEADER)Buffer)->Size);
}

/* Returns the number of units */
static
DWORD
TestInquiryData(
    _In_ HANDLE Device)
{
    static ULONG Buffer[4096];
    PSCSI_ADAPTER_BUS_INFO Info = (PSCSI_ADAPTER_BUS_INFO)Buffer;
    PSCSI_INQUIRY_DATA Unit;
    DWORD Returned = 0, Length, Offset, Count, Units = 0, Bus;
    BOOL Ret;

    FillMemory(Buffer, sizeof(Buffer), 0x55);
    Ret = DeviceIoControl(Device, IOCTL_SCSI_GET_INQUIRY_DATA, NULL, 0, Buffer, sizeof(Buffer), &Returned, NULL);
    ok(Ret, "IOCTL_SCSI_GET_INQUIRY_DATA failed with %lu\n", GetLastError());
    if (!Ret)
        return 0;
    ok(Info->NumberOfBuses != 0, "No bus\n");
    ok(Returned >= FIELD_OFFSET(SCSI_ADAPTER_BUS_INFO, BusData[1]), "%lu bytes returned\n", Returned);
    if (Returned < FIELD_OFFSET(SCSI_ADAPTER_BUS_INFO, BusData) + Info->NumberOfBuses * sizeof(SCSI_BUS_DATA))
        return 0;

    for (Bus = 0; Bus < Info->NumberOfBuses; Bus++)
    {
        Count = 0;
        for (Offset = Info->BusData[Bus].InquiryDataOffset; Offset != 0 && Count < 256;
             Offset = Unit->NextInquiryDataOffset)
        {
            ok(Offset % sizeof(ULONG) == 0 &&
               Offset + FIELD_OFFSET(SCSI_INQUIRY_DATA, InquiryData) + 36 <= Returned,
               "Unit at %lu of %lu\n", Offset, Returned);
            if (Offset + FIELD_OFFSET(SCSI_INQUIRY_DATA, InquiryData) + 36 > Returned)
                return Units;
            Unit = (PSCSI_INQUIRY_DATA)((PBYTE)Buffer + Offset);
            ok(Unit->PathId == Bus, "Bus %u in the list of bus %lu\n", Unit->PathId, Bus);
            ok(Unit->InquiryDataLength >= 36, "%lu bytes of inquiry data\n", Unit->InquiryDataLength);
            trace("Unit %u:%u:%u %.28s\n", Unit->PathId, Unit->TargetId, Unit->Lun, &Unit->InquiryData[8]);
            Count++;
        }
        ok(Count == Info->BusData[Bus].NumberOfLogicalUnits, "%lu units, not %u\n",
           Count, Info->BusData[Bus].NumberOfLogicalUnits);
        Units += Count;
    }

    Length = Returned;
    if (Units != 0)
    {
        /* The exact size is enough, less is not */
        Ret = DeviceIoControl(Device, IOCTL_SCSI_GET_INQUIRY_DATA, NULL, 0, Buffer, Length, &Returned, NULL);
        ok(Ret, "%lu bytes: error %lu\n", Length, GetLastError());
        Ret = DeviceIoControl(Device, IOCTL_SCSI_GET_INQUIRY_DATA, NULL, 0, Buffer, Length - 1, &Returned, NULL);
        ok(!Ret, "It needs %lu bytes, and got one less\n", Length);
    }
    return Units;
}

static
void
TestCapabilities(
    _In_ HANDLE Device,
    _In_ const STORAGE_ADAPTER_DESCRIPTOR *Adapter)
{
    IO_SCSI_CAPABILITIES Capabilities = { 0 };
    DWORD Returned = 0;
    BOOL Ret;

    Ret = DeviceIoControl(Device, IOCTL_SCSI_GET_CAPABILITIES, NULL, 0,
                          &Capabilities, sizeof(Capabilities), &Returned, NULL);
    ok(Ret, "IOCTL_SCSI_GET_CAPABILITIES failed with %lu\n", GetLastError());
    ok(Returned == sizeof(Capabilities), "%lu bytes returned\n", Returned);
    ok(Capabilities.Length == sizeof(Capabilities), "Length is %lu\n", Capabilities.Length);
    ok(Capabilities.MaximumTransferLength == Adapter->MaximumTransferLength, "%lu, not %lu bytes\n",
       Capabilities.MaximumTransferLength, Adapter->MaximumTransferLength);
    ok(Capabilities.MaximumPhysicalPages == Adapter->MaximumPhysicalPages, "%lu, not %lu pages\n",
       Capabilities.MaximumPhysicalPages, Adapter->MaximumPhysicalPages);
    ok(Capabilities.AlignmentMask == Adapter->AlignmentMask, "Alignment 0x%lx, not 0x%lx\n",
       Capabilities.AlignmentMask, Adapter->AlignmentMask);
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
    DWORD Index, Ports = 0, Interfaces = 0, Units = 0;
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
        {
            Ports++;
            trace("%S\n", Name);
            TestCapabilities(Device, &Adapter);
            Units += TestInquiryData(Device);
            TestBadRequests(Device);
        }
        CloseHandle(Device);
    }

    if (!Ports)
    {
        skip("No storage adapter\n");
        return;
    }
    ok(Units != 0, "%lu adapters without any unit\n", Ports);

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
