/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test that arp.exe works on the interface an address belongs to
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <stdio.h>
#include <winsock2.h>
#include <iphlpapi.h>

#define MAX_INTERFACES 8

typedef struct _TEST_INTERFACE
{
    DWORD Index;
    CHAR Address[16];
    DWORD Neighbor;
    CHAR NeighborString[16];
} TEST_INTERFACE;

static CHAR Output[32768];

static
BOOL
RunArp(PCSTR Arguments)
{
    SECURITY_ATTRIBUTES Security = { sizeof(Security), NULL, TRUE };
    PROCESS_INFORMATION Process;
    STARTUPINFOA Startup = { sizeof(Startup) };
    CHAR CommandLine[128];
    HANDLE Read, Write;
    DWORD Size = 0, Done, ExitCode = ~0u;

    Output[0] = 0;
    sprintf(CommandLine, "arp.exe %s", Arguments);
    if (!CreatePipe(&Read, &Write, &Security, 0))
        return FALSE;
    SetHandleInformation(Read, HANDLE_FLAG_INHERIT, 0);

    Startup.dwFlags = STARTF_USESTDHANDLES;
    Startup.hStdOutput = Write;
    Startup.hStdError = Write;
    if (!CreateProcessA(NULL, CommandLine, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                        NULL, NULL, &Startup, &Process))
    {
        CloseHandle(Read);
        CloseHandle(Write);
        return FALSE;
    }
    CloseHandle(Write);

    while (Size < sizeof(Output) - 1 &&
           ReadFile(Read, Output + Size, sizeof(Output) - 1 - Size, &Done, NULL) && Done)
    {
        Size += Done;
    }
    Output[Size] = 0;
    CloseHandle(Read);

    WaitForSingleObject(Process.hProcess, 10000);
    GetExitCodeProcess(Process.hProcess, &ExitCode);
    CloseHandle(Process.hThread);
    CloseHandle(Process.hProcess);
    ok(ExitCode == 0, "arp %s: exit code %lu, output: %s\n", Arguments, ExitCode, Output);
    return TRUE;
}

/* The number of blocks, and the interface index of the one an address is in.
 * The text of the header depends on the language, the index does not. */
static
ULONG
ParseOutput(PCSTR Address, DWORD *Index)
{
    CHAR Copy[sizeof(Output)], Word[32];
    ULONG Blocks = 0;
    DWORD Current = 0;
    PCHAR Line, Mark;

    *Index = 0;
    strcpy(Copy, Output);
    for (Line = strtok(Copy, "\r\n"); Line; Line = strtok(NULL, "\r\n"))
    {
        Mark = strstr(Line, "--- 0x");
        if (Mark)
        {
            Current = strtoul(Mark + 6, NULL, 16);
            Blocks++;
        }
        else if (sscanf(Line, "%31s", Word) == 1 && !strcmp(Word, Address))
        {
            *Index = Current;
        }
    }
    return Blocks;
}

/* The interface an address has a static entry on, 0 if it has none */
static
DWORD
FindEntry(DWORD Address)
{
    PMIB_IPNETTABLE Table = NULL;
    ULONG Size = 0;
    DWORD i, Index = 0;

    while (GetIpNetTable(Table, &Size, FALSE) == ERROR_INSUFFICIENT_BUFFER)
    {
        free(Table);
        Table = calloc(1, Size);
        if (!Table)
            return 0;
    }
    for (i = 0; Table && i < Table->dwNumEntries; i++)
    {
        if (Table->table[i].dwAddr == Address &&
            Table->table[i].dwType == MIB_IPNET_TYPE_STATIC)
        {
            Index = Table->table[i].dwIndex;
        }
    }
    free(Table);
    return Index;
}

static
ULONG
GetInterfaces(TEST_INTERFACE *Interfaces)
{
    PMIB_IPADDRTABLE Table;
    PMIB_IPADDRROW Row;
    struct in_addr Address;
    ULONG Size = 0, Count = 0;
    DWORD i, Host;

    GetIpAddrTable(NULL, &Size, FALSE);
    Table = calloc(1, Size);
    if (!Table || GetIpAddrTable(Table, &Size, FALSE) != NO_ERROR)
    {
        free(Table);
        return 0;
    }

    for (i = 0; i < Table->dwNumEntries && Count < MAX_INTERFACES; i++)
    {
        Row = &Table->table[i];
        Address.s_addr = Row->dwAddr;
        /* Needs room for a neighbor */
        if (!Row->dwAddr || Address.S_un.S_un_b.s_b1 == 127 || (Row->dwMask >> 24) != 0)
            continue;

        Interfaces[Count].Index = Row->dwIndex;
        strcpy(Interfaces[Count].Address, inet_ntoa(Address));

        Host = (Address.S_un.S_un_b.s_b4 == 250) ? 251 : 250;
        Address.S_un.S_un_b.s_b4 = (UCHAR)Host;
        Interfaces[Count].Neighbor = Address.s_addr;
        strcpy(Interfaces[Count].NeighborString, inet_ntoa(Address));
        Count++;
    }
    free(Table);
    return Count;
}

START_TEST(ArpTool)
{
    TEST_INTERFACE Interfaces[MAX_INTERFACES];
    CHAR Arguments[64];
    ULONG Count, i, Blocks;
    DWORD Index;
    MIB_IPNETROW Row = { 0 };

    Count = GetInterfaces(Interfaces);
    trace("%lu interfaces\n", Count);
    if (Count == 0)
    {
        skip("No interface with an address\n");
        return;
    }
    if (Count == 1)
        skip("Only one interface, can not mix them up\n");

    for (i = 0; i < Count; i++)
    {
        ok(FindEntry(Interfaces[i].Neighbor) == 0, "%s is in use\n", Interfaces[i].NeighborString);
        sprintf(Arguments, "-s %s 02-00-00-00-00-%02lx", Interfaces[i].NeighborString, i);
        if (!RunArp(Arguments))
        {
            skip("arp.exe does not start\n");
            return;
        }
        ok_long(FindEntry(Interfaces[i].Neighbor), Interfaces[i].Index);
    }

    RunArp("-a");
    for (i = 0; i < Count; i++)
    {
        Blocks = ParseOutput(Interfaces[i].NeighborString, &Index);
        ok(Blocks >= Count, "%lu blocks for %lu interfaces\n", Blocks, Count);
        ok(Index == Interfaces[i].Index, "%s is listed at interface 0x%lx, expected 0x%lx\n",
           Interfaces[i].NeighborString, Index, Interfaces[i].Index);
    }

    for (i = 0; i < Count; i++)
    {
        sprintf(Arguments, "-a -N %s", Interfaces[i].Address);
        RunArp(Arguments);
        ok_long(ParseOutput(Interfaces[i].NeighborString, &Index), 1);
        ok_long(Index, Interfaces[i].Index);
        if (Count > 1)
        {
            ParseOutput(Interfaces[(i + 1) % Count].NeighborString, &Index);
            ok_long(Index, 0);
        }

        sprintf(Arguments, "-a %s", Interfaces[i].NeighborString);
        RunArp(Arguments);
        ok_long(ParseOutput(Interfaces[i].NeighborString, &Index), 1);
        ok_long(Index, Interfaces[i].Index);
    }

    for (i = 0; i < Count; i++)
    {
        sprintf(Arguments, "-d %s", Interfaces[i].NeighborString);
        RunArp(Arguments);
        ok_long(FindEntry(Interfaces[i].Neighbor), 0);
        if (i + 1 < Count)
            ok_long(FindEntry(Interfaces[i + 1].Neighbor), Interfaces[i + 1].Index);

        /* There is nothing left to delete */
        Row.dwIndex = Interfaces[i].Index;
        Row.dwAddr = Interfaces[i].Neighbor;
        ok(DeleteIpNetEntry(&Row) != NO_ERROR, "Deleted an entry that is not there\n");
    }
}
