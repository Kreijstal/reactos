/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests restarting the PS/2 devices, the composite battery, and the buses of
 *              RAM disks and software devices
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <windows.h>
#include <winioctl.h>
#include <batclass.h>
#include <setupapi.h>
#include <cfgmgr32.h>

/* Returns the capacity of all batteries together, 0 if there is none */
static ULONG GetBatteryCapacity(void)
{
    BATTERY_QUERY_INFORMATION Query;
    BATTERY_INFORMATION Information;
    ULONG Tag = 0, Wait = 0, Capacity = 0;
    DWORD Returned;
    HANDLE Handle;

    Handle = CreateFileW(L"\\\\.\\CompositeBattery", GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (Handle == INVALID_HANDLE_VALUE)
        return 0;

    if (DeviceIoControl(Handle, IOCTL_BATTERY_QUERY_TAG, &Wait, sizeof(Wait),
                        &Tag, sizeof(Tag), &Returned, NULL) && Tag != 0)
    {
        ZeroMemory(&Query, sizeof(Query));
        Query.BatteryTag = Tag;
        Query.InformationLevel = BatteryInformation;
        if (DeviceIoControl(Handle, IOCTL_BATTERY_QUERY_INFORMATION, &Query, sizeof(Query),
                            &Information, sizeof(Information), &Returned, NULL))
        {
            Capacity = Information.FullChargedCapacity;
        }
    }
    CloseHandle(Handle);
    return Capacity;
}

static BOOL WaitForBatteryCapacity(ULONG Capacity)
{
    int i;

    for (i = 0; i < 50; i++)
    {
        if (GetBatteryCapacity() == Capacity)
            return TRUE;
        Sleep(100);
    }
    return FALSE;
}

static void TestDevice(DEVINST DevInst, PCSTR Id, BOOL MayRefuse)
{
    WCHAR VetoName[MAX_DEVICE_ID_LEN];
    PNP_VETO_TYPE VetoType;
    ULONG Status, Problem;
    CONFIGRET cr;
    int i;

    for (i = 0; i < 3; i++)
    {
        VetoType = PNP_VetoTypeUnknown;
        VetoName[0] = UNICODE_NULL;
        cr = CM_Query_And_Remove_SubTreeW(DevInst, &VetoType, VetoName, _countof(VetoName), CM_REMOVE_NO_RESTART);
        if (MayRefuse && cr == CR_REMOVE_VETOED)
        {
            trace("%s refuses to be removed\n", Id);
        }
        else
        {
            ok(cr == CR_SUCCESS, "%s %d: Removal returned 0x%lx, veto type %d\n", Id, i, cr, VetoType);
            if (cr != CR_SUCCESS)
                return;
        }

        cr = CM_Setup_DevNode(DevInst, CM_SETUP_DEVNODE_READY);
        ok(cr == CR_SUCCESS, "%s %d: CM_Setup_DevNode returned 0x%lx\n", Id, i, cr);

        cr = CM_Get_DevNode_Status(&Status, &Problem, DevInst, 0);
        ok(cr == CR_SUCCESS, "%s %d: CM_Get_DevNode_Status returned 0x%lx\n", Id, i, cr);
        ok((Status & DN_STARTED) && !(Status & DN_HAS_PROBLEM),
           "%s %d: Status 0x%lx, problem %lu\n", Id, i, Status, Problem);
    }
}

START_TEST(RestartSystemDevices)
{
    CHAR Service[64], Id[MAX_DEVICE_ID_LEN];
    ULONG Status, Problem, Capacity;
    SP_DEVINFO_DATA Device;
    HDEVINFO DevInfo;
    DWORD i;

    if (sizeof(PVOID) == 4)
    {
        BOOL Wow64 = FALSE;
        if (IsWow64Process(GetCurrentProcess(), &Wow64) && Wow64)
        {
            skip("A 32-bit program cannot control devices of a 64-bit system\n");
            return;
        }
    }

    DevInfo = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    ok(DevInfo != INVALID_HANDLE_VALUE, "SetupDiGetClassDevsW failed with %lu\n", GetLastError());
    if (DevInfo == INVALID_HANDLE_VALUE)
        return;

    Capacity = GetBatteryCapacity();
    trace("The batteries have a capacity of %lu\n", Capacity);

    Device.cbSize = sizeof(Device);
    for (i = 0; SetupDiEnumDeviceInfo(DevInfo, i, &Device); i++)
    {
        if (!SetupDiGetDeviceRegistryPropertyA(DevInfo, &Device, SPDRP_SERVICE, NULL,
                                               (PBYTE)Service, sizeof(Service), NULL) ||
            !SetupDiGetDeviceInstanceIdA(DevInfo, &Device, Id, sizeof(Id), NULL) ||
            CM_Get_DevNode_Status(&Status, &Problem, Device.DevInst, 0) != CR_SUCCESS ||
            !(Status & DN_STARTED))
        {
            continue;
        }

        if (!_stricmp(Service, "i8042prt"))
        {
            TestDevice(Device.DevInst, Id, FALSE);
        }
        else if (!_stricmp(Service, "CompBatt"))
        {
            /* The power manager follows the batteries, if there are any */
            TestDevice(Device.DevInst, Id, Capacity != 0);
            ok(WaitForBatteryCapacity(Capacity), "The capacity is %lu, it was %lu\n",
               GetBatteryCapacity(), Capacity);
        }
        else if (!_stricmp(Service, "swenum"))
        {
            /* The bus of the software devices cannot be disabled */
            TestDevice(Device.DevInst, Id, TRUE);
        }
        else if (!_stricmp(Service, "RamDisk"))
        {
            /* With a disk on it, it has to stay */
            TestDevice(Device.DevInst, Id, TRUE);
        }
    }
    SetupDiDestroyDeviceInfoList(DevInfo);
}
