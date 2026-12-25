/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a renewal ends when there is nothing more to wait for
 */

#include <apitest.h>
#include <ntstatus.h>
#include <winsock2.h>
#include <iphlpapi.h>
#include <dhcpcsdk.h>
#include <dhcpcapi.h>
#include <winsvc.h>
#include <stdio.h>
#include "adapter.h"

#define PREFIX L"\\DEVICE\\TCPIP_"
#define EVENT_NAME "RenewCancelWaits"

/* The client gives up after about 20 seconds without a server */
#define GIVE_UP_TIME 15000

static WCHAR AdapterGuid[64];

/* Finds the adapter with our GUID, or one that DHCP gave an address of its own */
static
BOOL
FindAdapter(
    _Out_ PIP_ADAPTER_INDEX_MAP Adapter)
{
    PIP_ADAPTER_INFO Info, Current;
    ULONG Size = 0;
    BOOL Found = FALSE;
    CHAR Guid[64];

    if (GetAdaptersInfo(NULL, &Size) != ERROR_BUFFER_OVERFLOW)
        return FALSE;
    Info = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!Info)
        return FALSE;
    if (GetAdaptersInfo(Info, &Size) == NO_ERROR)
    {
        WideCharToMultiByte(CP_ACP, 0, AdapterGuid, -1, Guid, sizeof(Guid), NULL, NULL);
        for (Current = Info; Current && !Found; Current = Current->Next)
        {
            if (AdapterGuid[0] ? !lstrcmpiA(Current->AdapterName, Guid) :
                (Current->DhcpEnabled && !strncmp(Current->IpAddressList.IpAddress.String, "169.254.", 8)))
            {
                MultiByteToWideChar(CP_ACP, 0, Current->AdapterName, -1, AdapterGuid, _countof(AdapterGuid));
                Adapter->Index = Current->Index;
                wsprintfW(Adapter->Name, PREFIX L"%s", AdapterGuid);
                Found = TRUE;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, Info);
    return Found;
}

/* The other process: its calls do not share an RPC connection with ours */
static
VOID
RenewInChild(VOID)
{
    IP_ADAPTER_INDEX_MAP Adapter;
    HANDLE Event = OpenEventA(EVENT_MODIFY_STATE, FALSE, EVENT_NAME);

    if (!Event || !FindAdapter(&Adapter))
        ExitProcess(NO_ERROR);
    SetEvent(Event);
    ExitProcess(IpRenewAddress(&Adapter));
}

static
VOID
Release(
    _In_ PIP_ADAPTER_INDEX_MAP Adapter)
{
    DWORD Error = IpReleaseAddress(Adapter);
    ok(Error == NO_ERROR, "IpReleaseAddress returned %lu\n", Error);
}

static
VOID
SetStaticAddress(
    _In_ PIP_ADAPTER_INDEX_MAP Adapter)
{
    DhcpStaticRefreshParams(Adapter->Index, inet_addr("192.0.2.5"), inet_addr("255.255.255.0"));
}

static
VOID
DisableDhcp(
    _In_ PIP_ADAPTER_INDEX_MAP Adapter)
{
    DWORD Error;

    UNREFERENCED_PARAMETER(Adapter);
    Error = DhcpNotifyConfigChange(NULL, AdapterGuid, TRUE, 0, inet_addr("192.0.2.5"), inet_addr("255.255.255.0"), 2);
    ok(Error == NO_ERROR, "DhcpNotifyConfigChange returned %lu\n", Error);
}

static
VOID
EnableDhcp(
    _In_ PIP_ADAPTER_INDEX_MAP Adapter)
{
    DWORD Error;

    UNREFERENCED_PARAMETER(Adapter);
    Error = DhcpNotifyConfigChange(NULL, AdapterGuid, FALSE, 0, 0, 0, 1);
    ok(Error == NO_ERROR, "DhcpNotifyConfigChange returned %lu\n", Error);
}

static
VOID
DisableAdapter(
    _In_ PIP_ADAPTER_INDEX_MAP Adapter)
{
    UNREFERENCED_PARAMETER(Adapter);
    ChangeAdapterState(AdapterGuid, DICS_DISABLE);
}

static
VOID
EnableAdapter(
    _In_ PIP_ADAPTER_INDEX_MAP Adapter)
{
    DWORD i;

    ChangeAdapterState(AdapterGuid, DICS_ENABLE);
    for (i = 0; i < 300 && !FindAdapter(Adapter); i++)
        Sleep(100);
    /* waits until the client knows the adapter */
    EnableDhcp(Adapter);
}

static
VOID
ControlDhcpService(
    _In_ BOOL Start)
{
    SC_HANDLE Manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    SC_HANDLE Service = OpenServiceW(Manager, L"Dhcp", SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS);
    SERVICE_STATUS Status = { 0 };
    DWORD i;

    ok(Service != NULL, "Cannot open the service: %lu\n", GetLastError());
    if (Start)
        ok(StartServiceW(Service, 0, NULL), "StartServiceW failed: %lu\n", GetLastError());
    else
        ok(ControlService(Service, SERVICE_CONTROL_STOP, &Status), "ControlService failed: %lu\n", GetLastError());
    for (i = 0; i < 300; i++)
    {
        if (!QueryServiceStatus(Service, &Status) ||
            Status.dwCurrentState == (Start ? SERVICE_RUNNING : SERVICE_STOPPED))
        {
            break;
        }
        Sleep(100);
    }
    ok(Status.dwCurrentState == (Start ? SERVICE_RUNNING : SERVICE_STOPPED), "State %lu\n", Status.dwCurrentState);
    CloseServiceHandle(Service);
    CloseServiceHandle(Manager);
}

static
VOID
StopService(
    _In_ PIP_ADAPTER_INDEX_MAP Adapter)
{
    UNREFERENCED_PARAMETER(Adapter);
    ControlDhcpService(FALSE);
}

static
VOID
StartDhcpService(
    _In_ PIP_ADAPTER_INDEX_MAP Adapter)
{
    ControlDhcpService(TRUE);
    /* waits until the client knows the adapter */
    EnableDhcp(Adapter);
}

START_TEST(RenewCancel)
{
    static const struct
    {
        PCSTR Name;
        VOID (*Cancel)(PIP_ADAPTER_INDEX_MAP);
        VOID (*Restore)(PIP_ADAPTER_INDEX_MAP);
    } Tests[] =
    {
        { "release", Release, NULL },
        { "static address", SetStaticAddress, EnableDhcp },
        { "DHCP disabled", DisableDhcp, EnableDhcp },
        { "adapter disabled", DisableAdapter, EnableAdapter },
        { "service stopped", StopService, StartDhcpService },
        /* the client works again after all this */
        { "release again", Release, NULL },
    };
    IP_ADAPTER_INDEX_MAP Adapter;
    STARTUPINFOA Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Process;
    CHAR CommandLine[MAX_PATH + 96], **Arguments;
    HANDLE Event;
    DWORD Version, Wait, Error, Time, i;

    if (winetest_get_mainargs(&Arguments) >= 3)
    {
        MultiByteToWideChar(CP_ACP, 0, Arguments[2], -1, AdapterGuid, _countof(AdapterGuid));
        RenewInChild();
    }

    if (!FindAdapter(&Adapter))
    {
        skip("Needs a network without a DHCP server\n");
        return;
    }
    DhcpCApiInitialize(&Version);
    Event = CreateEventA(NULL, FALSE, FALSE, EVENT_NAME);

    for (i = 0; i < _countof(Tests); i++)
    {
        sprintf(CommandLine, "\"%s\" RenewCancel %ls", Arguments[0], AdapterGuid);
        if (!CreateProcessA(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &Startup, &Process))
        {
            ok(FALSE, "CreateProcessA failed: %lu\n", GetLastError());
            break;
        }
        Wait = WaitForSingleObject(Event, 10000);
        ok(Wait == WAIT_OBJECT_0, "%s: the other process does not run\n", Tests[i].Name);
        Wait = WaitForSingleObject(Process.hProcess, 3000);
        ok(Wait == WAIT_TIMEOUT, "%s: the renewal does not wait\n", Tests[i].Name);

        Time = GetTickCount();
        Tests[i].Cancel(&Adapter);
        Wait = WaitForSingleObject(Process.hProcess, 60000);
        Time = GetTickCount() - Time;
        ok(Wait == WAIT_OBJECT_0, "%s: the renewal does not end\n", Tests[i].Name);
        ok(Time < GIVE_UP_TIME, "%s: the renewal ended after %lu ms\n", Tests[i].Name, Time);
        Error = NO_ERROR;
        GetExitCodeProcess(Process.hProcess, &Error);
        ok(Error != NO_ERROR && Error != ERROR_SEM_TIMEOUT && Error != STILL_ACTIVE,
           "%s: IpRenewAddress returned %lu\n", Tests[i].Name, Error);
        trace("%s: error %lu after %lu ms\n", Tests[i].Name, Error, Time);
        if (Wait != WAIT_OBJECT_0)
            TerminateProcess(Process.hProcess, 0);
        CloseHandle(Process.hThread);
        CloseHandle(Process.hProcess);

        if (Tests[i].Restore)
            Tests[i].Restore(&Adapter);
    }

    /* A renewal that nobody cancels. What the service left behind when it stopped
     * expires before that. */
    Error = IpRenewAddress(&Adapter);
    ok(Error == ERROR_SEM_TIMEOUT, "IpRenewAddress returned %lu\n", Error);

    CloseHandle(Event);
    DhcpCApiCleanup();
}
