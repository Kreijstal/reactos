/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for SetupDiSetClassInstallParamsA/W
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <regstr.h>
#include <strsafe.h>

typedef BOOL (WINAPI *PSET_PARAMS)(HDEVINFO, PSP_DEVINFO_DATA, PSP_CLASSINSTALL_HEADER, DWORD);

static const GUID GUID_DEVCLASS_SAMPLE = {
    0x4d36e978, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 }
};

static
DWORD
GetFlags(
    _In_ HDEVINFO DevInfo,
    _In_ PSP_DEVINFO_DATA DevInfoData)
{
    SP_DEVINSTALL_PARAMS_W InstallParams = { sizeof(InstallParams) };

    ok(SetupDiGetDeviceInstallParamsW(DevInfo, DevInfoData, &InstallParams),
       "SetupDiGetDeviceInstallParamsW failed: %lu\n", GetLastError());
    return InstallParams.Flags;
}

static
void
TestSetParams(
    _In_ PSET_PARAMS SetParams,
    _In_ PCSTR Name,
    _In_ HDEVINFO DevInfo,
    _In_ PSP_DEVINFO_DATA DevInfoData)
{
    SP_PROPCHANGE_PARAMS Params;
    BOOL Ret;

    ZeroMemory(&Params, sizeof(Params));
    Params.ClassInstallHeader.cbSize = sizeof(Params.ClassInstallHeader);
    Params.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
    Params.StateChange = DICS_PROPCHANGE;
    Params.Scope = DICS_FLAG_CONFIGSPECIFIC;

    Ret = SetParams(DevInfo, DevInfoData, &Params.ClassInstallHeader, sizeof(Params));
    ok(Ret, "%s: failed, error %lu\n", Name, GetLastError());
    ok(GetFlags(DevInfo, DevInfoData) & DI_CLASSINSTALLPARAMS, "%s: DI_CLASSINSTALLPARAMS is not set\n", Name);

    Ret = SetParams(DevInfo, DevInfoData, NULL, 0);
    ok(Ret, "%s: clearing failed, error %lu\n", Name, GetLastError());
    ok(!(GetFlags(DevInfo, DevInfoData) & DI_CLASSINSTALLPARAMS), "%s: DI_CLASSINSTALLPARAMS is set\n", Name);

    SetLastError(0xdeadbeef);
    Ret = SetParams(DevInfo, DevInfoData, &Params.ClassInstallHeader, sizeof(Params) - 1);
    ok(!Ret && GetLastError() == ERROR_INVALID_PARAMETER, "%s: got %d, error %lu\n", Name, Ret, GetLastError());

    Params.ClassInstallHeader.cbSize = sizeof(Params);
    SetLastError(0xdeadbeef);
    Ret = SetParams(DevInfo, DevInfoData, &Params.ClassInstallHeader, sizeof(Params));
    ok(!Ret && GetLastError() == ERROR_INVALID_USER_BUFFER, "%s: got %d, error %lu\n", Name, Ret, GetLastError());
}

/* Disables two devices that do not exist in the current hardware profile, and checks the registry */
static
void
TestConfigSpecific(
    _In_ HDEVINFO DevInfo)
{
    SP_DEVINFO_DATA Device = { sizeof(Device) };
    SP_PROPCHANGE_PARAMS Params;
    WCHAR Id[MAX_DEVICE_ID_LEN], Path[MAX_PATH + MAX_DEVICE_ID_LEN];
    DWORD Flags, Size;
    HKEY Key;
    LONG Error;
    int i;

    for (i = 0; i < 2; i++)
    {
        if (!SetupDiCreateDeviceInfoW(DevInfo, L"ApitestConfigSpecific", &GUID_DEVCLASS_SAMPLE,
                                      NULL, NULL, DICD_GENERATE_ID, &Device) ||
            !SetupDiRegisterDeviceInfo(DevInfo, &Device, 0, NULL, NULL, NULL))
        {
            skip("Device %d: cannot create it, error %lu\n", i, GetLastError());
            return;
        }

        SetLastError(0xdeadbeef);
        Key = SetupDiOpenDevRegKey(DevInfo, &Device, DICS_FLAG_CONFIGSPECIFIC, 0, DIREG_DEV, KEY_READ);
        ok(Key == INVALID_HANDLE_VALUE, "Device %d: got key %p\n", i, Key);

        ZeroMemory(&Params, sizeof(Params));
        Params.ClassInstallHeader.cbSize = sizeof(Params.ClassInstallHeader);
        Params.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
        Params.StateChange = DICS_DISABLE;
        Params.Scope = DICS_FLAG_CONFIGSPECIFIC;
        ok(SetupDiSetClassInstallParamsW(DevInfo, &Device, &Params.ClassInstallHeader, sizeof(Params)),
           "Device %d: SetupDiSetClassInstallParamsW failed: %lu\n", i, GetLastError());

        /* It cannot stop a device that is not there, but it has to note the new state */
        SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, DevInfo, &Device);

        ok(SetupDiGetDeviceInstanceIdW(DevInfo, &Device, Id, _countof(Id), NULL),
           "Device %d: SetupDiGetDeviceInstanceIdW failed: %lu\n", i, GetLastError());
        StringCbPrintfW(Path, sizeof(Path),
                        L"SYSTEM\\CurrentControlSet\\Hardware Profiles\\Current\\System\\CurrentControlSet\\Enum\\%s", Id);
        Flags = 0xdeadbeef;
        Size = sizeof(Flags);
        Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, Path, 0, KEY_READ, &Key);
        ok(Error == ERROR_SUCCESS, "Device %d: cannot open %ls, error %ld\n", i, Path, Error);
        if (Error == ERROR_SUCCESS)
        {
            Error = RegQueryValueExW(Key, L"CSConfigFlags", NULL, NULL, (PBYTE)&Flags, &Size);
            ok(Error == ERROR_SUCCESS && Flags == CSCONFIGFLAG_DISABLED,
               "Device %d: error %ld, flags 0x%lx\n", i, Error, Flags);
            RegCloseKey(Key);
            RegDeleteKeyW(HKEY_LOCAL_MACHINE, Path);
        }

        ok(SetupDiRemoveDevice(DevInfo, &Device), "Device %d: SetupDiRemoveDevice failed: %lu\n", i, GetLastError());
    }
}

START_TEST(SetupDiSetClassInstallParams)
{
    HDEVINFO DevInfo;
    SP_DEVINFO_DATA DevInfoData = { sizeof(DevInfoData) };

    DevInfo = SetupDiCreateDeviceInfoList(&GUID_DEVCLASS_SAMPLE, NULL);
    ok(DevInfo != INVALID_HANDLE_VALUE, "SetupDiCreateDeviceInfoList failed: %lu\n", GetLastError());
    if (DevInfo == INVALID_HANDLE_VALUE)
        return;

    if (SetupDiCreateDeviceInfoW(DevInfo, L"ApitestInstallParams", &GUID_DEVCLASS_SAMPLE,
                                 NULL, NULL, DICD_GENERATE_ID, &DevInfoData))
    {
        TestSetParams(SetupDiSetClassInstallParamsW, "W", DevInfo, &DevInfoData);
        TestSetParams(SetupDiSetClassInstallParamsA, "A", DevInfo, &DevInfoData);
        TestConfigSpecific(DevInfo);
    }
    else
    {
        skip("SetupDiCreateDeviceInfoW failed: %lu\n", GetLastError());
    }

    SetupDiDestroyDeviceInfoList(DevInfo);
}
