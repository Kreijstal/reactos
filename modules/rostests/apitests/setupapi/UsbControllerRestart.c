/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.0-or-later (https://spdx.org/licenses/LGPL-2.0-or-later)
 * PURPOSE:     Test that a USB controller can be disabled and enabled several times
 * COPYRIGHT:   Copyright 2026 Kreijstal (rainb@tfwno.gf)
 */

#include <apitest.h>
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <stdio.h>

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
        Tested++;
    }
    if (!Tested)
        skip("No USB 2 controller without devices\n");

    SetupDiDestroyDeviceInfoList(DevInfo);
}
