/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests the bus information the ACPI driver reports for its devices
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <windows.h>
#include <setupapi.h>

/* GUID_BUS_TYPE_ACPI */
static const GUID BusTypeAcpi = {
    0xd7b46895, 0x001a, 0x4942, { 0x89, 0x1f, 0xa7, 0xd4, 0x66, 0x10, 0xa8, 0x43 }
};

#define ACPI_BUS_INTERFACE_TYPE 17 /* ACPIBus */

/* The PCI host bridge is a child of \_SB on every ACPI PC */
static BOOL IsPciRootBridge(HDEVINFO DevInfo, PSP_DEVINFO_DATA DevInfoData)
{
    WCHAR Ids[1024];
    PCWSTR Id;

    if (!SetupDiGetDeviceRegistryPropertyW(DevInfo, DevInfoData, SPDRP_HARDWAREID, NULL,
                                           (PBYTE)Ids, sizeof(Ids) - 2 * sizeof(WCHAR), NULL))
    {
        return FALSE;
    }
    Ids[ARRAYSIZE(Ids) - 1] = Ids[ARRAYSIZE(Ids) - 2] = UNICODE_NULL;
    for (Id = Ids; *Id; Id += wcslen(Id) + 1)
    {
        if (!_wcsicmp(Id, L"ACPI\\PNP0A03") || !_wcsicmp(Id, L"ACPI\\PNP0A08"))
            return TRUE;
    }
    return FALSE;
}

START_TEST(AcpiBusInformation)
{
    HDEVINFO DevInfo;
    SP_DEVINFO_DATA DevInfoData = { sizeof(DevInfoData) };
    DWORD Index, Found = 0, BusType, Type;
    GUID BusGuid;
    BOOL Ret;

    DevInfo = SetupDiGetClassDevsW(NULL, L"ACPI", NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    ok(DevInfo != INVALID_HANDLE_VALUE, "SetupDiGetClassDevsW failed: %lu\n", GetLastError());
    if (DevInfo == INVALID_HANDLE_VALUE)
        return;

    for (Index = 0; SetupDiEnumDeviceInfo(DevInfo, Index, &DevInfoData); Index++)
    {
        if (!IsPciRootBridge(DevInfo, &DevInfoData))
            continue;
        Found++;

        BusType = 0xdeadbeef;
        Ret = SetupDiGetDeviceRegistryPropertyW(DevInfo, &DevInfoData, SPDRP_LEGACYBUSTYPE, &Type,
                                                (PBYTE)&BusType, sizeof(BusType), NULL);
        ok(Ret, "SPDRP_LEGACYBUSTYPE failed: %lu\n", GetLastError());
        ok(BusType == ACPI_BUS_INTERFACE_TYPE, "Legacy bus type is %lu\n", BusType);

        ZeroMemory(&BusGuid, sizeof(BusGuid));
        Ret = SetupDiGetDeviceRegistryPropertyW(DevInfo, &DevInfoData, SPDRP_BUSTYPEGUID, &Type,
                                                (PBYTE)&BusGuid, sizeof(BusGuid), NULL);
        ok(Ret, "SPDRP_BUSTYPEGUID failed: %lu\n", GetLastError());
        ok(IsEqualGUID(&BusGuid, &BusTypeAcpi), "Bus type GUID is %s\n", wine_dbgstr_guid(&BusGuid));
    }
    ok(Found == 1, "Found %lu PCI root bridges\n", Found);

    SetupDiDestroyDeviceInfoList(DevInfo);
}
