/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that two adapters can't have the same IPv4 address
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <apitest.h>
#include <winsock2.h>
#include <iphlpapi.h>

#define MAX_ADAPTERS 8

typedef struct _ADAPTER_ADDRESS
{
    DWORD Index;
    IPAddr Address;
    IPMask Mask;
} ADAPTER_ADDRESS;

/* The adapters that have an address, in the order of the system */
static
ULONG
GetAddresses(
    _Out_writes_(MAX_ADAPTERS) ADAPTER_ADDRESS *Adapters)
{
    PIP_ADAPTER_INFO Info, Current;
    ULONG Size = 0, Count = 0;

    if (GetAdaptersInfo(NULL, &Size) != ERROR_BUFFER_OVERFLOW)
        return 0;
    Info = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!Info)
        return 0;
    if (GetAdaptersInfo(Info, &Size) == NO_ERROR)
    {
        for (Current = Info; Current && Count < MAX_ADAPTERS; Current = Current->Next)
        {
            Adapters[Count].Index = Current->Index;
            Adapters[Count].Address = inet_addr(Current->IpAddressList.IpAddress.String);
            Adapters[Count].Mask = inet_addr(Current->IpAddressList.IpMask.String);
            if (Adapters[Count].Address != 0)
                Count++;
        }
    }
    HeapFree(GetProcessHeap(), 0, Info);
    return Count;
}

START_TEST(DuplicateAddress)
{
    ADAPTER_ADDRESS Adapters[MAX_ADAPTERS], After[MAX_ADAPTERS];
    ULONG Count, i, j, Context, Instance;
    DWORD Error;

    Count = GetAddresses(Adapters);
    if (Count < 2)
    {
        skip("Needs two adapters with an address\n");
        return;
    }

    /* Whatever the order of the two is */
    for (i = 0; i < Count; i++)
    {
        for (j = 0; j < Count; j++)
        {
            if (i == j)
                continue;

            Context = Instance = 0;
            Error = AddIPAddress(Adapters[j].Address, Adapters[j].Mask, Adapters[i].Index, &Context, &Instance);
            ok(Error == ERROR_OBJECT_ALREADY_EXISTS, "Address of adapter %lu for adapter %lu: error %lu\n",
               Adapters[j].Index, Adapters[i].Index, Error);
            if (Error == NO_ERROR)
                AddIPAddress(Adapters[i].Address, Adapters[i].Mask, Adapters[i].Index, &Context, &Instance);
        }
    }

    ok_long(GetAddresses(After), Count);
    ok(!memcmp(Adapters, After, Count * sizeof(Adapters[0])), "The addresses have changed\n");
}
