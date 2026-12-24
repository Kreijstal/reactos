/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for the connection manager class and its enumerator
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

static
ULONG
CountConnections(IEnumNetConnection *Enum)
{
    INetConnection *Connection;
    ULONG Fetched, Count = 0;

    while (IEnumNetConnection_Next(Enum, 1, &Connection, &Fetched) == S_OK)
    {
        ok_long(Fetched, 1);
        INetConnection_Release(Connection);
        Count++;
    }
    ok_long(Fetched, 0);
    return Count;
}

static
BOOL
GetConnectionGuid(INetConnection *Connection, GUID *Guid)
{
    NETCON_PROPERTIES *Properties = NULL;
    HRESULT hr;

    hr = INetConnection_GetProperties(Connection, &Properties);
    ok_hex(hr, S_OK);
    if (FAILED(hr))
        return FALSE;
    *Guid = Properties->guidId;
    FreeProperties(Properties);
    return TRUE;
}

START_TEST(ConnectionManager)
{
    INetConnectionManager *Manager = NULL;
    IEnumNetConnection *Enum = NULL, *Second = NULL, *Clone = NULL;
    INetConnection *Connections[2] = { NULL, NULL };
    GUID Guid, OtherGuid;
    ULONG Count, Adapters, Fetched;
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
    if (FAILED(hr))
    {
        skip("No enumerator\n");
        goto Cleanup;
    }

    /* Every Ethernet adapter that works has a connection */
    Adapters = CountEthernetAdapters();
    Count = CountConnections(Enum);
    trace("%lu connections, %lu adapters\n", Count, Adapters);
    ok(Count >= Adapters, "%lu connections for %lu adapters\n", Count, Adapters);
    if (Count == 0)
    {
        skip("No connections\n");
        goto Cleanup;
    }

    /* Another enumerator starts at the beginning, whatever the first one did */
    hr = INetConnectionManager_EnumConnections(Manager, NCME_DEFAULT, &Second);
    ok_hex(hr, S_OK);
    if (SUCCEEDED(hr))
    {
        ok_long(CountConnections(Second), Count);
        IEnumNetConnection_Release(Second);
    }

    hr = IEnumNetConnection_Next(Enum, 1, &Connections[0], &Fetched);
    ok_hex(hr, S_FALSE);
    ok_hex(IEnumNetConnection_Reset(Enum), S_OK);

    /* The count is optional for one connection */
    hr = IEnumNetConnection_Next(Enum, 1, &Connections[0], NULL);
    ok_hex(hr, S_OK);
    if (hr != S_OK)
        goto Cleanup;

    /* A copy goes on where the original is */
    hr = IEnumNetConnection_Clone(Enum, &Clone);
    ok_hex(hr, S_OK);
    if (SUCCEEDED(hr))
    {
        ok_long(CountConnections(Clone), Count - 1);
        ok_hex(IEnumNetConnection_Reset(Clone), S_OK);
        hr = IEnumNetConnection_Next(Clone, 1, &Connections[1], &Fetched);
        ok_hex(hr, S_OK);
        if (hr == S_OK)
        {
            if (GetConnectionGuid(Connections[0], &Guid) &&
                GetConnectionGuid(Connections[1], &OtherGuid))
            {
                ok(IsEqualGUID(&Guid, &OtherGuid), "The copy starts with another connection\n");
            }
            INetConnection_Release(Connections[1]);
            Connections[1] = NULL;
        }
        IEnumNetConnection_Release(Clone);
    }
    INetConnection_Release(Connections[0]);

    ok_hex(IEnumNetConnection_Reset(Enum), S_OK);
    ok_hex(IEnumNetConnection_Skip(Enum, Count), S_OK);
    ok_hex(IEnumNetConnection_Skip(Enum, 1), S_FALSE);

    if (Count >= 2)
    {
        ok_hex(IEnumNetConnection_Reset(Enum), S_OK);
        hr = IEnumNetConnection_Next(Enum, 2, Connections, &Fetched);
        ok_hex(hr, S_OK);
        ok_long(Fetched, 2);
        if (hr == S_OK)
        {
            if (GetConnectionGuid(Connections[0], &Guid) &&
                GetConnectionGuid(Connections[1], &OtherGuid))
            {
                ok(!IsEqualGUID(&Guid, &OtherGuid), "The same connection twice\n");
            }
            INetConnection_Release(Connections[0]);
            INetConnection_Release(Connections[1]);
        }
    }

Cleanup:
    if (Enum)
        IEnumNetConnection_Release(Enum);
    INetConnectionManager_Release(Manager);
    CoUninitialize();
}
