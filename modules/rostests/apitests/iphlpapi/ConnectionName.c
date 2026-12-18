/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Every IP adapter is a network-class device with a connection name
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <iphlpapi.h>
#include <winreg.h>
#include <strsafe.h>

#define NET_CLASS L"{4D36E972-E325-11CE-BFC1-08002BE10318}"

/* How many instances under Control\Class\{net} carry this NetCfgInstanceId */
static ULONG
CountClassInstances(PCWSTR Guid)
{
    HKEY hClass, hInst;
    WCHAR SubKey[64], Id[64];
    DWORD i, Size, Type;
    ULONG Count = 0;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Class\\" NET_CLASS,
                      0, KEY_READ, &hClass) != ERROR_SUCCESS)
        return 0;

    for (i = 0; ; i++)
    {
        Size = _countof(SubKey);
        if (RegEnumKeyExW(hClass, i, SubKey, &Size, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        if (RegOpenKeyExW(hClass, SubKey, 0, KEY_READ, &hInst) != ERROR_SUCCESS)
            continue;
        Size = sizeof(Id) - sizeof(WCHAR);
        ZeroMemory(Id, sizeof(Id));
        if (RegQueryValueExW(hInst, L"NetCfgInstanceId", NULL, &Type, (PBYTE)Id, &Size) == ERROR_SUCCESS &&
            Type == REG_SZ && _wcsicmp(Id, Guid) == 0)
        {
            Count++;
        }
        RegCloseKey(hInst);
    }
    RegCloseKey(hClass);
    return Count;
}

START_TEST(ConnectionName)
{
    PIP_ADAPTER_INFO Info, p;
    ULONG Size = 0, Adapters = 0;
    DWORD Error;

    Error = GetAdaptersInfo(NULL, &Size);
    if (Error == ERROR_NO_DATA)
    {
        skip("No IP adapters\n");
        return;
    }
    ok(Error == ERROR_BUFFER_OVERFLOW, "GetAdaptersInfo returned %lu\n", Error);
    Info = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!Info)
    {
        skip("Out of memory\n");
        return;
    }
    Error = GetAdaptersInfo(Info, &Size);
    ok(Error == ERROR_SUCCESS, "GetAdaptersInfo returned %lu\n", Error);

    for (p = (Error == ERROR_SUCCESS) ? Info : NULL; p != NULL; p = p->Next)
    {
        WCHAR Guid[64], Path[200], Name[256];
        HKEY hKey;
        DWORD Type, NameSize;
        LONG Result;

        Adapters++;
        StringCchPrintfW(Guid, _countof(Guid), L"%hs", p->AdapterName);
        trace("Adapter %s type %u: %s\n", p->AdapterName, p->Type, p->Description);

        /* netcfg gives every network-class device one class instance and
         * one connection; ipconfig and the connections folder name the
         * adapter by Network\{net}\{NetCfgInstanceId}\Connection\Name. */
        ok(CountClassInstances(Guid) == 1,
           "%s (%s): %lu class instances\n", p->AdapterName, p->Description,
           CountClassInstances(Guid));

        StringCchPrintfW(Path, _countof(Path), L"SYSTEM\\CurrentControlSet\\Control\\Network\\" NET_CLASS L"\\%s\\Connection", Guid);
        Result = RegOpenKeyExW(HKEY_LOCAL_MACHINE, Path, 0, KEY_READ, &hKey);
        ok(Result == ERROR_SUCCESS, "%s (%s): no connection key (%ld)\n",
           p->AdapterName, p->Description, Result);
        if (Result != ERROR_SUCCESS)
            continue;

        ZeroMemory(Name, sizeof(Name));
        NameSize = sizeof(Name) - sizeof(WCHAR);
        Result = RegQueryValueExW(hKey, L"Name", NULL, &Type, (PBYTE)Name, &NameSize);
        ok(Result == ERROR_SUCCESS && Type == REG_SZ && Name[0] != UNICODE_NULL,
           "%s: connection Name result %ld type %lu\n", p->AdapterName, Result, Type);
        trace("  connection name '%ls'\n", Name);
        RegCloseKey(hKey);
    }

    ok(Adapters > 0, "GetAdaptersInfo listed no adapters\n");
    HeapFree(GetProcessHeap(), 0, Info);
}
