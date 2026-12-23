/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Device starts and enumerations against a shutdown, user-mode test
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * The system shuts down only once the PnP manager is done with the devices: a
 * start that runs is completed before the drivers are told about the
 * shutdown, and no device is enumerated or started after that (bug #862, a
 * network adapter started after the power IRPs of the restart).
 *
 * The test restarts the machine, so it only runs with the SSDT of
 * PoShutdownPnp.asl. The run on the next boot checks the result.
 */

#include <kmt_test.h>
#include <cfgmgr32.h>

#include "../kmtest/kmtest.h"
#include "PoShutdownPnp.h"

#define PARAMETERS_KEY  L"SYSTEM\\CurrentControlSet\\Services\\" POSHUTDOWNPNP_SERVICE_NAME L"\\Parameters"
#define ENUM_KEY        L"SYSTEM\\CurrentControlSet\\Enum\\"
#define SYSTEM_CLASS    L"{4d36e97d-e325-11ce-bfc1-08002be10318}"

static
ULONG
GetValue(
    _In_ PCWSTR Name)
{
    DWORD Value = 0, Size = sizeof(Value), Type = REG_NONE;
    HKEY Key;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, PARAMETERS_KEY, 0, KEY_QUERY_VALUE, &Key))
        return 0;
    if (RegQueryValueExW(Key, Name, NULL, &Type, (BYTE *)&Value, &Size) || Type != REG_DWORD)
        Value = 0;
    RegCloseKey(Key);
    return Value;
}

static
LONG
SetRestart(VOID)
{
    DWORD Value = 1;
    HKEY Key;
    LONG Error;

    Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, PARAMETERS_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &Key, NULL);
    if (Error)
        return Error;
    Error = RegSetValueExW(Key, POSHUTDOWNPNP_VALUE_RESTART, 0, REG_DWORD, (const BYTE *)&Value, sizeof(Value));
    RegCloseKey(Key);
    return Error;
}

static
LONG
SetString(
    _In_ HKEY Key,
    _In_ PCWSTR Name,
    _In_ PCWSTR Value)
{
    return RegSetValueExW(Key, Name, 0, REG_SZ, (const BYTE *)Value, (DWORD)((wcslen(Value) + 1) * sizeof(WCHAR)));
}

/* Binds an instance to the driver before it is reported, with nothing to install */
static
LONG
PrepareInstance(
    _In_ PCWSTR InstancePath,
    _In_opt_ PCWSTR HardwareId)
{
    WCHAR KeyName[MAX_PATH], Ids[64] = { 0 };
    HKEY Key;
    LONG Error;

    wcscpy(KeyName, ENUM_KEY);
    wcscat(KeyName, InstancePath);
    Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, KeyName, 0, NULL, 0, KEY_SET_VALUE, NULL, &Key, NULL);
    if (Error)
        return Error;
    if (HardwareId)
    {
        wcscpy(Ids, HardwareId);
        RegSetValueExW(Key, L"HardwareID", 0, REG_MULTI_SZ, (const BYTE *)Ids,
                       (DWORD)((wcslen(Ids) + 2) * sizeof(WCHAR)));
    }
    SetString(Key, L"Class", L"System");
    SetString(Key, L"ClassGUID", SYSTEM_CLASS);
    Error = SetString(Key, L"Service", POSHUTDOWNPNP_SERVICE_NAME);
    RegCloseKey(Key);
    return Error;
}

START_TEST(PoShutdownPnp)
{
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    SC_HANDLE Service = NULL;
    DEVINST Root, Bus;
    CONFIGRET Cr;
    ULONG Result;
    DWORD Error;

    Error = KmtCreateService(POSHUTDOWNPNP_SERVICE_NAME, POSHUTDOWNPNP_IMAGE_NAME, NULL, &Service);
    if (Error == ERROR_SERVICE_EXISTS)
        Error = ERROR_SUCCESS;
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error)
        return;

    /* The driver leaves the result of the last boot in the registry */
    Error = KmtStartService(POSHUTDOWNPNP_SERVICE_NAME, &Service);
    trace("Starting the driver: %lu\n", Error);

    if (skip(GetValue(POSHUTDOWNPNP_VALUE_PRESENT), "No PnP shutdown test SSDT in this machine\n"))
        goto Cleanup;

    if (GetValue(POSHUTDOWNPNP_VALUE_ARMED))
    {
        /* The boot after the restart */
        Result = GetValue(POSHUTDOWNPNP_VALUE_RESULT);
        trace("Result 0x%lx\n", Result);
        ok(Result & RESULT_VALID, "The bus was not told about the shutdown\n");
        ok(!(Result & RESULT_STARTING), "The shutdown did not wait for the running device start\n");
        ok(!(Result & RESULT_ENUMERATED), "The bus was enumerated during the shutdown\n");
        goto Cleanup;
    }

    ok_eq_int(PrepareInstance(POSHUTDOWNPNP_CHILD_PATH, NULL), ERROR_SUCCESS);

    Cr = CM_Locate_DevNodeW(&Root, NULL, CM_LOCATE_DEVNODE_NORMAL);
    ok_eq_ulong(Cr, CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        goto Cleanup;

    /* The bus: registry first, as a phantom, so that nothing tries to install it */
    Cr = CM_Create_DevNodeW(&Bus, (DEVINSTID_W)POSHUTDOWNPNP_BUS_ID, Root,
                            CM_CREATE_DEVNODE_GENERATE_ID | CM_CREATE_DEVNODE_PHANTOM);
    ok_eq_ulong(Cr, CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        goto Cleanup;
    ok_eq_ulong(CM_Get_Device_IDW(Bus, InstanceId, RTL_NUMBER_OF(InstanceId), 0), CR_SUCCESS);
    ok_eq_int(PrepareInstance(InstanceId, POSHUTDOWNPNP_BUS_ID), ERROR_SUCCESS);

    ok_eq_int(SetRestart(), ERROR_SUCCESS);
    Cr = CM_Create_DevNodeW(&Bus, InstanceId, Root, 0);
    ok_eq_ulong(Cr, CR_SUCCESS);
    if (Cr == CR_SUCCESS)
        CM_Setup_DevNode(Bus, CM_SETUP_DEVNODE_READY);

    /* The start of the child restarts the machine */
    Sleep(60 * 1000);
    ok(FALSE, "The machine did not restart\n");

Cleanup:
    KmtDeleteService(POSHUTDOWNPNP_SERVICE_NAME, &Service);
}
