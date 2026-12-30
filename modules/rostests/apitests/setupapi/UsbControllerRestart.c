/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.0-or-later (https://spdx.org/licenses/LGPL-2.0-or-later)
 * PURPOSE:     Test that a USB controller can be disabled and enabled several times
 * COPYRIGHT:   Copyright 2026 Kreijstal (rainb@tfwno.gf)
 */

#include <apitest.h>
#define WIN32_NO_STATUS
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <ndk/cmfuncs.h>
#include <ndk/rtlfuncs.h>

#define ROUNDS 4

static BOOL HasCompatibleId(HDEVINFO DevInfo, PSP_DEVINFO_DATA Data, PCWSTR Id)
{
    WCHAR Buffer[1024] = { 0 };
    PCWSTR Current;

    if (!SetupDiGetDeviceRegistryPropertyW(DevInfo, Data, SPDRP_COMPATIBLEIDS, NULL,
                                           (PBYTE)Buffer, sizeof(Buffer) - 2 * sizeof(WCHAR), NULL))
        return FALSE;
    for (Current = Buffer; *Current; Current += wcslen(Current) + 1)
    {
        if (!_wcsicmp(Current, Id))
            return TRUE;
    }
    return FALSE;
}

/* Something in use, like the keyboard, can be on the bus */
static BOOL HasUsbDevices(DEVINST Controller)
{
    DEVINST RootHub, Device;

    if (CM_Get_Child(&RootHub, Controller, 0) != CR_SUCCESS)
        return FALSE;
    return CM_Get_Child(&Device, RootHub, 0) == CR_SUCCESS;
}

static BOOL ChangeState(HDEVINFO DevInfo, PSP_DEVINFO_DATA Data, DWORD State)
{
    SP_PROPCHANGE_PARAMS Params = { { sizeof(SP_CLASSINSTALL_HEADER), DIF_PROPERTYCHANGE } };

    Params.StateChange = State;
    Params.Scope = DICS_FLAG_GLOBAL;
    return SetupDiSetClassInstallParamsW(DevInfo, Data, &Params.ClassInstallHeader, sizeof(Params)) &&
           SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, DevInfo, Data);
}

static BOOL IsStarted(DEVINST Device, BOOL Expected)
{
    ULONG Status, Problem, i;
    BOOL Started = !Expected;

    for (i = 0; i < 50 && Started != Expected; i++)
    {
        if (i)
            Sleep(100);
        Started = CM_Get_DevNode_Status(&Status, &Problem, Device, 0) == CR_SUCCESS &&
                  (Status & DN_STARTED) != 0;
    }
    return Started;
}

static void TestRestart(HDEVINFO DevInfo, PSP_DEVINFO_DATA Data)
{
    DEVINST RootHub;
    BOOL Ret;
    ULONG i, Wait;

    for (i = 0; i < ROUNDS; i++)
    {
        Ret = ChangeState(DevInfo, Data, DICS_DISABLE);
        ok(Ret, "Round %lu: disable failed, error 0x%lx\n", i, GetLastError());
        if (!Ret)
            break;
        ok(!IsStarted(Data->DevInst, FALSE), "Round %lu: the disabled controller is started\n", i);

        Ret = ChangeState(DevInfo, Data, DICS_ENABLE);
        ok(Ret, "Round %lu: enable failed, error 0x%lx\n", i, GetLastError());
        ok(IsStarted(Data->DevInst, TRUE), "Round %lu: the enabled controller is not started\n", i);

        for (Wait = 0; Wait < 50; Wait++)
        {
            if (CM_Get_Child(&RootHub, Data->DevInst, 0) == CR_SUCCESS)
                break;
            Sleep(100);
        }
        ok(Wait < 50, "Round %lu: the enabled controller has no root hub\n", i);
        if (Wait < 50)
            ok(IsStarted(RootHub, TRUE), "Round %lu: the root hub is not started\n", i);
    }
}

/* A removed device that is reset starts again with the next enumeration */
static void TestReset(PSP_DEVINFO_DATA Data)
{
    PLUGPLAY_CONTROL_QUERY_REMOVE_DATA Remove = { { 0 } };
    PLUGPLAY_CONTROL_DEVICE_CONTROL_DATA Reset;
    PLUGPLAY_CONTROL_ENUMERATE_DEVICE_DATA Enumerate = { { 0 } };
    WCHAR DeviceId[MAX_DEVICE_ID_LEN], VetoName[MAX_PATH];
    NTSTATUS Status;

    ok_long(CM_Get_Device_IDW(Data->DevInst, DeviceId, _countof(DeviceId), 0), CR_SUCCESS);
    RtlInitUnicodeString(&Remove.DeviceInstance, DeviceId);
    Remove.VetoName = VetoName;
    Remove.NameLength = _countof(VetoName);
    Status = NtPlugPlayControl(PlugPlayControlQueryAndRemoveDevice, &Remove, sizeof(Remove));
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    ok(!IsStarted(Data->DevInst, FALSE), "The removed controller is started\n");

    RtlInitUnicodeString(&Reset.DeviceInstance, DeviceId);
    Status = NtPlugPlayControl(PlugPlayControlResetDevice, &Reset, sizeof(Reset));
    ok_hex(Status, STATUS_SUCCESS);
    RtlInitUnicodeString(&Enumerate.DeviceInstance, L"HTREE\\ROOT\\0");
    Status = NtPlugPlayControl(PlugPlayControlEnumerateDevice, &Enumerate, sizeof(Enumerate));
    ok_hex(Status, STATUS_SUCCESS);
    ok(IsStarted(Data->DevInst, TRUE), "The reset controller is not started\n");
}

START_TEST(UsbControllerRestart)
{
    SP_DEVINFO_DATA Data = { sizeof(Data) };
    HDEVINFO DevInfo;
    ULONG Tested = 0;
    DWORD i;

    DevInfo = SetupDiGetClassDevsW(NULL, L"PCI", NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    ok(DevInfo != INVALID_HANDLE_VALUE, "SetupDiGetClassDevsW failed, error 0x%lx\n", GetLastError());
    if (DevInfo == INVALID_HANDLE_VALUE)
        return;

    for (i = 0; SetupDiEnumDeviceInfo(DevInfo, i, &Data); i++)
    {
        /* EHCI */
        if (!HasCompatibleId(DevInfo, &Data, L"PCI\\CC_0C0320") ||
            !IsStarted(Data.DevInst, TRUE) || HasUsbDevices(Data.DevInst))
            continue;
        TestRestart(DevInfo, &Data);
        TestReset(&Data);
        Tested++;
    }
    if (!Tested)
        skip("No USB 2 controller without devices\n");

    SetupDiDestroyDeviceInfoList(DevInfo);
}
