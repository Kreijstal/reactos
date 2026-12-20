/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for NtAllocateUuids
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "precomp.h"

#include <iphlpapi.h>

typedef DWORD (WINAPI *PFN_GET_ADAPTERS_INFO)(PIP_ADAPTER_INFO, PULONG);

/* The UUID node is the MAC address of a network adapter whenever the
 * system has one: the RPC service seeds the kernel from it (NtSetUuidSeed). */
static BOOLEAN
SeedIsAdapterMac(const UCHAR *Seed, PIP_ADAPTER_INFO Adapters, PULONG EthernetCount)
{
    PIP_ADAPTER_INFO Adapter;
    BOOLEAN Found = FALSE;

    *EthernetCount = 0;
    for (Adapter = Adapters; Adapter != NULL; Adapter = Adapter->Next)
    {
        if (Adapter->Type != MIB_IF_TYPE_ETHERNET || Adapter->AddressLength != 6)
            continue;
        ++*EthernetCount;
        if (RtlCompareMemory(Seed, Adapter->Address, 6) == 6)
            Found = TRUE;
    }
    return Found;
}

START_TEST(NtAllocateUuids)
{
    ULARGE_INTEGER Time, Time2;
    ULONG Range, Sequence, Sequence2, Size, EthernetCount = 0;
    UCHAR Seed[6], Seed2[6];
    NTSTATUS Status;
    HMODULE Iphlpapi;
    PFN_GET_ADAPTERS_INFO pGetAdaptersInfo;
    PIP_ADAPTER_INFO Adapters;
    BOOLEAN Matched = FALSE;
    ULONG Try;

    Status = NtAllocateUuids(&Time, &Range, &Sequence, Seed);
    ok_hex(Status, STATUS_SUCCESS);
    Status = NtAllocateUuids(&Time2, &Range, &Sequence2, Seed2);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Time2.QuadPart >= Time.QuadPart, "time went back: %I64x -> %I64x\n", Time.QuadPart, Time2.QuadPart);
    ok(RtlCompareMemory(Seed, Seed2, sizeof(Seed)) == sizeof(Seed), "seed changed between calls\n");

    Iphlpapi = LoadLibraryW(L"iphlpapi.dll");
    pGetAdaptersInfo = Iphlpapi ? (PFN_GET_ADAPTERS_INFO)GetProcAddress(Iphlpapi, "GetAdaptersInfo") : NULL;
    if (!pGetAdaptersInfo)
    {
        skip("GetAdaptersInfo not available\n");
        return;
    }

    /* An adapter that arrives after the RPC service started reseeds the
     * kernel from its device-arrival notification: allow it a moment. */
    for (Try = 0; Try < 30 && !Matched; Try++)
    {
        if (Try)
            Sleep(1000);
        Size = 0;
        if (pGetAdaptersInfo(NULL, &Size) != ERROR_BUFFER_OVERFLOW)
            continue;
        Adapters = HeapAlloc(GetProcessHeap(), 0, Size);
        if (!Adapters)
            break;
        if (pGetAdaptersInfo(Adapters, &Size) == ERROR_SUCCESS)
        {
            Status = NtAllocateUuids(&Time, &Range, &Sequence, Seed);
            ok_hex(Status, STATUS_SUCCESS);
            Matched = SeedIsAdapterMac(Seed, Adapters, &EthernetCount);
        }
        HeapFree(GetProcessHeap(), 0, Adapters);
    }

    if (EthernetCount == 0)
    {
        skip("No Ethernet adapter\n");
        return;
    }
    ok(Matched, "UUID seed %02x-%02x-%02x-%02x-%02x-%02x is not the MAC of any of %lu Ethernet adapters\n",
       Seed[0], Seed[1], Seed[2], Seed[3], Seed[4], Seed[5], EthernetCount);
}
