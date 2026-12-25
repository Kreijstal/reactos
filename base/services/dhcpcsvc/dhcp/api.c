/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * FILE:             subsys/system/dhcp/api.c
 * PURPOSE:          DHCP client api handlers
 * PROGRAMMER:       arty
 */

#include <rosdhcp.h>

#define NDEBUG
#include <reactos/debug.h>

static CRITICAL_SECTION ApiCriticalSection;

extern HANDLE hAdapterStateChangedEvent;

/* A call of Server_AcquireParameters that waits for the outcome */
typedef struct _ACQUIRE_WAITER
{
    LIST_ENTRY ListEntry;
    struct interface_info *Interface;
    HANDLE Event;
    DWORD Result;
} ACQUIRE_WAITER, *PACQUIRE_WAITER;

/* Both are protected by the API lock */
static LIST_ENTRY AcquireWaiters;
static BOOL Stopped;

static
PDHCP_ADAPTER
FindAdapterNameWithDiscovery(
    _In_ LPWSTR AdapterName)
{
    PDHCP_ADAPTER Adapter;

    Adapter = AdapterFindName(AdapterName);
    if (Adapter != NULL)
        return Adapter;

    if (!AdapterRequestDiscovery())
        return NULL;

    ApiUnlock();
    WaitForSingleObject(hAdapterStateChangedEvent, 5000);
    ApiLock();

    Adapter = AdapterFindName(AdapterName);

    return Adapter;
}

VOID ApiInit() {
    static BOOL Initialized;

    /* A call can still end after the service has stopped, so the lock stays
     * when the service starts again */
    if (!Initialized)
    {
        InitializeCriticalSection( &ApiCriticalSection );
        InitializeListHead( &AcquireWaiters );
        Initialized = TRUE;
    }

    ApiLock();
    Stopped = FALSE;
    ApiUnlock();
}

VOID ApiLock() {
    EnterCriticalSection( &ApiCriticalSection );
}

VOID ApiUnlock() {
    LeaveCriticalSection( &ApiCriticalSection );
}

VOID ApiFree() {
    DeleteCriticalSection( &ApiCriticalSection );
}

/* Ends the calls that wait for a lease on an interface, or on every interface
 * if ip is NULL. The API lock must be held. */
VOID
ApiCompleteAcquire(
    struct interface_info *ip,
    DWORD Result)
{
    PLIST_ENTRY ListEntry, NextEntry;
    PACQUIRE_WAITER Waiter;

    for (ListEntry = AcquireWaiters.Flink; ListEntry != &AcquireWaiters; ListEntry = NextEntry)
    {
        NextEntry = ListEntry->Flink;
        Waiter = CONTAINING_RECORD(ListEntry, ACQUIRE_WAITER, ListEntry);

        if (ip == NULL || Waiter->Interface == ip)
        {
            /* The waiter is gone as soon as it can take the lock */
            RemoveEntryList(&Waiter->ListEntry);
            Waiter->Result = Result;
            SetEvent(Waiter->Event);
        }
    }
}

/* Nothing answers a request once the dispatch thread has ended */
VOID
ApiStop(VOID)
{
    ApiLock();
    Stopped = TRUE;
    ApiCompleteAcquire(NULL, ERROR_SERVICE_NOT_ACTIVE);
    ApiUnlock();
}

DWORD
WINAPI
RpcThreadRoutine(
    LPVOID lpParameter)
{
    RPC_STATUS Status;

    Status = RpcServerUseProtseqEpW(L"ncacn_np", 20, L"\\pipe\\dhcpcsvc", NULL);
    if (Status != RPC_S_OK)
    {
        DPRINT1("RpcServerUseProtseqEpW() failed (Status %lx)\n", Status);
        return 0;
    }

    Status = RpcServerRegisterIf(Server_dhcpcsvc_v0_0_s_ifspec, NULL, NULL);
    if (Status != RPC_S_OK)
    {
        DPRINT1("RpcServerRegisterIf() failed (Status %lx)\n", Status);
        return 0;
    }

    /* Return once the server listens: the process may already listen for
     * another service of the svchost group, and our stop does not end it */
    Status = RpcServerListen(1, RPC_C_LISTEN_MAX_CALLS_DEFAULT, TRUE);
    if (Status != RPC_S_OK && Status != RPC_S_ALREADY_LISTENING)
    {
        DPRINT1("RpcServerListen() failed (Status %lx)\n", Status);
    }

    return 0;
}

HANDLE
InitRpc(VOID)
{
    return CreateThread( NULL, 0, RpcThreadRoutine, (LPVOID)NULL, 0, NULL);
}

VOID
ShutdownRpc(VOID)
{
    /* Stop serving our interface.  The RPC server of the process is shared
     * with the other services in it: only the last one to stop may stop it
     * listening */
    RpcServerUnregisterIf(Server_dhcpcsvc_v0_0_s_ifspec, NULL, FALSE);
}

static
PBYTE
GetVendorOption(
    _In_ PBYTE Data,
    _In_ ULONG Length,
    _In_ ULONG OptionId)
{
    DWORD Offset, OptionLength;
    PBYTE Ptr;

    Ptr = Data;
    Offset = 0;
    while (Offset < Length)
    {
        if ((DWORD)*Ptr == OptionId)
            return Ptr;

        OptionLength = (DWORD)*(Ptr + 1);
        Offset += (OptionLength + 2);
        Ptr += (OptionLength + 2);
    }

    return NULL;
}

/* This represents the service portion of the DHCP client API */

/* Function 0 */
DWORD
__stdcall
Server_EnableDhcp(
    _In_ PDHCP_SERVER_NAME ServerName,
    _In_ LPWSTR AdapterName,
    _In_ BOOL Enable)
{
    PDHCP_ADAPTER Adapter;
    struct protocol* proto;
    DWORD ret = ERROR_SUCCESS;

    DPRINT1("Server_EnableDhcp(%S %u)\n", AdapterName, Enable);

    ApiLock();

    Adapter = FindAdapterNameWithDiscovery(AdapterName);
    if (Adapter == NULL)
    {
        ret = ERROR_FILE_NOT_FOUND;
        goto done;
    }

    DPRINT1("Adapter: %p\n", Adapter);

    if (Enable)
    {
        DPRINT1("Enable DHCP for Adapter: %p\n", Adapter);

        if (Adapter->DhclientState.state != S_STATIC)
        {
            DPRINT1("The Adapter is already enabled!\n");
            goto done;
        }

        add_protocol(Adapter->DhclientInfo.name,
                     Adapter->DhclientInfo.rfdesc, got_one,
                     &Adapter->DhclientInfo);

        Adapter->DhclientInfo.client->state = S_INIT;
        state_reboot(&Adapter->DhclientInfo);
    }
    else
    {
        DPRINT1("Disable DHCP for Adapter: %p\n", Adapter);

        if (Adapter->DhclientState.state == S_STATIC)
        {
            DPRINT1("The Adapter is already disabled!\n");
            goto done;
        }

        Adapter->DhclientState.state = S_STATIC;
        proto = find_protocol_by_adapter(&Adapter->DhclientInfo);
        if (proto)
            remove_protocol(proto);
        ApiCompleteAcquire(&Adapter->DhclientInfo, ERROR_CANCELLED);
    }

    if (hAdapterStateChangedEvent != NULL)
        SetEvent(hAdapterStateChangedEvent);

done:
    ApiUnlock();

    return ret;
}

/* Function 1 */
DWORD
__stdcall
Server_AcquireParameters(
    _In_ PDHCP_SERVER_NAME ServerName,
    _In_ LPWSTR AdapterName)
{
    PDHCP_ADAPTER Adapter;
    struct protocol* proto;
    ACQUIRE_WAITER Waiter;
    DWORD ret = ERROR_SUCCESS;

    DPRINT("Server_AcquireParameters(%S)\n", AdapterName);

    Waiter.Event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (Waiter.Event == NULL)
        return GetLastError();

    ApiLock();

    if (Stopped)
    {
        ret = ERROR_SERVICE_NOT_ACTIVE;
        goto done;
    }

    Adapter = AdapterFindName(AdapterName);
    if (Adapter == NULL || Adapter->DhclientState.state == S_STATIC)
    {
        ret = ERROR_FILE_NOT_FOUND;
        goto done;
    }

    DPRINT("Adapter: %p\n", Adapter);

    proto = find_protocol_by_adapter(&Adapter->DhclientInfo);
    if (proto)
        remove_protocol(proto);

    add_protocol(Adapter->DhclientInfo.name,
                 Adapter->DhclientInfo.rfdesc, got_one,
                 &Adapter->DhclientInfo);

    Waiter.Interface = &Adapter->DhclientInfo;
    InsertTailList(&AcquireWaiters, &Waiter.ListEntry);

    Adapter->DhclientInfo.client->state = S_INIT;
    state_reboot(&Adapter->DhclientInfo);

    if (hAdapterStateChangedEvent != NULL)
        SetEvent(hAdapterStateChangedEvent);

    /* Return when there is a lease, or when the state machine gives up. The
     * adapter may be gone by then */
    ApiUnlock();
    WaitForSingleObject(Waiter.Event, INFINITE);
    ApiLock();
    ret = Waiter.Result;

done:
    ApiUnlock();
    CloseHandle(Waiter.Event);

    return ret;
}

/* Function 2 */
DWORD
__stdcall
Server_AcquireParametersByBroadcast(
    _In_ PDHCP_SERVER_NAME ServerName,
    _In_ LPWSTR AdapterName)
{
    DPRINT1("Server_AcquireParametersByBroadcast(%S) is unimplemented!\n", AdapterName);
    return ERROR_SUCCESS;
}

/* Function 3 */
DWORD
__stdcall
Server_ReleaseParameters(
    _In_ PDHCP_SERVER_NAME ServerName,
    _In_ LPWSTR AdapterName)
{
    PDHCP_ADAPTER Adapter;
    struct protocol* proto;
    DWORD ret = ERROR_SUCCESS;

    DPRINT("Server_ReleaseParameters(%S)\n", AdapterName);

    ApiLock();

    Adapter = AdapterFindName(AdapterName);
    if (Adapter == NULL || Adapter->DhclientState.state == S_STATIC)
    {
        ret = ERROR_FILE_NOT_FOUND;
        goto done;
    }

    DPRINT("Adapter: %p\n", Adapter);

    state_release(&Adapter->DhclientInfo);
    ApiCompleteAcquire(&Adapter->DhclientInfo, ERROR_CANCELLED);

    proto = find_protocol_by_adapter(&Adapter->DhclientInfo);
    if (proto)
        remove_protocol(proto);

    if (hAdapterStateChangedEvent != NULL)
        SetEvent(hAdapterStateChangedEvent);

done:
    ApiUnlock();

    return ret;
}

/* Function 4 */
DWORD
__stdcall
Server_FallbackRefreshParams(
    _In_ PDHCP_SERVER_NAME ServerName,
    _In_ LPWSTR AdapterName)
{
    PDHCP_ADAPTER Adapter;
    HKEY hAdapterKey;
    DWORD ret = ERROR_SUCCESS;

    DPRINT("Server_FallbackRefreshParams(%S)\n", AdapterName);

    ApiLock();

    Adapter = AdapterFindName(AdapterName);
    if (Adapter == NULL)
    {
        ret = ERROR_FILE_NOT_FOUND;
        goto done;
    }

    DPRINT("Adapter: %p\n", Adapter);

    if (Adapter->AlternateConfiguration)
    {
        free(Adapter->AlternateConfiguration);
        Adapter->AlternateConfiguration = NULL;
    }

    hAdapterKey = FindAdapterKey(Adapter);
    if (hAdapterKey)
    {
        ret = LoadAlternateConfiguration(Adapter, hAdapterKey);
        RegCloseKey(hAdapterKey);
    }

done:
    ApiUnlock();

    return ret;
}


/* Function 5 */
DWORD
__stdcall
Server_StaticRefreshParams(
    _In_ PDHCP_SERVER_NAME ServerName,
    _In_ DWORD AdapterIndex,
    _In_ DWORD Address,
    _In_ DWORD Netmask)
{
    PDHCP_ADAPTER Adapter;
    struct protocol* proto;
    DWORD ret = ERROR_SUCCESS;

    DPRINT("Server_StaticRefreshParams()\n");

    ApiLock();

    Adapter = AdapterFindIndex(AdapterIndex);
    if (Adapter == NULL)
    {
        ret = ERROR_FILE_NOT_FOUND;
        goto done;
    }

    DPRINT("Adapter: %p\n", Adapter);

    if (Adapter->NteContext)
    {
        DeleteIPAddress(Adapter->NteContext);
        Adapter->NteContext = 0;
    }
    if (Adapter->RouterMib.dwForwardNextHop)
    {
        DeleteIpForwardEntry(&Adapter->RouterMib);
        Adapter->RouterMib.dwForwardNextHop = 0;
    }

    Adapter->DhclientState.state = S_STATIC;
    proto = find_protocol_by_adapter(&Adapter->DhclientInfo);
    if (proto)
        remove_protocol(proto);
    ApiCompleteAcquire(&Adapter->DhclientInfo, ERROR_CANCELLED);

    ret = AddIPAddress(Address,
                       Netmask,
                       AdapterIndex,
                       &Adapter->NteContext,
                       &Adapter->NteInstance);

    if (hAdapterStateChangedEvent != NULL)
        SetEvent(hAdapterStateChangedEvent);

done:
    ApiUnlock();

    return ret;
}

/* Function 6 */
DWORD
__stdcall
Server_RemoveDNSRegistrations(
    _In_ PDHCP_SERVER_NAME ServerName)
{
    DPRINT1("Server_RemoveDNSRegistrations()\n");
    /* FIXME: Call dnsapi.DnsRemoveRegistrations() */
    return ERROR_SUCCESS;
}

/* Function 7 */
DWORD
__stdcall
Server_RequestParams(
    _In_ PDHCP_SERVER_NAME ServerName,
    _In_ LPWSTR AdapterName,
    _In_ DHCPCAPI_CLASSID *ClassId,
    _In_ DHCPCAPI_PARAMS_ARRAY *SendParams,
    _In_ DHCPCAPI_PARAMS_ARRAY *RecdParams,
    _Inout_ LPDHCPCAPI_RESULT_ARRAY *RecdResults)
{
    PDHCP_ADAPTER Adapter;
    DHCPCAPI_RESULT_ARRAY *Results = NULL;
    DWORD i, dwReturnCount, dwReturnLength;
    DWORD OptionId, DataSize, Offset, Index;
    PBYTE Data, OptionPtr;
    struct option_data *Options;
    DWORD ret = ERROR_SUCCESS;

    DPRINT("Server_RequestParams(%S %p %p %p %p)\n",
           AdapterName, ClassId, SendParams, RecdParams, RecdResults);

#if 0
    if (SendParams != NULL)
    {
        DPRINT1("SendParams nParams %lu  Params %p\n", SendParams->nParams, SendParams->Params);
        for (i = 0; i < SendParams->nParams; i++)
        {
            DPRINT1("SendParam %lu: Option %lu  Vendor %u\n", i, SendParams->Params[i].OptionId, SendParams->Params[i].IsVendor);
        }
    }

    if (RecdParams != NULL)
    {
        DPRINT1("RecdParams nParams %lu  Params %p\n", RecdParams->nParams, RecdParams->Params);
        for (i = 0; i < RecdParams->nParams; i++)
        {
            DPRINT1("RecdParam %lu: Option %lu  Vendor %u\n", i, RecdParams->Params[i].OptionId, RecdParams->Params[i].IsVendor);
        }
    }
#endif

    ApiLock();

    Adapter = AdapterFindName(AdapterName);
    if (Adapter == NULL)
    {
        DPRINT1("Adapter not found\n");
        ret = ERROR_FILE_NOT_FOUND;
        goto done;
    }

    DPRINT("Adapter: %p\n", Adapter);

    if (Adapter->DhclientState.state != S_BOUND)
    {
        DPRINT1("Adapter is not in S_BOUND state!\n");
        ret = ERROR_FILE_NOT_FOUND;
        goto done;
    }

    dwReturnCount = 0;
    dwReturnLength = 0;

    DPRINT("ActiveLease: %p \n", Adapter->DhclientState.active);
    if (Adapter->DhclientState.active)
    {
        Options = Adapter->DhclientState.active->options;
        for (i = 0; i < RecdParams->nParams; i++)
        {
            OptionId = RecdParams->Params[i].OptionId;
            if (RecdParams->Params[i].IsVendor == FALSE)
            {
                DPRINT("Option %u: Length %d \n", OptionId, Options[OptionId].len);
                if (Options[OptionId].len != 0)
                {
                    dwReturnLength += Options[OptionId].len;
                    dwReturnCount++;
                }
            }
            else
            {
                if (Options[DHO_VENDOR_ENCAPSULATED_OPTIONS].len != 0)
                {
                    DPRINT("Have vendor options!\n");
                    OptionPtr = GetVendorOption(Options[DHO_VENDOR_ENCAPSULATED_OPTIONS].data,
                                                Options[DHO_VENDOR_ENCAPSULATED_OPTIONS].len,
                                                OptionId);
                    if (OptionPtr)
                    {
                        DPRINT("Vendor option %lu: Length %lu\n", OptionId, (DWORD)*(OptionPtr + 1));
                        dwReturnLength += (DWORD)*(OptionPtr + 1);
                        dwReturnCount++;
                    }
                }
            }
        }

        DPRINT("Return count: %lu  Return length: %lu\n", dwReturnCount, dwReturnLength);

        Results = MIDL_user_allocate(sizeof(DHCPCAPI_RESULT_ARRAY));
        if (Results == NULL)
        {
            DPRINT1("Result allocation failed!\n");
            ret = ERROR_NOT_ENOUGH_MEMORY;
            goto done;
        }

        Results->ResultsCount = dwReturnCount;
        Results->Results = MIDL_user_allocate(dwReturnCount * sizeof(DHCPCAPI_RESULTS));
        if (Results->Results == NULL)
        {
            DPRINT1("Results allocation failed!\n");
            ret = ERROR_NOT_ENOUGH_MEMORY;
            goto done;
        }

        Results->DataSize = dwReturnLength;
        Results->Data = MIDL_user_allocate(dwReturnLength);
        if (Results->Data == NULL)
        {
            DPRINT1("Data allocation failed!\n");
            ret = ERROR_NOT_ENOUGH_MEMORY;
            goto done;
        }

        Offset = 0;
        Index = 0;
        for (i = 0; i < RecdParams->nParams; i++)
        {
            OptionId = RecdParams->Params[i].OptionId;

            if (RecdParams->Params[i].IsVendor == FALSE)
            {
                DataSize = Options[OptionId].len;
                Data = Options[OptionId].data;

                DPRINT("Option %u: Length %d \n", OptionId, DataSize);

                if (DataSize != 0)
                {
                    Results->Results[Index].OptionId = OptionId;
                    Results->Results[Index].IsVendor = FALSE;
                    Results->Results[Index].DataSize = DataSize;
                    Results->Results[Index].DataOffset = Offset;

                    CopyMemory(&Results->Data[Offset], Data, DataSize);

                    Index++;
                    Offset += DataSize;
                }
            }
            else
            {
                if (Options[DHO_VENDOR_ENCAPSULATED_OPTIONS].len != 0)
                {
                    DPRINT1("Have vendor options!\n");
                    OptionPtr = GetVendorOption(Options[DHO_VENDOR_ENCAPSULATED_OPTIONS].data,
                                                Options[DHO_VENDOR_ENCAPSULATED_OPTIONS].len,
                                                OptionId);
                    if (OptionPtr)
                    {
                        DataSize = (DWORD)*(OptionPtr + 1);
                        Data = (OptionPtr + 2);

                        DPRINT1("Vendor option %u: Length %d\n", OptionId, DataSize);

                        Results->Results[Index].OptionId = OptionId;
                        Results->Results[Index].IsVendor = TRUE;
                        Results->Results[Index].DataSize = DataSize;
                        Results->Results[Index].DataOffset = Offset;

                        CopyMemory(&Results->Data[Offset], Data, DataSize);

                        Index++;
                        Offset += DataSize;
                    }
                }
            }
        }

        *RecdResults = Results;
    }

done:
    ApiUnlock();

    return ret;
}
