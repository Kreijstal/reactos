/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for the description of network adapters
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <winnls.h>
#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include "adapter.h"
#include <stdio.h>

/* The description of the device that has this adapter GUID */
static
BOOL
GetDeviceDescription(
    _In_ PCSTR AdapterName,
    _Out_ PWCHAR Description,
    _In_ DWORD Size)
{
    static const GUID NetClass = { 0x4d36e972, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };
    HDEVINFO DevInfo = SetupDiGetClassDevsW(&NetClass, NULL, NULL, DIGCF_PRESENT);
    SP_DEVINFO_DATA Device = { sizeof(Device) };
    CHAR Guid[64];
    DWORD i, GuidSize;
    HKEY Key;
    BOOL Found = FALSE;

    if (DevInfo == INVALID_HANDLE_VALUE)
        return FALSE;
    for (i = 0; !Found && SetupDiEnumDeviceInfo(DevInfo, i, &Device); i++)
    {
        Key = SetupDiOpenDevRegKey(DevInfo, &Device, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
        if (Key == INVALID_HANDLE_VALUE)
            continue;
        GuidSize = sizeof(Guid);
        Found = RegQueryValueExA(Key, "NetCfgInstanceId", NULL, NULL, (PBYTE)Guid, &GuidSize) == ERROR_SUCCESS &&
                !lstrcmpiA(Guid, AdapterName);
        RegCloseKey(Key);
        if (Found)
        {
            Found = SetupDiGetDeviceRegistryPropertyW(DevInfo, &Device, SPDRP_DEVICEDESC, NULL,
                                                      (PBYTE)Description, Size, NULL);
        }
    }
    SetupDiDestroyDeviceInfoList(DevInfo);
    return Found;
}

START_TEST(AdapterDescription)
{
    PIP_ADAPTER_INFO Info, Adapter;
    WCHAR Expected[256];
    CHAR ExpectedA[256];
    ULONG Size = 0;
    DWORD Error;

    Error = GetAdaptersInfo(NULL, &Size);
    if (Error == ERROR_NO_DATA)
    {
        skip("No network adapter\n");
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
    ok(Error == NO_ERROR, "GetAdaptersInfo returned %lu\n", Error);
    for (Adapter = Error == NO_ERROR ? Info : NULL; Adapter; Adapter = Adapter->Next)
    {
        if (!GetDeviceDescription(Adapter->AdapterName, Expected, sizeof(Expected)))
        {
            skip("No device for %s\n", Adapter->AdapterName);
            continue;
        }
        WideCharToMultiByte(CP_ACP, 0, Expected, -1, ExpectedA, sizeof(ExpectedA), NULL, NULL);
        ExpectedA[MAX_ADAPTER_DESCRIPTION_LENGTH] = ANSI_NULL;
        /* A second adapter of the same kind can have a number behind the name */
        ok(ExpectedA[0] && !strncmp(Adapter->Description, ExpectedA, strlen(ExpectedA)),
           "Adapter %s: description '%s', expected '%s'\n", Adapter->AdapterName, Adapter->Description, ExpectedA);
    }
    HeapFree(GetProcessHeap(), 0, Info);

#if (DLL_EXPORT_VERSION >= 0x600)
    {
        PIP_ADAPTER_ADDRESSES Addresses, Address;
        PMIB_IF_TABLE2 Table;
        CHAR GuidString[64];
        const GUID *Guid;
        ULONG i;

        Size = 0;
        Error = GetAdaptersAddresses(AF_UNSPEC, 0, NULL, NULL, &Size);
        ok(Error == ERROR_BUFFER_OVERFLOW, "GetAdaptersAddresses returned %lu\n", Error);
        Addresses = HeapAlloc(GetProcessHeap(), 0, Size);
        if (!Addresses)
        {
            skip("Out of memory\n");
            return;
        }
        Error = GetAdaptersAddresses(AF_UNSPEC, 0, NULL, Addresses, &Size);
        ok(Error == NO_ERROR, "GetAdaptersAddresses returned %lu\n", Error);
        for (Address = Error == NO_ERROR ? Addresses : NULL; Address; Address = Address->Next)
        {
            if (Address->IfType == IF_TYPE_SOFTWARE_LOOPBACK ||
                !GetDeviceDescription(Address->AdapterName, Expected, sizeof(Expected)))
            {
                continue;
            }
            ok(Expected[0] && !wcsncmp(Address->Description, Expected, wcslen(Expected)),
               "Adapter %s: description '%ls', expected '%ls'\n", Address->AdapterName, Address->Description, Expected);
        }
        HeapFree(GetProcessHeap(), 0, Addresses);

        Error = GetIfTable2(&Table);
        ok(Error == NO_ERROR, "GetIfTable2 returned %lu\n", Error);
        for (i = 0; Error == NO_ERROR && i < Table->NumEntries; i++)
        {
            Guid = &Table->Table[i].InterfaceGuid;
            sprintf(GuidString, "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                    Guid->Data1, Guid->Data2, Guid->Data3, Guid->Data4[0], Guid->Data4[1], Guid->Data4[2],
                    Guid->Data4[3], Guid->Data4[4], Guid->Data4[5], Guid->Data4[6], Guid->Data4[7]);
            if (!GetDeviceDescription(GuidString, Expected, sizeof(Expected)))
                continue;
            ok(!wcsncmp(Table->Table[i].Description, Expected, wcslen(Expected)),
               "Interface %s: description '%ls', expected '%ls'\n", GuidString, Table->Table[i].Description, Expected);
        }
        if (Error == NO_ERROR)
            FreeMibTable(Table);
    }
#endif
}
