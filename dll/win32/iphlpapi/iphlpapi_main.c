/*
 * iphlpapi dll implementation
 *
 * Copyright (C) 2003 Juan Lang
 *               2018 Pierre Schweitzer
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#define DEBUG

#include <config.h>
#include "iphlpapi_private.h"
#include <strsafe.h>
#include <psapi.h>

WINE_DEFAULT_DEBUG_CHANNEL(iphlpapi);

typedef struct _NAME_SERVER_LIST_CONTEXT {
    ULONG uSizeAvailable;
    ULONG uSizeRequired;
    PIP_PER_ADAPTER_INFO pData;
    UINT NumServers;
    IP_ADDR_STRING *pLastAddr;
} NAME_SERVER_LIST_CONTEXT, *PNAME_SERVER_LIST_CONTEXT;

BOOL WINAPI DllMain (HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
  switch (fdwReason) {
    case DLL_PROCESS_ATTACH:
      DisableThreadLibraryCalls( hinstDLL );
      interfaceMapInit();
      break;

    case DLL_PROCESS_DETACH:
      interfaceMapFree();
      break;
  }
  return TRUE;
}

/******************************************************************
 *    AddIPAddress (IPHLPAPI.@)
 *
 * PARAMS
 *  Address [In]
 *  IpMask [In]
 *  IfIndex [In]
 *  NTEContext [In/Out]
 *  NTEInstance [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI AddIPAddress(IPAddr Address, IPMask Netmask, DWORD IfIndex, PULONG NteContext, PULONG NteInstance)
{
    return RtlNtStatusToDosError(addIPAddress(Address, Netmask, IfIndex, NteContext, NteInstance));
}

DWORD getInterfaceGatewayByIndex(DWORD index)
{
    DWORD ndx, retVal = 0;
    RouteTable *table = getRouteTable();
    if (!table) return 0;

    for (ndx = 0; ndx < table->numRoutes; ndx++)
    {
        if ((table->routes[ndx].ifIndex == (index)) && (table->routes[ndx].dest == 0))
            retVal = table->routes[ndx].gateway;
    }
    HeapFree(GetProcessHeap(), 0, table);
    return retVal;
}

static BOOL
guidFromInterfaceName(const BYTE *Name, ULONG NameLength, GUID *InterfaceGuid);

/*
 * The LUID of an interface. A network adapter has the one the network
 * class installer gave it, as on Windows: its *IfType and NetLuidIndex,
 * kept in its software key. Other interfaces, and adapters installed
 * without one, are known by their type and interface index.
 */
VOID
luidFromInterface(DWORD Index, DWORD Type, const BYTE *Name, ULONG NameLength, PNET_LUID InterfaceLuid)
{
    WCHAR GuidString[MAX_ADAPTER_NAME_LENGTH], KeyName[32], Value[64];
    DWORD KeyIndex, Length, ValueType, Size, LuidIndex, IfType;
    HKEY ClassKey, Key;
    GUID Guid;

    InterfaceLuid->Value = 0;
    InterfaceLuid->Info.NetLuidIndex = Index;
    InterfaceLuid->Info.IfType = Type;

    if (!guidFromInterfaceName(Name, NameLength, &Guid))
        return;
    StringCchPrintfW(GuidString, ARRAYSIZE(GuidString),
                     L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                     Guid.Data1, Guid.Data2, Guid.Data3, Guid.Data4[0], Guid.Data4[1],
                     Guid.Data4[2], Guid.Data4[3], Guid.Data4[4], Guid.Data4[5],
                     Guid.Data4[6], Guid.Data4[7]);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4D36E972-E325-11CE-BFC1-08002BE10318}",
                      0, KEY_ENUMERATE_SUB_KEYS, &ClassKey) != ERROR_SUCCESS)
        return;

    for (KeyIndex = 0; ; KeyIndex++)
    {
        Length = ARRAYSIZE(KeyName);
        if (RegEnumKeyExW(ClassKey, KeyIndex, KeyName, &Length, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        if (RegOpenKeyExW(ClassKey, KeyName, 0, KEY_QUERY_VALUE, &Key) != ERROR_SUCCESS)
            continue;

        ZeroMemory(Value, sizeof(Value));
        Size = sizeof(Value) - sizeof(WCHAR);
        if (RegQueryValueExW(Key, L"NetCfgInstanceId", NULL, &ValueType, (PBYTE)Value, &Size) != ERROR_SUCCESS ||
            ValueType != REG_SZ || _wcsicmp(Value, GuidString))
        {
            RegCloseKey(Key);
            continue;
        }

        Size = sizeof(LuidIndex);
        if (RegQueryValueExW(Key, L"NetLuidIndex", NULL, &ValueType, (PBYTE)&LuidIndex, &Size) == ERROR_SUCCESS &&
            ValueType == REG_DWORD && LuidIndex != 0)
        {
            Size = sizeof(IfType);
            if (RegQueryValueExW(Key, L"*IfType", NULL, &ValueType, (PBYTE)&IfType, &Size) != ERROR_SUCCESS ||
                ValueType != REG_DWORD)
            {
                IfType = IF_TYPE_ETHERNET_CSMACD;
            }
            InterfaceLuid->Info.NetLuidIndex = LuidIndex;
            InterfaceLuid->Info.IfType = IfType;
        }
        RegCloseKey(Key);
        break;
    }
    RegCloseKey(ClassKey);
}

/* The name of an interface in tcpip, which is the GUID of an adapter.
 * wszName is the name of the device: \DEVICE\TCPIP_{GUID} */
static ULONG
tcpipNameFromRow(const MIB_IFROW *Row, CHAR Name[MAX_ADAPTER_NAME_LENGTH])
{
    static const WCHAR Prefix[] = L"\\DEVICE\\TCPIP_";
    PCWSTR DeviceName = Row->wszName;
    int Length;

    if (!_wcsnicmp(DeviceName, Prefix, ARRAYSIZE(Prefix) - 1))
        DeviceName += ARRAYSIZE(Prefix) - 1;
    Length = WideCharToMultiByte(CP_ACP, 0, DeviceName, -1, Name, MAX_ADAPTER_NAME_LENGTH, NULL, NULL);
    if (Length <= 0)
    {
        Name[0] = ANSI_NULL;
        return 0;
    }
    return Length - 1;
}

static VOID
luidFromMibIfRow(const MIB_IFROW *Row, PNET_LUID InterfaceLuid)
{
    CHAR Name[MAX_ADAPTER_NAME_LENGTH];
    ULONG Length = tcpipNameFromRow(Row, Name);

    luidFromInterface(Row->dwIndex, Row->dwType, (const BYTE *)Name, Length, InterfaceLuid);
}

static DWORD
getInterfaceInfoForLuid(const NET_LUID *InterfaceLuid, IFInfo *IfInfo)
{
    PMIB_IFTABLE table;
    HANDLE tcpFile;
    NTSTATUS status;
    NET_LUID luid;
    ULONG size = 0;
    DWORD i, index = 0;
    BOOL found = FALSE;

    if (!InterfaceLuid || !IfInfo || InterfaceLuid->Value == 0)
        return ERROR_INVALID_PARAMETER;

    /* Find the interface with that LUID */
    if (GetIfTable(NULL, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER)
        return ERROR_NOT_FOUND;
    table = HeapAlloc(GetProcessHeap(), 0, size);
    if (!table)
        return ERROR_NOT_ENOUGH_MEMORY;
    if (GetIfTable(table, &size, FALSE) == NO_ERROR)
    {
        for (i = 0; i < table->dwNumEntries && !found; i++)
        {
            luidFromMibIfRow(&table->table[i], &luid);
            if (luid.Value == InterfaceLuid->Value)
            {
                index = table->table[i].dwIndex;
                found = TRUE;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, table);
    if (!found)
        return ERROR_NOT_FOUND;

    status = openTcpFile(&tcpFile, FILE_READ_DATA);
    if (!NT_SUCCESS(status))
        return RtlNtStatusToDosError(status);

    status = getInterfaceInfoByIndex(tcpFile, index, IfInfo);
    closeTcpFile(tcpFile);
    if (!NT_SUCCESS(status))
        return ERROR_NOT_FOUND;

    return NO_ERROR;
}

static DWORD
interfaceNameFromRow(const MIB_IFROW *Row, PWSTR InterfaceName, SIZE_T Length)
{
    WCHAR fallback[16];
    PWSTR name = fallback;
    WCHAR converted[IF_MAX_STRING_SIZE + 1];
    SIZE_T required;
    int convertedLength;
    CHAR tcpipName[MAX_ADAPTER_NAME_LENGTH];
    ULONG nameLength;

    if (!InterfaceName || !Length || Length > IF_MAX_STRING_SIZE + 1)
        return ERROR_INVALID_PARAMETER;

    nameLength = tcpipNameFromRow(Row, tcpipName);
    if (nameLength)
    {
        convertedLength = MultiByteToWideChar(CP_ACP,
                                              0,
                                              tcpipName,
                                              nameLength,
                                              converted,
                                              IF_MAX_STRING_SIZE);
        if (convertedLength > 0)
        {
            converted[convertedLength] = UNICODE_NULL;
            name = converted;
        }
    }

    if (name == fallback)
        StringCchPrintfW(fallback, _countof(fallback), L"if%lu", Row->dwIndex);

    required = wcslen(name) + 1;
    if (Length < required)
    {
        InterfaceName[0] = UNICODE_NULL;
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    StringCchCopyW(InterfaceName, Length, name);
    return NO_ERROR;
}

DWORD WINAPI ConvertInterfaceIndexToLuid(NET_IFINDEX InterfaceIndex,
                                         PNET_LUID InterfaceLuid)
{
    HANDLE tcpFile;
    IFInfo ifInfo;
    NTSTATUS status;

    TRACE("InterfaceIndex %lu, InterfaceLuid %p\n", InterfaceIndex, InterfaceLuid);

    if (!InterfaceLuid)
        return ERROR_INVALID_PARAMETER;

    InterfaceLuid->Value = 0;

    status = openTcpFile(&tcpFile, FILE_READ_DATA);
    if (!NT_SUCCESS(status))
        return RtlNtStatusToDosError(status);

    status = getInterfaceInfoByIndex(tcpFile, InterfaceIndex, &ifInfo);
    closeTcpFile(tcpFile);
    if (!NT_SUCCESS(status))
        return ERROR_FILE_NOT_FOUND;

    luidFromInterface(ifInfo.if_info.ent.if_index, ifInfo.if_info.ent.if_type,
                      ifInfo.if_info.ent.if_descr, ifInfo.if_info.ent.if_descrlen,
                      InterfaceLuid);
    return NO_ERROR;
}

DWORD WINAPI ConvertInterfaceLuidToIndex(const NET_LUID *InterfaceLuid,
                                         PNET_IFINDEX InterfaceIndex)
{
    IFInfo ifInfo;
    DWORD ret;

    TRACE("InterfaceLuid %p, InterfaceIndex %p\n", InterfaceLuid, InterfaceIndex);

    if (!InterfaceLuid || !InterfaceIndex)
        return ERROR_INVALID_PARAMETER;

    *InterfaceIndex = 0;
    ret = getInterfaceInfoForLuid(InterfaceLuid, &ifInfo);
    if (ret != NO_ERROR)
        return ret == ERROR_NOT_FOUND ? ERROR_FILE_NOT_FOUND : ret;

    *InterfaceIndex = ifInfo.if_info.ent.if_index;
    return NO_ERROR;
}

DWORD WINAPI ConvertInterfaceLuidToNameW(const NET_LUID *InterfaceLuid,
                                         PWSTR InterfaceName,
                                         SIZE_T Length)
{
    IFInfo ifInfo;
    MIB_IFROW row;
    DWORD ret;

    TRACE("InterfaceLuid %p, InterfaceName %p, Length %lu\n",
          InterfaceLuid, InterfaceName, (ULONG)Length);

    if (!InterfaceLuid || !InterfaceName)
        return ERROR_INVALID_PARAMETER;

    ret = getInterfaceInfoForLuid(InterfaceLuid, &ifInfo);
    if (ret != NO_ERROR)
        return ret;

    fillInterfaceEntry(&ifInfo, &row);

    return interfaceNameFromRow(&row, InterfaceName, Length);
}

DWORD WINAPI ConvertInterfaceLuidToNameA(const NET_LUID *InterfaceLuid,
                                         PSTR InterfaceName,
                                         SIZE_T Length)
{
    WCHAR nameW[IF_MAX_STRING_SIZE + 1];
    int required;
    DWORD ret;

    TRACE("InterfaceLuid %p, InterfaceName %p, Length %lu\n",
          InterfaceLuid, InterfaceName, (ULONG)Length);

    if (!InterfaceName || !Length || Length > IF_MAX_STRING_SIZE + 1)
        return ERROR_INVALID_PARAMETER;

    ret = ConvertInterfaceLuidToNameW(InterfaceLuid, nameW, _countof(nameW));
    if (ret != NO_ERROR)
        return ret;

    required = WideCharToMultiByte(CP_ACP, 0, nameW, -1, NULL, 0, NULL, NULL);
    if (required <= 0)
        return GetLastError();

    if (Length < (SIZE_T)required)
    {
        InterfaceName[0] = ANSI_NULL;
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    WideCharToMultiByte(CP_ACP, 0, nameW, -1, InterfaceName, Length, NULL, NULL);
    return NO_ERROR;
}

static DWORD
convertInterfaceNameToLuidW(const WCHAR *InterfaceName,
                            PNET_LUID InterfaceLuid)
{
    PMIB_IFTABLE table;
    ULONG size = 0;
    DWORD ret;
    DWORD i;
    ULONG parsedIndex;
    WCHAR *end;

    if (!InterfaceName || !InterfaceLuid)
        return ERROR_INVALID_PARAMETER;

    if (wcslen(InterfaceName) > IF_MAX_STRING_SIZE)
        return ERROR_BUFFER_OVERFLOW;

    InterfaceLuid->Value = 0;

    if ((InterfaceName[0] == L'i' || InterfaceName[0] == L'I') &&
        (InterfaceName[1] == L'f' || InterfaceName[1] == L'F'))
    {
        parsedIndex = wcstoul(InterfaceName + 2, &end, 10);
        if (parsedIndex != 0 && *end == UNICODE_NULL)
            return ConvertInterfaceIndexToLuid(parsedIndex, InterfaceLuid);
    }

    ret = GetIfTable(NULL, &size, FALSE);
    if (ret != ERROR_INSUFFICIENT_BUFFER)
        return ret;

    table = HeapAlloc(GetProcessHeap(), 0, size);
    if (!table)
        return ERROR_NOT_ENOUGH_MEMORY;

    ret = GetIfTable(table, &size, FALSE);
    if (ret != NO_ERROR)
    {
        HeapFree(GetProcessHeap(), 0, table);
        return ret;
    }

    for (i = 0; i < table->dwNumEntries; i++)
    {
        WCHAR name[IF_MAX_STRING_SIZE + 1];

        if (interfaceNameFromRow(&table->table[i], name, _countof(name)) == NO_ERROR &&
            !wcscmp(name, InterfaceName))
        {
            luidFromMibIfRow(&table->table[i], InterfaceLuid);
            HeapFree(GetProcessHeap(), 0, table);
            return NO_ERROR;
        }
    }

    HeapFree(GetProcessHeap(), 0, table);
    return ERROR_INVALID_NAME;
}

DWORD WINAPI ConvertInterfaceNameToLuidW(const WCHAR *InterfaceName,
                                         PNET_LUID InterfaceLuid)
{
    TRACE("InterfaceName %s, InterfaceLuid %p\n",
          debugstr_w(InterfaceName), InterfaceLuid);

    return convertInterfaceNameToLuidW(InterfaceName, InterfaceLuid);
}

DWORD WINAPI ConvertInterfaceNameToLuidA(const char *InterfaceName,
                                         PNET_LUID InterfaceLuid)
{
    WCHAR nameW[IF_MAX_STRING_SIZE + 1];
    int required;

    TRACE("InterfaceName %s, InterfaceLuid %p\n",
          debugstr_a(InterfaceName), InterfaceLuid);

    if (!InterfaceName || !InterfaceLuid)
        return ERROR_INVALID_PARAMETER;

    required = MultiByteToWideChar(CP_ACP, 0, InterfaceName, -1, NULL, 0);
    if (required <= 0)
        return GetLastError();

    if (required > _countof(nameW))
        return ERROR_BUFFER_OVERFLOW;

    MultiByteToWideChar(CP_ACP, 0, InterfaceName, -1, nameW, _countof(nameW));
    return convertInterfaceNameToLuidW(nameW, InterfaceLuid);
}

static BOOL
guidFromInterfaceName(const BYTE *Name, ULONG NameLength, GUID *InterfaceGuid)
{
    char buffer[64];
    unsigned int d1, d2, d3, d4[8];
    int count;

    if (!Name || !NameLength || !InterfaceGuid)
        return FALSE;

    if (NameLength >= sizeof(buffer))
        return FALSE;

    memcpy(buffer, Name, NameLength);
    buffer[NameLength] = 0;

    count = sscanf(buffer,
                   "{%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x}",
                   &d1, &d2, &d3,
                   &d4[0], &d4[1], &d4[2], &d4[3],
                   &d4[4], &d4[5], &d4[6], &d4[7]);
    if (count != 11)
    {
        count = sscanf(buffer,
                       "%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x",
                       &d1, &d2, &d3,
                       &d4[0], &d4[1], &d4[2], &d4[3],
                       &d4[4], &d4[5], &d4[6], &d4[7]);
        if (count != 11)
            return FALSE;
    }

    InterfaceGuid->Data1 = d1;
    InterfaceGuid->Data2 = (USHORT)d2;
    InterfaceGuid->Data3 = (USHORT)d3;
    for (count = 0; count < 8; count++)
        InterfaceGuid->Data4[count] = (BYTE)d4[count];

    return TRUE;
}

DWORD WINAPI ConvertInterfaceLuidToGuid(const NET_LUID *InterfaceLuid,
                                        GUID *InterfaceGuid)
{
    IFInfo ifInfo;
    DWORD ret;

    TRACE("InterfaceLuid %p, InterfaceGuid %p\n", InterfaceLuid, InterfaceGuid);

    if (!InterfaceLuid || !InterfaceGuid)
        return ERROR_INVALID_PARAMETER;

    ZeroMemory(InterfaceGuid, sizeof(*InterfaceGuid));
    ret = getInterfaceInfoForLuid(InterfaceLuid, &ifInfo);
    if (ret != NO_ERROR)
        return ret == ERROR_NOT_FOUND ? ERROR_FILE_NOT_FOUND : ret;

    if (!guidFromInterfaceName(ifInfo.if_info.ent.if_descr,
                               ifInfo.if_info.ent.if_descrlen,
                               InterfaceGuid))
    {
        return ERROR_NOT_FOUND;
    }

    return NO_ERROR;
}

/******************************************************************
 *    ConvertInterfaceAliasToLuid (IPHLPAPI.@)
 *
 * The alias of an interface is the name of its network connection, the
 * Name value of Control\Network\{4D36E972-...}\{guid}\Connection.
 */
DWORD WINAPI ConvertInterfaceAliasToLuid(const WCHAR *InterfaceAlias,
                                         NET_LUID *InterfaceLuid)
{
    WCHAR SubKeyName[64], Name[MAX_INTERFACE_NAME_LEN];
    HKEY NetworkKey, ConnectionKey;
    DWORD Index, Size, Type, ret = ERROR_INVALID_PARAMETER;
    UNICODE_STRING GuidString;
    GUID Guid;

    if (!InterfaceLuid)
        return ERROR_INVALID_PARAMETER;
    InterfaceLuid->Value = 0;
    if (!InterfaceAlias || !*InterfaceAlias)
        return ERROR_INVALID_PARAMETER;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Network\\{4D36E972-E325-11CE-BFC1-08002BE10318}",
                      0, KEY_ENUMERATE_SUB_KEYS, &NetworkKey) != ERROR_SUCCESS)
        return ERROR_INVALID_PARAMETER;

    for (Index = 0; ret != ERROR_SUCCESS; Index++)
    {
        Size = ARRAYSIZE(SubKeyName);
        if (RegEnumKeyExW(NetworkKey, Index, SubKeyName, &Size, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        RtlInitUnicodeString(&GuidString, SubKeyName);
        if (!NT_SUCCESS(RtlGUIDFromString(&GuidString, &Guid)))
            continue;

        StringCchCatW(SubKeyName, ARRAYSIZE(SubKeyName), L"\\Connection");
        if (RegOpenKeyExW(NetworkKey, SubKeyName, 0, KEY_QUERY_VALUE, &ConnectionKey) != ERROR_SUCCESS)
            continue;
        Size = sizeof(Name) - sizeof(WCHAR);
        if (RegQueryValueExW(ConnectionKey, L"Name", NULL, &Type, (LPBYTE)Name, &Size) == ERROR_SUCCESS &&
            Type == REG_SZ)
        {
            Name[Size / sizeof(WCHAR)] = UNICODE_NULL;
            if (!_wcsicmp(Name, InterfaceAlias) &&
                ConvertInterfaceGuidToLuid(&Guid, InterfaceLuid) == NO_ERROR)
            {
                ret = ERROR_SUCCESS;
            }
        }
        RegCloseKey(ConnectionKey);
    }

    RegCloseKey(NetworkKey);
    if (ret != ERROR_SUCCESS)
        InterfaceLuid->Value = 0;
    return ret;
}

DWORD WINAPI ConvertInterfaceGuidToLuid(const GUID *InterfaceGuid,
                                        PNET_LUID InterfaceLuid)
{
    PMIB_IFTABLE table;
    ULONG size = 0;
    DWORD ret;
    DWORD i;

    TRACE("InterfaceGuid %p, InterfaceLuid %p\n", InterfaceGuid, InterfaceLuid);

    if (!InterfaceGuid || !InterfaceLuid)
        return ERROR_INVALID_PARAMETER;

    InterfaceLuid->Value = 0;

    ret = GetIfTable(NULL, &size, FALSE);
    if (ret != ERROR_INSUFFICIENT_BUFFER)
        return ret;

    table = HeapAlloc(GetProcessHeap(), 0, size);
    if (!table)
        return ERROR_NOT_ENOUGH_MEMORY;

    ret = GetIfTable(table, &size, FALSE);
    if (ret != NO_ERROR)
    {
        HeapFree(GetProcessHeap(), 0, table);
        return ret;
    }

    for (i = 0; i < table->dwNumEntries; i++)
    {
        GUID guid;
        CHAR name[MAX_ADAPTER_NAME_LENGTH];
        ULONG nameLength = tcpipNameFromRow(&table->table[i], name);

        if (guidFromInterfaceName((const BYTE *)name,
                                  nameLength,
                                  &guid) &&
            IsEqualGUID(&guid, InterfaceGuid))
        {
            luidFromMibIfRow(&table->table[i], InterfaceLuid);
            HeapFree(GetProcessHeap(), 0, table);
            return NO_ERROR;
        }
    }

    HeapFree(GetProcessHeap(), 0, table);
    return ERROR_NOT_FOUND;
}

/******************************************************************
 *    AllocateAndGetIfTableFromStack (IPHLPAPI.@)
 *
 * PARAMS
 *  ppIfTable [Out] -- pointer into which the MIB_IFTABLE is
 *   allocated and returned.
 *  bOrder [In] -- passed to GetIfTable to order the table
 *  heap [In] -- heap from which the table is allocated
 *  flags [In] -- flags to HeapAlloc
 *
 * RETURNS -- ERROR_INVALID_PARAMETER if ppIfTable is NULL, whatever
 *  GetIfTable returns otherwise
 */
DWORD WINAPI AllocateAndGetIfTableFromStack(PMIB_IFTABLE *ppIfTable,
 BOOL bOrder, HANDLE heap, DWORD flags)
{
  DWORD ret;

  TRACE("ppIfTable %p, bOrder %ld, heap 0x%p, flags 0x%08lx\n", ppIfTable,
   (DWORD)bOrder, heap, flags);
  if (!ppIfTable)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD dwSize = 0;

    *ppIfTable = NULL;
    ret = GetIfTable(*ppIfTable, &dwSize, bOrder);
    if (ret == ERROR_INSUFFICIENT_BUFFER) {
      *ppIfTable = (PMIB_IFTABLE)HeapAlloc(heap, flags, dwSize);
      ret = GetIfTable(*ppIfTable, &dwSize, bOrder);
      if (ret != NO_ERROR) {
        HeapFree(heap, flags, *ppIfTable);
        *ppIfTable = NULL;
      }
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    AllocateAndGetIpAddrTableFromStack (IPHLPAPI.@)
 *
 * PARAMS
 *  ppIpAddrTable [Out]
 *  bOrder [In] -- passed to GetIpAddrTable to order the table
 *  heap [In] -- heap from which the table is allocated
 *  flags [In] -- flags to HeapAlloc
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI AllocateAndGetIpAddrTableFromStack(PMIB_IPADDRTABLE *ppIpAddrTable,
 BOOL bOrder, HANDLE heap, DWORD flags)
{
  DWORD ret;

  TRACE("ppIpAddrTable %p, bOrder %ld, heap 0x%p, flags 0x%08lx\n",
   ppIpAddrTable, (DWORD)bOrder, heap, flags);
  if (!ppIpAddrTable)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD dwSize = 0;

    *ppIpAddrTable = NULL;
    ret = GetIpAddrTable(*ppIpAddrTable, &dwSize, bOrder);
    if (ret == ERROR_INSUFFICIENT_BUFFER) {
      *ppIpAddrTable = (PMIB_IPADDRTABLE)HeapAlloc(heap, flags, dwSize);
      ret = GetIpAddrTable(*ppIpAddrTable, &dwSize, bOrder);
      if (ret != NO_ERROR) {
        HeapFree(heap, flags, *ppIpAddrTable);
        *ppIpAddrTable = NULL;
      }
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    AllocateAndGetIpForwardTableFromStack (IPHLPAPI.@)
 *
 *  ppIpForwardTable [Out] -- pointer into which the MIB_IPFORWARDTABLE is
 *   allocated and returned.
 *  bOrder [In] -- passed to GetIfTable to order the table
 *  heap [In] -- heap from which the table is allocated
 *  flags [In] -- flags to HeapAlloc
 *
 * RETURNS -- ERROR_INVALID_PARAMETER if ppIfTable is NULL, whatever
 *  GetIpForwardTable returns otherwise
 */
DWORD WINAPI AllocateAndGetIpForwardTableFromStack(PMIB_IPFORWARDTABLE *
 ppIpForwardTable, BOOL bOrder, HANDLE heap, DWORD flags)
{
  DWORD ret;

  TRACE("ppIpForwardTable %p, bOrder %ld, heap 0x%p, flags 0x%08lx\n",
   ppIpForwardTable, (DWORD)bOrder, heap, flags);
  if (!ppIpForwardTable)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD dwSize = 0;

    *ppIpForwardTable = NULL;
    ret = GetIpForwardTable(*ppIpForwardTable, &dwSize, bOrder);
    if (ret == ERROR_INSUFFICIENT_BUFFER) {
      *ppIpForwardTable = (PMIB_IPFORWARDTABLE)HeapAlloc(heap, flags, dwSize);
      ret = GetIpForwardTable(*ppIpForwardTable, &dwSize, bOrder);
      if (ret != NO_ERROR) {
        HeapFree(heap, flags, *ppIpForwardTable);
        *ppIpForwardTable = NULL;
      }
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    AllocateAndGetIpNetTableFromStack (IPHLPAPI.@)
 *
 * PARAMS
 *  ppIpNetTable [Out]
 *  bOrder [In] -- passed to GetIpNetTable to order the table
 *  heap [In] -- heap from which the table is allocated
 *  flags [In] -- flags to HeapAlloc
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI AllocateAndGetIpNetTableFromStack(PMIB_IPNETTABLE *ppIpNetTable,
 BOOL bOrder, HANDLE heap, DWORD flags)
{
  DWORD ret;

  TRACE("ppIpNetTable %p, bOrder %ld, heap 0x%p, flags 0x%08lx\n",
   ppIpNetTable, (DWORD)bOrder, heap, flags);
  if (!ppIpNetTable)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD dwSize = 0;

    *ppIpNetTable = NULL;
    ret = GetIpNetTable(*ppIpNetTable, &dwSize, bOrder);
    if (ret == ERROR_INSUFFICIENT_BUFFER) {
      *ppIpNetTable = (PMIB_IPNETTABLE)HeapAlloc(heap, flags, dwSize);
      ret = GetIpNetTable(*ppIpNetTable, &dwSize, bOrder);
      if (ret != NO_ERROR) {
        HeapFree(heap, flags, *ppIpNetTable);
        *ppIpNetTable = NULL;
      }
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    AllocateAndGetTcpTableFromStack (IPHLPAPI.@)
 *
 * PARAMS
 *  ppTcpTable [Out]
 *  bOrder [In] -- passed to GetTcpTable to order the table
 *  heap [In] -- heap from which the table is allocated
 *  flags [In] -- flags to HeapAlloc
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI AllocateAndGetTcpTableFromStack(PMIB_TCPTABLE *ppTcpTable,
 BOOL bOrder, HANDLE heap, DWORD flags)
{
  DWORD ret;

  TRACE("ppTcpTable %p, bOrder %ld, heap 0x%p, flags 0x%08lx\n",
   ppTcpTable, (DWORD)bOrder, heap, flags);
  if (!ppTcpTable)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD dwSize = 0;

    *ppTcpTable = NULL;
    ret = GetTcpTable(*ppTcpTable, &dwSize, bOrder);
    if (ret == ERROR_INSUFFICIENT_BUFFER) {
      *ppTcpTable = (PMIB_TCPTABLE)HeapAlloc(heap, flags, dwSize);
      ret = GetTcpTable(*ppTcpTable, &dwSize, bOrder);
      if (ret != NO_ERROR) {
        HeapFree(heap, flags, *ppTcpTable);
        *ppTcpTable = NULL;
      }
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    AllocateAndGetTcpExTableFromStack (IPHLPAPI.@)
 *
 * PARAMS
 *  ppTcpTable [Out]
 *  bOrder [In] -- passed to GetExtendedTcpTable to order the table
 *  heap [In] -- heap from which the table is allocated
 *  flags [In] -- flags to HeapAlloc
 *  family [In] -- passed to GetExtendedTcpTable to select INET family
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI AllocateAndGetTcpExTableFromStack(PVOID *ppTcpTable,
 BOOL bOrder, HANDLE heap, DWORD flags, DWORD family)
{
  DWORD ret;

  TRACE("ppTcpTable %p, bOrder %ld, heap 0x%p, flags 0x%08lx, family 0x%08lx\n",
   ppTcpTable, (DWORD)bOrder, heap, flags, family);
  if (!ppTcpTable)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD dwSize = 0;

    *ppTcpTable = NULL;
    ret = GetExtendedTcpTable(*ppTcpTable, &dwSize, bOrder, family, TCP_TABLE_OWNER_PID_ALL, 0);
    if (ret == ERROR_INSUFFICIENT_BUFFER) {
      *ppTcpTable = (PMIB_TCPTABLE_OWNER_PID)HeapAlloc(heap, flags, dwSize);
      ret = GetExtendedTcpTable(*ppTcpTable, &dwSize, bOrder, family, TCP_TABLE_OWNER_PID_ALL, 0);
      if (ret != NO_ERROR) {
        HeapFree(heap, flags, *ppTcpTable);
        *ppTcpTable = NULL;
      }
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    AllocateAndGetTcpExTable2FromStack (IPHLPAPI.@)
 *
 * PARAMS
 *  ppTcpTable [Out]
 *  bOrder [In] -- passed to GetExtendedTcpTable to order the table
 *  heap [In] -- heap from which the table is allocated
 *  flags [In] -- flags to HeapAlloc
 *  family [In] -- passed to GetExtendedTcpTable to select INET family
 *  class [In] -- passed to GetExtendedTcpTable to select information
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI AllocateAndGetTcpExTable2FromStack(PVOID *ppTcpTable,
 BOOL bOrder, HANDLE heap, DWORD flags, DWORD family, TCP_TABLE_CLASS class)
{
  DWORD ret;

  TRACE("ppTcpTable %p, bOrder %ld, heap 0x%p, flags 0x%08lx, family %ld, class %ld\n",
   ppTcpTable, (DWORD)bOrder, heap, flags, family, class);
  if (!ppTcpTable)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD dwSize = 0;

    *ppTcpTable = NULL;
    ret = GetExtendedTcpTable(*ppTcpTable, &dwSize, bOrder, family, class, 0);
    if (ret == ERROR_INSUFFICIENT_BUFFER) {
      *ppTcpTable = HeapAlloc(heap, flags, dwSize);
      ret = GetExtendedTcpTable(*ppTcpTable, &dwSize, bOrder, family, class, 0);
      if (ret != NO_ERROR) {
        HeapFree(heap, flags, *ppTcpTable);
        *ppTcpTable = NULL;
      }
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    AllocateAndGetUdpTableFromStack (IPHLPAPI.@)
 *
 * PARAMS
 *  ppUdpTable [Out]
 *  bOrder [In] -- passed to GetUdpTable to order the table
 *  heap [In] -- heap from which the table is allocated
 *  flags [In] -- flags to HeapAlloc
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI AllocateAndGetUdpTableFromStack(PMIB_UDPTABLE *ppUdpTable,
 BOOL bOrder, HANDLE heap, DWORD flags)
{
  DWORD ret;

  TRACE("ppUdpTable %p, bOrder %ld, heap 0x%p, flags 0x%08lx\n",
   ppUdpTable, (DWORD)bOrder, heap, flags);
  if (!ppUdpTable)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD dwSize = 0;

    *ppUdpTable = NULL;
    ret = GetUdpTable(*ppUdpTable, &dwSize, bOrder);
    if (ret == ERROR_INSUFFICIENT_BUFFER) {
      *ppUdpTable = (PMIB_UDPTABLE)HeapAlloc(heap, flags, dwSize);
      ret = GetUdpTable(*ppUdpTable, &dwSize, bOrder);
      if (ret != NO_ERROR) {
        HeapFree(heap, flags, *ppUdpTable);
        *ppUdpTable = NULL;
      }
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    AllocateAndGetUdpExTableFromStack (IPHLPAPI.@)
 *
 * PARAMS
 *  ppUdpTable [Out]
 *  bOrder [In] -- passed to GetExtendedUdpTable to order the table
 *  heap [In] -- heap from which the table is allocated
 *  flags [In] -- flags to HeapAlloc
 *  family [In] -- passed to GetExtendedUdpTable to select INET family
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI AllocateAndGetUdpExTableFromStack(PVOID *ppUdpTable,
 BOOL bOrder, HANDLE heap, DWORD flags, DWORD family)
{
  DWORD ret;

  TRACE("ppUdpTable %p, bOrder %ld, heap 0x%p, flags 0x%08lx, family 0x%08lx\n",
   ppUdpTable, (DWORD)bOrder, heap, flags, family);
  if (!ppUdpTable)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD dwSize = 0;

    *ppUdpTable = NULL;
    ret = GetExtendedUdpTable(*ppUdpTable, &dwSize, bOrder, family, UDP_TABLE_OWNER_PID, 0);
    if (ret == ERROR_INSUFFICIENT_BUFFER) {
      *ppUdpTable = (PMIB_UDPTABLE_OWNER_PID)HeapAlloc(heap, flags, dwSize);
      ret = GetExtendedUdpTable(*ppUdpTable, &dwSize, bOrder, family, UDP_TABLE_OWNER_PID, 0);
      if (ret != NO_ERROR) {
        HeapFree(heap, flags, *ppUdpTable);
        *ppUdpTable = NULL;
      }
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    AllocateAndGetUdpExTable2FromStack (IPHLPAPI.@)
 *
 * PARAMS
 *  ppUdpTable [Out]
 *  bOrder [In] -- passed to GetExtendedUdpTable to order the table
 *  heap [In] -- heap from which the table is allocated
 *  flags [In] -- flags to HeapAlloc
 *  family [In] -- passed to GetExtendedUdpTable to select INET family
 *  class [In] -- passed to GetExtendedUdpTable to select information
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI AllocateAndGetUdpExTable2FromStack(PVOID *ppUdpTable,
 BOOL bOrder, HANDLE heap, DWORD flags, DWORD family, UDP_TABLE_CLASS class)
{
  DWORD ret;

  TRACE("ppUdpTable %p, bOrder %ld, heap 0x%p, flags 0x%08lx, family %ld, class %ld\n",
   ppUdpTable, (DWORD)bOrder, heap, flags, family, class);
  if (!ppUdpTable)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD dwSize = 0;

    *ppUdpTable = NULL;
    ret = GetExtendedUdpTable(*ppUdpTable, &dwSize, bOrder, family, class, 0);
    if (ret == ERROR_INSUFFICIENT_BUFFER) {
      *ppUdpTable = HeapAlloc(heap, flags, dwSize);
      ret = GetExtendedUdpTable(*ppUdpTable, &dwSize, bOrder, family, class, 0);
      if (ret != NO_ERROR) {
        HeapFree(heap, flags, *ppUdpTable);
        *ppUdpTable = NULL;
      }
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/* Whether the interface has an address in the network of the gateway */
static BOOL isGatewayOnLink(DWORD Gateway, DWORD IfIndex)
{
    PMIB_IPADDRTABLE Table = NULL;
    ULONG Size = 0;
    DWORD ret, i;
    BOOL OnLink = FALSE;

    while ((ret = GetIpAddrTable(Table, &Size, FALSE)) == ERROR_INSUFFICIENT_BUFFER)
    {
        HeapFree(GetProcessHeap(), 0, Table);
        Table = HeapAlloc(GetProcessHeap(), 0, Size);
        if (!Table)
            return FALSE;
    }

    if (ret == NO_ERROR && Table)
    {
        for (i = 0; i < Table->dwNumEntries && !OnLink; i++)
        {
            OnLink = Table->table[i].dwIndex == IfIndex && Table->table[i].dwAddr != 0 &&
                     ((Table->table[i].dwAddr ^ Gateway) & Table->table[i].dwMask) == 0;
        }
    }
    HeapFree(GetProcessHeap(), 0, Table);
    return OnLink;
}

/******************************************************************
 *    CreateIpForwardEntry (IPHLPAPI.@)
 *
 * PARAMS
 *  pRoute [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI CreateIpForwardEntry(PMIB_IPFORWARDROW pRoute)
{
    if (!pRoute)
        return ERROR_INVALID_PARAMETER;

    /* The configuration of an address (DHCP, for example) names no protocol.
     * It can have a gateway outside of the network: some networks give every
     * computer an address with the mask 255.255.255.255. */
    if (pRoute->dwForwardProto == MIB_IPPROTO_NETMGMT && pRoute->dwForwardNextHop != 0 &&
        !isGatewayOnLink(pRoute->dwForwardNextHop, pRoute->dwForwardIfIndex))
    {
        return ERROR_INVALID_PARAMETER;
    }

    return createIpForwardEntry( pRoute );
}


/******************************************************************
 *    CreateIpNetEntry (IPHLPAPI.@)
 *
 * PARAMS
 *  pArpEntry [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI CreateIpNetEntry(PMIB_IPNETROW pArpEntry)
{
  TRACE("pArpEntry %p\n", pArpEntry);
  return SetIpNetEntry(pArpEntry);
}


/******************************************************************
 *    CreateProxyArpEntry (IPHLPAPI.@)
 *
 * PARAMS
 *  dwAddress [In]
 *  dwMask [In]
 *  dwIfIndex [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI CreateProxyArpEntry(DWORD dwAddress, DWORD dwMask, DWORD dwIfIndex)
{
  TRACE("dwAddress 0x%08lx, dwMask 0x%08lx, dwIfIndex 0x%08lx\n", dwAddress,
   dwMask, dwIfIndex);
  FIXME(":stub\n");
  /* marking Win2K+ functions not supported */
  return ERROR_NOT_SUPPORTED;
}


/******************************************************************
 *    DeleteIPAddress (IPHLPAPI.@)
 *
 * PARAMS
 *  NTEContext [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI DeleteIPAddress(ULONG NTEContext)
{
  TRACE("NTEContext %ld\n", NTEContext);
  return RtlNtStatusToDosError(deleteIpAddress(NTEContext));
}


/******************************************************************
 *    DeleteIpForwardEntry (IPHLPAPI.@)
 *
 * PARAMS
 *  pRoute [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI DeleteIpForwardEntry(PMIB_IPFORWARDROW pRoute)
{
    return deleteIpForwardEntry( pRoute );
}


/******************************************************************
 *    DeleteIpNetEntry (IPHLPAPI.@)
 *
 * PARAMS
 *  pArpEntry [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI DeleteIpNetEntry(PMIB_IPNETROW pArpEntry)
{
  MIB_IPNETROW row;

  TRACE("pArpEntry %p\n", pArpEntry);

  if (!pArpEntry)
    return ERROR_INVALID_PARAMETER;

  /* Only the interface and the address count */
  ZeroMemory(&row, sizeof(row));
  row.dwIndex = pArpEntry->dwIndex;
  row.dwAddr = pArpEntry->dwAddr;
  row.dwType = MIB_IPNET_TYPE_INVALID;
  return SetIpNetEntry(&row);
}


/******************************************************************
 *    DeleteProxyArpEntry (IPHLPAPI.@)
 *
 * PARAMS
 *  dwAddress [In]
 *  dwMask [In]
 *  dwIfIndex [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI DeleteProxyArpEntry(DWORD dwAddress, DWORD dwMask, DWORD dwIfIndex)
{
  TRACE("dwAddress 0x%08lx, dwMask 0x%08lx, dwIfIndex 0x%08lx\n", dwAddress,
   dwMask, dwIfIndex);
  FIXME(":stub\n");
  /* marking Win2K+ functions not supported */
  return ERROR_NOT_SUPPORTED;
}

/******************************************************************
 *    EnableRouter (IPHLPAPI.@)
 *
 * PARAMS
 *  pHandle [In/Out]
 *  pOverlapped [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI EnableRouter(HANDLE * pHandle, OVERLAPPED * pOverlapped)
{
  TRACE("pHandle %p, pOverlapped %p\n", pHandle, pOverlapped);
  FIXME(":stub\n");
  /* could echo "1" > /proc/net/sys/net/ipv4/ip_forward, not sure I want to
     could map EACCESS to ERROR_ACCESS_DENIED, I suppose
     marking Win2K+ functions not supported */
  return ERROR_NOT_SUPPORTED;
}


/******************************************************************
 *    FlushIpNetTable (IPHLPAPI.@)
 *
 * PARAMS
 *  dwIfIndex [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI FlushIpNetTable(DWORD dwIfIndex)
{
  PMIB_IPNETTABLE table = NULL;
  MIB_IFROW ifRow;
  DWORD size = 0, ret, i;

  TRACE("dwIfIndex 0x%08lx\n", dwIfIndex);

  ZeroMemory(&ifRow, sizeof(ifRow));
  ifRow.dwIndex = dwIfIndex;
  ret = GetIfEntry(&ifRow);
  if (ret != NO_ERROR)
    return ERROR_INVALID_PARAMETER;

  while ((ret = GetIpNetTable(table, &size, FALSE)) == ERROR_INSUFFICIENT_BUFFER)
  {
    if (table)
      HeapFree(GetProcessHeap(), 0, table);
    table = HeapAlloc(GetProcessHeap(), 0, size);
    if (!table)
      return ERROR_NOT_ENOUGH_MEMORY;
  }

  if (ret == NO_ERROR && table)
  {
    /* An entry that timed out in the meantime is no error */
    for (i = 0; i < table->dwNumEntries; i++)
    {
      if (table->table[i].dwIndex == dwIfIndex)
        DeleteIpNetEntry(&table->table[i]);
    }
  }
  else if (ret == ERROR_NO_DATA)
  {
    ret = NO_ERROR;
  }

  if (table)
    HeapFree(GetProcessHeap(), 0, table);
  return ret;
}


/******************************************************************
 *    GetAdapterIndex (IPHLPAPI.@)
 *
 * PARAMS
 *  AdapterName [In/Out]
 *  IfIndex [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetAdapterIndex(LPWSTR AdapterName, PULONG IfIndex)
{
  UNICODE_STRING GuidString;
  NET_LUID Luid;
  GUID Guid;
  PWSTR Brace;
  DWORD ret;

  TRACE("AdapterName %s, IfIndex %p\n", debugstr_w(AdapterName), IfIndex);

  if (!AdapterName || !IfIndex)
    return ERROR_INVALID_PARAMETER;

  /* "\DEVICE\TCPIP_{GUID}", as in IP_ADAPTER_INDEX_MAP */
  Brace = wcschr(AdapterName, L'{');
  if (!Brace)
    return ERROR_INVALID_PARAMETER;
  RtlInitUnicodeString(&GuidString, Brace);
  if (!NT_SUCCESS(RtlGUIDFromString(&GuidString, &Guid)))
    return ERROR_INVALID_PARAMETER;

  ret = ConvertInterfaceGuidToLuid(&Guid, &Luid);
  if (ret != NO_ERROR)
    return ERROR_DEV_NOT_EXIST;

  return ConvertInterfaceLuidToIndex(&Luid, IfIndex);
}


/******************************************************************
 *    GetAdaptersInfo (IPHLPAPI.@)
 *
 * PARAMS
 *  pAdapterInfo [In/Out]
 *  pOutBufLen [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetAdaptersInfo(PIP_ADAPTER_INFO pAdapterInfo, PULONG pOutBufLen)
{
  DWORD ret;

  TRACE("pAdapterInfo %p, pOutBufLen %p\n", pAdapterInfo, pOutBufLen);
  if (!pOutBufLen)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD numNonLoopbackInterfaces = getNumNonLoopbackInterfaces();

    if (numNonLoopbackInterfaces > 0) {
      /* this calculation assumes only one address in the IP_ADDR_STRING lists.
         that's okay, because:
         - we don't get multiple addresses per adapter anyway
         - we don't know about per-adapter gateways
         - DHCP and WINS servers can have max one entry per list */
      ULONG size = sizeof(IP_ADAPTER_INFO) * numNonLoopbackInterfaces;

      if (!pAdapterInfo || *pOutBufLen < size) {
        *pOutBufLen = size;
        ret = ERROR_BUFFER_OVERFLOW;
      }
      else {
        InterfaceIndexTable *table = getNonLoopbackInterfaceIndexTable();

        if (table) {
          size = sizeof(IP_ADAPTER_INFO) * table->numIndexes;
          if (*pOutBufLen < size) {
            *pOutBufLen = size;
            ret = ERROR_INSUFFICIENT_BUFFER;
          }
          else {
            DWORD ndx;
            HKEY hKey;
            BOOL winsEnabled = FALSE;
            IP_ADDRESS_STRING primaryWINS, secondaryWINS;

            memset(pAdapterInfo, 0, size);
            /* @@ Wine registry key: HKCU\Software\Wine\Network */
            if (RegOpenKeyA(HKEY_CURRENT_USER, "Software\\Wine\\Network", &hKey) == ERROR_SUCCESS) {
              DWORD size = sizeof(primaryWINS.String);
              unsigned long addr;

              RegQueryValueExA(hKey, "WinsServer", NULL, NULL,
               (PBYTE)primaryWINS.String, &size);
              addr = inet_addr(primaryWINS.String);
              if (addr != INADDR_NONE && addr != INADDR_ANY)
                winsEnabled = TRUE;
              size = sizeof(secondaryWINS.String);
              RegQueryValueExA(hKey, "BackupWinsServer", NULL, NULL,
               (PBYTE)secondaryWINS.String, &size);
              addr = inet_addr(secondaryWINS.String);
              if (addr != INADDR_NONE && addr != INADDR_ANY)
                winsEnabled = TRUE;
              RegCloseKey(hKey);
            }
            TRACE("num of index is %lu\n", table->numIndexes);
            for (ndx = 0; ndx < table->numIndexes; ndx++) {
              PIP_ADAPTER_INFO ptr = &pAdapterInfo[ndx];
              DWORD addrLen = sizeof(ptr->Address), type;
              WCHAR description[MAX_ADAPTER_DESCRIPTION_LENGTH + 1];
              const char *ifname =
                  getInterfaceNameByIndex(table->indexes[ndx]);
              if (!ifname) {
                  ret = ERROR_OUTOFMEMORY;
                  break;
              }

              /* on Win98 this is left empty, but whatever */
              strncpy(ptr->AdapterName,ifname,sizeof(ptr->AdapterName));
              consumeInterfaceName(ifname);
              ptr->AdapterName[MAX_ADAPTER_NAME_LENGTH] = '\0';
              if (getAdapterDescription(ptr->AdapterName, description, ARRAYSIZE(description)))
              {
                  WideCharToMultiByte(CP_ACP, 0, description, -1, ptr->Description,
                                      sizeof(ptr->Description), NULL, NULL);
              }
              getInterfacePhysicalByIndex(table->indexes[ndx], &addrLen,
               ptr->Address, &type);
              /* MS defines address length and type as UINT in some places and
                 DWORD in others, **sigh**.  Don't want to assume that PUINT and
                 PDWORD are equiv (64-bit?) */
              ptr->AddressLength = addrLen;
              ptr->Type = type;
              ptr->Index = table->indexes[ndx];
              toIPAddressString(getInterfaceIPAddrByIndex(table->indexes[ndx]),
               ptr->IpAddressList.IpAddress.String);
              toIPAddressString(getInterfaceMaskByIndex(table->indexes[ndx]),
               ptr->IpAddressList.IpMask.String);
              ptr->IpAddressList.Context = ptr->Index;
              toIPAddressString(getInterfaceGatewayByIndex(table->indexes[ndx]),
               ptr->GatewayList.IpAddress.String);
              getDhcpInfoForAdapter(table->indexes[ndx], ptr);
              if (winsEnabled) {
                ptr->HaveWins = TRUE;
                memcpy(ptr->PrimaryWinsServer.IpAddress.String,
                 primaryWINS.String, sizeof(primaryWINS.String));
                memcpy(ptr->SecondaryWinsServer.IpAddress.String,
                 secondaryWINS.String, sizeof(secondaryWINS.String));
              }
              if (ndx < table->numIndexes - 1)
                ptr->Next = &pAdapterInfo[ndx + 1];
              else
                ptr->Next = NULL;
            }
            ret = NO_ERROR;
          }
          free(table);
        }
        else
          ret = ERROR_OUTOFMEMORY;
      }
    }
    else
      ret = ERROR_NO_DATA;
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    GetBestInterface (IPHLPAPI.@)
 *
 * PARAMS
 *  dwDestAddr [In]
 *  pdwBestIfIndex [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetBestInterface(IPAddr dwDestAddr, PDWORD pdwBestIfIndex)
{
  DWORD ret;

  TRACE("dwDestAddr 0x%08lx, pdwBestIfIndex %p\n", dwDestAddr, pdwBestIfIndex);
  if (!pdwBestIfIndex)
    ret = ERROR_INVALID_PARAMETER;
  else {
    MIB_IPFORWARDROW ipRow;

    ret = GetBestRoute(dwDestAddr, 0, &ipRow);
    if (ret == ERROR_SUCCESS)
      *pdwBestIfIndex = ipRow.dwForwardIfIndex;
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    GetBestRoute (IPHLPAPI.@)
 *
 * PARAMS
 *  dwDestAddr [In]
 *  dwSourceAddr [In]
 *  OUT [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetBestRoute(DWORD dwDestAddr, DWORD dwSourceAddr, PMIB_IPFORWARDROW pBestRoute)
{
  PMIB_IPFORWARDTABLE table;
  DWORD ret;

  TRACE("dwDestAddr 0x%08lx, dwSourceAddr 0x%08lx, pBestRoute %p\n", dwDestAddr,
   dwSourceAddr, pBestRoute);
  if (!pBestRoute)
    return ERROR_INVALID_PARAMETER;

  AllocateAndGetIpForwardTableFromStack(&table, FALSE, GetProcessHeap(), 0);
  if (table) {
    DWORD ndx, minMaskSize, matchedNdx = 0;

    for (ndx = 0, minMaskSize = 255; ndx < table->dwNumEntries; ndx++) {
      if ((dwDestAddr & table->table[ndx].dwForwardMask) ==
       (table->table[ndx].dwForwardDest & table->table[ndx].dwForwardMask)) {
        DWORD hostMaskSize;

        if (!_BitScanForward(&hostMaskSize, ntohl(table->table[ndx].dwForwardMask)))
        {
            hostMaskSize = 32;
        }
        if (hostMaskSize < minMaskSize ||
            (hostMaskSize == minMaskSize &&
             table->table[ndx].dwForwardMetric1 < table->table[matchedNdx].dwForwardMetric1)) {
          minMaskSize = hostMaskSize;
          matchedNdx = ndx;
        }
      }
    }
    memcpy(pBestRoute, &table->table[matchedNdx], sizeof(MIB_IPFORWARDROW));
    HeapFree(GetProcessHeap(), 0, table);
    ret = ERROR_SUCCESS;
  }
  else
    ret = ERROR_OUTOFMEMORY;
  TRACE("returning %ld\n", ret);
  return ret;
}

static int TcpTableSorter(const void *a, const void *b)
{
  int ret;

  if (a && b) {
    PMIB_TCPROW rowA = (PMIB_TCPROW)a, rowB = (PMIB_TCPROW)b;

    ret = rowA->dwLocalAddr - rowB->dwLocalAddr;
    if (ret == 0) {
      ret = rowA->dwLocalPort - rowB->dwLocalPort;
      if (ret == 0) {
        ret = rowA->dwRemoteAddr - rowB->dwRemoteAddr;
        if (ret == 0)
          ret = rowA->dwRemotePort - rowB->dwRemotePort;
      }
    }
  }
  else
    ret = 0;
  return ret;
}

/******************************************************************
 *    GetExtendedTcpTable (IPHLPAPI.@)
 *
 * Get the table of TCP endpoints available to the application.
 *
 * PARAMS
 *  pTcpTable [Out]    table struct with the filtered TCP endpoints available to application
 *  pdwSize   [In/Out] estimated size of the structure returned in pTcpTable, in bytes
 *  bOrder    [In]     whether to order the table
 *  ulAf	[in]	version of IP used by the TCP endpoints
 *  TableClass [in]	type of the TCP table structure from TCP_TABLE_CLASS
 *  Reserved [in]	reserved - this value must be zero
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: either ERROR_INSUFFICIENT_BUFFER or ERROR_INVALID_PARAMETER
 */
DWORD WINAPI GetExtendedTcpTable(PVOID pTcpTable, PDWORD pdwSize, BOOL bOrder, ULONG ulAf, TCP_TABLE_CLASS TableClass, ULONG Reserved)
{
    DWORD i, count, size;
	DWORD ret = NO_ERROR;

    if (!pdwSize)
    {
        return ERROR_INVALID_PARAMETER;
    }

    if (ulAf != AF_INET)
    {
        UNIMPLEMENTED;
        return ERROR_INVALID_PARAMETER;
    }

    switch (TableClass)
    {
        case TCP_TABLE_BASIC_ALL:
        {
            PMIB_TCPTABLE pOurTcpTable = getTcpTable(ClassBasic);
            PMIB_TCPTABLE pTheirTcpTable = pTcpTable;

            if (pOurTcpTable)
            {
                size = FIELD_OFFSET(MIB_TCPTABLE, table) + pOurTcpTable->dwNumEntries * sizeof(MIB_TCPROW);
                if (size > *pdwSize || !pTheirTcpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    memcpy(pTheirTcpTable, pOurTcpTable, size);

                    if (bOrder)
                        qsort(pTheirTcpTable->table, pTheirTcpTable->dwNumEntries,
                              sizeof(MIB_TCPROW), TcpTableSorter);
                }

                HeapFree(GetProcessHeap(),0, pOurTcpTable);
            }
        }
        break;

        case TCP_TABLE_BASIC_CONNECTIONS:
        {
            PMIB_TCPTABLE pOurTcpTable = getTcpTable(ClassBasic);
            PMIB_TCPTABLE pTheirTcpTable = pTcpTable;

            if (pOurTcpTable)
            {
                for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                {
                    if (pOurTcpTable->table[i].State != MIB_TCP_STATE_LISTEN)
                    {
                        ++count;
                    }
                }

                size = FIELD_OFFSET(MIB_TCPTABLE, table) + count * sizeof(MIB_TCPROW);
                if (size > *pdwSize || !pTheirTcpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    pTheirTcpTable->dwNumEntries = count;

                    for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                    {
                        if (pOurTcpTable->table[i].State != MIB_TCP_STATE_LISTEN)
                        {
                            memcpy(&pTheirTcpTable->table[count], &pOurTcpTable->table[i], sizeof(MIB_TCPROW));
                            ++count;
                        }
                    }
                    ASSERT(count == pTheirTcpTable->dwNumEntries);

                    if (bOrder)
                        qsort(pTheirTcpTable->table, pTheirTcpTable->dwNumEntries,
                              sizeof(MIB_TCPROW), TcpTableSorter);
                }

                HeapFree(GetProcessHeap(), 0, pOurTcpTable);
            }
        }
        break;

        case TCP_TABLE_BASIC_LISTENER:
        {
            PMIB_TCPTABLE pOurTcpTable = getTcpTable(ClassBasic);
            PMIB_TCPTABLE pTheirTcpTable = pTcpTable;

            if (pOurTcpTable)
            {
                for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                {
                    if (pOurTcpTable->table[i].State == MIB_TCP_STATE_LISTEN)
                    {
                        ++count;
                    }
                }

                size = FIELD_OFFSET(MIB_TCPTABLE, table) + count * sizeof(MIB_TCPROW);
                if (size > *pdwSize || !pTheirTcpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    pTheirTcpTable->dwNumEntries = count;

                    for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                    {
                        if (pOurTcpTable->table[i].State == MIB_TCP_STATE_LISTEN)
                        {
                            memcpy(&pTheirTcpTable->table[count], &pOurTcpTable->table[i], sizeof(MIB_TCPROW));
                            ++count;
                        }
                    }
                    ASSERT(count == pTheirTcpTable->dwNumEntries);

                    if (bOrder)
                        qsort(pTheirTcpTable->table, pTheirTcpTable->dwNumEntries,
                              sizeof(MIB_TCPROW), TcpTableSorter);
                }

                HeapFree(GetProcessHeap(), 0, pOurTcpTable);
            }
        }
        break;

        case TCP_TABLE_OWNER_PID_ALL:
        {
            PMIB_TCPTABLE_OWNER_PID pOurTcpTable = getTcpTable(ClassModulePid);
            PMIB_TCPTABLE_OWNER_PID pTheirTcpTable = pTcpTable;

            if (pOurTcpTable)
            {
                size = FIELD_OFFSET(MIB_TCPTABLE_OWNER_PID, table) + pOurTcpTable->dwNumEntries * sizeof(MIB_TCPROW_OWNER_PID);
                if (size > *pdwSize || !pTheirTcpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    memcpy(pTheirTcpTable, pOurTcpTable, size);

                    /* Don't sort on PID, so use basic helper */
                    if (bOrder)
                        qsort(pTheirTcpTable->table, pTheirTcpTable->dwNumEntries,
                              sizeof(MIB_TCPROW_OWNER_PID), TcpTableSorter);
                }

                HeapFree(GetProcessHeap(), 0, pOurTcpTable);
            }
        }
        break;

        case TCP_TABLE_OWNER_PID_CONNECTIONS:
        {
            PMIB_TCPTABLE_OWNER_PID pOurTcpTable = getTcpTable(ClassModulePid);
            PMIB_TCPTABLE_OWNER_PID pTheirTcpTable = pTcpTable;

            if (pOurTcpTable)
            {
                for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                {
                    if (pOurTcpTable->table[i].dwState != MIB_TCP_STATE_LISTEN)
                    {
                        ++count;
                    }
                }

                size = FIELD_OFFSET(MIB_TCPTABLE_OWNER_PID, table) + count * sizeof(MIB_TCPROW_OWNER_PID);
                if (size > *pdwSize || !pTheirTcpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    pTheirTcpTable->dwNumEntries = count;

                    for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                    {
                        if (pOurTcpTable->table[i].dwState != MIB_TCP_STATE_LISTEN)
                        {
                            memcpy(&pTheirTcpTable->table[count], &pOurTcpTable->table[i], sizeof(MIB_TCPROW_OWNER_PID));
                            ++count;
                        }
                    }
                    ASSERT(count == pTheirTcpTable->dwNumEntries);

                    /* Don't sort on PID, so use basic helper */
                    if (bOrder)
                        qsort(pTheirTcpTable->table, pTheirTcpTable->dwNumEntries,
                              sizeof(MIB_TCPROW_OWNER_PID), TcpTableSorter);
                }

                HeapFree(GetProcessHeap(), 0, pOurTcpTable);
            }
        }
        break;

        case TCP_TABLE_OWNER_PID_LISTENER:
        {
            PMIB_TCPTABLE_OWNER_PID pOurTcpTable = getTcpTable(ClassModulePid);
            PMIB_TCPTABLE_OWNER_PID pTheirTcpTable = pTcpTable;

            if (pOurTcpTable)
            {
                for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                {
                    if (pOurTcpTable->table[i].dwState == MIB_TCP_STATE_LISTEN)
                    {
                        ++count;
                    }
                }

                size = FIELD_OFFSET(MIB_TCPTABLE_OWNER_PID, table) + count * sizeof(MIB_TCPROW_OWNER_PID);
                if (size > *pdwSize || !pTheirTcpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    pTheirTcpTable->dwNumEntries = count;

                    for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                    {
                        if (pOurTcpTable->table[i].dwState == MIB_TCP_STATE_LISTEN)
                        {
                            memcpy(&pTheirTcpTable->table[count], &pOurTcpTable->table[i], sizeof(MIB_TCPROW_OWNER_PID));
                            ++count;
                        }
                    }
                    ASSERT(count == pTheirTcpTable->dwNumEntries);

                    /* Don't sort on PID, so use basic helper */
                    if (bOrder)
                        qsort(pTheirTcpTable->table, pTheirTcpTable->dwNumEntries,
                              sizeof(MIB_TCPROW_OWNER_PID), TcpTableSorter);
                }

                HeapFree(GetProcessHeap(), 0, pOurTcpTable);
            }
        }
        break;

        case TCP_TABLE_OWNER_MODULE_ALL:
        {
            PMIB_TCPTABLE_OWNER_MODULE pOurTcpTable = getTcpTable(ClassModule);
            PMIB_TCPTABLE_OWNER_MODULE pTheirTcpTable = pTcpTable;

            if (pOurTcpTable)
            {
                size = FIELD_OFFSET(MIB_TCPTABLE_OWNER_MODULE, table) + pOurTcpTable->dwNumEntries * sizeof(MIB_TCPROW_OWNER_MODULE);
                if (size > *pdwSize || !pTheirTcpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    memcpy(pTheirTcpTable, pOurTcpTable, size);

                    /* Don't sort on PID, so use basic helper */
                    if (bOrder)
                        qsort(pTheirTcpTable->table, pTheirTcpTable->dwNumEntries,
                              sizeof(MIB_TCPROW_OWNER_MODULE), TcpTableSorter);
                }

                HeapFree(GetProcessHeap(), 0, pOurTcpTable);
            }
        }
        break;

        case TCP_TABLE_OWNER_MODULE_CONNECTIONS:
        {
            PMIB_TCPTABLE_OWNER_MODULE pOurTcpTable = getTcpTable(ClassModule);
            PMIB_TCPTABLE_OWNER_MODULE pTheirTcpTable = pTcpTable;

            if (pOurTcpTable)
            {
                for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                {
                    if (pOurTcpTable->table[i].dwState != MIB_TCP_STATE_LISTEN)
                    {
                        ++count;
                    }
                }

                size = FIELD_OFFSET(MIB_TCPTABLE_OWNER_MODULE, table) + count * sizeof(MIB_TCPROW_OWNER_MODULE);
                if (size > *pdwSize || !pTheirTcpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    pTheirTcpTable->dwNumEntries = count;

                    for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                    {
                        if (pOurTcpTable->table[i].dwState != MIB_TCP_STATE_LISTEN)
                        {
                            memcpy(&pTheirTcpTable->table[count], &pOurTcpTable->table[i], sizeof(MIB_TCPROW_OWNER_MODULE));
                            ++count;
                        }
                    }
                    ASSERT(count == pTheirTcpTable->dwNumEntries);

                    /* Don't sort on PID, so use basic helper */
                    if (bOrder)
                        qsort(pTheirTcpTable->table, pTheirTcpTable->dwNumEntries,
                              sizeof(MIB_TCPROW_OWNER_MODULE), TcpTableSorter);
                }

                HeapFree(GetProcessHeap(), 0, pOurTcpTable);
            }
        }
        break;

        case TCP_TABLE_OWNER_MODULE_LISTENER:
        {
            PMIB_TCPTABLE_OWNER_MODULE pOurTcpTable = getTcpTable(ClassModule);
            PMIB_TCPTABLE_OWNER_MODULE pTheirTcpTable = pTcpTable;

            if (pOurTcpTable)
            {
                for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                {
                    if (pOurTcpTable->table[i].dwState == MIB_TCP_STATE_LISTEN)
                    {
                        ++count;
                    }
                }

                size = FIELD_OFFSET(MIB_TCPTABLE_OWNER_MODULE, table) + count * sizeof(MIB_TCPROW_OWNER_MODULE);
                if (size > *pdwSize || !pTheirTcpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    pTheirTcpTable->dwNumEntries = count;

                    for (i = 0, count = 0; i < pOurTcpTable->dwNumEntries; ++i)
                    {
                        if (pOurTcpTable->table[i].dwState == MIB_TCP_STATE_LISTEN)
                        {
                            memcpy(&pTheirTcpTable->table[count], &pOurTcpTable->table[i], sizeof(MIB_TCPROW_OWNER_MODULE));
                            ++count;
                        }
                    }
                    ASSERT(count == pTheirTcpTable->dwNumEntries);

                    /* Don't sort on PID, so use basic helper */
                    if (bOrder)
                        qsort(pTheirTcpTable->table, pTheirTcpTable->dwNumEntries,
                              sizeof(MIB_TCPROW_OWNER_MODULE), TcpTableSorter);
                }

                HeapFree(GetProcessHeap(), 0, pOurTcpTable);
            }
        }
        break;

        default:
            ret = ERROR_INVALID_PARAMETER;
            break;
    }

    return ret;
}

static int UdpTableSorter(const void *a, const void *b)
{
  int ret;

  if (a && b) {
    PMIB_UDPROW rowA = (PMIB_UDPROW)a, rowB = (PMIB_UDPROW)b;

    ret = rowA->dwLocalAddr - rowB->dwLocalAddr;
    if (ret == 0)
      ret = rowA->dwLocalPort - rowB->dwLocalPort;
  }
  else
    ret = 0;
  return ret;
}

/******************************************************************
 *    GetExtendedUdpTable (IPHLPAPI.@)
 *
 * Get the table of UDP endpoints available to the application.
 *
 * PARAMS
 *  pUdpTable [Out]    table struct with the filtered UDP endpoints available to application
 *  pdwSize   [In/Out] estimated size of the structure returned in pUdpTable, in bytes
 *  bOrder    [In]     whether to order the table
 *  ulAf	[in]	version of IP used by the UDP endpoints
 *  TableClass [in]	type of the UDP table structure from UDP_TABLE_CLASS
 *  Reserved [in]	reserved - this value must be zero
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: either ERROR_INSUFFICIENT_BUFFER or ERROR_INVALID_PARAMETER
 */
DWORD WINAPI GetExtendedUdpTable(PVOID pUdpTable, PDWORD pdwSize, BOOL bOrder, ULONG ulAf, UDP_TABLE_CLASS TableClass, ULONG Reserved)
{
    DWORD size;
    DWORD ret = NO_ERROR;

    if (!pdwSize)
    {
        return ERROR_INVALID_PARAMETER;
    }

    if (ulAf != AF_INET)
    {
        UNIMPLEMENTED;
        return ERROR_INVALID_PARAMETER;
    }

    switch (TableClass)
    {
        case UDP_TABLE_BASIC:
        {
            PMIB_UDPTABLE pOurUdpTable = getUdpTable(ClassBasic);
            PMIB_UDPTABLE pTheirUdpTable = pUdpTable;

            if (pOurUdpTable)
            {
                size = FIELD_OFFSET(MIB_UDPTABLE, table) + pOurUdpTable->dwNumEntries * sizeof(MIB_UDPROW);
                if (size > *pdwSize || !pTheirUdpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    memcpy(pTheirUdpTable, pOurUdpTable, size);

                    if (bOrder)
                        qsort(pTheirUdpTable->table, pTheirUdpTable->dwNumEntries,
                              sizeof(MIB_UDPROW), UdpTableSorter);
                }

                HeapFree(GetProcessHeap(), 0, pOurUdpTable);
            }
        }
        break;

        case UDP_TABLE_OWNER_PID:
        {
            PMIB_UDPTABLE_OWNER_PID pOurUdpTable = getUdpTable(ClassModulePid);
            PMIB_UDPTABLE_OWNER_PID pTheirUdpTable = pUdpTable;

            if (pOurUdpTable)
            {
                size = FIELD_OFFSET(MIB_UDPTABLE_OWNER_PID, table) + pOurUdpTable->dwNumEntries * sizeof(MIB_UDPROW_OWNER_PID);
                if (size > *pdwSize || !pTheirUdpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    memcpy(pTheirUdpTable, pOurUdpTable, size);

                    if (bOrder)
                        qsort(pTheirUdpTable->table, pTheirUdpTable->dwNumEntries,
                              sizeof(MIB_UDPROW_OWNER_PID), UdpTableSorter);
                }

                HeapFree(GetProcessHeap(), 0, pOurUdpTable);
            }
        }
        break;

        case UDP_TABLE_OWNER_MODULE:
        {
            PMIB_UDPTABLE_OWNER_MODULE pOurUdpTable = getUdpTable(ClassModule);
            PMIB_UDPTABLE_OWNER_MODULE pTheirUdpTable = pUdpTable;

            if (pOurUdpTable)
            {
                size = FIELD_OFFSET(MIB_UDPTABLE_OWNER_MODULE, table) + pOurUdpTable->dwNumEntries * sizeof(MIB_UDPROW_OWNER_MODULE);
                if (size > *pdwSize || !pTheirUdpTable)
                {
                    *pdwSize = size;
                    ret = ERROR_INSUFFICIENT_BUFFER;
                }
                else
                {
                    memcpy(pTheirUdpTable, pOurUdpTable, size);

                    if (bOrder)
                        qsort(pTheirUdpTable->table, pTheirUdpTable->dwNumEntries,
                              sizeof(MIB_UDPROW_OWNER_MODULE), UdpTableSorter);
                }

                HeapFree(GetProcessHeap(), 0, pOurUdpTable);
            }
        }
        break;

        default:
            ret = ERROR_INVALID_PARAMETER;
            break;
    }

    return ret;
}


/******************************************************************
 *    GetFriendlyIfIndex (IPHLPAPI.@)
 *
 * PARAMS
 *  IfIndex [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetFriendlyIfIndex(DWORD IfIndex)
{
  /* windows doesn't validate these, either, just makes sure the top byte is
     cleared.  I assume my ifenum module never gives an index with the top
     byte set. */
  TRACE("returning %ld\n", IfIndex);
  return IfIndex;
}


/******************************************************************
 *    GetIcmpStatistics (IPHLPAPI.@)
 *
 * PARAMS
 *  pStats [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetIcmpStatistics(PMIB_ICMP pStats)
{
  DWORD ret;

  TRACE("pStats %p\n", pStats);
  ret = getICMPStats(pStats);
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    GetIfEntry (IPHLPAPI.@)
 *
 * PARAMS
 *  pIfRow [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetIfEntry(PMIB_IFROW pIfRow)
{
  DWORD ret;
  const char *name;

  TRACE("pIfRow %p\n", pIfRow);
  if (!pIfRow)
    return ERROR_INVALID_PARAMETER;

  name = getInterfaceNameByIndex(pIfRow->dwIndex);
  if (name) {
    ret = getInterfaceEntryByIndex(pIfRow->dwIndex, pIfRow);
    if (ret == NO_ERROR)
      ret = getInterfaceStatsByName(name, pIfRow);
    consumeInterfaceName(name);
  }
  else
    ret = ERROR_INVALID_DATA;
  TRACE("returning %ld\n", ret);
  return ret;
}


static int IfTableSorter(const void *a, const void *b)
{
  int ret;

  if (a && b)
    ret = ((PMIB_IFROW)a)->dwIndex - ((PMIB_IFROW)b)->dwIndex;
  else
    ret = 0;
  return ret;
}


/******************************************************************
 *    GetIfTable (IPHLPAPI.@)
 *
 * PARAMS
 *  pIfTable [In/Out]
 *  pdwSize [In/Out]
 *  bOrder [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetIfTable(PMIB_IFTABLE pIfTable, PULONG pdwSize, BOOL bOrder)
{
  DWORD ret;

  TRACE("pIfTable %p, pdwSize %p, bOrder %ld\n", pdwSize, pdwSize,
   (DWORD)bOrder);
  if (!pdwSize)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD numInterfaces = getNumInterfaces();
    ULONG size;
    TRACE("GetIfTable: numInterfaces = %d\n", (int)numInterfaces);
    size = sizeof(MIB_IFTABLE) + (numInterfaces - 1) * sizeof(MIB_IFROW);

    if (!pIfTable || *pdwSize < size) {
      *pdwSize = size;
      ret = ERROR_INSUFFICIENT_BUFFER;
    }
    else {
      InterfaceIndexTable *table = getInterfaceIndexTable();

      if (table) {
        size = sizeof(MIB_IFTABLE) + (table->numIndexes - 1) *
         sizeof(MIB_IFROW);
        if (*pdwSize < size) {
          *pdwSize = size;
          ret = ERROR_INSUFFICIENT_BUFFER;
        }
        else {
          DWORD ndx;

          pIfTable->dwNumEntries = 0;
          for (ndx = 0; ndx < table->numIndexes; ndx++) {
            pIfTable->table[ndx].dwIndex = table->indexes[ndx];
            GetIfEntry(&pIfTable->table[ndx]);
            pIfTable->dwNumEntries++;
          }
          if (bOrder)
            qsort(pIfTable->table, pIfTable->dwNumEntries, sizeof(MIB_IFROW),
             IfTableSorter);
          ret = NO_ERROR;
        }
        free(table);
      }
      else
        ret = ERROR_OUTOFMEMORY;
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


/******************************************************************
 *    GetInterfaceInfo (IPHLPAPI.@)
 *
 * PARAMS
 *  pIfTable [In/Out]
 *  dwOutBufLen [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetInterfaceInfo(PIP_INTERFACE_INFO pIfTable, PULONG dwOutBufLen)
{
  DWORD ret;

  TRACE("pIfTable %p, dwOutBufLen %p\n", pIfTable, dwOutBufLen);
  if (!dwOutBufLen)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD numNonLoopbackInterfaces = getNumNonLoopbackInterfaces();
    ULONG size;
    TRACE("numNonLoopbackInterfaces == 0x%x\n", numNonLoopbackInterfaces);
    size = sizeof(IP_INTERFACE_INFO) + (numNonLoopbackInterfaces) *
     sizeof(IP_ADAPTER_INDEX_MAP);

    if (!pIfTable || *dwOutBufLen < size) {
      *dwOutBufLen = size;
      ret = ERROR_INSUFFICIENT_BUFFER;
    }
    else {
      InterfaceIndexTable *table = getNonLoopbackInterfaceIndexTable();

      if (table) {
        TRACE("table->numIndexes == 0x%x\n", table->numIndexes);
        size = sizeof(IP_INTERFACE_INFO) + (table->numIndexes) *
         sizeof(IP_ADAPTER_INDEX_MAP);
        if (*dwOutBufLen < size) {
          *dwOutBufLen = size;
          ret = ERROR_INSUFFICIENT_BUFFER;
        }
        else {
          DWORD ndx;

          pIfTable->NumAdapters = 0;
          for (ndx = 0; ndx < table->numIndexes; ndx++) {
            const char *walker, *name;
            WCHAR *assigner;

            pIfTable->Adapter[ndx].Index = table->indexes[ndx];
            name = getInterfaceNameByIndex(table->indexes[ndx]);
            wcscpy(pIfTable->Adapter[ndx].Name, L"\\DEVICE\\TCPIP_");
            for (walker = name, assigner = &pIfTable->Adapter[ndx].Name[14];
             walker && *walker &&
             assigner - pIfTable->Adapter[ndx].Name < MAX_ADAPTER_NAME - 1 - 14;
             walker++, assigner++)
              *assigner = *walker;
            *assigner = 0;
            consumeInterfaceName(name);
            pIfTable->NumAdapters++;
          }
          ret = NO_ERROR;
        }
        free(table);
      }
      else
        ret = ERROR_OUTOFMEMORY;
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


static int IpAddrTableSorter(const void *a, const void *b)
{
  int ret;

  if (a && b)
    ret = ((PMIB_IPADDRROW)a)->dwAddr - ((PMIB_IPADDRROW)b)->dwAddr;
  else
    ret = 0;
  return ret;
}


/******************************************************************
 *    GetIpAddrTable (IPHLPAPI.@)
 *
 * PARAMS
 *  pIpAddrTable [In/Out]
 *  pdwSize [In/Out]
 *  bOrder [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetIpAddrTable(PMIB_IPADDRTABLE pIpAddrTable, PULONG pdwSize, BOOL bOrder)
{
  DWORD ret;

  TRACE("pIpAddrTable %p, pdwSize %p, bOrder %ld\n", pIpAddrTable, pdwSize,
   (DWORD)bOrder);
  if (!pdwSize)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD numInterfaces = getNumInterfaces();
    ULONG size = sizeof(MIB_IPADDRTABLE) + (numInterfaces - 1) *
     sizeof(MIB_IPADDRROW);

    if (!pIpAddrTable || *pdwSize < size) {
      *pdwSize = size;
      ret = ERROR_INSUFFICIENT_BUFFER;
    }
    else {
      InterfaceIndexTable *table = getInterfaceIndexTable();

      if (table) {
        size = sizeof(MIB_IPADDRTABLE) + (table->numIndexes - 1) *
         sizeof(MIB_IPADDRROW);
        if (*pdwSize < size) {
          *pdwSize = size;
          ret = ERROR_INSUFFICIENT_BUFFER;
        }
        else {
          DWORD ndx, bcast;

          pIpAddrTable->dwNumEntries = 0;
          for (ndx = 0; ndx < table->numIndexes; ndx++) {
            pIpAddrTable->table[ndx].dwIndex = table->indexes[ndx];
            pIpAddrTable->table[ndx].dwAddr =
             getInterfaceIPAddrByIndex(table->indexes[ndx]);
            pIpAddrTable->table[ndx].dwMask =
             getInterfaceMaskByIndex(table->indexes[ndx]);
            /* the dwBCastAddr member isn't the broadcast address, it indicates
             * whether the interface uses the 1's broadcast address (1) or the
             * 0's broadcast address (0).
             */
            bcast = getInterfaceBCastAddrByIndex(table->indexes[ndx]);
            pIpAddrTable->table[ndx].dwBCastAddr =
             (bcast & pIpAddrTable->table[ndx].dwMask) ? 1 : 0;
            /* FIXME: hardcoded reasm size, not sure where to get it */
            pIpAddrTable->table[ndx].dwReasmSize = 65535;
            pIpAddrTable->table[ndx].unused1 = 0;
            pIpAddrTable->table[ndx].wType = MIB_IPADDR_PRIMARY; /* aka unused2 */
            pIpAddrTable->dwNumEntries++;
          }
          if (bOrder)
            qsort(pIpAddrTable->table, pIpAddrTable->dwNumEntries,
             sizeof(MIB_IPADDRROW), IpAddrTableSorter);
          ret = NO_ERROR;
        }
        free(table);
      }
      else
        ret = ERROR_OUTOFMEMORY;
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


static int IpForwardTableSorter(const void *a, const void *b)
{
  int ret;

  if (a && b) {
    PMIB_IPFORWARDROW rowA = (PMIB_IPFORWARDROW)a, rowB = (PMIB_IPFORWARDROW)b;

    ret = rowA->dwForwardDest - rowB->dwForwardDest;
    if (ret == 0) {
      ret = rowA->dwForwardProto - rowB->dwForwardProto;
      if (ret == 0) {
        ret = rowA->dwForwardPolicy - rowB->dwForwardPolicy;
        if (ret == 0)
          ret = rowA->dwForwardNextHop - rowB->dwForwardNextHop;
      }
    }
  }
  else
    ret = 0;
  return ret;
}


/******************************************************************
 *    GetIpForwardTable (IPHLPAPI.@)
 *
 * PARAMS
 *  pIpForwardTable [In/Out]
 *  pdwSize [In/Out]
 *  bOrder [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetIpForwardTable(PMIB_IPFORWARDTABLE pIpForwardTable, PULONG pdwSize, BOOL bOrder)
{
  DWORD ret;

  TRACE("pIpForwardTable %p, pdwSize %p, bOrder %ld\n", pIpForwardTable,
        pdwSize, (DWORD)bOrder);
  if (!pdwSize)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD numRoutes = getNumRoutes();
    ULONG sizeNeeded = sizeof(MIB_IPFORWARDTABLE) + (numRoutes - 1) *
     sizeof(MIB_IPFORWARDROW);

    if (!pIpForwardTable || *pdwSize < sizeNeeded) {
      *pdwSize = sizeNeeded;
      ret = ERROR_INSUFFICIENT_BUFFER;
    }
    else {
      RouteTable *table = getRouteTable();
      if (table) {
        sizeNeeded = sizeof(MIB_IPFORWARDTABLE) + (table->numRoutes - 1) *
         sizeof(MIB_IPFORWARDROW);
        if (*pdwSize < sizeNeeded) {
          *pdwSize = sizeNeeded;
          ret = ERROR_INSUFFICIENT_BUFFER;
        }
        else {
          DWORD ndx;

          pIpForwardTable->dwNumEntries = table->numRoutes;
          for (ndx = 0; ndx < table->numRoutes; ndx++) {
            pIpForwardTable->table[ndx].dwForwardIfIndex =
             table->routes[ndx].ifIndex;
            pIpForwardTable->table[ndx].dwForwardDest =
             table->routes[ndx].dest;
            pIpForwardTable->table[ndx].dwForwardMask =
             table->routes[ndx].mask;
            pIpForwardTable->table[ndx].dwForwardPolicy = 0;
            pIpForwardTable->table[ndx].dwForwardNextHop =
             table->routes[ndx].gateway;
            /* FIXME: this type is appropriate for local interfaces; may not
               always be appropriate */
            pIpForwardTable->table[ndx].dwForwardType = MIB_IPROUTE_TYPE_DIRECT;
            /* FIXME: other protos might be appropriate, e.g. the default route
               is typically set with MIB_IPPROTO_NETMGMT instead */
            pIpForwardTable->table[ndx].dwForwardProto = MIB_IPPROTO_LOCAL;
            /* punt on age and AS */
            pIpForwardTable->table[ndx].dwForwardAge = 0;
            pIpForwardTable->table[ndx].dwForwardNextHopAS = 0;
            pIpForwardTable->table[ndx].dwForwardMetric1 =
             table->routes[ndx].metric;
            /* rest of the metrics are 0.. */
            pIpForwardTable->table[ndx].dwForwardMetric2 = 0;
            pIpForwardTable->table[ndx].dwForwardMetric3 = 0;
            pIpForwardTable->table[ndx].dwForwardMetric4 = 0;
            pIpForwardTable->table[ndx].dwForwardMetric5 = 0;
          }
          if (bOrder)
            qsort(pIpForwardTable->table, pIpForwardTable->dwNumEntries,
             sizeof(MIB_IPFORWARDROW), IpForwardTableSorter);
          ret = NO_ERROR;
        }
        HeapFree(GetProcessHeap(), 0, table);
      }
      else
        ret = ERROR_OUTOFMEMORY;
    }
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


static int IpNetTableSorter(const void *a, const void *b)
{
  int ret;

  if (a && b)
    ret = ((PMIB_IPNETROW)a)->dwAddr - ((PMIB_IPNETROW)b)->dwAddr;
  else
    ret = 0;
  return ret;
}


/******************************************************************
 *    GetIpNetTable (IPHLPAPI.@)
 *
 * PARAMS
 *  pIpNetTable [In/Out]
 *  pdwSize [In/Out]
 *  bOrder [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetIpNetTable(PMIB_IPNETTABLE pIpNetTable, PULONG pdwSize, BOOL bOrder)
{
  DWORD ret = NO_ERROR;

  TRACE("pIpNetTable %p, pdwSize %p, bOrder %d\n", pIpNetTable, pdwSize,
   (DWORD)bOrder);
  if (!pdwSize)
    ret = ERROR_INVALID_PARAMETER;
  else {
    DWORD numEntries = getNumArpEntries();
    ULONG size = sizeof(MIB_IPNETTABLE);

    if (numEntries > 1)
      size += (numEntries - 1) * sizeof(MIB_IPNETROW);
    if (!pIpNetTable || *pdwSize < size) {
      *pdwSize = size;
      ret = ERROR_INSUFFICIENT_BUFFER;
    }
    else {
      PMIB_IPNETTABLE table = getArpTable();
      if (table) {
        size = sizeof(MIB_IPNETTABLE);
        if (table->dwNumEntries > 1)
          size += (table->dwNumEntries - 1) * sizeof(MIB_IPNETROW);
        if (*pdwSize < size) {
          *pdwSize = size;
          ret = ERROR_INSUFFICIENT_BUFFER;
        }
        else {
          *pdwSize = size;
          memcpy(pIpNetTable, table, size);
          if (bOrder)
            qsort(pIpNetTable->table, pIpNetTable->dwNumEntries,
             sizeof(MIB_IPNETROW), IpNetTableSorter);
          ret = NO_ERROR;
        }
        HeapFree(GetProcessHeap(), 0, table);
      }
      else
        ret = ERROR_OUTOFMEMORY;
    }
  }
  TRACE("returning %d\n", ret);
  return ret;
}


/******************************************************************
 *    GetIpStatistics (IPHLPAPI.@)
 *
 * PARAMS
 *  pStats [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetIpStatistics(PMIB_IPSTATS pStats)
{
    return GetIpStatisticsEx(pStats, PF_INET);
}

/******************************************************************
 *    GetIpStatisticsEx (IPHLPAPI.@)
 *
 * PARAMS
 *  pStats [In/Out]
 *  dwFamily [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetIpStatisticsEx(PMIB_IPSTATS pStats, DWORD dwFamily)
{
    HANDLE tcpFile;
    DWORD ret;

    if (!pStats)
        return ERROR_INVALID_PARAMETER;

    if (dwFamily != AF_INET && dwFamily != AF_INET6)
        return ERROR_INVALID_PARAMETER;

    if (!NT_SUCCESS(openTcpFile(&tcpFile, FILE_READ_DATA)))
        return ERROR_NOT_SUPPORTED;

    TRACE("pStats %p\n", pStats);
    ret = getIPStats(tcpFile, pStats);
    closeTcpFile(tcpFile);
    TRACE("returning %ld\n", ret);
    return ret;
}

/******************************************************************
 *    GetNetworkParams (IPHLPAPI.@)
 *
 * PARAMS
 *  pFixedInfo [In/Out]
 *  pOutBufLen [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetNetworkParams(PFIXED_INFO pFixedInfo, PULONG pOutBufLen)
{
  DWORD ret, size, type;
  LONG regReturn;
  HKEY hKey;
  PIPHLP_RES_INFO resInfo;

  TRACE("pFixedInfo %p, pOutBufLen %p\n", pFixedInfo, pOutBufLen);
  if (!pOutBufLen)
    return ERROR_INVALID_PARAMETER;

  resInfo = getResInfo();
  if (!resInfo)
    return ERROR_OUTOFMEMORY;

  size = sizeof(FIXED_INFO) + (resInfo->riCount > 1 ? (resInfo->riCount-1) *
   sizeof(IP_ADDR_STRING) : 0);
  if (!pFixedInfo || *pOutBufLen < size) {
    *pOutBufLen = size;
    disposeResInfo( resInfo );
    return ERROR_BUFFER_OVERFLOW;
  }

  memset(pFixedInfo, 0, size);
  /* Check for DhcpHostname and DhcpDomain first */
  regReturn = RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                            "SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters",
                            0,
                            KEY_READ,
                            &hKey);
  if (regReturn == ERROR_SUCCESS) {
      /* Windows doesn't honor DHCP option 12 even if RFC requires it if it is returned by DHCP server! */
#if 0
      type = REG_SZ;
      size = sizeof(pFixedInfo->HostName);
      regReturn = RegQueryValueExA(hKey,
                                      "DhcpHostname",
                                      NULL,
                                      &type,
                                      (LPBYTE)pFixedInfo->HostName,
                                      &size);
      if (regReturn == ERROR_FILE_NOT_FOUND || (regReturn == ERROR_SUCCESS && size < 1))
      {
#endif
          type = REG_SZ;
          size = sizeof(pFixedInfo->HostName);
          regReturn = RegQueryValueExA(hKey,
                                          "Hostname",
                                          NULL,
                                          &type,
                                          (LPBYTE)pFixedInfo->HostName,
                                          &size);
#if 0
      }
#endif

      type = REG_SZ;
      size = sizeof(pFixedInfo->DomainName);
      regReturn = RegQueryValueExA(hKey,
                                      "DhcpDomain",
                                      NULL,
                                      &type,
                                      (LPBYTE)pFixedInfo->DomainName,
                                      &size);
      if (regReturn == ERROR_FILE_NOT_FOUND || (regReturn == ERROR_SUCCESS && size < 1))
      {
          type = REG_SZ;
          size = sizeof(pFixedInfo->DomainName);
          regReturn = RegQueryValueExA(hKey,
                                          "Domain",
                                          NULL,
                                          &type,
                                          (LPBYTE)pFixedInfo->DomainName,
                                          &size);
      }
      RegCloseKey(hKey);
  }

  TRACE("GetComputerNameExA: %s\n", pFixedInfo->DomainName);

  if (resInfo->riCount > 0) 
  {
    CopyMemory(&pFixedInfo->DnsServerList, resInfo->DnsList, sizeof(IP_ADDR_STRING));
    if (resInfo->riCount > 1)
    {
      IP_ADDR_STRING *pSrc = resInfo->DnsList->Next;
      IP_ADDR_STRING *pTarget = (struct _IP_ADDR_STRING*)((char*)pFixedInfo + sizeof(FIXED_INFO));

      pFixedInfo->DnsServerList.Next = pTarget;

      do
      {
        CopyMemory(pTarget, pSrc, sizeof(IP_ADDR_STRING));
        resInfo->riCount--;
        if (resInfo->riCount > 1)
        {
          pTarget->Next = (IP_ADDR_STRING*)((char*)pTarget + sizeof(IP_ADDR_STRING));
          pTarget = pTarget->Next;
          pSrc = pSrc->Next;
        }
        else
        {
          pTarget->Next = NULL;
          break;
        }
      }
      while(TRUE);
    }
    else
    {
      pFixedInfo->DnsServerList.Next = NULL;
    }
  }

  pFixedInfo->NodeType = HYBRID_NODETYPE;
  regReturn = RegOpenKeyExA(HKEY_LOCAL_MACHINE,
   "SYSTEM\\CurrentControlSet\\Services\\VxD\\MSTCP", 0, KEY_READ, &hKey);
  if (regReturn != ERROR_SUCCESS)
    regReturn = RegOpenKeyExA(HKEY_LOCAL_MACHINE,
     "SYSTEM\\CurrentControlSet\\Services\\NetBT\\Parameters", 0, KEY_READ,
     &hKey);
  if (regReturn == ERROR_SUCCESS)
  {
    DWORD size = sizeof(pFixedInfo->ScopeId);

    RegQueryValueExA(hKey, "ScopeID", NULL, NULL, (PBYTE)pFixedInfo->ScopeId, &size);
    RegCloseKey(hKey);
  }

  disposeResInfo( resInfo );
  /* FIXME: can check whether routing's enabled in /proc/sys/net/ipv4/ip_forward
     I suppose could also check for a listener on port 53 to set EnableDns */
  ret = NO_ERROR;
  TRACE("returning %ld\n", ret);

  return ret;
}


/******************************************************************
 *    GetNumberOfInterfaces (IPHLPAPI.@)
 *
 * PARAMS
 *  pdwNumIf [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetNumberOfInterfaces(PDWORD pdwNumIf)
{
  DWORD ret;

  TRACE("pdwNumIf %p\n", pdwNumIf);
  if (!pdwNumIf)
    ret = ERROR_INVALID_PARAMETER;
  else {
    *pdwNumIf = getNumInterfaces();
    ret = NO_ERROR;
  }
  TRACE("returning %ld\n", ret);
  return ret;
}


static DWORD GetOwnerModuleFromPidEntry(DWORD OwningPid, TCPIP_OWNER_MODULE_INFO_CLASS Class, PVOID Buffer, PDWORD pdwSize)
{
    HANDLE Process;
    DWORD FileLen, PathLen, Error;
    WCHAR File[MAX_PATH], Path[MAX_PATH];
    PTCPIP_OWNER_MODULE_BASIC_INFO BasicInfo;

    if (IsBadWritePtr(pdwSize, sizeof(DWORD)) ||
        IsBadWritePtr(Buffer, *pdwSize))
    {
        return ERROR_INVALID_PARAMETER;
    }

    if (OwningPid == 0)
    {
        return ERROR_NOT_FOUND;
    }

    Process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, OwningPid);
    if (Process == NULL)
    {
        return GetLastError();
    }

    FileLen = GetModuleBaseNameW(Process, NULL, File, MAX_PATH);
    if (FileLen != 0)
    {
        PathLen = GetModuleFileNameExW(Process, NULL, Path, MAX_PATH);
        if (PathLen == 0)
        {
            CloseHandle(Process);
            return GetLastError();
        }

        /* Add NULL char */
        ++FileLen;
        ++PathLen;
        PathLen *= sizeof(WCHAR);
        FileLen *= sizeof(WCHAR);
    }
    else
    {
        Error = GetLastError();

        if (Error == ERROR_PARTIAL_COPY)
        {
            wcscpy(File, L"System");
            wcscpy(Path, L"System");

            PathLen = sizeof(L"System");
            FileLen = sizeof(L"System");
        }
        else
        {
            CloseHandle(Process);
            return Error;
        }
    }

    CloseHandle(Process);

    if (*pdwSize < sizeof(TCPIP_OWNER_MODULE_BASIC_INFO) + PathLen + FileLen)
    {
        *pdwSize = sizeof(TCPIP_OWNER_MODULE_BASIC_INFO) + PathLen + FileLen;
        return ERROR_INSUFFICIENT_BUFFER;
    }

    BasicInfo = Buffer;
    BasicInfo->pModuleName = (PVOID)((ULONG_PTR)BasicInfo + sizeof(TCPIP_OWNER_MODULE_BASIC_INFO));
    BasicInfo->pModulePath = (PVOID)((ULONG_PTR)BasicInfo->pModuleName + FileLen);
    wcscpy(BasicInfo->pModuleName, File);
    wcscpy(BasicInfo->pModulePath, Path);
    *pdwSize = sizeof(TCPIP_OWNER_MODULE_BASIC_INFO) + PathLen + FileLen;

    return NO_ERROR;
}

static DWORD GetOwnerModuleFromTagEntry(DWORD OwningPid, DWORD OwningTag, TCPIP_OWNER_MODULE_INFO_CLASS Class, PVOID Buffer, PDWORD pdwSize)
{
    UINT Size;
    HRESULT Res;
    HANDLE hAdvapi32;
    WCHAR SysDir[MAX_PATH];
    PTCPIP_OWNER_MODULE_BASIC_INFO BasicInfo;
    ULONG (NTAPI *_I_QueryTagInformation)(PVOID, DWORD, PVOID);
    struct
    {
        DWORD ProcessId;
        DWORD ServiceTag;
        DWORD TagType;
        PWSTR Buffer;
    } ServiceQuery;

    if (IsBadWritePtr(pdwSize, sizeof(DWORD)) ||
        IsBadWritePtr(Buffer, *pdwSize))
    {
        return ERROR_INVALID_PARAMETER;
    }

    /* First, secure (avoid injections) load advapi32.dll */
    Size = GetSystemDirectoryW(SysDir, MAX_PATH);
    if (Size == 0)
    {
        return GetLastError();
    }

    Res = StringCchCatW(&SysDir[Size], MAX_PATH - Size, L"\\advapi32.dll");
    if (FAILED(Res))
    {
        return Res;
    }

    hAdvapi32 = GetModuleHandleW(SysDir);
    if (hAdvapi32 == NULL)
    {
        return GetLastError();
    }

    /* Now, we'll query the service associated with the tag */
    _I_QueryTagInformation = (PVOID)GetProcAddress(hAdvapi32, "I_QueryTagInformation");
    if (_I_QueryTagInformation == NULL)
    {
        return GetLastError();
    }

    /* Set tag and PID for the query */
    ServiceQuery.ProcessId = OwningPid;
    ServiceQuery.ServiceTag = OwningTag;
    ServiceQuery.TagType = 0;
    ServiceQuery.Buffer = NULL;

    /* And query */
    Res = _I_QueryTagInformation(NULL, 1, &ServiceQuery);
    if (Res != ERROR_SUCCESS)
    {
        return Res;
    }

    /* Compute service name length */
    Size = wcslen(ServiceQuery.Buffer) * sizeof(WCHAR) + sizeof(UNICODE_NULL);

    /* We'll copy it twice, so make sure we have enough room */
    if (*pdwSize < sizeof(TCPIP_OWNER_MODULE_BASIC_INFO) + 2 * Size)
    {
        *pdwSize = sizeof(TCPIP_OWNER_MODULE_BASIC_INFO) + 2 * Size;
        LocalFree(ServiceQuery.Buffer);
        return ERROR_INSUFFICIENT_BUFFER;
    }

    /* Copy back data */
    BasicInfo = Buffer;
    BasicInfo->pModuleName = (PVOID)((ULONG_PTR)BasicInfo + sizeof(TCPIP_OWNER_MODULE_BASIC_INFO));
    BasicInfo->pModulePath = (PVOID)((ULONG_PTR)BasicInfo->pModuleName + Size);
    wcscpy(BasicInfo->pModuleName, ServiceQuery.Buffer);
    wcscpy(BasicInfo->pModulePath, ServiceQuery.Buffer);
    *pdwSize = sizeof(TCPIP_OWNER_MODULE_BASIC_INFO) + 2 * Size;
    LocalFree(ServiceQuery.Buffer);

    return NO_ERROR;
}

/******************************************************************
 *    GetOwnerModuleFromTcpEntry (IPHLPAPI.@)
 *
 * Get data about the module that issued the context bind for a specific IPv4 TCP endpoint in a MIB table row
 *
 * PARAMS
 *  pTcpEntry [in]    pointer to a MIB_TCPROW_OWNER_MODULE structure
 *  Class [in]    	TCPIP_OWNER_MODULE_INFO_CLASS enumeration value
 *  Buffer [out]     	pointer a buffer containing a TCPIP_OWNER_MODULE_BASIC_INFO structure with the owner module data. 
 *  pdwSize [in, out]	estimated size of the structure returned in Buffer, in bytes
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: ERROR_INSUFFICIENT_BUFFER, ERROR_INVALID_PARAMETER, ERROR_NOT_ENOUGH_MEMORY
 * 	       ERROR_NOT_FOUND or ERROR_PARTIAL_COPY
 *
 * NOTES
 * The type of data returned in Buffer is indicated by the value of the Class parameter.
 */
DWORD WINAPI GetOwnerModuleFromTcpEntry(PMIB_TCPROW_OWNER_MODULE pTcpEntry, TCPIP_OWNER_MODULE_INFO_CLASS Class, PVOID Buffer, PDWORD pdwSize)
{
    /* If we have a service tag, that's a service connection */
    if (pTcpEntry->OwningModuleInfo[0] != 0)
    {
        return GetOwnerModuleFromTagEntry(pTcpEntry->dwOwningPid, (DWORD)(pTcpEntry->OwningModuleInfo[0]), Class, Buffer, pdwSize);
    }
    else
    {
        return GetOwnerModuleFromPidEntry(pTcpEntry->dwOwningPid, Class, Buffer, pdwSize);
    }
}

/******************************************************************
 *    GetOwnerModuleFromUdpEntry (IPHLPAPI.@)
 *
 * Get data about the module that issued the context bind for a specific IPv4 UDP endpoint in a MIB table row
 *
 * PARAMS
 *  pUdpEntry [in]    pointer to a MIB_UDPROW_OWNER_MODULE structure
 *  Class [in]    	TCPIP_OWNER_MODULE_INFO_CLASS enumeration value
 *  Buffer [out]     	pointer a buffer containing a TCPIP_OWNER_MODULE_BASIC_INFO structure with the owner module data. 
 *  pdwSize [in, out]	estimated size of the structure returned in Buffer, in bytes
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: ERROR_INSUFFICIENT_BUFFER, ERROR_INVALID_PARAMETER, ERROR_NOT_ENOUGH_MEMORY
 * 	       ERROR_NOT_FOUND or ERROR_PARTIAL_COPY
 *
 * NOTES
 * The type of data returned in Buffer is indicated by the value of the Class parameter.
 */
DWORD WINAPI GetOwnerModuleFromUdpEntry(PMIB_UDPROW_OWNER_MODULE pUdpEntry, TCPIP_OWNER_MODULE_INFO_CLASS Class, PVOID Buffer, PDWORD pdwSize)
{
    /* If we have a service tag, that's a service connection */
    if (pUdpEntry->OwningModuleInfo[0] != 0)
    {
        return GetOwnerModuleFromTagEntry(pUdpEntry->dwOwningPid, (DWORD)(pUdpEntry->OwningModuleInfo[0]), Class, Buffer, pdwSize);
    }
    else
    {
        return GetOwnerModuleFromPidEntry(pUdpEntry->dwOwningPid, Class, Buffer, pdwSize);
    }
}

static void CreateNameServerListEnumNamesFunc( PWCHAR Interface, PWCHAR Server, PVOID Data)
{
  IP_ADDR_STRING *pNext;
  PNAME_SERVER_LIST_CONTEXT Context = (PNAME_SERVER_LIST_CONTEXT)Data;

  if (!Context->NumServers)
  {
    if (Context->uSizeAvailable >= Context->uSizeRequired)
    {
      WideCharToMultiByte(CP_ACP, 0, Server, -1, Context->pData->DnsServerList.IpAddress.String, 16, NULL, NULL);
      Context->pData->DnsServerList.IpAddress.String[15] = '\0';
      Context->pLastAddr = &Context->pData->DnsServerList;
    }
  }
  else
  {
     Context->uSizeRequired += sizeof(IP_ADDR_STRING);
     if (Context->uSizeAvailable >= Context->uSizeRequired)
     {
         pNext = (IP_ADDR_STRING*)(((char*)Context->pLastAddr) + sizeof(IP_ADDR_STRING));
         WideCharToMultiByte(CP_ACP, 0, Server, -1, pNext->IpAddress.String, 16, NULL, NULL);
         pNext->IpAddress.String[15] = '\0';
         Context->pLastAddr->Next = pNext;
         Context->pLastAddr = pNext;
         pNext->Next = NULL;
     }
  }
  Context->NumServers++;
}

/******************************************************************
 *    GetPerAdapterInfo (IPHLPAPI.@)
 *
 * PARAMS
 *  IfIndex [In]
 *  pPerAdapterInfo [In/Out]
 *  pOutBufLen [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetPerAdapterInfo(ULONG IfIndex, PIP_PER_ADAPTER_INFO pPerAdapterInfo, PULONG pOutBufLen)
{
  HKEY hkey;
  DWORD dwSize = 0;
  const char *ifName;
  NAME_SERVER_LIST_CONTEXT Context;
  WCHAR keyname[200] = L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces\\";

  if (!pOutBufLen)
    return ERROR_INVALID_PARAMETER;

  if (!pPerAdapterInfo || *pOutBufLen < sizeof(IP_PER_ADAPTER_INFO))
  {
    *pOutBufLen = sizeof(IP_PER_ADAPTER_INFO);
    return ERROR_BUFFER_OVERFLOW;
  }

  ifName = getInterfaceNameByIndex(IfIndex);
  if (!ifName)
    return ERROR_INVALID_PARAMETER;

  MultiByteToWideChar(CP_ACP, 0, ifName, -1, &keyname[62], sizeof(keyname)/sizeof(WCHAR) - 63);
  HeapFree(GetProcessHeap(), 0, (LPVOID)ifName);

  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, keyname, 0, KEY_READ, &hkey) != ERROR_SUCCESS)
  {
    return ERROR_NOT_SUPPORTED;
  }
  Context.NumServers = 0;
  Context.uSizeAvailable = *pOutBufLen;
  Context.uSizeRequired = sizeof(IP_PER_ADAPTER_INFO);
  Context.pData = pPerAdapterInfo;

  if (*pOutBufLen >= sizeof(IP_PER_ADAPTER_INFO))
    ZeroMemory(pPerAdapterInfo, sizeof(IP_PER_ADAPTER_INFO));

  EnumNameServers(hkey, &keyname[62], &Context, CreateNameServerListEnumNamesFunc);

  if (Context.uSizeRequired > Context.uSizeAvailable)
  {
    *pOutBufLen = Context.uSizeRequired;
    RegCloseKey(hkey);
    return ERROR_BUFFER_OVERFLOW;
  }

  if(RegQueryValueExW(hkey, L"NameServer", NULL, NULL, NULL, &dwSize) == ERROR_SUCCESS)
  {
    pPerAdapterInfo->AutoconfigActive = FALSE;
  }
  else
  {
    pPerAdapterInfo->AutoconfigActive = TRUE;
  }

  RegCloseKey(hkey);
  return NOERROR;
}


/******************************************************************
 *    GetRTTAndHopCount (IPHLPAPI.@)
 *
 * PARAMS
 *  DestIpAddress [In]
 *  HopCount [In/Out]
 *  MaxHops [In]
 *  RTT [In/Out]
 *
 * RETURNS
 *  BOOL
 */
BOOL WINAPI GetRTTAndHopCount(IPAddr DestIpAddress, PULONG HopCount, ULONG MaxHops, PULONG RTT)
{
  TRACE("DestIpAddress 0x%08lx, HopCount %p, MaxHops %ld, RTT %p\n",
   DestIpAddress, HopCount, MaxHops, RTT);
  FIXME(":stub\n");
  return (BOOL) 0;
}


/******************************************************************
 *    GetTcpStatisticsEx (IPHLPAPI.@)
 *
 * PARAMS
 *  pStats [In/Out]
 *  dwFamily [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetTcpStatisticsEx(PMIB_TCPSTATS pStats, DWORD dwFamily)
{
    HANDLE tcpFile;
    DWORD ret;

    if (!pStats)
        return ERROR_INVALID_PARAMETER;

    if (dwFamily != AF_INET && dwFamily != AF_INET6)
        return ERROR_INVALID_PARAMETER;

    if (!NT_SUCCESS(openTcpFile(&tcpFile, FILE_READ_DATA)))
        return ERROR_NOT_SUPPORTED;

    TRACE("pStats %p\n", pStats);
    ret = getTCPStats(tcpFile, pStats);
    closeTcpFile(tcpFile);
    TRACE("returning %ld\n", ret);
    return ret;
}

/******************************************************************
 *    GetTcpStatistics (IPHLPAPI.@)
 *
 * PARAMS
 *  pStats [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetTcpStatistics(PMIB_TCPSTATS pStats)
{
    return GetTcpStatisticsEx(pStats, PF_INET);
}


/******************************************************************
 *    GetTcpTable (IPHLPAPI.@)
 *
 * Get the table of active TCP connections.
 *
 * PARAMS
 *  pTcpTable [Out]    buffer for TCP connections table
 *  pdwSize   [In/Out] length of output buffer
 *  bOrder    [In]     whether to order the table
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 *
 * NOTES
 *  If pdwSize is less than required, the function will return 
 *  ERROR_INSUFFICIENT_BUFFER, and *pdwSize will be set to 
 *  the required byte size.
 *  If bOrder is true, the returned table will be sorted, first by
 *  local address and port number, then by remote address and port
 *  number.
 */
DWORD WINAPI GetTcpTable(PMIB_TCPTABLE pTcpTable, PDWORD pdwSize, BOOL bOrder)
{
    return GetExtendedTcpTable(pTcpTable, pdwSize, bOrder, AF_INET, TCP_TABLE_BASIC_ALL, 0);
}


/******************************************************************
 *    GetUdpStatisticsEx (IPHLPAPI.@)
 *
 * PARAMS
 *  pStats [In/Out]
 *  dwFamily [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetUdpStatisticsEx(PMIB_UDPSTATS pStats, DWORD dwFamily)
{
    HANDLE tcpFile;
    DWORD ret;

    if (!pStats)
        return ERROR_INVALID_PARAMETER;

    if (dwFamily != AF_INET && dwFamily != AF_INET6)
        return ERROR_INVALID_PARAMETER;

    if (!NT_SUCCESS(openTcpFile(&tcpFile, FILE_READ_DATA)))
        return ERROR_NOT_SUPPORTED;

    TRACE("pStats %p\n", pStats);
    ret = getUDPStats(tcpFile, pStats);
    closeTcpFile(tcpFile);
    TRACE("returning %ld\n", ret);
    return ret;
}

/******************************************************************
 *    GetUdpStatistics (IPHLPAPI.@)
 *
 * PARAMS
 *  pStats [In/Out]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetUdpStatistics(PMIB_UDPSTATS pStats)
{
    return GetUdpStatisticsEx(pStats, PF_INET);
}


/******************************************************************
 *    GetUdpTable (IPHLPAPI.@)
 *
 * PARAMS
 *  pUdpTable [In/Out]
 *  pdwSize [In/Out]
 *  bOrder [In]
 *
 * RETURNS
 *  DWORD
 */
DWORD WINAPI GetUdpTable(PMIB_UDPTABLE pUdpTable, PDWORD pdwSize, BOOL bOrder)
{
    return GetExtendedUdpTable(pUdpTable, pdwSize, bOrder, AF_INET, UDP_TABLE_BASIC, 0);
}


/******************************************************************
 *    GetUniDirectionalAdapterInfo (IPHLPAPI.@)
 *
 * This is a Win98-only function to get information on "unidirectional"
 * adapters.  Since this is pretty nonsensical in other contexts, it
 * never returns anything.
 *
 * PARAMS
 *  pIPIfInfo   [Out] buffer for adapter infos
 *  dwOutBufLen [Out] length of the output buffer
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 *
 * FIXME
 *  Stub, returns ERROR_NOT_SUPPORTED.
 */
DWORD WINAPI GetUniDirectionalAdapterInfo(PIP_UNIDIRECTIONAL_ADAPTER_ADDRESS pIPIfInfo, PULONG dwOutBufLen)
{
  TRACE("pIPIfInfo %p, dwOutBufLen %p\n", pIPIfInfo, dwOutBufLen);
  /* a unidirectional adapter?? not bloody likely! */
  return ERROR_NOT_SUPPORTED;
}


/* The DHCP client knows an adapter by its GUID, an IP_ADAPTER_INDEX_MAP
 * has the name of its device: \DEVICE\TCPIP_{GUID} */
static LPWSTR getDhcpAdapterName(PIP_ADAPTER_INDEX_MAP AdapterInfo)
{
  static const WCHAR Prefix[] = L"\\DEVICE\\TCPIP_";
  const DWORD Length = ARRAYSIZE(Prefix) - 1;

  if (!_wcsnicmp(AdapterInfo->Name, Prefix, Length))
      return AdapterInfo->Name + Length;

  return AdapterInfo->Name;
}


/******************************************************************
 *    IpReleaseAddress (IPHLPAPI.@)
 *
 * Release an IP obtained through DHCP,
 *
 * PARAMS
 *  AdapterInfo [In] adapter to release IP address
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 */
DWORD WINAPI IpReleaseAddress(PIP_ADAPTER_INDEX_MAP AdapterInfo)
{
  DWORD Status, Version = 0;

  if (!AdapterInfo)
      return ERROR_INVALID_PARAMETER;

  /* Maybe we should do this in DllMain */
  if (DhcpCApiInitialize(&Version) != ERROR_SUCCESS)
      return ERROR_PROC_NOT_FOUND;

  Status = DhcpReleaseParameters(getDhcpAdapterName(AdapterInfo));

  DhcpCApiCleanup();

  return Status;
}


/******************************************************************
 *    IpRenewAddress (IPHLPAPI.@)
 *
 * Renew an IP obtained through DHCP.
 *
 * PARAMS
 *  AdapterInfo [In] adapter to renew IP address
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 */
DWORD WINAPI IpRenewAddress(PIP_ADAPTER_INDEX_MAP AdapterInfo)
{
  DWORD Status, Version = 0;

  if (!AdapterInfo)
      return ERROR_INVALID_PARAMETER;

  /* Maybe we should do this in DllMain */
  if (DhcpCApiInitialize(&Version) != ERROR_SUCCESS)
      return ERROR_PROC_NOT_FOUND;

  Status = DhcpAcquireParameters(getDhcpAdapterName(AdapterInfo));

  DhcpCApiCleanup();

  return Status;
}


/******************************************************************
 *    NotifyAddrChange (IPHLPAPI.@)
 *
 * Notify caller whenever the ip-interface map is changed.
 *
 * PARAMS
 *  Handle     [Out] handle usable in asynchronous notification
 *  overlapped [In]  overlapped structure that notifies the caller
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 *
 * FIXME
 *  Stub, returns ERROR_NOT_SUPPORTED.
 */
DWORD WINAPI NotifyAddrChange(PHANDLE Handle, LPOVERLAPPED overlapped)
{
  FIXME("(Handle %p, overlapped %p): stub\n", Handle, overlapped);
  if (Handle) *Handle = INVALID_HANDLE_VALUE;
  if (overlapped) ((IO_STATUS_BLOCK *) overlapped)->Status = STATUS_PENDING;
  return ERROR_IO_PENDING;
}


/******************************************************************
 *    NotifyRouteChange (IPHLPAPI.@)
 *
 * Notify caller whenever the ip routing table is changed.
 *
 * PARAMS
 *  Handle     [Out] handle usable in asynchronous notification
 *  overlapped [In]  overlapped structure that notifies the caller
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 *
 * FIXME
 *  Stub, returns ERROR_NOT_SUPPORTED.
 */
DWORD WINAPI NotifyRouteChange(PHANDLE Handle, LPOVERLAPPED overlapped)
{
  FIXME("(Handle %p, overlapped %p): stub\n", Handle, overlapped);
  return ERROR_NOT_SUPPORTED;
}

/******************************************************************
 *    SendARP (IPHLPAPI.@)
 *
 * Send an ARP request.
 *
 * PARAMS
 *  DestIP     [In]     attempt to obtain this IP
 *  SrcIP      [In]     optional sender IP address
 *  pMacAddr   [Out]    buffer for the mac address
 *  PhyAddrLen [In/Out] length of the output buffer
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 */
DWORD WINAPI SendARP(IPAddr DestIP, IPAddr SrcIP, PULONG pMacAddr, PULONG PhyAddrLen)
{
  IPAddr IPs[2];
  ULONG Size;

  if (IsBadWritePtr(pMacAddr, sizeof(ULONG)) || IsBadWritePtr(PhyAddrLen, sizeof(ULONG)))
    return ERROR_INVALID_PARAMETER;

  IPs[0] = DestIP;
  IPs[1] = SrcIP;
  Size = sizeof(IPs);
  return TCPSendIoctl(INVALID_HANDLE_VALUE, IOCTL_QUERY_IP_HW_ADDRESS, IPs, &Size, pMacAddr, PhyAddrLen);
}


/******************************************************************
 *    SetIfEntry (IPHLPAPI.@)
 *
 * Set the administrative status of an interface.
 *
 * PARAMS
 *  pIfRow [In] dwAdminStatus member specifies the new status.
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 *
 * FIXME
 *  Stub, returns ERROR_NOT_SUPPORTED.
 */
DWORD WINAPI SetIfEntry(PMIB_IFROW pIfRow)
{
  FIXME("(pIfRow %p): stub\n", pIfRow);
  /* this is supposed to set an interface administratively up or down.
     Could do SIOCSIFFLAGS and set/clear IFF_UP, but, not sure I want to, and
     this sort of down is indistinguishable from other sorts of down (e.g. no
     link). */
  return ERROR_NOT_SUPPORTED;
}


/******************************************************************
 *    SetIpForwardEntry (IPHLPAPI.@)
 *
 * Modify an existing route.
 *
 * PARAMS
 *  pRoute [In] route with the new information
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 */
DWORD WINAPI SetIpForwardEntry(PMIB_IPFORWARDROW pRoute)
{
    return setIpForwardEntry( pRoute );
}


/******************************************************************
 *    SetIpNetEntry (IPHLPAPI.@)
 *
 * Modify an existing ARP entry.
 *
 * PARAMS
 *  pArpEntry [In] ARP entry with the new information
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 */
DWORD WINAPI SetIpNetEntry(PMIB_IPNETROW pArpEntry)
{
  HANDLE tcpFile;
  NTSTATUS status;
  TCP_REQUEST_SET_INFORMATION_EX_ARP_ENTRY req =
      TCP_REQUEST_SET_INFORMATION_INIT;
  TDIEntityID id;
  DWORD returnSize;
  PMIB_IPNETROW arpBuff;

  if (!pArpEntry)
      return ERROR_INVALID_PARAMETER;

  if (!NT_SUCCESS(openTcpFile( &tcpFile, FILE_READ_DATA | FILE_WRITE_DATA )))
      return ERROR_NOT_SUPPORTED;

  if (!NT_SUCCESS(getIpEntityByInterfaceIndex( tcpFile,
                                               pArpEntry->dwIndex,
                                               &id )))
  {
      closeTcpFile(tcpFile);
      return ERROR_INVALID_PARAMETER;
  }

  req.Req.ID.toi_class = INFO_CLASS_PROTOCOL;
  req.Req.ID.toi_type = INFO_TYPE_PROVIDER;
  req.Req.ID.toi_id = IP_MIB_ARPTABLE_ENTRY_ID;
  req.Req.ID.toi_entity.tei_instance = id.tei_instance;
  req.Req.ID.toi_entity.tei_entity = AT_ENTITY;
  req.Req.BufferSize = sizeof(MIB_IPNETROW);
  arpBuff = (PMIB_IPNETROW)&req.Req.Buffer[0];

  RtlCopyMemory(arpBuff, pArpEntry, sizeof(MIB_IPNETROW));

  status = DeviceIoControl( tcpFile,
                            IOCTL_TCP_SET_INFORMATION_EX,
                            &req,
                            sizeof(req),
                            NULL,
                            0,
                            &returnSize,
                            NULL );

  closeTcpFile(tcpFile);

  if (status)
     return NO_ERROR;
  else
     return ERROR_INVALID_PARAMETER;
}


/******************************************************************
 *    SetIpStatistics (IPHLPAPI.@)
 *
 * Toggle IP forwarding and det the default TTL value.
 *
 * PARAMS
 *  pIpStats [In] IP statistics with the new information
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 *
 * FIXME
 *  Stub, returns NO_ERROR.
 */
DWORD WINAPI SetIpStatistics(PMIB_IPSTATS pIpStats)
{
  FIXME("(pIpStats %p): stub\n", pIpStats);
  return 0;
}


/******************************************************************
 *    SetIpTTL (IPHLPAPI.@)
 *
 * Set the default TTL value.
 *
 * PARAMS
 *  nTTL [In] new TTL value
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 *
 * FIXME
 *  Stub, returns NO_ERROR.
 */
DWORD WINAPI SetIpTTL(UINT nTTL)
{
  FIXME("(nTTL %d): stub\n", nTTL);
  return 0;
}


/******************************************************************
 *    SetTcpEntry (IPHLPAPI.@)
 *
 * Set the state of a TCP connection.
 *
 * PARAMS
 *  pTcpRow [In] specifies connection with new state
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 *
 * FIXME
 *  Stub, returns NO_ERROR.
 */
DWORD WINAPI SetTcpEntry(PMIB_TCPROW pTcpRow)
{
  FIXME("(pTcpRow %p): stub\n", pTcpRow);
  return 0;
}


/******************************************************************
 *    UnenableRouter (IPHLPAPI.@)
 *
 * Decrement the IP-forwarding reference count. Turn off IP-forwarding
 * if it reaches zero.
 *
 * PARAMS
 *  pOverlapped     [In/Out] should be the same as in EnableRouter()
 *  lpdwEnableCount [Out]    optional, receives reference count
 *
 * RETURNS
 *  Success: NO_ERROR
 *  Failure: error code from winerror.h
 *
 * FIXME
 *  Stub, returns ERROR_NOT_SUPPORTED.
 */
DWORD WINAPI UnenableRouter(OVERLAPPED * pOverlapped, LPDWORD lpdwEnableCount)
{
  FIXME("(pOverlapped %p, lpdwEnableCount %p): stub\n", pOverlapped,
   lpdwEnableCount);
  return ERROR_NOT_SUPPORTED;
}

/*
 * @unimplemented
 */
DWORD WINAPI GetIpErrorString(IP_STATUS ErrorCode,PWCHAR Buffer,PDWORD Size)
{
    FIXME(":stub\n");
    return 0L;
}


/*
 * @unimplemented
 */
PIP_ADAPTER_ORDER_MAP WINAPI GetAdapterOrderMap(VOID)
{
    FIXME(":stub\n");
    return 0L;
}

#ifdef GetAdaptersAddressesV1
DWORD WINAPI DECLSPEC_HOTPATCH GetAdaptersAddresses(ULONG Family,ULONG Flags,PVOID Reserved,PIP_ADAPTER_ADDRESSES pAdapterAddresses,PULONG pOutBufLen)
{
    InterfaceIndexTable *indexTable;
    IFInfo ifInfo;
    int i;
    ULONG ret, requiredSize = 0;
    PIP_ADAPTER_ADDRESSES currentAddress;
    PUCHAR currentLocation;
    HANDLE tcpFile;

    if (!pOutBufLen) return ERROR_INVALID_PARAMETER;
    if (Reserved) return ERROR_INVALID_PARAMETER;

    indexTable = getInterfaceIndexTable();
    if (!indexTable)
        return ERROR_NOT_ENOUGH_MEMORY;

    ret = openTcpFile(&tcpFile, FILE_READ_DATA);
    if (!NT_SUCCESS(ret))
    {
        free(indexTable);
        return ERROR_NO_DATA;
    }

    for (i = indexTable->numIndexes; i >= 0; i--)
    {
        if (NT_SUCCESS(getIPAddrEntryForIf(tcpFile,
                                           NULL,
                                           indexTable->indexes[i],
                                           &ifInfo)))
        {
            /* The whole struct */
            requiredSize += sizeof(IP_ADAPTER_ADDRESSES);

            /* Friendly name */
            if (!(Flags & GAA_FLAG_SKIP_FRIENDLY_NAME))
                requiredSize += ifInfo.if_info.ent.if_descrlen + 1; //FIXME

            /* Adapter name */
            requiredSize += ifInfo.if_info.ent.if_descrlen + 1;

            /* Unicast address */
            if (!(Flags & GAA_FLAG_SKIP_UNICAST))
                requiredSize += sizeof(IP_ADAPTER_UNICAST_ADDRESS);

            /* FIXME: Implement multicast, anycast, and dns server stuff */

            /* FIXME: Implement dns suffix and description */
            requiredSize += 2 * sizeof(WCHAR);

            /* We're only going to implement what's required for XP SP0 */
        }
    }
    TRACE("size: %d, requiredSize: %d\n", *pOutBufLen, requiredSize);
    if (!pAdapterAddresses || *pOutBufLen < requiredSize)
    {
        *pOutBufLen = requiredSize;
        closeTcpFile(tcpFile);
        free(indexTable);
        return ERROR_BUFFER_OVERFLOW;
    }

    RtlZeroMemory(pAdapterAddresses, requiredSize);

    /* Let's set up the pointers */
    currentAddress = pAdapterAddresses;
    for (i = indexTable->numIndexes; i >= 0; i--)
    {
        if (NT_SUCCESS(getIPAddrEntryForIf(tcpFile,
                                           NULL,
                                           indexTable->indexes[i],
                                           &ifInfo)))
        {
            currentLocation = (PUCHAR)currentAddress + (ULONG_PTR)sizeof(IP_ADAPTER_ADDRESSES);

            /* FIXME: Friendly name */
            if (!(Flags & GAA_FLAG_SKIP_FRIENDLY_NAME))
            {
                currentAddress->FriendlyName = (PVOID)currentLocation;
                currentLocation += sizeof(WCHAR);
            }

            /* Adapter name */
            currentAddress->AdapterName = (PVOID)currentLocation;
            currentLocation += ifInfo.if_info.ent.if_descrlen + 1;

            /* Unicast address */
            if (!(Flags & GAA_FLAG_SKIP_UNICAST))
            {
                currentAddress->FirstUnicastAddress = (PVOID)currentLocation;
                currentLocation += sizeof(IP_ADAPTER_UNICAST_ADDRESS);
                currentAddress->FirstUnicastAddress->Address.lpSockaddr = (PVOID)currentLocation;
                currentLocation += sizeof(struct sockaddr);
            }

            /* FIXME: Implement multicast, anycast, and dns server stuff */

            /* FIXME: Implement dns suffix and description */
            currentAddress->DnsSuffix = (PVOID)currentLocation;
            currentLocation += sizeof(WCHAR);

            currentAddress->Description = (PVOID)currentLocation;
            currentLocation += sizeof(WCHAR);

            currentAddress->Next = (PVOID)currentLocation;
            /* Terminate the last address correctly */
            if(i==0)
                currentAddress->Next = NULL;

            /* We're only going to implement what's required for XP SP0 */

            currentAddress = currentAddress->Next;
        }
    }

    /* Now again, for real this time */

    currentAddress = pAdapterAddresses;
    for (i = indexTable->numIndexes; i >= 0; i--)
    {
        if (NT_SUCCESS(getIPAddrEntryForIf(tcpFile,
                                           NULL,
                                           indexTable->indexes[i],
                                           &ifInfo)))
        {
            /* Make sure we're not looping more than we hoped for */
            ASSERT(currentAddress);

            /* Alignment information */
            currentAddress->Length = sizeof(IP_ADAPTER_ADDRESSES);
            currentAddress->IfIndex = indexTable->indexes[i];

            /* Adapter name */
            memcpy(currentAddress->AdapterName, ifInfo.if_info.ent.if_descr, ifInfo.if_info.ent.if_descrlen);
            currentAddress->AdapterName[ifInfo.if_info.ent.if_descrlen] = '\0';

            if (!(Flags & GAA_FLAG_SKIP_UNICAST))
            {
                currentAddress->FirstUnicastAddress->Length = sizeof(IP_ADAPTER_UNICAST_ADDRESS);
                currentAddress->FirstUnicastAddress->Flags = 0; //FIXME
                currentAddress->FirstUnicastAddress->Next = NULL; //FIXME: Support more than one address per adapter
                currentAddress->FirstUnicastAddress->Address.lpSockaddr->sa_family = AF_INET;
                memcpy(currentAddress->FirstUnicastAddress->Address.lpSockaddr->sa_data,
                       &ifInfo.ip_addr.iae_addr,
                       sizeof(ifInfo.ip_addr.iae_addr));
                currentAddress->FirstUnicastAddress->Address.iSockaddrLength = sizeof(ifInfo.ip_addr.iae_addr) + sizeof(USHORT);
                currentAddress->FirstUnicastAddress->PrefixOrigin = IpPrefixOriginOther; //FIXME
                currentAddress->FirstUnicastAddress->SuffixOrigin = IpPrefixOriginOther; //FIXME
                currentAddress->FirstUnicastAddress->DadState = IpDadStatePreferred; //FIXME
                currentAddress->FirstUnicastAddress->ValidLifetime = 0xFFFFFFFF; //FIXME
                currentAddress->FirstUnicastAddress->PreferredLifetime = 0xFFFFFFFF; //FIXME
                currentAddress->FirstUnicastAddress->LeaseLifetime = 0xFFFFFFFF; //FIXME
            }

            /* FIXME: Implement multicast, anycast, and dns server stuff */
            currentAddress->FirstAnycastAddress = NULL;
            currentAddress->FirstMulticastAddress = NULL;
            currentAddress->FirstDnsServerAddress = NULL;

            /* FIXME: Implement dns suffix, description, and friendly name */
            currentAddress->DnsSuffix[0] = UNICODE_NULL;
            currentAddress->Description[0] = UNICODE_NULL;
            currentAddress->FriendlyName[0] = UNICODE_NULL;

            /* Physical Address */
            memcpy(currentAddress->PhysicalAddress, ifInfo.if_info.ent.if_physaddr, ifInfo.if_info.ent.if_physaddrlen);
            currentAddress->PhysicalAddressLength = ifInfo.if_info.ent.if_physaddrlen;

            /* Flags */
            currentAddress->Flags = 0; //FIXME

            /* MTU */
            currentAddress->Mtu = ifInfo.if_info.ent.if_mtu;

            /* Interface type */
            currentAddress->IfType = ifInfo.if_info.ent.if_type;

            /* Operational status */
            if(ifInfo.if_info.ent.if_operstatus >= IF_OPER_STATUS_CONNECTING)
                currentAddress->OperStatus = IfOperStatusUp;
            else
                currentAddress->OperStatus = IfOperStatusDown;

            /* We're only going to implement what's required for XP SP0 */

            /* Move to the next address */
            currentAddress = currentAddress->Next;
        }
    }

    closeTcpFile(tcpFile);
    free(indexTable);

    return NO_ERROR;
}
#endif

/*
 * @unimplemented
 */
BOOL WINAPI CancelIPChangeNotify(LPOVERLAPPED notifyOverlapped)
{
    FIXME(":stub\n");
    return 0L;
}

#ifdef GetAdaptersAddressesV1
/*
 * @unimplemented
 */
DWORD WINAPI NhpAllocateAndGetInterfaceInfoFromStack(IP_INTERFACE_NAME_INFO **ppTable,PDWORD pdwCount,BOOL bOrder,HANDLE hHeap,DWORD dwFlags)
{
    FIXME(":stub\n");
    return 0L;
}
#endif

/*
 * @unimplemented
 */
DWORD WINAPI GetIcmpStatisticsEx(PMIB_ICMP_EX pStats,DWORD dwFamily)
{
    FIXME(":stub\n");

    if (!pStats)
        return ERROR_INVALID_PARAMETER;

    if (dwFamily != AF_INET && dwFamily != AF_INET6)
        return ERROR_INVALID_PARAMETER;

    return 0L;
}

DWORD WINAPI
SetIpForwardEntryToStack(PMIB_IPFORWARDROW pRoute)
{
    FIXME("SetIpForwardEntryToStack() stub\n");
    return 0L;
}

DWORD GetInterfaceNameInternal(_In_ const GUID * pInterfaceGUID,
                               _Out_writes_bytes_to_(*pOutBufLen, *pOutBufLen) PWCHAR pInterfaceName,
                               _Inout_ PULONG pOutBufLen)
{
    UNICODE_STRING GuidString;
    DWORD result, type;
    WCHAR szKeyName[2*MAX_PATH];
    HRESULT hr;
    HKEY hKey;

    if (pInterfaceGUID == NULL || pOutBufLen == NULL)
        return ERROR_INVALID_PARAMETER;

    result = RtlStringFromGUID(pInterfaceGUID, &GuidString);

    if (!NT_SUCCESS(result))
    {
        // failed to convert guid to string
        return RtlNtStatusToDosError(result);
    }

    hr = StringCbPrintfW(szKeyName, sizeof(szKeyName), L"SYSTEM\\CurrentControlSet\\Control\\Network\\{4D36E972-E325-11CE-BFC1-08002BE10318}\\%s\\Connection", GuidString.Buffer);
    RtlFreeUnicodeString(&GuidString);

    if (FAILED(hr))
    {
        // key name is too long
        return ERROR_BUFFER_OVERFLOW;
    }

    result = RegOpenKeyExW(HKEY_LOCAL_MACHINE, szKeyName, 0, KEY_READ, &hKey);

    if (result != ERROR_SUCCESS)
    {
        // failed to find adapter entry
        return ERROR_NOT_FOUND;
    }

    result = RegQueryValueExW(hKey, L"Name", NULL, &type, (PVOID)pInterfaceName, pOutBufLen);

    RegCloseKey(hKey);

    if (result == ERROR_MORE_DATA)
    {
        *pOutBufLen = MAX_INTERFACE_NAME_LEN * 2;
        return ERROR_INSUFFICIENT_BUFFER;
    }

    if (result != ERROR_SUCCESS || type != REG_SZ)
    {
        // failed to read adapter name
        return ERROR_NO_DATA;
    }
    return ERROR_SUCCESS;
}

#if (DLL_EXPORT_VERSION >= _WIN32_WINNT_VISTA)
/*
 * Since Vista both functions behave the same way: a NULL GUID or name, or an
 * unknown interface, is ERROR_INVALID_PARAMETER; the buffer size is read
 * before anything else (a NULL pointer faults), the last error is then set
 * to ERROR_SUCCESS, and a buffer too small is ERROR_NOT_ENOUGH_MEMORY with
 * the size of a maximal name and its terminator.
 */
static DWORD
GetInterfaceNameVista(_In_ const GUID *pInterfaceGUID,
                      _Out_writes_bytes_to_(*pOutBufLen, *pOutBufLen) PWCHAR pInterfaceName,
                      _Inout_ PULONG pOutBufLen)
{
    ULONG BufferLength;
    DWORD result;

    if (!pInterfaceGUID)
        return ERROR_INVALID_PARAMETER;

    BufferLength = *pOutBufLen;
    SetLastError(ERROR_SUCCESS);

    if (!pInterfaceName)
        return ERROR_INVALID_PARAMETER;

    result = GetInterfaceNameInternal(pInterfaceGUID, pInterfaceName, &BufferLength);
    if (result == ERROR_INSUFFICIENT_BUFFER)
    {
        *pOutBufLen = (MAX_INTERFACE_NAME_LEN + 1) * sizeof(WCHAR);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    if (result != ERROR_SUCCESS)
        return ERROR_INVALID_PARAMETER;

    *pOutBufLen = BufferLength;
    return ERROR_SUCCESS;
}
#endif

DWORD WINAPI
NhGetInterfaceNameFromDeviceGuid(_In_ const GUID * pInterfaceGUID,
                                 _Out_writes_bytes_to_(*pOutBufLen, *pOutBufLen) PWCHAR pInterfaceName,
                                 _Inout_ PULONG pOutBufLen,
                                 DWORD dwUnknown4,
                                 DWORD dwUnknown5)
{
#if (DLL_EXPORT_VERSION >= _WIN32_WINNT_VISTA)
    return GetInterfaceNameVista(pInterfaceGUID, pInterfaceName, pOutBufLen);
#else
    SetLastError(ERROR_SUCCESS);

    if (pInterfaceName == NULL)
        return ERROR_INVALID_PARAMETER;

    return GetInterfaceNameInternal(pInterfaceGUID, pInterfaceName, pOutBufLen);
#endif
}

DWORD WINAPI
NhGetInterfaceNameFromGuid(_In_ const GUID * pInterfaceGUID,
                           _Out_writes_bytes_to_(*pOutBufLen, *pOutBufLen) PWCHAR pInterfaceName,
                           _Inout_ PULONG pOutBufLen,
                           DWORD dwUnknown4,
                           DWORD dwUnknown5)
{
#if (DLL_EXPORT_VERSION >= _WIN32_WINNT_VISTA)
    return GetInterfaceNameVista(pInterfaceGUID, pInterfaceName, pOutBufLen);
#else
    DWORD result;

    result = GetInterfaceNameInternal(pInterfaceGUID, pInterfaceName, pOutBufLen);

    if (result == ERROR_NOT_FOUND)
        SetLastError(ERROR_PATH_NOT_FOUND);

    return result;
#endif
}

DWORD WINAPI
NhGetGuidFromInterfaceName(_In_ PWCHAR pInterfaceName,
                           _Out_ GUID *pInterfaceGUID,
                           DWORD dwUnknown3,
                           DWORD dwUnknown4)
{
    WCHAR szGuidBuffer[45];
    UNICODE_STRING GuidString;
    HKEY hAdaptersKey = NULL, hAdapterKey = NULL, hConnectionKey = NULL;
    PWSTR pszNameBuffer = NULL;
    DWORD i, dwNameSize, dwValueSize;
    BOOL bFound = FALSE;
    DWORD result = ERROR_SUCCESS;

    result = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Network\\{4D36E972-E325-11CE-BFC1-08002BE10318}", 0, KEY_READ, &hAdaptersKey);
    if (result != ERROR_SUCCESS)
    {
        // failed to find adapter entry
        return ERROR_NOT_FOUND;
    }

    for (i = 0; ; i++)
    {
        dwNameSize = ARRAYSIZE(szGuidBuffer);
        result = RegEnumKeyExW(hAdaptersKey,
                               i,
                               szGuidBuffer,
                               &dwNameSize,
                               NULL,
                               NULL,
                               NULL,
                               NULL);
        if (result != ERROR_SUCCESS)
            break;

        TRACE("Guid %S\n", szGuidBuffer);

        result = RegOpenKeyExW(hAdaptersKey, szGuidBuffer, 0, KEY_READ, &hAdapterKey);
        if (result == ERROR_SUCCESS)
        {
            result = RegOpenKeyExW(hAdapterKey, L"Connection", 0, KEY_READ, &hConnectionKey);
            if (result == ERROR_SUCCESS)
            {
                RegQueryValueExW(hConnectionKey, L"Name", NULL, NULL, NULL, &dwValueSize);
                pszNameBuffer = HeapAlloc(GetProcessHeap(), 0, dwValueSize);
                if (pszNameBuffer)
                {
                    RegQueryValueExW(hConnectionKey, L"Name", NULL, NULL, (PBYTE)pszNameBuffer, &dwValueSize);

                    TRACE("%S -- %S\n", pInterfaceName, pszNameBuffer);
                    if (_wcsnicmp(pInterfaceName, pszNameBuffer, wcslen(pszNameBuffer)) == 0)
                    {
                        TRACE("Found it!\n");
                        RtlInitUnicodeString(&GuidString, szGuidBuffer);
                        RtlGUIDFromString(&GuidString, pInterfaceGUID);

                        bFound = TRUE;
                    }

                    HeapFree(GetProcessHeap(), 0, pszNameBuffer);
                }

                RegCloseKey(hConnectionKey);
            }

            RegCloseKey(hAdapterKey);
        }

        if (bFound == TRUE)
            break;
    }

    RegCloseKey(hAdaptersKey);

    return bFound ? ERROR_SUCCESS : ERROR_NOT_FOUND;
}

/*
 * IP Helper v2 functions for IPv4. The TCP/IP driver has no IPv6, so
 * IPv6 rows are not found and IPv6 requests are not supported.
 */

static DWORD
resolveInterfaceIndex(const NET_LUID *InterfaceLuid, NET_IFINDEX InterfaceIndex, PNET_IFINDEX Index)
{
    MIB_IFROW IfRow;

    if (InterfaceLuid && InterfaceLuid->Value)
        return ConvertInterfaceLuidToIndex(InterfaceLuid, Index);

    /* The loopback interface of the TCP/IP driver has index 0 */
    IfRow.dwIndex = InterfaceIndex;
    if (GetIfEntry(&IfRow) != NO_ERROR)
        return ERROR_NOT_FOUND;

    *Index = InterfaceIndex;
    return NO_ERROR;
}

/******************************************************************
 *    InitializeIpInterfaceEntry (IPHLPAPI.@)
 */
VOID WINAPI InitializeIpInterfaceEntry(PMIB_IPINTERFACE_ROW Row)
{
    TRACE("Row %p\n", Row);

    if (!Row)
        return;

    ZeroMemory(Row, sizeof(*Row));
    Row->Family = AF_UNSPEC;
    Row->SitePrefixLength = (ULONG)-1;
    Row->Metric = (ULONG)-1;
    Row->NlMtu = (ULONG)-1;
}

/******************************************************************
 *    GetIpInterfaceEntry (IPHLPAPI.@)
 */
DWORD WINAPI GetIpInterfaceEntry(PMIB_IPINTERFACE_ROW Row)
{
    MIB_IFROW IfRow;
    NET_IFINDEX Index;
    DWORD ret;

    TRACE("Row %p\n", Row);

    if (!Row)
        return ERROR_INVALID_PARAMETER;
    if (Row->Family != AF_INET && Row->Family != AF_INET6)
        return ERROR_INVALID_PARAMETER;
    if (Row->Family == AF_INET6)
        return ERROR_NOT_FOUND;

    /* An unknown LUID is ERROR_NOT_FOUND (Wine's tests), an unknown index
     * ERROR_FILE_NOT_FOUND (Windows 8.1) */
    ret = resolveInterfaceIndex(&Row->InterfaceLuid, Row->InterfaceIndex, &Index);
    if (ret != NO_ERROR)
        return Row->InterfaceLuid.Value ? ERROR_NOT_FOUND : ERROR_FILE_NOT_FOUND;

    IfRow.dwIndex = Index;
    ret = GetIfEntry(&IfRow);
    if (ret != NO_ERROR)
        return Row->InterfaceLuid.Value ? ERROR_NOT_FOUND : ERROR_FILE_NOT_FOUND;

    ZeroMemory(Row, sizeof(*Row));
    Row->Family = AF_INET;
    luidFromMibIfRow(&IfRow, &Row->InterfaceLuid);
    Row->InterfaceIndex = Index;
    Row->MaxReassemblySize = 0xFFFF;
    Row->UseAutomaticMetric = TRUE;
    Row->UseNeighborUnreachabilityDetection = (IfRow.dwPhysAddrLen != 0);
    Row->RouterDiscoveryBehavior = RouterDiscoveryDhcp;
    Row->BaseReachableTime = 30000;
    Row->ReachableTime = 30000;
    Row->RetransmitTime = 1000;
    Row->PathMtuDiscoveryTimeout = 600000;
    Row->LinkLocalAddressBehavior = LinkLocalDelayed;
    Row->ZoneIndices[ScopeLevelInterface] = Index;
    Row->ZoneIndices[ScopeLevelLink] = Index;
    Row->Metric = 0;
    /* As Windows reports them (Wine's tests, Windows 8.1): a site prefix
     * length of 64 for IPv4 too, and no MTU for the loopback interface */
    Row->SitePrefixLength = 64;
    Row->MinRouterAdvertisementInterval = 200;
    Row->MaxRouterAdvertisementInterval = 600;
    Row->NlMtu = (IfRow.dwType == MIB_IF_TYPE_LOOPBACK) ? (ULONG)-1 : IfRow.dwMtu;
    Row->Connected = (IfRow.dwOperStatus >= MIB_IF_OPER_STATUS_CONNECTED);
    Row->SupportsNeighborDiscovery = (IfRow.dwPhysAddrLen != 0);
    return NO_ERROR;
}

/******************************************************************
 *    SetIpInterfaceEntry (IPHLPAPI.@)
 *
 * NOTES
 *  The TCP/IP driver takes the MTU from the adapter and has nothing
 *  to change, so only a row matching the current one is accepted.
 */
DWORD WINAPI SetIpInterfaceEntry(PMIB_IPINTERFACE_ROW Row)
{
    MIB_IPINTERFACE_ROW Current;
    DWORD ret;

    TRACE("Row %p\n", Row);

    if (!Row)
        return ERROR_INVALID_PARAMETER;

    /* IPv4 has no site prefix: the 64 GetIpInterfaceEntry reports must be
     * cleared to write the row back (Windows 8.1) */
    if (Row->Family == AF_INET && Row->SitePrefixLength != 0)
        return ERROR_INVALID_PARAMETER;

    Current.Family = Row->Family;
    Current.InterfaceLuid = Row->InterfaceLuid;
    Current.InterfaceIndex = Row->InterfaceIndex;
    ret = GetIpInterfaceEntry(&Current);
    if (ret != NO_ERROR)
        return ret;

    if (Row->NlMtu != Current.NlMtu)
    {
        FIXME("Changing the MTU of interface %lu from %lu to %lu is not supported\n",
              Current.InterfaceIndex, Current.NlMtu, Row->NlMtu);
        return ERROR_NOT_SUPPORTED;
    }

    return NO_ERROR;
}

/******************************************************************
 *    GetBestInterfaceEx (IPHLPAPI.@)
 */
DWORD WINAPI GetBestInterfaceEx(struct sockaddr *pDestAddr, PDWORD pdwBestIfIndex)
{
    TRACE("pDestAddr %p, pdwBestIfIndex %p\n", pDestAddr, pdwBestIfIndex);

    if (!pDestAddr || !pdwBestIfIndex)
        return ERROR_INVALID_PARAMETER;

    if (pDestAddr->sa_family != AF_INET)
        return ERROR_NOT_SUPPORTED;

    return GetBestInterface(((struct sockaddr_in *)pDestAddr)->sin_addr.S_un.S_addr, pdwBestIfIndex);
}

UINT8
prefixLengthFromMask(DWORD Mask)
{
    UINT8 Length = 0;

    Mask = ntohl(Mask);
    while (Mask & 0x80000000)
    {
        Length++;
        Mask <<= 1;
    }
    return Length;
}

static VOID
forwardRow2FromRow(const MIB_IPFORWARDROW *Route, PMIB_IPFORWARD_ROW2 Row)
{
    MIB_IFROW IfRow;

    ZeroMemory(Row, sizeof(*Row));
    IfRow.dwIndex = Route->dwForwardIfIndex;
    if (GetIfEntry(&IfRow) == NO_ERROR)
        luidFromMibIfRow(&IfRow, &Row->InterfaceLuid);
    Row->InterfaceIndex = Route->dwForwardIfIndex;
    Row->DestinationPrefix.Prefix.si_family = AF_INET;
    Row->DestinationPrefix.Prefix.Ipv4.sin_addr.S_un.S_addr = Route->dwForwardDest;
    Row->DestinationPrefix.PrefixLength = prefixLengthFromMask(Route->dwForwardMask);
    Row->NextHop.si_family = AF_INET;
    Row->NextHop.Ipv4.sin_addr.S_un.S_addr = Route->dwForwardNextHop;
    Row->ValidLifetime = 0xFFFFFFFF;
    Row->PreferredLifetime = 0xFFFFFFFF;
    Row->Metric = Route->dwForwardMetric1;
    Row->Protocol = Route->dwForwardProto;
    Row->Loopback = ((Route->dwForwardDest & 0xFF) == 127);
    Row->Immortal = TRUE;
    Row->Age = Route->dwForwardAge;
    Row->Origin = NlroManual;
}

static DWORD
forwardRowFromRow2(const MIB_IPFORWARD_ROW2 *Row, PMIB_IPFORWARDROW Route)
{
    NET_IFINDEX Index;
    UINT8 Length;
    DWORD ret;

    if (Row->DestinationPrefix.Prefix.si_family == AF_INET6 || Row->NextHop.si_family == AF_INET6)
        return ERROR_NOT_SUPPORTED;
    if (Row->DestinationPrefix.Prefix.si_family != AF_INET)
        return ERROR_INVALID_PARAMETER;

    Length = Row->DestinationPrefix.PrefixLength;
    if (Length > 32)
        return ERROR_INVALID_PARAMETER;

    ret = resolveInterfaceIndex(&Row->InterfaceLuid, Row->InterfaceIndex, &Index);
    if (ret != NO_ERROR)
        return ERROR_NOT_FOUND;

    ZeroMemory(Route, sizeof(*Route));
    Route->dwForwardMask = Length ? htonl(0xFFFFFFFF << (32 - Length)) : 0;
    Route->dwForwardDest = Row->DestinationPrefix.Prefix.Ipv4.sin_addr.S_un.S_addr & Route->dwForwardMask;
    Route->dwForwardNextHop = (Row->NextHop.si_family == AF_INET) ? Row->NextHop.Ipv4.sin_addr.S_un.S_addr : 0;
    Route->dwForwardIfIndex = Index;
    /* A route without a gateway is on the link */
    Route->dwForwardType = Route->dwForwardNextHop ? MIB_IPROUTE_TYPE_INDIRECT : MIB_IPROUTE_TYPE_DIRECT;
    Route->dwForwardProto = Row->Protocol ? Row->Protocol : MIB_IPPROTO_NETMGMT;
    /* (ULONG)-1 asks for the default metric */
    Route->dwForwardMetric1 = (Row->Metric == (ULONG)-1) ? 1 : Row->Metric;
    Route->dwForwardMetric2 = (DWORD)-1;
    Route->dwForwardMetric3 = (DWORD)-1;
    Route->dwForwardMetric4 = (DWORD)-1;
    Route->dwForwardMetric5 = (DWORD)-1;
    return NO_ERROR;
}

static DWORD
findForwardRow(const MIB_IPFORWARDROW *Key, PMIB_IPFORWARDROW Found)
{
    PMIB_IPFORWARDTABLE Table;
    DWORD ret = ERROR_NOT_FOUND, i;

    AllocateAndGetIpForwardTableFromStack(&Table, FALSE, GetProcessHeap(), 0);
    if (!Table)
        return ERROR_NOT_ENOUGH_MEMORY;

    for (i = 0; i < Table->dwNumEntries; i++)
    {
        if (Table->table[i].dwForwardDest == Key->dwForwardDest &&
            Table->table[i].dwForwardMask == Key->dwForwardMask &&
            Table->table[i].dwForwardIfIndex == Key->dwForwardIfIndex &&
            Table->table[i].dwForwardNextHop == Key->dwForwardNextHop)
        {
            *Found = Table->table[i];
            ret = NO_ERROR;
            break;
        }
    }

    HeapFree(GetProcessHeap(), 0, Table);
    return ret;
}

/******************************************************************
 *    GetIpForwardEntry2 (IPHLPAPI.@)
 */
DWORD WINAPI GetIpForwardEntry2(PMIB_IPFORWARD_ROW2 Row)
{
    MIB_IPFORWARDROW Key, Route;
    DWORD ret;

    TRACE("Row %p\n", Row);

    if (!Row)
        return ERROR_INVALID_PARAMETER;

    ret = forwardRowFromRow2(Row, &Key);
    if (ret != NO_ERROR)
        return ret;

    ret = findForwardRow(&Key, &Route);
    if (ret == NO_ERROR)
        forwardRow2FromRow(&Route, Row);
    return ret;
}

/******************************************************************
 *    CreateIpForwardEntry2 (IPHLPAPI.@)
 */
DWORD WINAPI CreateIpForwardEntry2(const MIB_IPFORWARD_ROW2 *Row)
{
    MIB_IPFORWARDROW Route, Existing;
    DWORD ret;

    TRACE("Row %p\n", Row);

    if (!Row)
        return ERROR_INVALID_PARAMETER;

    ret = forwardRowFromRow2(Row, &Route);
    if (ret != NO_ERROR)
        return ret;

    if (findForwardRow(&Route, &Existing) == NO_ERROR)
        return ERROR_OBJECT_ALREADY_EXISTS;

    return createIpForwardEntry(&Route);
}

/******************************************************************
 *    DeleteIpForwardEntry2 (IPHLPAPI.@)
 */
DWORD WINAPI DeleteIpForwardEntry2(const MIB_IPFORWARD_ROW2 *Row)
{
    MIB_IPFORWARDROW Key, Route;
    DWORD ret;

    TRACE("Row %p\n", Row);

    if (!Row)
        return ERROR_INVALID_PARAMETER;

    ret = forwardRowFromRow2(Row, &Key);
    if (ret != NO_ERROR)
        return ret;

    ret = findForwardRow(&Key, &Route);
    if (ret != NO_ERROR)
        return ret;

    return DeleteIpForwardEntry(&Route);
}

/******************************************************************
 *    GetBestRoute2 (IPHLPAPI.@)
 */
DWORD WINAPI GetBestRoute2(NET_LUID *InterfaceLuid, NET_IFINDEX InterfaceIndex,
                           const SOCKADDR_INET *SourceAddress, const SOCKADDR_INET *DestinationAddress,
                           ULONG AddressSortOptions, PMIB_IPFORWARD_ROW2 BestRoute,
                           SOCKADDR_INET *BestSourceAddress)
{
    PMIB_IPFORWARDTABLE Table;
    NET_IFINDEX Index = 0;
    DWORD Dest, Source = 0, i, Best = (DWORD)-1, ret;
    int BestLength = -1;

    TRACE("InterfaceLuid %p, InterfaceIndex %lu, SourceAddress %p, DestinationAddress %p, "
          "AddressSortOptions 0x%lx, BestRoute %p, BestSourceAddress %p\n",
          InterfaceLuid, InterfaceIndex, SourceAddress, DestinationAddress,
          AddressSortOptions, BestRoute, BestSourceAddress);

    if (!DestinationAddress || !BestRoute || !BestSourceAddress)
        return ERROR_INVALID_PARAMETER;

    ZeroMemory(BestRoute, sizeof(*BestRoute));
    ZeroMemory(BestSourceAddress, sizeof(*BestSourceAddress));

    if (DestinationAddress->si_family == AF_INET6)
        return ERROR_NOT_SUPPORTED;
    if (DestinationAddress->si_family != AF_INET)
        return ERROR_INVALID_PARAMETER;
    Dest = DestinationAddress->Ipv4.sin_addr.S_un.S_addr;

    if ((InterfaceLuid && InterfaceLuid->Value) || InterfaceIndex)
    {
        ret = resolveInterfaceIndex(InterfaceLuid, InterfaceIndex, &Index);
        if (ret != NO_ERROR)
            return ERROR_FILE_NOT_FOUND;
    }

    if (SourceAddress && SourceAddress->si_family == AF_INET)
        Source = SourceAddress->Ipv4.sin_addr.S_un.S_addr;

    AllocateAndGetIpForwardTableFromStack(&Table, FALSE, GetProcessHeap(), 0);
    if (!Table)
        return ERROR_NOT_ENOUGH_MEMORY;

    /* Longest prefix, then lowest metric, on the given interface if any */
    for (i = 0; i < Table->dwNumEntries; i++)
    {
        const MIB_IPFORWARDROW *Route = &Table->table[i];
        int Length;

        if (Index && Route->dwForwardIfIndex != Index)
            continue;
        if ((Dest & Route->dwForwardMask) != (Route->dwForwardDest & Route->dwForwardMask))
            continue;
        if (Source && getInterfaceIPAddrByIndex(Route->dwForwardIfIndex) != Source)
            continue;

        Length = prefixLengthFromMask(Route->dwForwardMask);
        if (Length > BestLength ||
            (Length == BestLength && Route->dwForwardMetric1 < Table->table[Best].dwForwardMetric1))
        {
            BestLength = Length;
            Best = i;
        }
    }

    if (Best == (DWORD)-1)
    {
        HeapFree(GetProcessHeap(), 0, Table);
        return ERROR_NETWORK_UNREACHABLE;
    }

    forwardRow2FromRow(&Table->table[Best], BestRoute);
    BestSourceAddress->si_family = AF_INET;
    BestSourceAddress->Ipv4.sin_addr.S_un.S_addr = getInterfaceIPAddrByIndex(Table->table[Best].dwForwardIfIndex);

    HeapFree(GetProcessHeap(), 0, Table);
    return NO_ERROR;
}

/******************************************************************
 *    ConvertInterfaceLuidToAlias (IPHLPAPI.@)
 *
 * The alias is the name of the interface's network connection.
 */
DWORD WINAPI ConvertInterfaceLuidToAlias(const NET_LUID *InterfaceLuid,
                                         WCHAR *InterfaceAlias,
                                         SIZE_T Length)
{
    WCHAR KeyName[128], Name[MAX_INTERFACE_NAME_LEN];
    UNICODE_STRING GuidText;
    HKEY Key;
    DWORD Size, Type, ret;
    GUID Guid;

    if (!InterfaceLuid || !InterfaceAlias)
        return ERROR_INVALID_PARAMETER;

    ret = ConvertInterfaceLuidToGuid(InterfaceLuid, &Guid);
    if (ret != NO_ERROR)
        return ret;
    if (!NT_SUCCESS(RtlStringFromGUID(&Guid, &GuidText)))
        return ERROR_NOT_ENOUGH_MEMORY;
    StringCchPrintfW(KeyName, ARRAYSIZE(KeyName),
                     L"SYSTEM\\CurrentControlSet\\Control\\Network\\{4D36E972-E325-11CE-BFC1-08002BE10318}\\%.*s\\Connection",
                     GuidText.Length / sizeof(WCHAR), GuidText.Buffer);
    RtlFreeUnicodeString(&GuidText);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, KeyName, 0, KEY_QUERY_VALUE, &Key) != ERROR_SUCCESS)
        return ERROR_FILE_NOT_FOUND;
    Size = sizeof(Name) - sizeof(WCHAR);
    ret = RegQueryValueExW(Key, L"Name", NULL, &Type, (LPBYTE)Name, &Size);
    RegCloseKey(Key);
    if (ret != ERROR_SUCCESS || Type != REG_SZ)
        return ERROR_FILE_NOT_FOUND;
    Name[Size / sizeof(WCHAR)] = UNICODE_NULL;
    if (wcslen(Name) + 1 > Length)
        return ERROR_NOT_ENOUGH_MEMORY;
    wcscpy(InterfaceAlias, Name);
    return NO_ERROR;
}

#if (DLL_EXPORT_VERSION >= _WIN32_WINNT_VISTA)
/* An MIB_IF_ROW2 from the MIB_IFROW the stack reports */
static VOID FillIfRow2(const MIB_IFROW *Row, MIB_IF_ROW2 *Row2, MIB_IF_TABLE_LEVEL Level)
{
    BOOL Loopback = Row->dwType == IF_TYPE_SOFTWARE_LOOPBACK;
    ULONG Length;

    ZeroMemory(Row2, sizeof(*Row2));
    Row2->InterfaceIndex = Row->dwIndex;
    ConvertInterfaceIndexToLuid(Row->dwIndex, &Row2->InterfaceLuid);
    ConvertInterfaceLuidToGuid(&Row2->InterfaceLuid, &Row2->InterfaceGuid);
    Length = min(Row->dwDescrLen, IF_MAX_STRING_SIZE);
    MultiByteToWideChar(CP_ACP, 0, (LPCSTR)Row->bDescr, Length, Row2->Description, IF_MAX_STRING_SIZE);
    Row2->Description[IF_MAX_STRING_SIZE] = UNICODE_NULL;
    if (Length && Row2->Description[Length - 1] == UNICODE_NULL)
        Length--;
    Row2->Description[Length] = UNICODE_NULL;
    if (ConvertInterfaceLuidToAlias(&Row2->InterfaceLuid, Row2->Alias, ARRAYSIZE(Row2->Alias)) != NO_ERROR)
        wcscpy(Row2->Alias, Row2->Description);
    Row2->PhysicalAddressLength = min(Row->dwPhysAddrLen, IF_MAX_PHYS_ADDRESS_LENGTH);
    memcpy(Row2->PhysicalAddress, Row->bPhysAddr, Row2->PhysicalAddressLength);
    memcpy(Row2->PermanentPhysicalAddress, Row->bPhysAddr, Row2->PhysicalAddressLength);
    Row2->Mtu = Row->dwMtu;
    Row2->Type = Row->dwType;
    Row2->TunnelType = TUNNEL_TYPE_NONE;
    Row2->MediaType = NdisMedium802_3;
    Row2->PhysicalMediumType = NdisPhysicalMediumUnspecified;
    Row2->AccessType = Loopback ? NET_IF_ACCESS_LOOPBACK : NET_IF_ACCESS_BROADCAST;
    Row2->DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
    Row2->InterfaceAndOperStatusFlags.HardwareInterface = !Loopback;
    Row2->InterfaceAndOperStatusFlags.ConnectorPresent = !Loopback;
    Row2->AdminStatus = Row->dwAdminStatus == MIB_IF_ADMIN_STATUS_UP ? NET_IF_ADMIN_STATUS_UP : NET_IF_ADMIN_STATUS_DOWN;
    if (Level == MibIfTableRaw)
    {
        Row2->OperStatus = IfOperStatusUnknown;
        Row2->MediaConnectState = MediaConnectStateUnknown;
    }
    else
    {
        BOOL Up = Row->dwOperStatus == MIB_IF_OPER_STATUS_OPERATIONAL ||
                  Row->dwOperStatus == MIB_IF_OPER_STATUS_CONNECTED;
        Row2->OperStatus = Up ? IfOperStatusUp : IfOperStatusDown;
        Row2->MediaConnectState = Up ? MediaConnectStateConnected : MediaConnectStateDisconnected;
        Row2->InterfaceAndOperStatusFlags.NotMediaConnected = !Up;
    }
    Row2->ConnectionType = NET_IF_CONNECTION_DEDICATED;
    Row2->TransmitLinkSpeed = Row2->ReceiveLinkSpeed = Row->dwSpeed;
    if (Level != MibIfTableNormalWithoutStatistics)
    {
        Row2->InOctets = Row->dwInOctets;
        Row2->InUcastPkts = Row->dwInUcastPkts;
        Row2->InNUcastPkts = Row->dwInNUcastPkts;
        Row2->InDiscards = Row->dwInDiscards;
        Row2->InErrors = Row->dwInErrors;
        Row2->InUnknownProtos = Row->dwInUnknownProtos;
        Row2->OutOctets = Row->dwOutOctets;
        Row2->OutUcastPkts = Row->dwOutUcastPkts;
        Row2->OutNUcastPkts = Row->dwOutNUcastPkts;
        Row2->OutDiscards = Row->dwOutDiscards;
        Row2->OutErrors = Row->dwOutErrors;
        Row2->OutQLen = Row->dwOutQLen;
    }
}

/* TRUE if a table of this address family can be asked for. The TCP/IP driver has
 * no IPv6: those tables are empty */
static BOOL
isIpFamily(ADDRESS_FAMILY Family)
{
    return Family == AF_UNSPEC || Family == AF_INET || Family == AF_INET6;
}

/******************************************************************
 *    ConvertLengthToIpv4Mask (IPHLPAPI.@)
 */
DWORD WINAPI ConvertLengthToIpv4Mask(ULONG MaskLength, ULONG *Mask)
{
    TRACE("MaskLength %lu, Mask %p\n", MaskLength, Mask);

    if (!Mask)
        return ERROR_INVALID_PARAMETER;
    if (MaskLength > 32)
    {
        *Mask = INADDR_NONE;
        return ERROR_INVALID_PARAMETER;
    }

    *Mask = MaskLength ? htonl(0xFFFFFFFF << (32 - MaskLength)) : 0;
    return NO_ERROR;
}

/******************************************************************
 *    ConvertGuidToStringW (IPHLPAPI.@)
 */
DWORD WINAPI ConvertGuidToStringW(const GUID *Guid, WCHAR *String, DWORD Length)
{
    TRACE("Guid %p, String %p, Length %lu\n", Guid, String, Length);

    if (!Guid || !String)
        return ERROR_INVALID_PARAMETER;
    if (Length < sizeof("{00000000-0000-0000-0000-000000000000}"))
        return ERROR_INSUFFICIENT_BUFFER;

    _snwprintf(String, Length, L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
               Guid->Data1, Guid->Data2, Guid->Data3, Guid->Data4[0], Guid->Data4[1], Guid->Data4[2],
               Guid->Data4[3], Guid->Data4[4], Guid->Data4[5], Guid->Data4[6], Guid->Data4[7]);
    return NO_ERROR;
}

/******************************************************************
 *    ConvertGuidToStringA (IPHLPAPI.@)
 */
DWORD WINAPI ConvertGuidToStringA(const GUID *Guid, CHAR *String, DWORD Length)
{
    WCHAR StringW[sizeof("{00000000-0000-0000-0000-000000000000}")];
    DWORD ret;

    if (!String)
        return ERROR_INVALID_PARAMETER;
    ret = ConvertGuidToStringW(Guid, StringW, min(Length, ARRAYSIZE(StringW)));
    if (ret == NO_ERROR)
        WideCharToMultiByte(CP_ACP, 0, StringW, -1, String, Length, NULL, NULL);
    return ret;
}

/******************************************************************
 *    ConvertStringToGuidW (IPHLPAPI.@)
 */
DWORD WINAPI ConvertStringToGuidW(const WCHAR *String, GUID *Guid)
{
    UNICODE_STRING GuidString;

    TRACE("String %s, Guid %p\n", debugstr_w(String), Guid);

    if (!String || !Guid)
        return ERROR_INVALID_PARAMETER;
    RtlInitUnicodeString(&GuidString, String);
    return NT_SUCCESS(RtlGUIDFromString(&GuidString, Guid)) ? NO_ERROR : ERROR_INVALID_PARAMETER;
}

/******************************************************************
 *    GetCurrentThreadCompartmentId (IPHLPAPI.@)
 *
 * The TCP/IP driver has one compartment.
 */
NET_IF_COMPARTMENT_ID WINAPI GetCurrentThreadCompartmentId(VOID)
{
    return NET_IF_COMPARTMENT_ID_PRIMARY;
}

/******************************************************************
 *    GetIpForwardTable2 (IPHLPAPI.@)
 */
DWORD WINAPI GetIpForwardTable2(ADDRESS_FAMILY Family, MIB_IPFORWARD_TABLE2 **Table)
{
    PMIB_IPFORWARDTABLE Routes = NULL;
    PMIB_IPFORWARD_TABLE2 Result;
    DWORD Count = 0, i, ret;

    TRACE("Family %u, Table %p\n", Family, Table);

    if (!Table || !isIpFamily(Family))
        return ERROR_INVALID_PARAMETER;
    *Table = NULL;

    if (Family != AF_INET6)
    {
        ret = AllocateAndGetIpForwardTableFromStack(&Routes, FALSE, GetProcessHeap(), 0);
        if (ret != NO_ERROR)
            return ret;
        Count = Routes->dwNumEntries;
    }

    Result = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                       FIELD_OFFSET(MIB_IPFORWARD_TABLE2, Table) + max(Count, 1) * sizeof(Result->Table[0]));
    if (Result)
    {
        for (i = 0; i < Count; i++)
            forwardRow2FromRow(&Routes->table[i], &Result->Table[i]);
        Result->NumEntries = Count;
    }

    if (Routes)
        HeapFree(GetProcessHeap(), 0, Routes);
    *Table = Result;
    return Result ? NO_ERROR : ERROR_NOT_ENOUGH_MEMORY;
}

/******************************************************************
 *    GetIpNetTable2 (IPHLPAPI.@)
 */
DWORD WINAPI GetIpNetTable2(ADDRESS_FAMILY Family, MIB_IPNET_TABLE2 **Table)
{
    PMIB_IPNETTABLE Neighbors = NULL;
    PMIB_IPNET_TABLE2 Result;
    PMIB_IPNET_ROW2 Row;
    DWORD Count = 0, i, ret;

    TRACE("Family %u, Table %p\n", Family, Table);

    if (!Table || !isIpFamily(Family))
        return ERROR_INVALID_PARAMETER;
    *Table = NULL;

    if (Family != AF_INET6)
    {
        ret = AllocateAndGetIpNetTableFromStack(&Neighbors, TRUE, GetProcessHeap(), 0);
        if (ret != NO_ERROR && ret != ERROR_NO_DATA)
            return ret;
        if (ret == NO_ERROR)
            Count = Neighbors->dwNumEntries;
    }

    Result = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                       FIELD_OFFSET(MIB_IPNET_TABLE2, Table) + max(Count, 1) * sizeof(Result->Table[0]));
    if (Result)
    {
        for (i = 0; i < Count; i++)
        {
            Row = &Result->Table[i];
            Row->Address.Ipv4.sin_family = AF_INET;
            Row->Address.Ipv4.sin_addr.S_un.S_addr = Neighbors->table[i].dwAddr;
            Row->InterfaceIndex = Neighbors->table[i].dwIndex;
            ConvertInterfaceIndexToLuid(Row->InterfaceIndex, &Row->InterfaceLuid);
            Row->PhysicalAddressLength = min(Neighbors->table[i].dwPhysAddrLen, MAXLEN_PHYSADDR);
            memcpy(Row->PhysicalAddress, Neighbors->table[i].bPhysAddr, Row->PhysicalAddressLength);
            switch (Neighbors->table[i].dwType)
            {
                case MIB_IPNET_TYPE_STATIC:
                    Row->State = NlnsPermanent;
                    break;
                case MIB_IPNET_TYPE_DYNAMIC:
                    Row->State = NlnsReachable;
                    break;
                case MIB_IPNET_TYPE_INVALID:
                    Row->State = NlnsUnreachable;
                    Row->IsUnreachable = TRUE;
                    break;
                default:
                    Row->State = NlnsIncomplete;
                    break;
            }
        }
        Result->NumEntries = Count;
    }

    if (Neighbors)
        HeapFree(GetProcessHeap(), 0, Neighbors);
    *Table = Result;
    return Result ? NO_ERROR : ERROR_NOT_ENOUGH_MEMORY;
}

static DWORD
getAddressTable(PMIB_IPADDRTABLE *Table)
{
    ULONG Size = 0;
    DWORD ret;

    *Table = NULL;
    while ((ret = GetIpAddrTable(*Table, &Size, FALSE)) == ERROR_INSUFFICIENT_BUFFER)
    {
        if (*Table)
            HeapFree(GetProcessHeap(), 0, *Table);
        *Table = HeapAlloc(GetProcessHeap(), 0, Size);
        if (!*Table)
            return ERROR_NOT_ENOUGH_MEMORY;
    }
    if (ret != NO_ERROR && *Table)
    {
        HeapFree(GetProcessHeap(), 0, *Table);
        *Table = NULL;
    }
    return ret;
}

/* The same values as in the IP_ADAPTER_UNICAST_ADDRESS of GetAdaptersAddresses */
static VOID
unicastRowFromAddress(const MIB_IPADDRROW *Address, PMIB_UNICASTIPADDRESS_ROW Row)
{
    SYSTEM_TIMEOFDAY_INFORMATION TimeOfDay;
    const char *Name = getInterfaceNameByIndex(Address->dwIndex);
    DWORD Flags = 0;

    ZeroMemory(Row, sizeof(*Row));
    Row->Address.Ipv4.sin_family = AF_INET;
    Row->Address.Ipv4.sin_addr.S_un.S_addr = Address->dwAddr;
    Row->InterfaceIndex = Address->dwIndex;
    ConvertInterfaceIndexToLuid(Row->InterfaceIndex, &Row->InterfaceLuid);
    if (Name)
    {
        QueryFlags((PUCHAR)Name, strlen(Name), &Flags);
        consumeInterfaceName(Name);
    }
    getAddressOrigin(Address->dwAddr, Flags, &Row->PrefixOrigin, &Row->SuffixOrigin);
    Row->ValidLifetime = 0xFFFFFFFF;
    Row->PreferredLifetime = 0xFFFFFFFF;
    Row->OnLinkPrefixLength = prefixLengthFromMask(Address->dwMask);
    Row->DadState = IpDadStatePreferred;

    /* The driver does not remember when it got the address */
    if (NT_SUCCESS(NtQuerySystemInformation(SystemTimeOfDayInformation, &TimeOfDay, sizeof(TimeOfDay), NULL)))
        Row->CreationTimeStamp = TimeOfDay.BootTime;
}

/******************************************************************
 *    GetUnicastIpAddressTable (IPHLPAPI.@)
 */
DWORD WINAPI GetUnicastIpAddressTable(ADDRESS_FAMILY Family, MIB_UNICASTIPADDRESS_TABLE **Table)
{
    PMIB_UNICASTIPADDRESS_TABLE Result;
    PMIB_IPADDRTABLE Addresses = NULL;
    DWORD Count = 0, i, ret;

    TRACE("Family %u, Table %p\n", Family, Table);

    if (!Table || !isIpFamily(Family))
        return ERROR_INVALID_PARAMETER;
    *Table = NULL;

    if (Family != AF_INET6)
    {
        ret = getAddressTable(&Addresses);
        if (ret != NO_ERROR)
            return ret;
        Count = Addresses->dwNumEntries;
    }

    Result = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                       FIELD_OFFSET(MIB_UNICASTIPADDRESS_TABLE, Table) + max(Count, 1) * sizeof(Result->Table[0]));
    if (Result)
    {
        for (i = 0; i < Count; i++)
        {
            /* An interface without an address has the address zero */
            if (Addresses->table[i].dwAddr)
                unicastRowFromAddress(&Addresses->table[i], &Result->Table[Result->NumEntries++]);
        }
    }

    if (Addresses)
        HeapFree(GetProcessHeap(), 0, Addresses);
    *Table = Result;
    return Result ? NO_ERROR : ERROR_NOT_ENOUGH_MEMORY;
}

/******************************************************************
 *    GetUnicastIpAddressEntry (IPHLPAPI.@)
 */
DWORD WINAPI GetUnicastIpAddressEntry(MIB_UNICASTIPADDRESS_ROW *Row)
{
    PMIB_IPADDRTABLE Addresses;
    NET_IFINDEX Index;
    DWORD i, ret;

    TRACE("Row %p\n", Row);

    if (!Row || (Row->Address.si_family != AF_INET && Row->Address.si_family != AF_INET6))
        return ERROR_INVALID_PARAMETER;
    if (resolveInterfaceIndex(&Row->InterfaceLuid, Row->InterfaceIndex, &Index) != NO_ERROR)
        return ERROR_FILE_NOT_FOUND;

    /* Zero is the index of the loopback interface here, and no interface on Windows */
    ret = (Row->InterfaceLuid.Value || Row->InterfaceIndex) ? ERROR_NOT_FOUND : ERROR_FILE_NOT_FOUND;
    if (Row->Address.si_family == AF_INET6)
        return ret;

    i = getAddressTable(&Addresses);
    if (i != NO_ERROR)
        return i;
    for (i = 0; i < Addresses->dwNumEntries; i++)
    {
        if (Addresses->table[i].dwAddr && Addresses->table[i].dwIndex == Index &&
            Addresses->table[i].dwAddr == Row->Address.Ipv4.sin_addr.S_un.S_addr)
        {
            unicastRowFromAddress(&Addresses->table[i], Row);
            ret = NO_ERROR;
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, Addresses);
    return ret;
}

/******************************************************************
 *    GetIfTable2Ex (IPHLPAPI.@)
 */
DWORD WINAPI GetIfTable2Ex(MIB_IF_TABLE_LEVEL Level, MIB_IF_TABLE2 **Table)
{
    PMIB_IFTABLE IfTable;
    PMIB_IF_TABLE2 Result;
    ULONG Size = 0, i;
    DWORD ret;

    TRACE("Level %d, Table %p\n", Level, Table);

    if (!Table || Level > MibIfTableNormalWithoutStatistics)
        return ERROR_INVALID_PARAMETER;
    *Table = NULL;

    ret = GetIfTable(NULL, &Size, TRUE);
    if (ret != ERROR_INSUFFICIENT_BUFFER)
        return ret;
    IfTable = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!IfTable)
        return ERROR_NOT_ENOUGH_MEMORY;
    ret = GetIfTable(IfTable, &Size, TRUE);
    if (ret != NO_ERROR)
    {
        HeapFree(GetProcessHeap(), 0, IfTable);
        return ret;
    }

    Result = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                       FIELD_OFFSET(MIB_IF_TABLE2, Table[max(IfTable->dwNumEntries, 1)]));
    if (!Result)
    {
        HeapFree(GetProcessHeap(), 0, IfTable);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    Result->NumEntries = IfTable->dwNumEntries;
    for (i = 0; i < IfTable->dwNumEntries; i++)
        FillIfRow2(&IfTable->table[i], &Result->Table[i], Level);
    HeapFree(GetProcessHeap(), 0, IfTable);

    /* Freed with FreeMibTable */
    *Table = Result;
    return NO_ERROR;
}

/******************************************************************
 *    GetIfTable2 (IPHLPAPI.@)
 */
DWORD WINAPI GetIfTable2(MIB_IF_TABLE2 **Table)
{
    return GetIfTable2Ex(MibIfTableNormal, Table);
}

/******************************************************************
 *    GetIfEntry2Ex (IPHLPAPI.@)
 *
 * The interface is the one of Row's InterfaceLuid, or of its
 * InterfaceIndex when the LUID is zero.
 */
DWORD WINAPI GetIfEntry2Ex(MIB_IF_TABLE_LEVEL Level, MIB_IF_ROW2 *Row)
{
    PMIB_IF_TABLE2 Table;
    DWORD ret, i;

    if (!Row)
        return ERROR_INVALID_PARAMETER;
    if (!Row->InterfaceLuid.Value && !Row->InterfaceIndex)
        return ERROR_INVALID_PARAMETER;

    ret = GetIfTable2Ex(Level, &Table);
    if (ret != NO_ERROR)
        return ret;
    ret = ERROR_FILE_NOT_FOUND;
    for (i = 0; i < Table->NumEntries; i++)
    {
        if (Row->InterfaceLuid.Value ? Table->Table[i].InterfaceLuid.Value == Row->InterfaceLuid.Value
                                     : Table->Table[i].InterfaceIndex == Row->InterfaceIndex)
        {
            *Row = Table->Table[i];
            ret = NO_ERROR;
            break;
        }
    }
    FreeMibTable(Table);
    return ret;
}

/******************************************************************
 *    GetIfEntry2 (IPHLPAPI.@)
 */
DWORD WINAPI GetIfEntry2(MIB_IF_ROW2 *Row)
{
    return GetIfEntry2Ex(MibIfTableNormal, Row);
}

#endif /* DLL_EXPORT_VERSION >= _WIN32_WINNT_VISTA */

/******************************************************************
 *    if_indextoname (IPHLPAPI.@)
 *
 * The interface's name (as ConvertInterfaceLuidToNameA gives it), in a
 * buffer of IF_NAMESIZE characters.
 */
PCHAR WINAPI if_indextoname(NET_IFINDEX InterfaceIndex, PCHAR InterfaceName)
{
    NET_LUID Luid;

    if (!InterfaceName)
        return NULL;
    if (ConvertInterfaceIndexToLuid(InterfaceIndex, &Luid) != NO_ERROR ||
        ConvertInterfaceLuidToNameA(&Luid, InterfaceName, IF_NAMESIZE) != NO_ERROR)
    {
        return NULL;
    }
    return InterfaceName;
}

/******************************************************************
 *    if_nametoindex (IPHLPAPI.@)
 */
NET_IFINDEX WINAPI if_nametoindex(PCSTR InterfaceName)
{
    NET_IFINDEX Index;
    NET_LUID Luid;

    if (!InterfaceName ||
        ConvertInterfaceNameToLuidA(InterfaceName, &Luid) != NO_ERROR ||
        ConvertInterfaceLuidToIndex(&Luid, &Index) != NO_ERROR)
    {
        return 0;
    }
    return Index;
}
