/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.0-or-later (https://spdx.org/licenses/LGPL-2.0-or-later)
 * PURPOSE:     Test that a started device runs with the driver that was installed for it
 * COPYRIGHT:   Copyright 2026 Kreijstal (rainb@tfwno.gf)
 */

#include <apitest.h>
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <winsvc.h>

/*
 * A device that may run without a function driver, like a processor, is started
 * before its driver is installed. The installation has to start it again, or the
 * driver is not even loaded.
 */
START_TEST(StartedDeviceService)
{
    SP_DEVINFO_DATA Data = { sizeof(Data) };
    WCHAR Service[MAX_SERVICE_NAME_LEN], Id[MAX_DEVICE_ID_LEN];
    ULONG Status, Problem, Index, Checked = 0;
    SERVICE_STATUS ServiceStatus;
    SC_HANDLE Manager, Handle;
    HDEVINFO DevInfo;
    DWORD Type;

    /* The devices found by the boot are installed in the background */
    ok(CMP_WaitNoPendingInstallEvents(120000) == WAIT_OBJECT_0, "Devices are still being installed\n");

    Manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    ok(Manager != NULL, "OpenSCManagerW failed with error %lu\n", GetLastError());
    DevInfo = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    ok(DevInfo != INVALID_HANDLE_VALUE, "SetupDiGetClassDevsW failed with error %lu\n", GetLastError());
    if (Manager == NULL || DevInfo == INVALID_HANDLE_VALUE)
        goto Cleanup;

    for (Index = 0; SetupDiEnumDeviceInfo(DevInfo, Index, &Data); Index++)
    {
        if (CM_Get_DevNode_Status(&Status, &Problem, Data.DevInst, 0) != CR_SUCCESS ||
            !(Status & DN_STARTED) || (Status & (DN_HAS_PROBLEM | DN_NEED_RESTART)))
        {
            continue;
        }

        if (!SetupDiGetDeviceRegistryPropertyW(DevInfo, &Data, SPDRP_SERVICE, &Type,
                                               (PBYTE)Service, sizeof(Service), NULL) ||
            Type != REG_SZ || Service[0] == UNICODE_NULL)
        {
            continue;
        }

        /* Drivers built into the kernel are no services */
        Handle = OpenServiceW(Manager, Service, SERVICE_QUERY_STATUS);
        if (Handle == NULL)
            continue;

        if (!SetupDiGetDeviceInstanceIdW(DevInfo, &Data, Id, ARRAYSIZE(Id), NULL))
            Id[0] = UNICODE_NULL;

        ZeroMemory(&ServiceStatus, sizeof(ServiceStatus));
        ok(QueryServiceStatus(Handle, &ServiceStatus), "%S: QueryServiceStatus failed with error %lu\n",
           Service, GetLastError());
        ok(ServiceStatus.dwCurrentState == SERVICE_RUNNING, "%S is started, but its driver %S is in state %lu\n",
           Id, Service, ServiceStatus.dwCurrentState);
        CloseServiceHandle(Handle);
        Checked++;
    }
    trace("%lu devices of %lu have a driver\n", Checked, Index);
    ok(Checked != 0, "No device has a driver\n");

Cleanup:
    if (DevInfo != INVALID_HANDLE_VALUE)
        SetupDiDestroyDeviceInfoList(DevInfo);
    if (Manager != NULL)
        CloseServiceHandle(Manager);
}
