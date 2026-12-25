/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the buffers of the requests to sysaudio
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>

#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include <winreg.h>
#include <winioctl.h>
#include <mmsystem.h>
#include <setupapi.h>
#include <ks.h>
#include <ksmedia.h>

/* Neither is ever mapped */
#define USER_ADDRESS    ((PVOID)(ULONG_PTR)0x10)
#ifdef _WIN64
#define KERNEL_ADDRESS  ((PVOID)(ULONG_PTR)0xFFFF900000001000ULL)
#else
#define KERNEL_ADDRESS  ((PVOID)(ULONG_PTR)0xFFBFF000)
#endif

static const GUID SetSysaudio = {STATIC_KSPROPSETID_Sysaudio};
static const GUID SetPin = {STATIC_KSPROPSETID_Pin};
static const GUID SetTopology = {STATIC_KSPROPSETID_Topology};

static HANDLE Device;

static HANDLE
OpenSysaudio(void)
{
    static const GUID Category = {STATIC_KSCATEGORY_SYSAUDIO};
    WCHAR Buffer[MAX_PATH + 16];
    PSP_DEVICE_INTERFACE_DETAIL_DATA_W Detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)Buffer;
    SP_DEVICE_INTERFACE_DATA Interface = { sizeof(Interface) };
    HANDLE Handle = INVALID_HANDLE_VALUE;
    HDEVINFO Info;

    Info = SetupDiGetClassDevsW(&Category, NULL, NULL, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (Info == INVALID_HANDLE_VALUE)
        return Handle;
    Detail->cbSize = sizeof(*Detail);
    if (SetupDiEnumDeviceInterfaces(Info, NULL, &Category, 0, &Interface) &&
        SetupDiGetDeviceInterfaceDetailW(Info, &Interface, Detail, sizeof(Buffer), NULL, NULL))
    {
        Detail->DevicePath[1] = L'\\';
        Handle = CreateFileW(Detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    }
    SetupDiDestroyDeviceInfoList(Info);
    return Handle;
}

static DWORD
Request(PVOID Property, DWORD PropertyLength, PVOID Data, DWORD DataLength, PDWORD Returned)
{
    *Returned = 0;
    if (DeviceIoControl(Device, IOCTL_KS_PROPERTY, Property, PropertyLength, Data, DataLength, Returned, NULL))
        return ERROR_SUCCESS;
    return GetLastError();
}

START_TEST(SysAudio)
{
    PVOID Bad[] = { USER_ADDRESS, KERNEL_ADDRESS };
    struct { KSPROPERTY Property; ULONG Index; ULONG Reserved; } Name;
    KSPROPERTY Property;
    KSP_PIN Pin;
    WCHAR Buffer[MAX_PATH];
    ULONG Count = 0xDEADBEEF, Pins = 0, Value;
    DWORD Error, Returned, i;

    Device = OpenSysaudio();
    if (Device == INVALID_HANDLE_VALUE)
    {
        skip("No sysaudio, error %lu\n", GetLastError());
        return;
    }

    Property.Set = SetSysaudio;
    Property.Id = KSPROPERTY_SYSAUDIO_DEVICE_COUNT;
    Property.Flags = KSPROPERTY_TYPE_GET;
    Error = Request(&Property, sizeof(Property), &Count, sizeof(Count), &Returned);
    ok(Error == ERROR_SUCCESS, "Error %lu\n", Error);
    ok(Returned == sizeof(Count), "Returned %lu\n", Returned);
    trace("%lu devices\n", Count);

    ZeroMemory(&Name, sizeof(Name));
    Name.Property.Set = SetSysaudio;
    Name.Property.Id = KSPROPERTY_SYSAUDIO_DEVICE_INTERFACE_NAME;
    Name.Property.Flags = KSPROPERTY_TYPE_GET;
    Name.Index = Count;
    Error = Request(&Name, sizeof(KSPROPERTY) + sizeof(ULONG), Buffer, sizeof(Buffer), &Returned);
    ok(Error != ERROR_SUCCESS, "There is a device %lu\n", Count);

    ZeroMemory(&Pin, sizeof(Pin));
    Pin.Property.Set = SetPin;
    Pin.Property.Id = KSPROPERTY_PIN_CTYPES;
    Pin.Property.Flags = KSPROPERTY_TYPE_GET;

    for (i = 0; i < _countof(Bad); i++)
    {
        Error = Request(&Property, sizeof(Property), Bad[i], sizeof(ULONG), &Returned);
        ok(Error == ERROR_NOACCESS, "%lu: error %lu\n", i, Error);
        Error = Request(Bad[i], sizeof(Property), &Value, sizeof(Value), &Returned);
        ok(Error == ERROR_NOACCESS, "%lu: error %lu\n", i, Error);
    }

    if (Count == 0)
    {
        skip("No audio devices\n");
        CloseHandle(Device);
        return;
    }

    Name.Index = 0;
    ZeroMemory(Buffer, sizeof(Buffer));
    Error = Request(&Name, sizeof(KSPROPERTY) + sizeof(ULONG), Buffer, sizeof(Buffer), &Returned);
    ok(Error == ERROR_SUCCESS, "Error %lu\n", Error);
    ok(Returned == (wcslen(Buffer) + 1) * sizeof(WCHAR), "Returned %lu for '%S'\n", Returned, Buffer);

    Error = Request(&Pin, sizeof(Pin), &Pins, sizeof(Pins), &Returned);
    ok(Error == ERROR_SUCCESS, "Error %lu\n", Error);
    ok(Returned == sizeof(Pins), "Returned %lu\n", Returned);
    ok(Pins != 0, "No pins\n");

    /* These go on to the filter of the device */
    for (i = 0; i < _countof(Bad); i++)
    {
        Error = Request(&Name, sizeof(KSPROPERTY) + sizeof(ULONG), Bad[i], sizeof(Buffer), &Returned);
        ok(Error == ERROR_NOACCESS, "%lu: error %lu\n", i, Error);
        Error = Request(&Pin, sizeof(Pin), Bad[i], sizeof(ULONG), &Returned);
        ok(Error == ERROR_NOACCESS, "%lu: error %lu\n", i, Error);
    }

    /* No such device */
    Pin.Reserved = Count;
    Error = Request(&Pin, sizeof(Pin), &Pins, sizeof(Pins), &Returned);
    ok(Error != ERROR_SUCCESS, "There is a device %lu\n", Count);
    Pin.Property.Set = SetTopology;
    Pin.Property.Id = KSPROPERTY_TOPOLOGY_CATEGORIES;
    Error = Request(&Pin, sizeof(Pin), &Pins, sizeof(Pins), &Returned);
    ok(Error != ERROR_SUCCESS, "There is a device %lu\n", Count);

    CloseHandle(Device);
}
