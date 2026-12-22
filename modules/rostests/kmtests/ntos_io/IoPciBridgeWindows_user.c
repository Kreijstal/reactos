/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     BARs behind a PCI-to-PCI bridge, user-mode test
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * A bridge forwards to its secondary bus only the I/O and memory ranges of
 * its windows. A device behind it whose BARs the PnP manager has to place
 * (a hot-added one, or one the firmware left unprogrammed) must get them
 * inside those windows, as Windows' pci.sys arbitrates them; pci.sys
 * offered the whole address space instead, and the BARs landed where the
 * bridge does not forward them (bug 1838).
 *
 * Needs a PCI network adapter behind a bridge, e.g. QEMU
 * -device pci-bridge,id=br1,chassis_nr=1 -device e1000,bus=br1,addr=1,...
 * It is disabled, its BARs are cleared as on a hot-added device, it is
 * enabled again and has to come back with its BARs in the bridge's windows.
 *
 * Then the bridge's windows: it has to hold them as its resources, and with
 * the windows closed and its ISA enable set (an rtl8139 behind it as well,
 * -device rtl8139,bus=br1,addr=2,...), pci.sys has to give it windows that
 * hold both adapters, and place their I/O where the bridge forwards it
 * (bug 1860).
 */

#include <kmt_test.h>
#include <winuser.h>
#include <setupapi.h>
#include <cfgmgr32.h>

/* Whether one of the compatible IDs of a PCI device starts with Prefix */
static
BOOLEAN
HasCompatibleId(
    _In_ HDEVINFO DevInfo,
    _In_ PSP_DEVINFO_DATA DevInfoData,
    _In_ PCWSTR Prefix)
{
    WCHAR Ids[512];
    PCWSTR Id;
    DWORD Type;

    ZeroMemory(Ids, sizeof(Ids));
    if (!SetupDiGetDeviceRegistryPropertyW(DevInfo, DevInfoData, SPDRP_COMPATIBLEIDS, &Type,
                                           (PBYTE)Ids, sizeof(Ids) - 2 * sizeof(WCHAR), NULL))
    {
        return FALSE;
    }
    for (Id = Ids; *Id; Id += wcslen(Id) + 1)
    {
        if (_wcsnicmp(Id, Prefix, wcslen(Prefix)) == 0)
            return TRUE;
    }
    return FALSE;
}

/* Whether one of the hardware IDs of a PCI device starts with Prefix */
static
BOOLEAN
HasHardwareId(
    _In_ HDEVINFO DevInfo,
    _In_ PSP_DEVINFO_DATA DevInfoData,
    _In_ PCWSTR Prefix)
{
    WCHAR Ids[512];
    PCWSTR Id;
    DWORD Type;

    ZeroMemory(Ids, sizeof(Ids));
    if (!SetupDiGetDeviceRegistryPropertyW(DevInfo, DevInfoData, SPDRP_HARDWAREID, &Type,
                                           (PBYTE)Ids, sizeof(Ids) - 2 * sizeof(WCHAR), NULL))
    {
        return FALSE;
    }
    for (Id = Ids; *Id; Id += wcslen(Id) + 1)
    {
        if (_wcsnicmp(Id, Prefix, wcslen(Prefix)) == 0)
            return TRUE;
    }
    return FALSE;
}

/* Looks for a PCI-to-PCI bridge and the e1000 network adapter behind one;
 * the adapter need not have a driver yet. Also counts the network adapters
 * behind a bridge */
static
VOID
FindAdapterBehindBridge(
    _Out_ PBOOLEAN BridgeFound,
    _Out_ PBOOLEAN AdapterFound,
    _Out_ PDEVINST DevInst,
    _Out_writes_(MAX_DEVICE_ID_LEN) PWSTR InstanceId,
    _Out_opt_ PDEVINST BridgeDevInst,
    _Out_opt_ PDEVINST Adapters,
    _Out_opt_ PULONG AdapterCount)
{
    SP_DEVINFO_DATA DevInfoData;
    HDEVINFO DevInfo;
    DWORD Bus, Type, i;

    *BridgeFound = FALSE;
    *AdapterFound = FALSE;
    if (AdapterCount)
        *AdapterCount = 0;

    DevInfo = SetupDiGetClassDevsW(NULL, L"PCI", NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    ok(DevInfo != INVALID_HANDLE_VALUE, "SetupDiGetClassDevsW failed with %lu\n", GetLastError());
    if (DevInfo == INVALID_HANDLE_VALUE)
        return;

    DevInfoData.cbSize = sizeof(DevInfoData);
    for (i = 0; SetupDiEnumDeviceInfo(DevInfo, i, &DevInfoData); i++)
    {
        if (HasCompatibleId(DevInfo, &DevInfoData, L"PCI\\CC_0604"))
        {
            *BridgeFound = TRUE;
            if (BridgeDevInst)
                *BridgeDevInst = DevInfoData.DevInst;
            continue;
        }
        if (!HasCompatibleId(DevInfo, &DevInfoData, L"PCI\\CC_02"))
            continue;
        if (!SetupDiGetDeviceRegistryPropertyW(DevInfo, &DevInfoData, SPDRP_BUSNUMBER, &Type,
                                               (PBYTE)&Bus, sizeof(Bus), NULL) ||
            Bus == 0)
        {
            continue;
        }
        if (AdapterCount && *AdapterCount < 4)
            Adapters[(*AdapterCount)++] = DevInfoData.DevInst;
        if (*AdapterFound || !HasHardwareId(DevInfo, &DevInfoData, L"PCI\\VEN_8086&DEV_100E"))
            continue;
        if (CM_Get_Device_IDW(DevInfoData.DevInst, InstanceId, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS)
            continue;

        *DevInst = DevInfoData.DevInst;
        *AdapterFound = TRUE;
    }
    SetupDiDestroyDeviceInfoList(DevInfo);
}

static
BOOLEAN
WaitStarted(
    _In_ DEVINST DevInst,
    _In_ BOOLEAN Started,
    _In_ ULONG Tries)
{
    ULONG Status = 0, Problem = 0, i;
    CONFIGRET Cr = CR_SUCCESS;

    for (i = 0; i < Tries; i++)
    {
        Cr = CM_Get_DevNode_Status(&Status, &Problem, DevInst, 0);
        if (Started ? (Cr == CR_SUCCESS && (Status & DN_STARTED))
                    : (Cr != CR_SUCCESS || !(Status & DN_STARTED)))
        {
            return TRUE;
        }
        Sleep(100);
    }
    trace("Device status: cr %lu, status 0x%lx, problem %lu\n", Cr, Status, Problem);
    return FALSE;
}

START_TEST(IoPciBridgeWindows)
{
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    BOOLEAN BridgeFound, AdapterFound;
    DEVINST DevInst, Bridge = 0, Adapters[4];
    CONFIGRET Cr;
    ULONG i, AdapterCount;

    /* The devices behind a bridge come after the bridge has started */
    for (i = 0; i < 300; i++)
    {
        FindAdapterBehindBridge(&BridgeFound, &AdapterFound, &DevInst, InstanceId,
                                &Bridge, NULL, NULL);
        if (!BridgeFound || AdapterFound)
            break;
        Sleep(100);
    }
    if (!AdapterFound)
    {
        skip(FALSE, "No PCI network adapter behind a bridge\n");
        return;
    }
    trace("Adapter %S\n", InstanceId);

    /* Installed and started; its interrupt comes through the bridge */
    ok(WaitStarted(DevInst, TRUE, 600), "The adapter behind the bridge did not start\n");

    Cr = CM_Disable_DevNode(DevInst, 0);
    ok_eq_ulong(Cr, CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        return;
    ok(WaitStarted(DevInst, FALSE, 100), "Adapter still started\n");

    KmtRunKernelTest("IoPciBridgeBarClear");

    Cr = CM_Enable_DevNode(DevInst, 0);
    ok_eq_ulong(Cr, CR_SUCCESS);
    ok(WaitStarted(DevInst, TRUE, 100), "Adapter not started again\n");

    KmtRunKernelTest("IoPciBridgeBarCheck");

    /* The bridge keeps its windows to itself */
    KmtRunKernelTest("IoPciBridgeReserved");

    /*
     * A bridge whose windows nobody programmed, with the ISA enable set and
     * two adapters behind it, both with an I/O BAR (e.g. QEMU e1000 and
     * rtl8139 behind the pci-bridge): pci.sys has to open windows for them.
     */
    ok(Bridge != 0, "No bridge\n");
    if (!Bridge)
        return;
    Cr = CM_Disable_DevNode(Bridge, 0);
    ok_eq_ulong(Cr, CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        return;
    ok(WaitStarted(Bridge, FALSE, 100), "Bridge still started\n");

    KmtRunKernelTest("IoPciBridgeClose");

    Cr = CM_Enable_DevNode(Bridge, 0);
    ok_eq_ulong(Cr, CR_SUCCESS);
    ok(WaitStarted(Bridge, TRUE, 100), "Bridge not started again\n");

    /* Its children are found again and start in the new windows */
    for (i = 0; i < 300; i++)
    {
        FindAdapterBehindBridge(&BridgeFound, &AdapterFound, &DevInst, InstanceId,
                                NULL, Adapters, &AdapterCount);
        if (AdapterCount >= 2)
            break;
        Sleep(100);
    }
    ok(AdapterCount >= 2, "%lu adapters behind the bridge again, the test needs two\n", AdapterCount);
    for (i = 0; i < AdapterCount; i++)
        ok(WaitStarted(Adapters[i], TRUE, 300), "Adapter %lu behind the bridge did not start\n", i);

    KmtRunKernelTest("IoPciBridgeReopened");
}

/*
 * A network adapter hot-added behind a bridge (QEMU, with the ACPI PCI
 * hot-plug of i440fx: device_add e1000,bus=br1,... once this test has begun)
 * is found and starts in the bridge's windows: the ACPI notification of its
 * slot has to make the bus behind the bridge be enumerated again, not only
 * the root bus (bug 1861).
 *
 * Then it is hot-removed (device_del hpnic once its BARs are assigned): QEMU
 * sends an eject request to its slot and waits for the OS to run the slot's
 * _EJ0. As on Windows, the PnP manager removes the adapter and ejects it
 * (ACPI, which makes its slot ejectable and removable, runs _EJ0), and the
 * device is gone once pci.sys no longer finds it (bug 1862).
 */
START_TEST(IoPciHotplug)
{
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    BOOLEAN BridgeFound, AdapterFound;
    DEVINST DevInst, Bridge = 0, Adapters[4];
    ULONG i, Before, AdapterCount, Capabilities, Size;
    CONFIGRET Cr;

    for (i = 0; i < 300; i++)
    {
        FindAdapterBehindBridge(&BridgeFound, &AdapterFound, &DevInst, InstanceId,
                                &Bridge, Adapters, &Before);
        if (BridgeFound)
            break;
        Sleep(100);
    }
    if (!BridgeFound)
    {
        skip(FALSE, "No PCI-to-PCI bridge\n");
        return;
    }
    trace("%lu adapters behind the bridge, waiting for one to be hot-added\n", Before);

    AdapterCount = Before;
    /* Within the time kmtcdrunner gives a test */
    for (i = 0; i < 600 && AdapterCount <= Before; i++)
    {
        Sleep(100);
        FindAdapterBehindBridge(&BridgeFound, &AdapterFound, &DevInst, InstanceId,
                                NULL, Adapters, &AdapterCount);
    }
    ok(AdapterCount == Before + 1, "%lu adapters behind the bridge after the hot-add, expected %lu\n",
       AdapterCount, Before + 1);
    if (AdapterCount <= Before || !AdapterFound)
        return;

    trace("Hot-added %S\n", InstanceId);
    ok(WaitStarted(DevInst, TRUE, 300), "The hot-added adapter did not start\n");

    KmtRunKernelTest("IoPciBridgeBarCheck");

    /* Its slot has _EJ0 */
    Capabilities = 0;
    Size = sizeof(Capabilities);
    Cr = CM_Get_DevNode_Registry_PropertyW(DevInst, CM_DRP_CAPABILITIES, NULL,
                                           &Capabilities, &Size, 0);
    ok(Cr == CR_SUCCESS, "CM_DRP_CAPABILITIES: cr %lu\n", Cr);
    ok((Capabilities & (CM_DEVCAP_EJECTSUPPORTED | CM_DEVCAP_REMOVABLE)) ==
       (CM_DEVCAP_EJECTSUPPORTED | CM_DEVCAP_REMOVABLE),
       "Capabilities 0x%lx, expected eject supported and removable\n", Capabilities);

    trace("Waiting for the adapter to be hot-removed\n");
    for (i = 0; i < 450 && AdapterCount > Before; i++)
    {
        Sleep(100);
        FindAdapterBehindBridge(&BridgeFound, &AdapterFound, &DevInst, InstanceId,
                                NULL, Adapters, &AdapterCount);
    }
    ok(AdapterCount == Before, "%lu adapters behind the bridge after the hot-remove, expected %lu\n",
       AdapterCount, Before);
    Cr = CM_Locate_DevNodeW(&DevInst, InstanceId, CM_LOCATE_DEVNODE_NORMAL);
    ok(Cr == CR_NO_SUCH_DEVNODE, "Locating the removed adapter: cr %lu, expected CR_NO_SUCH_DEVNODE\n", Cr);
}
