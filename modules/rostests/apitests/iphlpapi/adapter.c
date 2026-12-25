/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Disabling and enabling a network adapter
 */

#include <apitest.h>
#include "adapter.h"

VOID
ChangeAdapterState(
    _In_ PCWSTR AdapterGuid,
    _In_ DWORD StateChange)
{
    static const GUID NetClass = { 0x4d36e972, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };
    HDEVINFO DevInfo = SetupDiGetClassDevsW(&NetClass, NULL, NULL, DIGCF_PRESENT);
    SP_DEVINFO_DATA Device = { sizeof(Device) };
    SP_PROPCHANGE_PARAMS Params;
    WCHAR Guid[64];
    DWORD i, Size;
    HKEY Key;
    BOOL Found = FALSE;

    ok(DevInfo != INVALID_HANDLE_VALUE, "SetupDiGetClassDevsW failed: %lu\n", GetLastError());
    for (i = 0; !Found && SetupDiEnumDeviceInfo(DevInfo, i, &Device); i++)
    {
        Key = SetupDiOpenDevRegKey(DevInfo, &Device, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
        if (Key == INVALID_HANDLE_VALUE)
            continue;
        Size = sizeof(Guid);
        Found = RegQueryValueExW(Key, L"NetCfgInstanceId", NULL, NULL, (PBYTE)Guid, &Size) == ERROR_SUCCESS &&
                !lstrcmpiW(Guid, AdapterGuid);
        RegCloseKey(Key);
    }
    ok(Found, "No device for %ls\n", AdapterGuid);
    if (Found)
    {
        ZeroMemory(&Params, sizeof(Params));
        Params.ClassInstallHeader.cbSize = sizeof(Params.ClassInstallHeader);
        Params.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
        Params.StateChange = StateChange;
        Params.Scope = DICS_FLAG_GLOBAL;
        ok(SetupDiSetClassInstallParamsW(DevInfo, &Device, &Params.ClassInstallHeader, sizeof(Params)) &&
           SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, DevInfo, &Device),
           "Cannot change the state to %lu: %lu\n", StateChange, GetLastError());
    }
    SetupDiDestroyDeviceInfoList(DevInfo);
}
