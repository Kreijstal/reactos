/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Root-enumerated network devices for the NDIS tests
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>
#include <strsafe.h>

#include "NdisDevice.h"

#define NET_CLASS_GUID      L"{4d36e972-e325-11ce-bfc1-08002be10318}"

static
ULONG
StringSize(
    _In_ PCWSTR String)
{
    return (ULONG)((wcslen(String) + 1) * sizeof(WCHAR));
}

static
VOID
SetString(
    _In_ HKEY Key,
    _In_ PCWSTR Name,
    _In_ PCWSTR Value)
{
    LONG Error = RegSetValueExW(Key, Name, 0, REG_SZ, (const BYTE *)Value,
                                (DWORD)((wcslen(Value) + 1) * sizeof(WCHAR)));
    ok_eq_int(Error, ERROR_SUCCESS);
}

/* What the network class installer writes for an adapter */
static
BOOLEAN
WriteClassKey(
    _In_ const NDIS_TEST_DEVICE *Device)
{
    WCHAR Path[MAX_PATH], Export[64];
    HKEY Key, Linkage;
    DWORD One = 1;
    LONG Error;

    StringCbPrintfW(Path, sizeof(Path), L"SYSTEM\\CurrentControlSet\\Control\\Class\\" NET_CLASS_GUID L"\\%s",
                    Device->ClassInstance);
    StringCbPrintfW(Export, sizeof(Export), L"\\Device\\%s", Device->Guid);

    Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, Path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Key, NULL);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error != ERROR_SUCCESS)
        return FALSE;
    SetString(Key, L"DriverDesc", Device->Description);
    SetString(Key, L"NetCfgInstanceId", Device->Guid);
    RegSetValueExW(Key, L"Characteristics", 0, REG_DWORD, (const BYTE *)&One, sizeof(One));

    Error = RegCreateKeyExW(Key, L"Linkage", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Linkage, NULL);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error == ERROR_SUCCESS)
    {
        SetString(Linkage, L"Export", Export);
        SetString(Linkage, L"RootDevice", Device->Guid);
        RegCloseKey(Linkage);
    }
    RegCloseKey(Key);
    return Error == ERROR_SUCCESS;
}

static
VOID
SetProperty(
    _In_ DEVINST DevInst,
    _In_ ULONG Property,
    _In_ PCWSTR Value,
    _In_ ULONG Length)
{
    CONFIGRET Cr = CM_Set_DevNode_Registry_PropertyW(DevInst, Property, Value, Length, 0);

    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
}

/* FailStart: the start of the device must fail. The PnP manager then keeps the
 * device with a problem, or removes it */
BOOLEAN
InstallNdisDevice(
    _In_ const NDIS_TEST_DEVICE *Device,
    _In_ BOOLEAN FailStart,
    _Out_ DEVINST *DevInst,
    _Out_writes_(MAX_DEVICE_ID_LEN) PWSTR InstanceId)
{
    WCHAR HardwareId[64] = L"", Driver[64];
    ULONG Status = 0, Problem = 0, i;
    DEVINST Root;
    CONFIGRET Cr;

    if (!WriteClassKey(Device))
        return FALSE;

    Cr = CM_Locate_DevNodeW(&Root, NULL, CM_LOCATE_DEVNODE_NORMAL);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        return FALSE;

    /* Registry first, as a phantom: nothing must try to install it */
    Cr = CM_Create_DevNodeW(DevInst, (DEVINSTID_W)Device->Name, Root,
                            CM_CREATE_DEVNODE_GENERATE_ID | CM_CREATE_DEVNODE_PHANTOM);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        return FALSE;
    Cr = CM_Get_Device_IDW(*DevInst, InstanceId, MAX_DEVICE_ID_LEN, 0);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);

    /* A REG_MULTI_SZ of one string */
    StringCbCopyW(HardwareId, sizeof(HardwareId), Device->Name);
    StringCbPrintfW(Driver, sizeof(Driver), NET_CLASS_GUID L"\\%s", Device->ClassInstance);

    SetProperty(*DevInst, CM_DRP_CLASS, L"Net", sizeof(L"Net"));
    SetProperty(*DevInst, CM_DRP_CLASSGUID, NET_CLASS_GUID, sizeof(NET_CLASS_GUID));
    SetProperty(*DevInst, CM_DRP_HARDWAREID, HardwareId, StringSize(HardwareId) + sizeof(WCHAR));
    SetProperty(*DevInst, CM_DRP_DEVICEDESC, Device->Description, StringSize(Device->Description));
    SetProperty(*DevInst, CM_DRP_SERVICE, Device->Name, StringSize(Device->Name));
    SetProperty(*DevInst, CM_DRP_DRIVER, Driver, StringSize(Driver));

    /* Now make it a device and start it */
    Cr = CM_Create_DevNodeW(DevInst, InstanceId, Root, 0);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        return FALSE;
    Cr = CM_Setup_DevNode(*DevInst, CM_SETUP_DEVNODE_READY);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);

    for (i = 0; i < 100; i++)
    {
        Cr = CM_Get_DevNode_Status(&Status, &Problem, *DevInst, 0);
        if (!FailStart && Cr == CR_SUCCESS && (Status & DN_STARTED))
            return TRUE;
        if (FailStart && Cr == CR_SUCCESS && (Status & DN_HAS_PROBLEM) && Problem == CM_PROB_FAILED_START)
            return TRUE;
        if (FailStart && Cr == CR_NO_SUCH_DEVNODE)
            return TRUE;
        Sleep(100);
    }
    ok(FALSE, "Start of the device: cr %lu, status 0x%lx, problem %lu\n", Cr, Status, Problem);
    return FALSE;
}

VOID
RemoveNdisDevice(
    _In_ BOOLEAN StartFailed,
    _In_ DEVINST DevInst,
    _In_ PWSTR InstanceId,
    _Inout_ SC_HANDLE *Service)
{
    PNP_VETO_TYPE VetoType = PNP_VetoTypeUnknown;
    SERVICE_STATUS ServiceStatus = { 0 };
    WCHAR VetoName[MAX_PATH] = L"";
    ULONG Status, Problem, i;
    CONFIGRET Cr;

    Cr = CM_Query_And_Remove_SubTreeW(DevInst, &VetoType, VetoName, RTL_NUMBER_OF(VetoName),
                                      CM_REMOVE_NO_RESTART);
    if (StartFailed && Cr == CR_NO_SUCH_DEVNODE)
        Cr = CR_SUCCESS; /* The PnP manager removed it */
    ok(Cr == CR_SUCCESS, "Removal failed with %lu, veto %d %S\n", Cr, VetoType, VetoName);
    if (Cr != CR_SUCCESS)
        return;

    for (i = 0; i < 50; i++)
    {
        if (CM_Get_DevNode_Status(&Status, &Problem, DevInst, 0) != CR_SUCCESS)
            break;
        Sleep(100);
    }
    Cr = CM_Locate_DevNodeW(&DevInst, InstanceId, CM_LOCATE_DEVNODE_PHANTOM);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    if (Cr == CR_SUCCESS)
    {
        Cr = CM_Uninstall_DevNode(DevInst, 0);
        ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    }

    for (i = 0; i < 50; i++)
    {
        if (QueryServiceStatus(*Service, &ServiceStatus) &&
            ServiceStatus.dwCurrentState == SERVICE_STOPPED)
            break;
        Sleep(100);
    }
    ok(ServiceStatus.dwCurrentState == SERVICE_STOPPED, "Driver not unloaded, state %lu\n",
       ServiceStatus.dwCurrentState);
}
