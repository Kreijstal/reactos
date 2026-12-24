/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Queries of devices that are being removed, user-mode test
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * The PnP manager finds the device of a query (CM_Get_DevNode_Status) by a walk
 * through its device tree, and takes a reference to it. Other devices come and
 * go meanwhile. A query must find the device or fail, but it must not bring a
 * device back that is just being deleted: the kernel deleted it twice then
 * (bug #2149, a bugcheck in ObfDereferenceObject after a failed start).
 *
 * Such a reference may outlive the removal. The device is gone for everybody
 * nevertheless once its removal has succeeded, and can be created again.
 */

#include <kmt_test.h>
#include <cfgmgr32.h>
#include <regstr.h>

#include "../kmtest/kmtest.h"

#define DEVICE_ID           L"KmtRemoveQuery"
/* As in IoRemoveQuery.c */
#define HARDWARE_ID         L"KmtRemoveQueryHeld"
#define QUERY_THREADS       4
#define ROUNDS              500

static DEVINST TestDevInst;
static volatile LONG StopQueries;
static volatile LONG Found, Missing, Siblings, OtherErrors;

/* The status of the device that comes and goes */
static
DWORD
WINAPI
StatusThread(
    _In_ PVOID Context)
{
    ULONG Status, Problem;
    CONFIGRET Cr;

    while (!StopQueries)
    {
        Cr = CM_Get_DevNode_Status(&Status, &Problem, TestDevInst, 0);
        if (Cr == CR_SUCCESS)
            InterlockedIncrement(&Found);
        else if (Cr == CR_NO_SUCH_DEVNODE)
            InterlockedIncrement(&Missing);
        else
            InterlockedIncrement(&OtherErrors);
    }
    return 0;
}

/* The devices on the root bus: it is one of them */
static
DWORD
WINAPI
SiblingThread(
    _In_ PVOID Context)
{
    DEVINST Root, DevInst, Next = 0;
    CONFIGRET Cr;

    if (CM_Locate_DevNodeW(&Root, NULL, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
    {
        InterlockedIncrement(&OtherErrors);
        return 0;
    }

    while (!StopQueries)
    {
        Cr = CM_Get_Child(&DevInst, Root, 0);
        while (Cr == CR_SUCCESS && !StopQueries)
        {
            InterlockedIncrement(&Siblings);
            /* It fails after the last one, or if this one is gone */
            Cr = CM_Get_Sibling(&Next, DevInst, 0);
            DevInst = Next;
        }
    }
    return 0;
}

/* Whether a walk over the devices on the root bus finds the device */
static
BOOLEAN
IsOnRootBus(
    _In_ DEVINST Root,
    _In_ PCWSTR InstanceId)
{
    WCHAR Id[MAX_DEVICE_ID_LEN];
    DEVINST DevInst, Next = 0;
    CONFIGRET Cr;

    for (Cr = CM_Get_Child(&DevInst, Root, 0); Cr == CR_SUCCESS; DevInst = Next)
    {
        if (CM_Get_Device_IDW(DevInst, Id, RTL_NUMBER_OF(Id), 0) == CR_SUCCESS &&
            !_wcsicmp(Id, InstanceId))
        {
            return TRUE;
        }
        Cr = CM_Get_Sibling(&Next, DevInst, 0);
    }
    return FALSE;
}

/* Removes the device while the kernel references its PDO, and creates it again */
static
VOID
TestReferencedDevice(
    _In_ DEVINST Root,
    _In_ PWSTR InstanceId)
{
    static const WCHAR HardwareId[] = HARDWARE_ID L"\0";
    PNP_VETO_TYPE VetoType = PNP_VetoTypeUnknown;
    WCHAR VetoName[MAX_PATH] = L"";
    ULONG Status, Problem, i;
    DEVINST DevInst;
    CONFIGRET Cr;

    Cr = CM_Set_DevNode_Registry_PropertyW(TestDevInst, CM_DRP_HARDWAREID, HardwareId,
                                           sizeof(HardwareId), 0);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);

    /* The second time next to the object of the first one */
    for (i = 0; i < 2; i++)
    {
        Cr = CM_Create_DevNodeW(&DevInst, InstanceId, Root, 0);
        ok(Cr == CR_SUCCESS, "Creation %lu failed with %lu\n", i, Cr);
        Cr = CM_Get_DevNode_Status(&Status, &Problem, TestDevInst, 0);
        ok(Cr == CR_SUCCESS, "Status %lu failed with %lu\n", i, Cr);
        ok(IsOnRootBus(Root, InstanceId), "Device %lu is not on the root bus\n", i);

        if (i == 0)
            KmtRunKernelTest("IoRemoveQueryHold");

        Cr = CM_Query_And_Remove_SubTreeW(TestDevInst, &VetoType, VetoName, RTL_NUMBER_OF(VetoName),
                                          CM_REMOVE_NO_RESTART);
        ok(Cr == CR_SUCCESS, "Removal %lu failed with %lu\n", i, Cr);
        Cr = CM_Get_DevNode_Status(&Status, &Problem, TestDevInst, 0);
        ok(Cr == CR_NO_SUCH_DEVNODE, "Status after removal %lu: %lu\n", i, Cr);
        Cr = CM_Locate_DevNodeW(&DevInst, InstanceId, CM_LOCATE_DEVNODE_NORMAL);
        ok(Cr == CR_NO_SUCH_DEVNODE, "Locate after removal %lu: %lu\n", i, Cr);
        ok(!IsOnRootBus(Root, InstanceId), "Removed device %lu is on the root bus\n", i);
    }

    KmtRunKernelTest("IoRemoveQueryRelease");
    Cr = CM_Get_DevNode_Status(&Status, &Problem, TestDevInst, 0);
    ok_eq_ulong(Cr, (ULONG)CR_NO_SUCH_DEVNODE);
}

START_TEST(IoRemoveQuery)
{
    HANDLE Threads[QUERY_THREADS];
    ULONG ConfigFlags = CONFIGFLAG_FAILEDINSTALL, i;
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    PNP_VETO_TYPE VetoType;
    WCHAR VetoName[MAX_PATH];
    DEVINST Root, DevInst;
    CONFIGRET Cr;
    DWORD Wait;

    Cr = CM_Locate_DevNodeW(&Root, NULL, CM_LOCATE_DEVNODE_NORMAL);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        return;

    /* It has no driver, and nothing must look for one */
    Cr = CM_Create_DevNodeW(&TestDevInst, (DEVINSTID_W)DEVICE_ID, Root,
                            CM_CREATE_DEVNODE_GENERATE_ID | CM_CREATE_DEVNODE_PHANTOM);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        return;
    Cr = CM_Get_Device_IDW(TestDevInst, InstanceId, RTL_NUMBER_OF(InstanceId), 0);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    Cr = CM_Set_DevNode_Registry_PropertyW(TestDevInst, CM_DRP_CONFIGFLAGS, &ConfigFlags,
                                           sizeof(ConfigFlags), 0);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);

    TestReferencedDevice(Root, InstanceId);

    for (i = 0; i < QUERY_THREADS; i++)
    {
        Threads[i] = CreateThread(NULL, 0, (i == 0) ? SiblingThread : StatusThread, NULL, 0, NULL);
        ok(Threads[i] != NULL, "CreateThread failed with %lu\n", GetLastError());
    }

    for (i = 0; i < ROUNDS; i++)
    {
        Cr = CM_Create_DevNodeW(&DevInst, InstanceId, Root, 0);
        ok(Cr == CR_SUCCESS, "Round %lu: creation failed with %lu\n", i, Cr);
        if (Cr != CR_SUCCESS)
            break;
        VetoType = PNP_VetoTypeUnknown;
        VetoName[0] = UNICODE_NULL;
        Cr = CM_Query_And_Remove_SubTreeW(DevInst, &VetoType, VetoName, RTL_NUMBER_OF(VetoName),
                                          CM_REMOVE_NO_RESTART);
        ok(Cr == CR_SUCCESS, "Round %lu: removal failed with %lu, veto %d %S\n",
           i, Cr, VetoType, VetoName);
        if (Cr != CR_SUCCESS)
            break;
    }

    InterlockedExchange(&StopQueries, 1);
    for (i = 0; i < QUERY_THREADS; i++)
    {
        if (Threads[i] == NULL)
            continue;
        Wait = WaitForSingleObject(Threads[i], 20000);
        ok_eq_ulong(Wait, (ULONG)WAIT_OBJECT_0);
        CloseHandle(Threads[i]);
    }

    trace("Found %ld times, missing %ld times, %ld siblings\n", Found, Missing, Siblings);
    ok(Found != 0, "The device was never found\n");
    ok(Missing != 0, "The device was never missing\n");
    ok(Siblings != 0, "The root bus has no devices\n");
    ok_eq_long(OtherErrors, 0L);

    Cr = CM_Locate_DevNodeW(&DevInst, InstanceId, CM_LOCATE_DEVNODE_PHANTOM);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    if (Cr == CR_SUCCESS)
    {
        Cr = CM_Uninstall_DevNode(DevInst, 0);
        ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    }
}
