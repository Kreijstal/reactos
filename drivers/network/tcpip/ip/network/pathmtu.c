/*
 * PROJECT:     ReactOS TCP/IP protocol driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Path MTU discovery (RFC 1191): the path MTUs learned per destination
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#include <pathmtu.h>

typedef struct _PATH_MTU_ENTRY
{
    IPv4_RAW_ADDRESS Destination; /* 0: the entry is free */
    ULONG Mtu;
    ULONGLONG Expires;            /* Interrupt time */
} PATH_MTU_ENTRY, *PPATH_MTU_ENTRY;

#define PATH_MTU_ENTRIES 64

BOOLEAN IPPathMtuDiscovery = TRUE;

static PATH_MTU_ENTRY PathMtuCache[PATH_MTU_ENTRIES];
static KSPIN_LOCK PathMtuLock;

VOID
PathMtuStartup(VOID)
{
    RTL_QUERY_REGISTRY_TABLE Table[2];
    ULONG Default = 1, Enable = 1;

    TcpipInitializeSpinLock(&PathMtuLock);

    RtlZeroMemory(Table, sizeof(Table));
    Table[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Table[0].Name = L"EnablePMTUDiscovery";
    Table[0].EntryContext = &Enable;
    Table[0].DefaultType = REG_DWORD;
    Table[0].DefaultData = &Default;
    Table[0].DefaultLength = sizeof(Default);
    RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"Tcpip\\Parameters", Table, NULL, NULL);

    IPPathMtuDiscovery = (Enable != 0);
}

static
PPATH_MTU_ENTRY
PathMtuFind(
    _In_ IPv4_RAW_ADDRESS Destination,
    _In_ ULONGLONG Now)
{
    ULONG i;

    for (i = 0; i < PATH_MTU_ENTRIES; i++)
    {
        if (PathMtuCache[i].Destination == Destination && PathMtuCache[i].Expires > Now)
            return &PathMtuCache[i];
    }

    return NULL;
}

/* The MTU of the path to Destination: that of the interface it goes out of,
 * or less if a router on the path said so */
ULONG
PathMtuGet(
    _In_ IPv4_RAW_ADDRESS Destination,
    _In_ ULONG InterfaceMtu)
{
    PPATH_MTU_ENTRY Entry;
    ULONG Mtu = InterfaceMtu;
    KIRQL OldIrql;

    TcpipAcquireSpinLock(&PathMtuLock, &OldIrql);
    Entry = PathMtuFind(Destination, KeQueryInterruptTime());
    if (Entry && Entry->Mtu < Mtu)
        Mtu = Entry->Mtu;
    TcpipReleaseSpinLock(&PathMtuLock, OldIrql);

    return Mtu;
}

/* A router on the path to Destination cannot forward datagrams larger than
 * Mtu without fragmenting them.  Returns whether the path MTU went down: a
 * path MTU only goes up when it ages out */
BOOLEAN
PathMtuLower(
    _In_ IPv4_RAW_ADDRESS Destination,
    _In_ ULONG Mtu)
{
    PPATH_MTU_ENTRY Entry;
    ULONGLONG Now;
    KIRQL OldIrql;
    ULONG i;

    if (!IPPathMtuDiscovery)
        return FALSE;

    if (Mtu < PATH_MTU_MINIMUM)
        Mtu = PATH_MTU_MINIMUM;

    TcpipAcquireSpinLock(&PathMtuLock, &OldIrql);

    Now = KeQueryInterruptTime();
    Entry = PathMtuFind(Destination, Now);
    if (Entry && Entry->Mtu <= Mtu)
    {
        TcpipReleaseSpinLock(&PathMtuLock, OldIrql);
        return FALSE;
    }

    if (!Entry)
    {
        /* A free entry, or else the one that expires first */
        Entry = &PathMtuCache[0];
        for (i = 0; i < PATH_MTU_ENTRIES; i++)
        {
            if (PathMtuCache[i].Destination == 0)
            {
                Entry = &PathMtuCache[i];
                break;
            }
            if (PathMtuCache[i].Expires < Entry->Expires)
                Entry = &PathMtuCache[i];
        }
    }

    Entry->Destination = Destination;
    Entry->Mtu = Mtu;
    Entry->Expires = Now + (ULONGLONG)PATH_MTU_AGING_SECONDS * 10000000;

    TcpipReleaseSpinLock(&PathMtuLock, OldIrql);

    TI_DbgPrint(MID_TRACE, ("Path MTU to %lx is %lu\n", Destination, Mtu));

    return TRUE;
}

typedef struct _PATH_MTU_EXPIRED
{
    ULONG Count;
    IPv4_RAW_ADDRESS Destinations[PATH_MTU_ENTRIES];
} PATH_MTU_EXPIRED, *PPATH_MTU_EXPIRED;

static
VOID
PathMtuExpiredWorker(
    _In_ PVOID Context)
{
    PPATH_MTU_EXPIRED Expired = Context;
    ULONG i;

    /* lwIP takes its messages at passive level only */
    for (i = 0; i < Expired->Count; i++)
    {
        TI_DbgPrint(MID_TRACE, ("Path MTU to %lx aged out\n", Expired->Destinations[i]));
        LibTCPPathMtuChanged(Expired->Destinations[i]);
    }

    ExFreePoolWithTag(Expired, PATH_MTU_TAG);
}

/* Called once a second, at DISPATCH_LEVEL: the path MTUs that aged out are
 * those of the interface again, and the TCP connections on those paths may
 * send larger segments */
VOID
PathMtuTimeout(VOID)
{
    PPATH_MTU_EXPIRED Expired = NULL;
    ULONGLONG Now;
    KIRQL OldIrql;
    ULONG i;

    TcpipAcquireSpinLock(&PathMtuLock, &OldIrql);
    Now = KeQueryInterruptTime();
    for (i = 0; i < PATH_MTU_ENTRIES; i++)
    {
        if (PathMtuCache[i].Destination == 0 || PathMtuCache[i].Expires > Now)
            continue;

        if (!Expired)
        {
            Expired = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Expired), PATH_MTU_TAG);
            if (!Expired)
                break;
            Expired->Count = 0;
        }
        Expired->Destinations[Expired->Count++] = PathMtuCache[i].Destination;
        PathMtuCache[i].Destination = 0;
    }
    TcpipReleaseSpinLock(&PathMtuLock, OldIrql);

    if (Expired && !ChewCreate(PathMtuExpiredWorker, Expired))
        ExFreePoolWithTag(Expired, PATH_MTU_TAG);
}

/* EOF */
