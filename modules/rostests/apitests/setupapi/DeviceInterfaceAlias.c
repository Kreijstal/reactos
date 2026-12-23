/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for SetupDiGetDeviceInterfaceAlias, SetupDiOpenDeviceInterfaceW
 *              and the registry key of a device interface
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <apitest.h>

#include <windows.h>
#include <initguid.h>
#include <setupapi.h>
#include <shlwapi.h>
#include <strsafe.h>

DEFINE_GUID(GUID_TestClassA, 0x3f5c1c3a, 0x7a41, 0x4b0e, 0x9d, 0x55, 0x1e, 0x0a, 0x64, 0x2f, 0x7b, 0x01);
DEFINE_GUID(GUID_TestClassB, 0x3f5c1c3a, 0x7a41, 0x4b0e, 0x9d, 0x55, 0x1e, 0x0a, 0x64, 0x2f, 0x7b, 0x02);
DEFINE_GUID(GUID_TestClassC, 0x3f5c1c3a, 0x7a41, 0x4b0e, 0x9d, 0x55, 0x1e, 0x0a, 0x64, 0x2f, 0x7b, 0x03);

static
BOOL
GetInterfacePath(
    _In_ HDEVINFO Set,
    _In_ PSP_DEVICE_INTERFACE_DATA Interface,
    _Out_writes_(MAX_PATH) PWSTR Path)
{
    BYTE Buffer[sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) + MAX_PATH * sizeof(WCHAR)];
    PSP_DEVICE_INTERFACE_DETAIL_DATA_W Detail = (PVOID)Buffer;

    Path[0] = UNICODE_NULL;
    Detail->cbSize = sizeof(*Detail);
    if (!SetupDiGetDeviceInterfaceDetailW(Set, Interface, Detail, sizeof(Buffer), NULL, NULL))
        return FALSE;

    lstrcpynW(Path, Detail->DevicePath, MAX_PATH);
    return TRUE;
}

/* Reads the value back through the registry, to see which key it is in */
static
void
TestKey(
    _In_ HDEVINFO Set,
    _In_ PSP_DEVICE_INTERFACE_DATA Interface,
    _In_z_ PCWSTR Class,
    _In_z_ PCWSTR Reference)
{
    WCHAR Path[MAX_PATH], KeyName[2 * MAX_PATH], Value[32];
    HKEY Key;
    DWORD Size;
    LONG Error;
    PWCHAR p;

    Key = SetupDiOpenDeviceInterfaceRegKey(Set, Interface, 0, KEY_READ);
    ok(Key == INVALID_HANDLE_VALUE, "There is a key before it is created\n");
    if (Key != INVALID_HANDLE_VALUE)
        RegCloseKey(Key);

    Key = SetupDiCreateDeviceInterfaceRegKeyW(Set, Interface, 0, KEY_ALL_ACCESS, NULL, NULL);
    ok(Key != INVALID_HANDLE_VALUE, "Error 0x%lx\n", GetLastError());
    if (Key == INVALID_HANDLE_VALUE)
        return;
    Error = RegSetValueExW(Key, L"Probe", 0, REG_SZ, (const BYTE *)L"test", sizeof(L"test"));
    ok(Error == ERROR_SUCCESS, "Error %ld\n", Error);
    RegCloseKey(Key);

    Key = SetupDiOpenDeviceInterfaceRegKey(Set, Interface, 0, KEY_READ);
    ok(Key != INVALID_HANDLE_VALUE, "Error 0x%lx\n", GetLastError());
    if (Key != INVALID_HANDLE_VALUE)
    {
        Size = sizeof(Value);
        Value[0] = UNICODE_NULL;
        Error = RegQueryValueExW(Key, L"Probe", NULL, NULL, (PBYTE)Value, &Size);
        ok(Error == ERROR_SUCCESS, "Error %ld\n", Error);
        ok_wstr(Value, L"test");
        RegCloseKey(Key);
    }

    if (!GetInterfacePath(Set, Interface, Path))
    {
        ok(FALSE, "No path, error 0x%lx\n", GetLastError());
        return;
    }
    p = wcschr(Path, L'}');
    if (!p)
    {
        ok(FALSE, "No class in %S\n", Path);
        return;
    }
    p[1] = UNICODE_NULL;
    for (p = Path; *p; p++)
    {
        if (*p == L'\\')
            *p = L'#';
    }
    StringCbPrintfW(KeyName, sizeof(KeyName),
             L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses\\%s\\%s\\#%s\\Device Parameters",
             Class, Path, Reference);
    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, KeyName, 0, KEY_READ, &Key);
    ok(Error == ERROR_SUCCESS, "Error %ld for %S\n", Error, KeyName);
    if (Error == ERROR_SUCCESS)
    {
        Error = RegQueryValueExW(Key, L"Probe", NULL, NULL, NULL, NULL);
        ok(Error == ERROR_SUCCESS, "Error %ld\n", Error);
        RegCloseKey(Key);
    }
}

START_TEST(DeviceInterfaceAlias)
{
    SP_DEVINFO_DATA Device = { sizeof(Device) };
    SP_DEVICE_INTERFACE_DATA A = { sizeof(A) }, B = { sizeof(B) }, Plain = { sizeof(Plain) };
    SP_DEVICE_INTERFACE_DATA Alias = { sizeof(Alias) }, Opened = { sizeof(Opened) };
    WCHAR PathA[MAX_PATH], PathB[MAX_PATH], PathPlain[MAX_PATH], Path[MAX_PATH];
    HDEVINFO Set, Other;
    BOOL Ret;

    Set = SetupDiCreateDeviceInfoList(NULL, NULL);
    ok(Set != INVALID_HANDLE_VALUE, "Error 0x%lx\n", GetLastError());

    Ret = SetupDiCreateDeviceInfoW(Set, L"ROOT\\LEGACY_ROSALIAS\\0000", &GUID_TestClassA, NULL, NULL, 0, &Device);
    if (!Ret)
    {
        skip("Can't create a device, error 0x%lx\n", GetLastError());
        SetupDiDestroyDeviceInfoList(Set);
        return;
    }
    Ret = SetupDiRegisterDeviceInfo(Set, &Device, 0, NULL, NULL, NULL);
    ok(Ret, "Error 0x%lx\n", GetLastError());

    Ret = SetupDiCreateDeviceInterfaceW(Set, &Device, &GUID_TestClassA, L"global", 0, &A);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    Ret = SetupDiCreateDeviceInterfaceW(Set, &Device, &GUID_TestClassB, L"global", 0, &B);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    Ret = SetupDiCreateDeviceInterfaceW(Set, &Device, &GUID_TestClassC, NULL, 0, &Plain);
    ok(Ret, "Error 0x%lx\n", GetLastError());

    Ret = GetInterfacePath(Set, &A, PathA) && GetInterfacePath(Set, &B, PathB) && GetInterfacePath(Set, &Plain, PathPlain);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    if (!Ret)
        goto Cleanup;

    TestKey(Set, &A, L"{3F5C1C3A-7A41-4B0E-9D55-1E0A642F7B01}", L"global");
    TestKey(Set, &Plain, L"{3F5C1C3A-7A41-4B0E-9D55-1E0A642F7B03}", L"");

    /* The interface of the other class with the same reference string */
    Ret = SetupDiGetDeviceInterfaceAlias(Set, &A, &GUID_TestClassB, &Alias);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    if (Ret)
    {
        ok(IsEqualGUID(&Alias.InterfaceClassGuid, &GUID_TestClassB), "Wrong class\n");
        ok(GetInterfacePath(Set, &Alias, Path), "Error 0x%lx\n", GetLastError());
        ok(!_wcsicmp(Path, PathB), "Got %S, expected %S\n", Path, PathB);
    }

    /* This one has another reference string */
    Ret = SetupDiGetDeviceInterfaceAlias(Set, &A, &GUID_TestClassC, &Alias);
    ok(!Ret, "There is an alias\n");

    /* A set that has interfaces already finds one of them, and opens others */
    Ret = SetupDiOpenDeviceInterfaceW(Set, PathB, 0, &Opened);
    ok(Ret, "Error 0x%lx\n", GetLastError());

    Other = SetupDiCreateDeviceInfoList(NULL, NULL);
    ok(Other != INVALID_HANDLE_VALUE, "Error 0x%lx\n", GetLastError());
    Ret = SetupDiOpenDeviceInterfaceW(Other, PathA, 0, &Opened);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    ok(!(Opened.Flags & SPINT_ACTIVE), "No driver has enabled it\n");
    Ret = SetupDiOpenDeviceInterfaceW(Other, PathB, 0, &Opened);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    Ret = SetupDiOpenDeviceInterfaceW(Other, PathPlain, 0, &Opened);
    ok(Ret, "Error 0x%lx\n", GetLastError());
    Ret = SetupDiOpenDeviceInterfaceW(Other,
                                      L"\\\\?\\ROOT#NONE#0000#{3f5c1c3a-7a41-4b0e-9d55-1e0a642f7b01}\\global",
                                      0,
                                      &Opened);
    ok(!Ret, "Opened an interface that isn't there\n");
    SetupDiDestroyDeviceInfoList(Other);

Cleanup:
    SetupDiRemoveDevice(Set, &Device);
    SetupDiDestroyDeviceInfoList(Set);

    SHDeleteKeyW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses\\{3F5C1C3A-7A41-4B0E-9D55-1E0A642F7B01}");
    SHDeleteKeyW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses\\{3F5C1C3A-7A41-4B0E-9D55-1E0A642F7B02}");
    SHDeleteKeyW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses\\{3F5C1C3A-7A41-4B0E-9D55-1E0A642F7B03}");
}
