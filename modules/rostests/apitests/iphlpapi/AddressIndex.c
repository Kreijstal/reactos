/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test that all functions give an interface the same IPv4 address
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <winsock2.h>
#include <iphlpapi.h>

static
PVOID
Allocate(ULONG Size)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
}

static
PMIB_IPADDRTABLE
QueryIpAddrTable(VOID)
{
    PMIB_IPADDRTABLE Table;
    ULONG Size = 0;

    ok_long(GetIpAddrTable(NULL, &Size, FALSE), ERROR_INSUFFICIENT_BUFFER);
    Table = Allocate(Size);
    if (Table && GetIpAddrTable(Table, &Size, FALSE) != NO_ERROR)
    {
        HeapFree(GetProcessHeap(), 0, Table);
        Table = NULL;
    }
    return Table;
}

static
BOOL
TableHasAddress(PMIB_IPADDRTABLE Table, DWORD Index, DWORD Address)
{
    DWORD i;

    for (i = 0; i < Table->dwNumEntries; i++)
    {
        if (Table->table[i].dwIndex == Index && Table->table[i].dwAddr == Address)
            return TRUE;
    }
    return FALSE;
}

/* The addresses of GetAdaptersAddresses are in both other lists, at the same interface */
START_TEST(AddressIndex)
{
    PIP_ADAPTER_ADDRESSES Addresses = NULL, Adapter;
    PIP_ADAPTER_UNICAST_ADDRESS Unicast;
    PIP_ADAPTER_INFO Infos = NULL, Info;
    PIP_ADDR_STRING String;
    PMIB_IPADDRTABLE Table;
    ULONG Size, Count = 0;
    DWORD Address;
    BOOL Found;

    Table = QueryIpAddrTable();
    ok(Table != NULL, "No address table\n");

    Size = 0;
    ok_long(GetAdaptersAddresses(AF_INET, 0, NULL, NULL, &Size), ERROR_BUFFER_OVERFLOW);
    Addresses = Allocate(Size);
    if (Addresses)
        ok_long(GetAdaptersAddresses(AF_INET, 0, NULL, Addresses, &Size), NO_ERROR);

    Size = 0;
    if (GetAdaptersInfo(NULL, &Size) == ERROR_BUFFER_OVERFLOW)
    {
        Infos = Allocate(Size);
        if (Infos)
            ok_long(GetAdaptersInfo(Infos, &Size), NO_ERROR);
    }

    if (!Table || !Addresses || !Infos)
    {
        skip("No network adapter\n");
        goto Cleanup;
    }

    for (Adapter = Addresses; Adapter; Adapter = Adapter->Next)
    {
        /* Windows leaves addresses of a disconnected adapter out of the other lists */
        if (Adapter->OperStatus != IfOperStatusUp)
            continue;

        for (Unicast = Adapter->FirstUnicastAddress; Unicast; Unicast = Unicast->Next)
        {
            Address = ((PSOCKADDR_IN)Unicast->Address.lpSockaddr)->sin_addr.s_addr;
            trace("Interface %lu has the address %08lx\n", Adapter->IfIndex, ntohl(Address));
            if (Address == 0)
                continue;

            ok(TableHasAddress(Table, Adapter->IfIndex, Address),
               "GetIpAddrTable: %08lx is not at interface %lu\n", ntohl(Address), Adapter->IfIndex);

            if (Adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
                continue;

            Count++;
            Found = FALSE;
            for (Info = Infos; Info; Info = Info->Next)
            {
                if (Info->Index != Adapter->IfIndex)
                    continue;
                for (String = &Info->IpAddressList; String; String = String->Next)
                {
                    if (inet_addr(String->IpAddress.String) == Address)
                        Found = TRUE;
                }
            }
            ok(Found, "GetAdaptersInfo: %08lx is not at interface %lu\n", ntohl(Address), Adapter->IfIndex);
        }
    }
    trace("%lu adapter addresses\n", Count);

Cleanup:
    if (Infos)
        HeapFree(GetProcessHeap(), 0, Infos);
    if (Addresses)
        HeapFree(GetProcessHeap(), 0, Addresses);
    if (Table)
        HeapFree(GetProcessHeap(), 0, Table);
}
