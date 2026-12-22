/*
 * PROJECT:     ReactOS RPC Subsystem Service
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     UUID initialization.
 * COPYRIGHT:   Copyright 2019 Pierre Schweitzer
 */

/* INCLUDES *****************************************************************/

/* PSDK/NDK Headers */
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <winsvc.h>
#include <ntddndis.h>
#include <stdio.h>

#include <ndk/exfuncs.h>
#include <ntsecapi.h>

#define NDEBUG
#include <debug.h>

#define SEED_BUFFER_SIZE 6

/* FUNCTIONS ****************************************************************/

/* Network adapters: the setup class of every NDIS miniport */
#define NET_CLASS_KEY L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4D36E972-E325-11CE-BFC1-08002BE10318}"

static BOOLEAN
queryAdapterMac(PCWSTR NetCfgInstanceId, UCHAR * MacAddress)
{
    WCHAR DeviceName[MAX_PATH];
    HANDLE Adapter;
    NDIS_OID Oid;
    UCHAR Address[16];
    DWORD Returned;
    BOOL Ret;
    ULONG i;

    /* NDIS names each miniport \Device\{NetCfgInstanceId} */
    if (_snwprintf(DeviceName, ARRAYSIZE(DeviceName), L"\\\\?\\GLOBALROOT\\Device\\%s", NetCfgInstanceId) < 0)
        return FALSE;
    DeviceName[ARRAYSIZE(DeviceName) - 1] = UNICODE_NULL;

    Adapter = CreateFileW(DeviceName, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (Adapter == INVALID_HANDLE_VALUE)
        return FALSE;

    /* The burnt-in address first, the current one if the miniport lacks it */
    Oid = OID_802_3_PERMANENT_ADDRESS;
    Ret = DeviceIoControl(Adapter, IOCTL_NDIS_QUERY_GLOBAL_STATS, &Oid, sizeof(Oid),
                          Address, sizeof(Address), &Returned, NULL);
    if (!Ret || Returned != SEED_BUFFER_SIZE)
    {
        Oid = OID_802_3_CURRENT_ADDRESS;
        Ret = DeviceIoControl(Adapter, IOCTL_NDIS_QUERY_GLOBAL_STATS, &Oid, sizeof(Oid),
                              Address, sizeof(Address), &Returned, NULL);
    }
    CloseHandle(Adapter);
    if (!Ret || Returned != SEED_BUFFER_SIZE)
        return FALSE;

    /* A unicast address only: a multicast one cannot name a node */
    if (Address[0] & 0x01)
        return FALSE;
    for (i = 0; i < SEED_BUFFER_SIZE; i++)
    {
        if (Address[i] != 0)
        {
            RtlCopyMemory(MacAddress, Address, SEED_BUFFER_SIZE);
            return TRUE;
        }
    }
    return FALSE;
}

static BOOLEAN
getMacAddress(UCHAR * MacAddress)
{
    HKEY ClassKey, AdapterKey;
    WCHAR SubKeyName[16], NetCfgInstanceId[64];
    DWORD Index, Size, Type;
    BOOLEAN Found = FALSE;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, NET_CLASS_KEY, 0, KEY_ENUMERATE_SUB_KEYS, &ClassKey) != ERROR_SUCCESS)
        return FALSE;

    /* The first Ethernet adapter that reports a unicast address names the node */
    for (Index = 0; !Found; Index++)
    {
        Size = ARRAYSIZE(SubKeyName);
        if (RegEnumKeyExW(ClassKey, Index, SubKeyName, &Size, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        if (RegOpenKeyExW(ClassKey, SubKeyName, 0, KEY_QUERY_VALUE, &AdapterKey) != ERROR_SUCCESS)
            continue;
        Size = sizeof(NetCfgInstanceId) - sizeof(WCHAR);
        if (RegQueryValueExW(AdapterKey, L"NetCfgInstanceId", NULL, &Type, (PBYTE)NetCfgInstanceId, &Size) == ERROR_SUCCESS &&
            Type == REG_SZ)
        {
            NetCfgInstanceId[Size / sizeof(WCHAR)] = UNICODE_NULL;
            Found = queryAdapterMac(NetCfgInstanceId, MacAddress);
        }
        RegCloseKey(AdapterKey);
    }

    RegCloseKey(ClassKey);
    return Found;
}

static VOID
CookupNodeId(UCHAR * NodeId)
{
    CHAR ComputerName[MAX_COMPUTERNAME_LENGTH + 1];
    CHAR * CurrentChar;
    DWORD Size;
    LARGE_INTEGER PerformanceCount;
    PDWORD NodeBegin, NodeMiddle;
    DWORD dwValue;
    MEMORYSTATUS MemoryStatus;
    LUID Luid;
    WCHAR szSystem[MAX_PATH];
    ULARGE_INTEGER FreeBytesToCaller, TotalBytes, TotalFreeBytes;

    /* Initialize node id */
    memset(NodeId, 0x11, SEED_BUFFER_SIZE * sizeof(UCHAR));

    /* Randomize it with computer name */
    Size = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameA(ComputerName, &Size))
    {
        Size = 0;
        CurrentChar = &ComputerName[0];
        while (*CurrentChar != ANSI_NULL)
        {
            NodeId[Size] ^= *CurrentChar;
            ++CurrentChar;

            /* Don't overflow our NodeId */
            if (++Size >= SEED_BUFFER_SIZE)
            {
                Size = 0;
            }
        }
    }

    /* Now, we'll work directly on DWORD values */
    NodeBegin = (DWORD *)&NodeId[0];
    NodeMiddle = (DWORD *)&NodeId[2];

    /* Randomize with performance counter */
    if (QueryPerformanceCounter(&PerformanceCount))
    {
        *NodeMiddle = *NodeMiddle ^ PerformanceCount.u.HighPart ^ PerformanceCount.u.LowPart;

        dwValue = PerformanceCount.u.HighPart ^ PerformanceCount.u.LowPart ^ *NodeBegin;
    }
    else
    {
        dwValue = *NodeBegin;
    }

    *NodeBegin = *NodeBegin ^ dwValue;
    *NodeMiddle = *NodeMiddle ^ *NodeBegin;

    /* Then, with memory status */
    MemoryStatus.dwLength = sizeof(MemoryStatus);
    GlobalMemoryStatus(&MemoryStatus);

    *NodeBegin = *NodeBegin ^ MemoryStatus.dwMemoryLoad;
    *NodeMiddle = *NodeMiddle ^ MemoryStatus.dwTotalPhys;
    *NodeBegin = *NodeBegin ^ MemoryStatus.dwTotalPageFile ^ MemoryStatus.dwAvailPhys;
    *NodeMiddle = *NodeMiddle ^ MemoryStatus.dwTotalVirtual ^ MemoryStatus.dwAvailPageFile;
    *NodeBegin = *NodeBegin ^ MemoryStatus.dwAvailVirtual;

    /* With a LUID */
    if (AllocateLocallyUniqueId(&Luid))
    {
        *NodeBegin = *NodeBegin ^ Luid.LowPart;
        *NodeMiddle = *NodeMiddle ^ Luid.HighPart;
    }

    /* Get system directory */
    GetSystemDirectoryW(szSystem, ARRAYSIZE(szSystem));

    /* And finally with free disk space */
    if (GetDiskFreeSpaceExW(szSystem, &FreeBytesToCaller, &TotalBytes, &TotalFreeBytes))
    {
        *NodeMiddle ^= FreeBytesToCaller.LowPart ^ TotalFreeBytes.HighPart;
        *NodeMiddle ^= FreeBytesToCaller.HighPart ^ TotalFreeBytes.LowPart;
        *NodeBegin ^= TotalBytes.LowPart ^ TotalFreeBytes.LowPart;
        *NodeBegin ^= TotalBytes.HighPart ^ TotalFreeBytes.HighPart;
    }

    /*
     * Because it was locally generated, force the seed to be local
     * setting this, will trigger the check for validness in the kernel
     * and make the seed local
     */
    NodeId[0] |= 0x80u;
}

VOID DealWithDeviceEvent(VOID)
{
    static BOOLEAN SeededFromMac;
    NTSTATUS Status;
    UCHAR UuidSeed[SEED_BUFFER_SIZE];

    /* A node named by an adapter stays; a generated one is replaced as soon
     * as an adapter arrives (this runs again on every network device arrival) */
    if (SeededFromMac)
        return;

    /* First, try to get a MAC address */
    if (getMacAddress(UuidSeed))
    {
        SeededFromMac = TRUE;
    }
    else
    {
        DPRINT("No network adapter address yet, will generate seed\n");
        CookupNodeId(UuidSeed);
    }

    /* Seed our UUID generator */
    Status = NtSetUuidSeed(UuidSeed);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("NtSetUuidSeed failed with status: %lx\n", Status);
        SeededFromMac = FALSE;
    }
}
