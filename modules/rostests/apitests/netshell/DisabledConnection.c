/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test that a connection gives the state of its own adapter
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 * NOTE:        This takes the network down for some seconds
 */

#include "precomp.h"

#define MAX_CONNECTIONS 8

typedef struct _TEST_CONNECTION
{
    INetConnection *Connection;
    GUID Guid;
    DEVINST DevInst;
    BOOL HadLease;
} TEST_CONNECTION;

VOID
FreeProperties(NETCON_PROPERTIES *Properties)
{
    CoTaskMemFree(Properties->pszwName);
    CoTaskMemFree(Properties->pszwDeviceName);
    CoTaskMemFree(Properties);
}

/* The index of the adapter, 0 without one. Pass NULL to count the adapters. */
static
ULONG
QueryAdapters(const GUID *Guid)
{
    PIP_ADAPTER_INFO Infos = NULL, Info;
    ULONG Size = 0, Result = 0;
    WCHAR GuidString[40];
    CHAR Name[40];

    if (Guid)
    {
        StringFromGUID2(Guid, GuidString, _countof(GuidString));
        WideCharToMultiByte(CP_ACP, 0, GuidString, -1, Name, sizeof(Name), NULL, NULL);
    }

    while (GetAdaptersInfo(Infos, &Size) == ERROR_BUFFER_OVERFLOW)
    {
        free(Infos);
        Infos = calloc(1, Size);
        if (!Infos)
            return 0;
    }
    if (Size == 0)
        return 0;

    for (Info = Infos; Info; Info = Info->Next)
    {
        if (!Guid)
            Result += (Info->Type == MIB_IF_TYPE_ETHERNET);
        else if (!_stricmp(Info->AdapterName, Name))
            Result = Info->Index;
    }
    free(Infos);
    return Result;
}

/* Whether the adapter has an address from a DHCP server */
static
BOOL
HasLease(const GUID *Guid)
{
    PIP_ADAPTER_INFO Infos = NULL, Info;
    WCHAR GuidString[40];
    CHAR Name[40];
    ULONG Size = 0;
    BOOL Result = FALSE;

    StringFromGUID2(Guid, GuidString, _countof(GuidString));
    WideCharToMultiByte(CP_ACP, 0, GuidString, -1, Name, sizeof(Name), NULL, NULL);

    while (GetAdaptersInfo(Infos, &Size) == ERROR_BUFFER_OVERFLOW)
    {
        free(Infos);
        Infos = calloc(1, Size);
        if (!Infos)
            return FALSE;
    }
    for (Info = (Size != 0) ? Infos : NULL; Info; Info = Info->Next)
    {
        if (!_stricmp(Info->AdapterName, Name))
        {
            Result = Info->DhcpEnabled &&
                     strcmp(Info->IpAddressList.IpAddress.String, "0.0.0.0") &&
                     Info->IpAddressList.IpAddress.String[0];
        }
    }
    free(Infos);
    return Result;
}

/* Every adapter that had an address gets one again, also if another adapter
 * has the interface index now that it had */
static
VOID
CheckLeases(TEST_CONNECTION *Tests, ULONG Count, const char *When)
{
    ULONG i, j;

    for (i = 0; i < Count; i++)
    {
        if (!Tests[i].HadLease)
            continue;
        for (j = 0; j < 400 && !HasLease(&Tests[i].Guid); j++)
            Sleep(100);
        ok(j < 400, "%s: adapter %lu (index %lu) has no address after 40 s\n",
           When, i, QueryAdapters(&Tests[i].Guid));
    }
}

ULONG
CountEthernetAdapters(VOID)
{
    return QueryAdapters(NULL);
}

static
DEVINST
FindDevice(const GUID *Guid)
{
    SP_DEVINFO_DATA Device = { sizeof(Device) };
    WCHAR GuidString[40], Value[64];
    DEVINST DevInst = 0;
    HDEVINFO Set;
    DWORD i, Size;
    HKEY Key;

    StringFromGUID2(Guid, GuidString, _countof(GuidString));
    Set = SetupDiGetClassDevsW(&GUID_DEVCLASS_NET, NULL, NULL, DIGCF_PRESENT);
    if (Set == INVALID_HANDLE_VALUE)
        return 0;

    for (i = 0; !DevInst && SetupDiEnumDeviceInfo(Set, i, &Device); i++)
    {
        Key = SetupDiOpenDevRegKey(Set, &Device, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
        if (Key == INVALID_HANDLE_VALUE)
            continue;
        Size = sizeof(Value) - sizeof(WCHAR);
        ZeroMemory(Value, sizeof(Value));
        if (RegQueryValueExW(Key, L"NetCfgInstanceId", NULL, NULL, (PBYTE)Value, &Size) == ERROR_SUCCESS &&
            !_wcsicmp(Value, GuidString))
        {
            DevInst = Device.DevInst;
        }
        RegCloseKey(Key);
    }
    SetupDiDestroyDeviceInfoList(Set);
    return DevInst;
}

static
NETCON_STATUS
GetStatus(TEST_CONNECTION *Test)
{
    NETCON_PROPERTIES *Properties = NULL;
    NETCON_STATUS Status;
    HRESULT hr;

    hr = INetConnection_GetProperties(Test->Connection, &Properties);
    if (FAILED(hr))
    {
        ok_hex(hr, S_OK);
        return (NETCON_STATUS)-1;
    }
    ok(IsEqualGUID(&Properties->guidId, &Test->Guid), "Another GUID\n");
    Status = Properties->Status;
    FreeProperties(Properties);
    return Status;
}

/* Windows and ReactOS need some time after a device change */
static
NETCON_STATUS
WaitForStatus(TEST_CONNECTION *Test, NETCON_STATUS Expected)
{
    NETCON_STATUS Status;
    ULONG i;

    for (i = 0; i < 100; i++)
    {
        Status = GetStatus(Test);
        if (Status == Expected)
            break;
        Sleep(100);
    }
    return Status;
}

static
ULONG
WaitForAdapter(const GUID *Guid, BOOL Present)
{
    ULONG Index, i;

    for (i = 0; i < 100; i++)
    {
        Index = QueryAdapters(Guid);
        if ((Index != 0) == Present)
            break;
        Sleep(100);
    }
    return Index;
}

/* Find the connection in a new list */
static
INetConnection *
ListConnection(INetConnectionManager *Manager, const GUID *Guid, NETCON_STATUS *Status)
{
    IEnumNetConnection *Enum = NULL;
    INetConnection *Connection, *Found = NULL;
    NETCON_PROPERTIES *Properties;
    ULONG Fetched;
    HRESULT hr;

    hr = INetConnectionManager_EnumConnections(Manager, NCME_DEFAULT, &Enum);
    ok_hex(hr, S_OK);
    if (FAILED(hr))
        return NULL;

    while (!Found && IEnumNetConnection_Next(Enum, 1, &Connection, &Fetched) == S_OK)
    {
        Properties = NULL;
        if (SUCCEEDED(INetConnection_GetProperties(Connection, &Properties)))
        {
            if (IsEqualGUID(&Properties->guidId, Guid))
            {
                Found = Connection;
                *Status = Properties->Status;
                ok(Properties->pszwName && Properties->pszwName[0], "No name\n");
                ok(Properties->pszwDeviceName && Properties->pszwDeviceName[0], "No device name\n");
                ok_int(Properties->MediaType, NCM_LAN);
            }
            FreeProperties(Properties);
        }
        if (!Found)
            INetConnection_Release(Connection);
    }
    IEnumNetConnection_Release(Enum);
    return Found;
}

/* Send all the time, also while an adapter is being bound */
static volatile LONG StopSender;

static
DWORD
WINAPI
SenderThread(PVOID Parameter)
{
    struct sockaddr_in Address = { AF_INET };
    BOOL Broadcast = TRUE;
    WSADATA WsaData;
    ULONG Sent = 0;
    SOCKET Socket;

    if (WSAStartup(MAKEWORD(2, 2), &WsaData))
        return 0;
    Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (Socket != INVALID_SOCKET)
    {
        setsockopt(Socket, SOL_SOCKET, SO_BROADCAST, (const char *)&Broadcast, sizeof(Broadcast));
        Address.sin_port = htons(9);
        Address.sin_addr.s_addr = INADDR_BROADCAST;
        while (!StopSender)
        {
            if (sendto(Socket, "test", 4, 0, (struct sockaddr *)&Address, sizeof(Address)) == 4)
                Sent++;
            if (Sent % 16 == 0)
                Sleep(1);
        }
        closesocket(Socket);
    }
    WSACleanup();
    return Sent;
}

START_TEST(DisabledConnection)
{
    HANDLE hThread = NULL;
    DWORD Sent = 0;
    TEST_CONNECTION Tests[MAX_CONNECTIONS];
    INetConnectionManager *Manager = NULL;
    IEnumNetConnection *Enum = NULL;
    INetConnection *Listed;
    NETCON_PROPERTIES *Properties;
    NETCON_STATUS Status;
    ULONG Count = 0, Index[2], i, Fetched;
    HRESULT hr;

    CoInitialize(NULL);

    hr = CoCreateInstance(&CLSID_ConnectionManager, NULL, CLSCTX_ALL,
                          &IID_INetConnectionManager, (void **)&Manager);
    ok_hex(hr, S_OK);
    if (FAILED(hr))
    {
        skip("No connection manager\n");
        CoUninitialize();
        return;
    }
    hr = INetConnectionManager_EnumConnections(Manager, NCME_DEFAULT, &Enum);
    ok_hex(hr, S_OK);
    while (SUCCEEDED(hr) && Count < MAX_CONNECTIONS &&
           IEnumNetConnection_Next(Enum, 1, &Tests[Count].Connection, &Fetched) == S_OK)
    {
        Properties = NULL;
        if (SUCCEEDED(INetConnection_GetProperties(Tests[Count].Connection, &Properties)))
        {
            Tests[Count].Guid = Properties->guidId;
            Tests[Count].DevInst = FindDevice(&Properties->guidId);
            if (Properties->Status == NCS_CONNECTED && Tests[Count].DevInst &&
                QueryAdapters(&Properties->guidId))
            {
                Tests[Count].HadLease = HasLease(&Properties->guidId);
                trace("Adapter %lu %s an address from a DHCP server\n", Count,
                      Tests[Count].HadLease ? "has" : "does not have");
                Count++;
                FreeProperties(Properties);
                continue;
            }
            FreeProperties(Properties);
        }
        INetConnection_Release(Tests[Count].Connection);
    }

    if (Count == 0)
    {
        skip("No connected adapter\n");
        goto Cleanup;
    }

    hThread = CreateThread(NULL, 0, SenderThread, NULL, 0, NULL);
    ok(hThread != NULL, "No thread\n");

    /* One adapter goes and comes back */
    if (CM_Disable_DevNode(Tests[0].DevInst, 0) != CR_SUCCESS)
    {
        skip("Can not disable the adapter\n");
        goto Cleanup;
    }
    ok_long(WaitForAdapter(&Tests[0].Guid, FALSE), 0);
    ok_int(WaitForStatus(&Tests[0], NCS_DISCONNECTED), NCS_DISCONNECTED);
    for (i = 1; i < Count; i++)
        ok_int(GetStatus(&Tests[i]), NCS_CONNECTED);
    ok_long(CM_Enable_DevNode(Tests[0].DevInst, 0), CR_SUCCESS);
    ok(WaitForAdapter(&Tests[0].Guid, TRUE) != 0, "The adapter did not come back\n");
    ok_int(WaitForStatus(&Tests[0], NCS_CONNECTED), NCS_CONNECTED);

    /* Disconnect disables the adapter. It stays in the list, and Connect
     * enables it again. */
    hr = INetConnection_Disconnect(Tests[0].Connection);
    ok_hex(hr, S_OK);
    ok_long(WaitForAdapter(&Tests[0].Guid, FALSE), 0);
    ok_int(WaitForStatus(&Tests[0], NCS_DISCONNECTED), NCS_DISCONNECTED);
    Status = (NETCON_STATUS)-1;
    Listed = ListConnection(Manager, &Tests[0].Guid, &Status);
    ok(Listed != NULL, "The disabled adapter is not listed\n");
    if (Listed)
    {
        ok_int(Status, NCS_DISCONNECTED);
        hr = INetConnection_Connect(Listed);
        ok_hex(hr, S_OK);
        INetConnection_Release(Listed);
    }
    if (!Listed || FAILED(hr))
        CM_Enable_DevNode(Tests[0].DevInst, 0);
    ok(WaitForAdapter(&Tests[0].Guid, TRUE) != 0, "The adapter did not come back\n");
    ok_int(WaitForStatus(&Tests[0], NCS_CONNECTED), NCS_CONNECTED);

    CheckLeases(Tests, Count, "One adapter");

    if (Count < 2)
    {
        skip("Only one connected adapter\n");
        goto Cleanup;
    }

    /* Two adapters go. The one with the higher index comes back first, and
     * can get the index that the other one had. */
    Index[0] = QueryAdapters(&Tests[0].Guid);
    Index[1] = QueryAdapters(&Tests[1].Guid);
    if (Index[0] > Index[1])
    {
        TEST_CONNECTION Swap = Tests[0];
        Tests[0] = Tests[1];
        Tests[1] = Swap;
    }
    for (i = 0; i < 2; i++)
    {
        ok_long(CM_Disable_DevNode(Tests[i].DevInst, 0), CR_SUCCESS);
        ok_long(WaitForAdapter(&Tests[i].Guid, FALSE), 0);
    }
    ok_int(WaitForStatus(&Tests[0], NCS_DISCONNECTED), NCS_DISCONNECTED);
    ok_int(WaitForStatus(&Tests[1], NCS_DISCONNECTED), NCS_DISCONNECTED);

    ok_long(CM_Enable_DevNode(Tests[1].DevInst, 0), CR_SUCCESS);
    trace("Indices %lu and %lu, the second is now %lu\n", min(Index[0], Index[1]),
          max(Index[0], Index[1]), WaitForAdapter(&Tests[1].Guid, TRUE));
    ok_int(WaitForStatus(&Tests[1], NCS_CONNECTED), NCS_CONNECTED);
    ok_int(GetStatus(&Tests[0]), NCS_DISCONNECTED);

    ok_long(CM_Enable_DevNode(Tests[0].DevInst, 0), CR_SUCCESS);
    ok(WaitForAdapter(&Tests[0].Guid, TRUE) != 0, "The adapter did not come back\n");
    ok_int(WaitForStatus(&Tests[0], NCS_CONNECTED), NCS_CONNECTED);
    ok_int(GetStatus(&Tests[1]), NCS_CONNECTED);
    CheckLeases(Tests, Count, "Two adapters");

Cleanup:
    if (hThread)
    {
        InterlockedExchange(&StopSender, 1);
        ok_long(WaitForSingleObject(hThread, 30000), WAIT_OBJECT_0);
        GetExitCodeThread(hThread, &Sent);
        ok(Sent != 0, "Nothing was sent\n");
        CloseHandle(hThread);
    }
    for (i = 0; i < Count; i++)
        INetConnection_Release(Tests[i].Connection);
    if (Enum)
        IEnumNetConnection_Release(Enum);
    INetConnectionManager_Release(Manager);
    CoUninitialize();
}
