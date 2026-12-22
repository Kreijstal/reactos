/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for where SetupDiInstallDevice puts the values of a .HW section
 * COPYRIGHT:   Copyright 2026 ReactOS Project
 */

#include <apitest.h>

#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <shlwapi.h>

static const GUID TestClass =
    { 0x5b1f6e3a, 0x2d57, 0x4c0e, { 0x9a, 0x41, 0x7e, 0x0c, 0x55, 0x1d, 0x62, 0x90 } };

static const char Inf[] =
    "[Version]\r\n"
    "Signature=\"$Windows NT$\"\r\n"
    "Class=RosHwTest\r\n"
    "ClassGuid={5b1f6e3a-2d57-4c0e-9a41-7e0c551d6290}\r\n"
    "Provider=ReactOS\r\n"
    "DriverVer=12/22/2026,1.0\r\n"
    "[ClassInstall32]\r\n"
    "AddReg=Class.Reg\r\n"
    "[Class.Reg]\r\n"
    "HKR,,,,\"ReactOS .HW test\"\r\n"
    "[Manufacturer]\r\n"
    "ReactOS=Models,NTamd64,NTx86\r\n"
    "[Models]\r\n"
    "\"ReactOS .HW test\"=Install,Root\\RosHwTest\r\n"
    "[Models.NTamd64]\r\n"
    "\"ReactOS .HW test\"=Install,Root\\RosHwTest\r\n"
    "[Models.NTx86]\r\n"
    "\"ReactOS .HW test\"=Install,Root\\RosHwTest\r\n"
    "[Install]\r\n"
    "[Install.Services]\r\n"
    "AddService=,2\r\n"
    "[Install.HW]\r\n"
    "AddReg=Hw.Reg\r\n"
    "[Hw.Reg]\r\n"
    "HKR,,Setting,0x00010001,7\r\n"
    "HKR,Sub\\Key,Value,0x00010001,8\r\n"
    "HKR,Sub,UpperFilters,0x00010001,9\r\n"
    "HKR,,FriendlyName,,\"Friendly\"\r\n"
    "HKR,,LowerFilters,0x00010000,\"rosfilter\"\r\n";

static
LONG
Query(HKEY Key, PCWSTR SubKey, PCWSTR Value, PDWORD Data)
{
    DWORD Size = sizeof(*Data);

    *Data = 0;
    return RegGetValueW(Key, SubKey, Value, RRF_RT_REG_DWORD, NULL, Data, &Size);
}

START_TEST(SetupDiInstallDevice)
{
    static const WCHAR HardwareId[] = L"Root\\RosHwTest\0";
    SP_DEVINFO_DATA Device = { sizeof(Device) };
    SP_DRVINFO_DATA_W Driver = { sizeof(Driver) };
    SP_DEVINSTALL_PARAMS_W Params = { sizeof(Params) };
    WCHAR Directory[MAX_PATH], Path[MAX_PATH], Id[MAX_DEVICE_ID_LEN], KeyName[MAX_PATH + 40];
    HANDLE File;
    HDEVINFO Set;
    HKEY Key;
    DWORD Size, Data;
    LONG Error;
    BOOL Ret;

    GetTempPathW(_countof(Directory), Directory);
    GetTempFileNameW(Directory, L"hwi", 0, Path);
    File = CreateFileW(Path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "Error %lu\n", GetLastError());
    WriteFile(File, Inf, sizeof(Inf) - 1, &Size, NULL);
    CloseHandle(File);

    Ret = SetupDiInstallClassW(NULL, Path, DI_QUIETINSTALL, NULL);
    if (!Ret)
    {
        skip("Cannot install a class: 0x%lx\n", GetLastError());
        DeleteFileW(Path);
        return;
    }

    Set = SetupDiCreateDeviceInfoList(&TestClass, NULL);
    ok(Set != INVALID_HANDLE_VALUE, "Error 0x%lx\n", GetLastError());
    Ret = SetupDiCreateDeviceInfoW(Set, L"RosHwTest", &TestClass, L"ReactOS .HW test", NULL,
                                   DICD_GENERATE_ID, &Device);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    Ret = SetupDiSetDeviceRegistryPropertyW(Set, &Device, SPDRP_HARDWAREID, (const BYTE *)HardwareId,
                                            sizeof(HardwareId));
    ok(Ret, "Error 0x%lx\n", GetLastError());
    Ret = SetupDiRegisterDeviceInfo(Set, &Device, 0, NULL, NULL, NULL);
    ok(Ret, "Error 0x%lx\n", GetLastError());

    Ret = SetupDiGetDeviceInstallParamsW(Set, &Device, &Params);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    Params.Flags |= DI_ENUMSINGLEINF | DI_QUIETINSTALL | DI_DONOTCALLCONFIGMG;
    wcscpy(Params.DriverPath, Path);
    Ret = SetupDiSetDeviceInstallParamsW(Set, &Device, &Params);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    Ret = SetupDiBuildDriverInfoList(Set, &Device, SPDIT_COMPATDRIVER);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    Ret = SetupDiEnumDriverInfoW(Set, &Device, SPDIT_COMPATDRIVER, 0, &Driver);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    Ret = SetupDiSetSelectedDriverW(Set, &Device, &Driver);
    ok(Ret, "Error 0x%lx\n", GetLastError());

    SetLastError(0xdeadbeef);
    Ret = SetupDiInstallDevice(Set, &Device);
    if (!Ret && GetLastError() == ERROR_NO_CATALOG_FOR_OEM_INF)
    {
        skip("The INF has to be signed\n");
        goto Cleanup;
    }
    ok(Ret, "Error 0x%lx\n", GetLastError());

    Ret = SetupDiGetDeviceInstanceIdW(Set, &Device, Id, _countof(Id), NULL);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    _snwprintf(KeyName, _countof(KeyName), L"SYSTEM\\CurrentControlSet\\Enum\\%s", Id);
    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, KeyName, 0, KEY_READ, &Key);
    ok(Error == ERROR_SUCCESS, "Error %ld\n", Error);
    if (Error != ERROR_SUCCESS)
        goto Cleanup;

    /* The section is relative to the Device Parameters */
    Error = Query(Key, L"Device Parameters", L"Setting", &Data);
    ok(Error == ERROR_SUCCESS && Data == 7, "Error %ld, value %lu\n", Error, Data);
    Error = Query(Key, L"Device Parameters\\Sub\\Key", L"Value", &Data);
    ok(Error == ERROR_SUCCESS && Data == 8, "Error %ld, value %lu\n", Error, Data);
    Error = Query(Key, NULL, L"Setting", &Data);
    ok(Error == ERROR_FILE_NOT_FOUND, "Error %ld\n", Error);
    Error = Query(Key, L"Sub\\Key", L"Value", &Data);
    ok(Error == ERROR_FILE_NOT_FOUND, "Error %ld\n", Error);

    /* Device properties are not, but only those without a subkey */
    Error = RegQueryValueExW(Key, L"FriendlyName", NULL, NULL, NULL, NULL);
    ok(Error == ERROR_SUCCESS, "Error %ld\n", Error);
    Error = RegQueryValueExW(Key, L"LowerFilters", NULL, NULL, NULL, NULL);
    ok(Error == ERROR_SUCCESS, "Error %ld\n", Error);
    Error = Query(Key, L"Device Parameters", L"FriendlyName", &Data);
    ok(Error == ERROR_FILE_NOT_FOUND, "Error %ld\n", Error);
    Error = Query(Key, L"Device Parameters\\Sub", L"UpperFilters", &Data);
    ok(Error == ERROR_SUCCESS && Data == 9, "Error %ld, value %lu\n", Error, Data);

    /* What the installation writes itself is still in the enum key */
    Error = RegQueryValueExW(Key, L"ClassGUID", NULL, NULL, NULL, NULL);
    ok(Error == ERROR_SUCCESS, "Error %ld\n", Error);
    RegCloseKey(Key);

Cleanup:
    Ret = SetupDiCallClassInstaller(DIF_REMOVE, Set, &Device);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    SetupDiDestroyDeviceInfoList(Set);
    SHDeleteKeyW(HKEY_LOCAL_MACHINE,
                 L"SYSTEM\\CurrentControlSet\\Control\\Class\\{5b1f6e3a-2d57-4c0e-9a41-7e0c551d6290}");
    DeleteFileW(Path);
}
