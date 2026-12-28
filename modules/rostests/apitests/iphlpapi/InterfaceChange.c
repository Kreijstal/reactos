/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for reading the interfaces while an adapter is restarted
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <winsock2.h>
#include <iphlpapi.h>
#include "adapter.h"

#define NUM_THREADS     3
#define NUM_RESTARTS    8

static volatile LONG Stop, Tables, Failures, LastFailure;

/* An interface that goes away is missing in the table, the others are not */
static
DWORD
WINAPI
ReadThread(
    _In_ PVOID Context)
{
    PMIB_IFTABLE Table;
    ULONG Size, Capacity = FIELD_OFFSET(MIB_IFTABLE, table[32]);
    DWORD Error;

    Table = HeapAlloc(GetProcessHeap(), 0, Capacity);
    if (!Table)
        return 1;
    while (!Stop)
    {
        Size = Capacity;
        Error = GetIfTable(Table, &Size, FALSE);
        InterlockedIncrement(&Tables);
        if (Error != NO_ERROR)
        {
            LastFailure = Error;
            InterlockedIncrement(&Failures);
        }
    }
    HeapFree(GetProcessHeap(), 0, Table);
    return 0;
}

/* The adapter with a default gateway. The DHCP client has to notice each restart. */
static
BOOL
FindAdapter(
    _Out_writes_(Size) PWSTR Name,
    _In_ DWORD Size)
{
    PIP_ADAPTER_INFO Info, Current;
    ULONG Length = 0;
    BOOL Found = FALSE;

    if (GetAdaptersInfo(NULL, &Length) != ERROR_BUFFER_OVERFLOW)
        return FALSE;
    Info = HeapAlloc(GetProcessHeap(), 0, Length);
    if (!Info)
        return FALSE;
    if (GetAdaptersInfo(Info, &Length) == NO_ERROR)
    {
        for (Current = Info; Current && !Found; Current = Current->Next)
        {
            if (inet_addr(Current->IpAddressList.IpAddress.String) != 0 &&
                inet_addr(Current->GatewayList.IpAddress.String) != 0 &&
                inet_addr(Current->GatewayList.IpAddress.String) != INADDR_NONE)
            {
                MultiByteToWideChar(CP_ACP, 0, Current->AdapterName, -1, Name, Size);
                Found = TRUE;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, Info);
    return Found;
}

START_TEST(InterfaceChange)
{
    HANDLE Threads[NUM_THREADS];
    WCHAR Name[64], Current[64];
    ULONG i, Wait;

    if (!FindAdapter(Name, _countof(Name)))
    {
        skip("No adapter with a gateway\n");
        return;
    }

    for (i = 0; i < NUM_THREADS; i++)
    {
        Threads[i] = CreateThread(NULL, 0, ReadThread, NULL, 0, NULL);
        ok(Threads[i] != NULL, "CreateThread failed: %lu\n", GetLastError());
    }

    for (i = 0; i < NUM_RESTARTS; i++)
    {
        ChangeAdapterState(Name, DICS_DISABLE);
        ChangeAdapterState(Name, DICS_ENABLE);
        for (Wait = 0; Wait < 300 && !FindAdapter(Current, _countof(Current)); Wait++)
            Sleep(100);
        ok(Wait < 300, "No address after restart %lu\n", i);
        if (Wait == 300)
            break;
    }

    Stop = TRUE;
    for (i = 0; i < NUM_THREADS; i++)
    {
        WaitForSingleObject(Threads[i], INFINITE);
        CloseHandle(Threads[i]);
    }
    ok(Tables > 0, "No tables\n");
    ok(Failures == 0, "GetIfTable failed %ld of %ld times, the last time with %ld\n", Failures, Tables, LastFailure);
}
