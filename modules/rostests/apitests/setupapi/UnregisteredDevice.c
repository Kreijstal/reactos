/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for devices that are created, but never registered, and for their interfaces and properties
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <windows.h>
#include <initguid.h>
#include <setupapi.h>
#include <cfgmgr32.h>

DEFINE_GUID(GUID_TestClass, 0x5b1a7c10, 0x93d2, 0x4d0e, 0xa1, 0x6f, 0x23, 0x71, 0x5e, 0x90, 0xc4, 0x01);
DEFINE_GUID(GUID_TestInterface, 0x5b1a7c10, 0x93d2, 0x4d0e, 0xa1, 0x6f, 0x23, 0x71, 0x5e, 0x90, 0xc4, 0x02);

#define TEST_DEVICE L"ROOT\\ROSUNREGISTERED\\0000"

static BOOL KeyExists(PCWSTR Path)
{
    HKEY hKey;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, Path, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return FALSE;
    RegCloseKey(hKey);
    return TRUE;
}

static UINT CountInterfaces(HDEVINFO Set)
{
    SP_DEVICE_INTERFACE_DATA Data = { sizeof(Data) };
    UINT Count = 0;

    while (SetupDiEnumDeviceInterfaces(Set, NULL, &GUID_TestInterface, Count, &Data))
        Count++;
    return Count;
}

static UINT CountInstalledInterfaces(void)
{
    HDEVINFO Set;
    UINT Count;

    Set = SetupDiGetClassDevsW(&GUID_TestInterface, NULL, NULL, DIGCF_DEVICEINTERFACE);
    ok(Set != INVALID_HANDLE_VALUE, "SetupDiGetClassDevsW: %lu\n", GetLastError());
    if (Set == INVALID_HANDLE_VALUE)
        return 0;
    Count = CountInterfaces(Set);
    SetupDiDestroyDeviceInfoList(Set);
    return Count;
}

static void Test_Unregistered(void)
{
    SP_DEVINFO_DATA Device = { sizeof(Device) };
    WCHAR Id[MAX_DEVICE_ID_LEN];
    HDEVINFO Set;
    HKEY hKey;
    UINT i;

    /* Creating it over and over works, as the list takes it along each time */
    for (i = 0; i < 3; i++)
    {
        Set = SetupDiCreateDeviceInfoList(&GUID_TestClass, NULL);
        ok(Set != INVALID_HANDLE_VALUE, "SetupDiCreateDeviceInfoList: %lu\n", GetLastError());

        ok(SetupDiCreateDeviceInfoW(Set, L"Root\\RosUnregistered\\0000", &GUID_TestClass, NULL, NULL, 0, &Device),
           "Pass %u: SetupDiCreateDeviceInfoW: 0x%lx\n", i, GetLastError());
        ok(KeyExists(L"SYSTEM\\CurrentControlSet\\Enum\\" TEST_DEVICE), "Pass %u: no key\n", i);

        /* Instance IDs are in upper case */
        Id[0] = UNICODE_NULL;
        ok(SetupDiGetDeviceInstanceIdW(Set, &Device, Id, ARRAYSIZE(Id), NULL),
           "Pass %u: SetupDiGetDeviceInstanceIdW: 0x%lx\n", i, GetLastError());
        ok(!wcscmp(Id, TEST_DEVICE), "Pass %u: ID %ls\n", i, Id);

        SetLastError(0xdeadbeef);
        hKey = SetupDiOpenDevRegKey(Set, &Device, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
        ok(hKey == INVALID_HANDLE_VALUE, "Pass %u: there is a driver key\n", i);
        ok(GetLastError() == ERROR_DEVINFO_NOT_REGISTERED, "Pass %u: error 0x%lx\n", i, GetLastError());

        SetupDiDestroyDeviceInfoList(Set);
        ok(!KeyExists(L"SYSTEM\\CurrentControlSet\\Enum\\" TEST_DEVICE), "Pass %u: the device is still there\n", i);
        ok(!KeyExists(L"SYSTEM\\CurrentControlSet\\Enum\\ROOT\\ROSUNREGISTERED"),
           "Pass %u: the key above the device is still there\n", i);
    }
}

static void Test_Registered(void)
{
    SP_DEVICE_INTERFACE_DATA Interface = { sizeof(Interface) };
    SP_DEVINFO_DATA Device = { sizeof(Device) };
    WCHAR Buffer[MAX_DEVICE_ID_LEN];
    HDEVINFO Set;
    HKEY hKey;

    Set = SetupDiCreateDeviceInfoList(&GUID_TestClass, NULL);
    ok(Set != INVALID_HANDLE_VALUE, "SetupDiCreateDeviceInfoList: %lu\n", GetLastError());
    ok(SetupDiCreateDeviceInfoW(Set, TEST_DEVICE, &GUID_TestClass, NULL, NULL, 0, &Device),
       "SetupDiCreateDeviceInfoW: 0x%lx\n", GetLastError());
    ok(SetupDiCreateDeviceInterfaceW(Set, &Device, &GUID_TestInterface, NULL, 0, &Interface),
       "SetupDiCreateDeviceInterfaceW: 0x%lx\n", GetLastError());
    ok(SetupDiCreateDeviceInterfaceW(Set, &Device, &GUID_TestInterface, L"second", 0, &Interface),
       "SetupDiCreateDeviceInterfaceW: 0x%lx\n", GetLastError());
    ok(SetupDiRegisterDeviceInfo(Set, &Device, 0, NULL, NULL, NULL),
       "SetupDiRegisterDeviceInfo: 0x%lx\n", GetLastError());

    /* A registered device without a driver has no driver key */
    SetLastError(0xdeadbeef);
    hKey = SetupDiOpenDevRegKey(Set, &Device, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
    ok(hKey == INVALID_HANDLE_VALUE, "There is a driver key\n");
    ok(GetLastError() == ERROR_KEY_DOES_NOT_EXIST, "Error 0x%lx\n", GetLastError());

    /* A property that the device does not have */
    SetLastError(0xdeadbeef);
    ok(!SetupDiGetDeviceRegistryPropertyW(Set, &Device, SPDRP_HARDWAREID, NULL, (PBYTE)Buffer, sizeof(Buffer), NULL),
       "The device has a hardware ID\n");
    ok(GetLastError() == ERROR_INVALID_DATA, "Error 0x%lx\n", GetLastError());

    /* The drivers can be searched for a device that has a hardware ID, but no compatible IDs */
    ok(SetupDiSetDeviceRegistryPropertyW(Set, &Device, SPDRP_HARDWAREID, (PBYTE)L"ROSUNREGISTERED\0", sizeof(L"ROSUNREGISTERED\0")),
       "SetupDiSetDeviceRegistryPropertyW: 0x%lx\n", GetLastError());
    ok(SetupDiBuildDriverInfoList(Set, &Device, SPDIT_COMPATDRIVER),
       "SetupDiBuildDriverInfoList: 0x%lx\n", GetLastError());

    /* Without data the property is deleted */
    ok(SetupDiSetDeviceRegistryPropertyW(Set, &Device, SPDRP_FRIENDLYNAME, (PBYTE)L"Name", sizeof(L"Name")),
       "SetupDiSetDeviceRegistryPropertyW: 0x%lx\n", GetLastError());
    ok(SetupDiSetDeviceRegistryPropertyW(Set, &Device, SPDRP_FRIENDLYNAME, NULL, 0),
       "SetupDiSetDeviceRegistryPropertyW: 0x%lx\n", GetLastError());
    ok(!SetupDiGetDeviceRegistryPropertyW(Set, &Device, SPDRP_FRIENDLYNAME, NULL, (PBYTE)Buffer, sizeof(Buffer), NULL),
       "The name is still there\n");

    /* Deleting it from the list leaves the interface installed, removing it does not */
    ok_int(CountInterfaces(Set), 2);
    ok_int(CountInstalledInterfaces(), 2);
    ok(SetupDiEnumDeviceInterfaces(Set, NULL, &GUID_TestInterface, 1, &Interface),
       "SetupDiEnumDeviceInterfaces: 0x%lx\n", GetLastError());
    ok(SetupDiRemoveDeviceInterface(Set, &Interface), "SetupDiRemoveDeviceInterface: 0x%lx\n", GetLastError());
    ok(Interface.Flags & SPINT_REMOVED, "Flags 0x%lx\n", Interface.Flags);
    ok_int(CountInstalledInterfaces(), 1);
    ok(SetupDiDeleteDeviceInterfaceData(Set, &Interface),
       "SetupDiDeleteDeviceInterfaceData: 0x%lx\n", GetLastError());
    ok_int(CountInterfaces(Set), 1);
    ok_int(CountInstalledInterfaces(), 1);

    /* A registered device outlives the list */
    SetupDiDestroyDeviceInfoList(Set);
    ok(KeyExists(L"SYSTEM\\CurrentControlSet\\Enum\\" TEST_DEVICE), "The registered device is gone\n");

    Set = SetupDiCreateDeviceInfoList(NULL, NULL);
    ok(SetupDiOpenDeviceInfoW(Set, L"root\\rosunregistered\\0000", NULL, 0, &Device),
       "SetupDiOpenDeviceInfoW: 0x%lx\n", GetLastError());
    ok(SetupDiRemoveDevice(Set, &Device), "SetupDiRemoveDevice: 0x%lx\n", GetLastError());
    SetLastError(0xdeadbeef);
    ok(!SetupDiGetDeviceInstanceIdW(Set, &Device, Buffer, ARRAYSIZE(Buffer), NULL), "The removed device has an ID\n");
    ok(GetLastError() == ERROR_NO_SUCH_DEVINST, "Error 0x%lx\n", GetLastError());
    SetupDiDestroyDeviceInfoList(Set);
    ok(!KeyExists(L"SYSTEM\\CurrentControlSet\\Enum\\" TEST_DEVICE), "The removed device is still there\n");
    ok_int(CountInstalledInterfaces(), 0);
}

START_TEST(UnregisteredDevice)
{
    Test_Unregistered();
    Test_Registered();

    RegDeleteKeyW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses\\{5b1a7c10-93d2-4d0e-a16f-23715e90c402}");
}
