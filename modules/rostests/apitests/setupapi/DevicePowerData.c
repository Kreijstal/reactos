/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test the S->D state mapping in CM_DRP_DEVICE_POWER_DATA
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <cfgmgr32.h>

/* CM_POWER_DATA (ntpoapi.h); the PSDK headers do not have it */
typedef struct _TEST_POWER_DATA
{
    ULONG PD_Size;
    DEVICE_POWER_STATE PD_MostRecentPowerState;
    ULONG PD_Capabilities;
    ULONG PD_D1Latency;
    ULONG PD_D2Latency;
    ULONG PD_D3Latency;
    DEVICE_POWER_STATE PD_PowerStateMapping[PowerSystemMaximum];
    SYSTEM_POWER_STATE PD_DeepestSystemWake;
} TEST_POWER_DATA;

/*
 * IRP_MN_QUERY_CAPABILITIES of every started PCI and USB device maps S0 to D0
 * and S5 to D3 on Windows: a bus driver derives the mapping from its parent
 * bus, and function drivers read the D-IRP for a shutdown from it.
 */
static void
TestDevice(PCWSTR DeviceId)
{
    TEST_POWER_DATA PowerData;
    DEVINST DevInst;
    ULONG Status, Problem, Size, Type;
    CONFIGRET Cr;

    if (CM_Locate_DevNodeW(&DevInst, (DEVINSTID_W)DeviceId, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
        return;
    if (CM_Get_DevNode_Status(&Status, &Problem, DevInst, 0) != CR_SUCCESS ||
        !(Status & DN_STARTED))
    {
        return;
    }

    ZeroMemory(&PowerData, sizeof(PowerData));
    Size = sizeof(PowerData);
    Cr = CM_Get_DevNode_Registry_PropertyW(DevInst, CM_DRP_DEVICE_POWER_DATA, &Type,
                                           &PowerData, &Size, 0);
    ok(Cr == CR_SUCCESS, "%ls: CR %lu\n", DeviceId, Cr);
    if (Cr != CR_SUCCESS)
        return;

    ok(Type == REG_BINARY, "%ls: type %lu\n", DeviceId, Type);
    ok(PowerData.PD_PowerStateMapping[PowerSystemWorking] == PowerDeviceD0,
       "%ls: S0 -> %d\n", DeviceId, PowerData.PD_PowerStateMapping[PowerSystemWorking]);
    ok(PowerData.PD_PowerStateMapping[PowerSystemShutdown] == PowerDeviceD3,
       "%ls: S5 -> %d\n", DeviceId, PowerData.PD_PowerStateMapping[PowerSystemShutdown]);
}

START_TEST(DevicePowerData)
{
    PWSTR List, Id;
    ULONG Length = 0;
    ULONG Tested = 0;
    CONFIGRET Cr;

    Cr = CM_Get_Device_ID_List_SizeW(&Length, NULL, CM_GETIDLIST_FILTER_NONE);
    ok(Cr == CR_SUCCESS, "CM_Get_Device_ID_List_SizeW: CR %lu\n", Cr);
    if (Cr != CR_SUCCESS)
        return;

    List = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (Length + 2) * sizeof(WCHAR));
    if (!List)
    {
        skip("Out of memory\n");
        return;
    }

    Cr = CM_Get_Device_ID_ListW(NULL, List, Length, CM_GETIDLIST_FILTER_NONE);
    ok(Cr == CR_SUCCESS, "CM_Get_Device_ID_ListW: CR %lu\n", Cr);

    for (Id = List; Cr == CR_SUCCESS && *Id; Id += wcslen(Id) + 1)
    {
        if (_wcsnicmp(Id, L"PCI\\", 4) && _wcsnicmp(Id, L"USB\\", 4))
            continue;

        TestDevice(Id);
        Tested++;
    }

    trace("%lu PCI and USB devices\n", Tested);
    ok(Tested > 0, "No PCI device found\n");

    HeapFree(GetProcessHeap(), 0, List);
}
