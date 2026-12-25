/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for reading the routes while they change
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <winsock2.h>
#include <iphlpapi.h>

#define NUM_ROUTES 8
#define DURATION 5000

static MIB_IPFORWARDROW Routes[NUM_ROUTES];
static volatile LONG Stop, Changes;

static
DWORD
WINAPI
ChangeThread(
    _In_ PVOID Context)
{
    ULONG i;

    while (!Stop)
    {
        for (i = 0; i < NUM_ROUTES; i++)
        {
            if (CreateIpForwardEntry(&Routes[i]) == NO_ERROR)
                Changes++;
        }
        for (i = 0; i < NUM_ROUTES; i++)
            DeleteIpForwardEntry(&Routes[i]);
    }
    return 0;
}

START_TEST(RouteChange)
{
    MIB_IPFORWARDROW Default;
    PMIB_IPFORWARDTABLE Table;
    ULONG Size, Capacity, i, Tables = 0, TooMany = 0, Garbage = 0, Damaged = 0;
    DWORD Start, Error;
    HANDLE Thread;

    if (GetBestRoute(inet_addr("8.8.8.8"), 0, &Default) != NO_ERROR || Default.dwForwardDest != 0)
    {
        skip("No default route\n");
        return;
    }

    /* 198.51.100.0/24 is for documentation, nobody has these addresses */
    for (i = 0; i < NUM_ROUTES; i++)
    {
        Routes[i] = Default;
        Routes[i].dwForwardDest = htonl(0xC6336400 + i);
        Routes[i].dwForwardMask = 0xFFFFFFFF;
    }

    /* Room for more routes than there can be */
    Capacity = 0;
    GetIpForwardTable(NULL, &Capacity, FALSE);
    Capacity += 4 * NUM_ROUTES * sizeof(MIB_IPFORWARDROW);
    Table = HeapAlloc(GetProcessHeap(), 0, Capacity);
    Thread = CreateThread(NULL, 0, ChangeThread, NULL, 0, NULL);
    ok(Table != NULL && Thread != NULL, "No table or no thread\n");
    if (Table && Thread)
    {
        Start = GetTickCount();
        while (GetTickCount() - Start < DURATION && !Damaged)
        {
            FillMemory(Table, Capacity, 0xCC);
            Size = Capacity;
            Error = GetIpForwardTable(Table, &Size, FALSE);
            if (Error != NO_ERROR)
            {
                ok(FALSE, "GetIpForwardTable returned %lu\n", Error);
                break;
            }
            Tables++;
            if (FIELD_OFFSET(MIB_IPFORWARDTABLE, table[Table->dwNumEntries]) > Capacity)
            {
                TooMany++;
                continue;
            }
            for (i = 0; i < Table->dwNumEntries; i++)
            {
                if (Table->table[i].dwForwardIfIndex == 0xCCCCCCCC)
                {
                    Garbage++;
                    break;
                }
            }
            if (!HeapValidate(GetProcessHeap(), 0, NULL))
                Damaged++;
        }
        ok(Changes > 0, "The routes did not change\n");
        ok(Tables > 0, "No tables\n");
        ok(TooMany == 0, "%lu of %lu tables have too many routes\n", TooMany, Tables);
        ok(Garbage == 0, "%lu of %lu tables have routes that were not filled in\n", Garbage, Tables);
        ok(Damaged == 0, "The heap is damaged after %lu tables\n", Tables);
        trace("%lu tables, %ld changes\n", Tables, Changes);
    }

    if (Thread)
    {
        Stop = TRUE;
        WaitForSingleObject(Thread, INFINITE);
        CloseHandle(Thread);
    }
    if (Table)
        HeapFree(GetProcessHeap(), 0, Table);
}
