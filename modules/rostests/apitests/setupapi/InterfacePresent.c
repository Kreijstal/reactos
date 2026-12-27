/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for the device interfaces that SetupDiGetClassDevs lists
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <windows.h>
#include <setupapi.h>

/* Not registered by anything else */
static const GUID GUID_TestInterface = {
    0x6d1ab6f0, 0x2f0c, 0x4d5b, { 0x9b, 0x1e, 0x55, 0x0c, 0x7a, 0x20, 0x55, 0x01 }
};
static const GUID GUID_DiskInterface = {
    0x53f56307, 0xb6bf, 0x11d0, { 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b }
};
/* A device class without a class installer to get in the way */
static const GUID GUID_SampleClass = {
    0x4d36e978, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 }
};

#define ClassesKey L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses\\{6D1AB6F0-2F0C-4D5B-9B1E-550C7A205501}"
#define StaleKey   L"##?#ROOT#ROSTEST_GONE#0000#{6d1ab6f0-2f0c-4d5b-9b1e-550c7a205501}"

/* Counts the devices and the interfaces, and how many of them are active */
static void Count(const GUID *Interface, DWORD Flags, UINT *Devices, UINT *Interfaces, UINT *Active)
{
    SP_DEVINFO_DATA Device = { sizeof(Device) };
    SP_DEVICE_INTERFACE_DATA Data = { sizeof(Data) };
    HDEVINFO Set;

    *Devices = *Interfaces = *Active = 0;
    Set = SetupDiGetClassDevsW(Interface, NULL, NULL, DIGCF_DEVICEINTERFACE | Flags);
    ok(Set != INVALID_HANDLE_VALUE, "SetupDiGetClassDevs failed: 0x%lx\n", GetLastError());
    if (Set == INVALID_HANDLE_VALUE)
        return;

    while (SetupDiEnumDeviceInfo(Set, *Devices, &Device))
        ++*Devices;
    while (SetupDiEnumDeviceInterfaces(Set, NULL, Interface, *Interfaces, &Data))
    {
        ++*Interfaces;
        if (Data.Flags & SPINT_ACTIVE)
            ++*Active;
    }
    SetupDiDestroyDeviceInfoList(Set);
}

START_TEST(InterfacePresent)
{
    SP_DEVINFO_DATA Device = { sizeof(Device) };
    UINT Devices, Interfaces, Active;
    HKEY hKey, hStale;
    HDEVINFO Set;
    LONG rc;

    /* The disks of the machine */
    Count(&GUID_DiskInterface, DIGCF_PRESENT, &Devices, &Interfaces, &Active);
    trace("%u present disks\n", Interfaces);
    ok_int(Active, Interfaces);

    /* No driver enables the interfaces of this device */
    Set = SetupDiCreateDeviceInfoList(&GUID_SampleClass, NULL);
    ok(Set != INVALID_HANDLE_VALUE, "SetupDiCreateDeviceInfoList failed: 0x%lx\n", GetLastError());
    if (!SetupDiCreateDeviceInfoW(Set, L"ROSTEST_IFACE", &GUID_SampleClass, NULL, NULL, DICD_GENERATE_ID, &Device) ||
        !SetupDiRegisterDeviceInfo(Set, &Device, 0, NULL, NULL, NULL))
    {
        skip("No device: 0x%lx\n", GetLastError());
        SetupDiDestroyDeviceInfoList(Set);
        return;
    }
    ok(SetupDiCreateDeviceInterfaceW(Set, &Device, &GUID_TestInterface, NULL, 0, NULL), "Error 0x%lx\n", GetLastError());
    ok(SetupDiCreateDeviceInterfaceW(Set, &Device, &GUID_TestInterface, L"Two", 0, NULL), "Error 0x%lx\n", GetLastError());

    Count(&GUID_TestInterface, 0, &Devices, &Interfaces, &Active);
    ok_int(Devices, 1);
    ok_int(Interfaces, 2);
    ok_int(Active, 0);
    Count(&GUID_TestInterface, DIGCF_PRESENT, &Devices, &Interfaces, &Active);
    ok_int(Devices, 0);
    ok_int(Interfaces, 0);

    /* An interface that was left behind by a device does not hide the others */
    rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, ClassesKey, 0, KEY_CREATE_SUB_KEY, &hKey);
    ok_long(rc, ERROR_SUCCESS);
    if (rc == ERROR_SUCCESS)
    {
        rc = RegCreateKeyExW(hKey, StaleKey, 0, NULL, 0, KEY_SET_VALUE, NULL, &hStale, NULL);
        ok_long(rc, ERROR_SUCCESS);
        if (rc == ERROR_SUCCESS)
        {
            RegSetValueExW(hStale, L"DeviceInstance", 0, REG_SZ, (const BYTE *)L"ROOT\\ROSTEST_GONE\\0000",
                           sizeof(L"ROOT\\ROSTEST_GONE\\0000"));
            RegCloseKey(hStale);
            Count(&GUID_TestInterface, 0, &Devices, &Interfaces, &Active);
            ok_int(Devices, 1);
            ok_int(Interfaces, 2);
            RegDeleteKeyW(hKey, StaleKey);
        }
        RegCloseKey(hKey);
    }

    ok(SetupDiCallClassInstaller(DIF_REMOVE, Set, &Device), "DIF_REMOVE failed: 0x%lx\n", GetLastError());
    SetupDiDestroyDeviceInfoList(Set);
}
