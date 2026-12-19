/*
 * PROJECT:     ReactOS WLAN service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driving a native 802.11 adapter through NDISUIO and the dot11 OIDs
 * COPYRIGHT:   Copyright 2026 Justin Miller <justin.miller@reactos.org>
 */

#include "precomp.h"

#include <stdio.h>
#include <wchar.h>
#include <winnls.h>
#include <strsafe.h>
#include <nuiouser.h>

#define NDEBUG
#include <debug.h>

/* dot11 OIDs and structures the RPC header does not carry. The base dot11
   types come from wlansvc_s.h through precomp.h. */
#define OID_DOT11_NDIS_START                        0x0D010300
#define OID_DOT11_CURRENT_OPERATION_MODE            (OID_DOT11_NDIS_START + 8)
#define OID_DOT11_NIC_POWER_STATE                   (OID_DOT11_NDIS_START + 17)
#define OID_DOT11_SCAN_REQUEST                      (OID_DOT11_NDIS_START + 11)
#define OID_DOT11_ENUM_BSS_LIST \
    ((0x0E000000U) | (0x01U << 16) | (0x01U << 8) | 0x79)
#define OID_DOT11_DESIRED_SSID_LIST \
    ((0x0E000000U) | (0x01U << 16) | (0x01U << 8) | 0x7C)
#define OID_DOT11_CONNECT_REQUEST \
    ((0x0E000000U) | (0x01U << 16) | (0x01U << 8) | 0x81)
#define OID_DOT11_DISCONNECT_REQUEST \
    ((0x0E000000U) | (0x01U << 16) | (0x01U << 8) | 0x8E)

#define OID_GEN_MEDIA_CONNECT_STATUS                0x00010114
#define OID_802_3_CURRENT_ADDRESS                   0x01010102
#define OID_GEN_PHYSICAL_MEDIUM                     0x00010202

/* NdisPhysicalMediumNative802_11, the adapters this service drives */
#define WLAN_PHYSICAL_MEDIUM_NATIVE_80211           9

/* 802.11 capability bits and information element ids used to read security */
#define WLAN_CAP_PRIVACY                            0x0010
#define WLAN_IE_SSID                                0
#define WLAN_IE_RSN                                 48
#define WLAN_IE_VENDOR                              221

#define DOT11_OPERATION_MODE_EXTENSIBLE_STATION     0x00000004
#define DOT11_SSID_LIST_REVISION_1                  1
#define NDIS_WLAN_OBJECT_TYPE_DEFAULT               0x80

typedef struct _WLAN_DOT11_SSID_LIST
{
    NDIS_OBJECT_HEADER Header;
    ULONG uNumOfEntries;
    ULONG uTotalNumOfEntries;
    DOT11_SSID SSIDs[1];
} WLAN_DOT11_SSID_LIST, *PWLAN_DOT11_SSID_LIST;

typedef struct _WLAN_DOT11_BYTE_ARRAY
{
    NDIS_OBJECT_HEADER Header;
    ULONG uNumOfBytes;
    ULONG uTotalNumOfBytes;
    UCHAR ucBuffer[1];
} WLAN_DOT11_BYTE_ARRAY, *PWLAN_DOT11_BYTE_ARRAY;

/* How long a scan is given before its results are read */
#define WLAN_SCAN_SETTLE_MS         4000
/* How long a connection attempt is polled before it is called a failure */
#define WLAN_CONNECT_TIMEOUT_MS     8000
#define WLAN_CONNECT_POLL_MS        250

/* wlanapi.h values the RPC header leaves out */
#ifndef WLAN_MAX_NAME_LENGTH
#define WLAN_MAX_NAME_LENGTH                        256
#endif
#ifndef WLAN_AVAILABLE_NETWORK_CONNECTED
#define WLAN_AVAILABLE_NETWORK_CONNECTED            0x00000001
#endif

/* What the service knows about the link on one adapter */
typedef struct _WLAN_LINK
{
    GUID InterfaceGuid;
    WLAN_INTERFACE_STATE State;
    WLAN_CONNECTION_MODE Mode;
    DOT11_SSID Ssid;
    DOT11_AUTH_ALGORITHM Auth;
    DOT11_CIPHER_ALGORITHM Cipher;
    WCHAR ProfileName[WLAN_MAX_NAME_LENGTH];
} WLAN_LINK, *PWLAN_LINK;

#define WLAN_MAX_LINKS              8

static WLAN_LINK WlanLinks[WLAN_MAX_LINKS];
static ULONG WlanLinkCount;
static CRITICAL_SECTION WlanLinkLock;

/* NDISUIO opens an adapter exclusively, so every adapter access is serialized */
static CRITICAL_SECTION WlanDeviceLock;

/**
 * @brief
 * Sets up the locks the adapter code relies on, before the RPC server starts.
 */
VOID
WlanInitializeDevices(VOID)
{
    InitializeCriticalSection(&WlanLinkLock);
    InitializeCriticalSection(&WlanDeviceLock);
}

/**
 * @brief
 * Opens NDISUIO bound to one adapter by its interface GUID.
 */
HANDLE
WlanOpenInterface(
    _In_ const GUID *InterfaceGuid)
{
    WCHAR Name[64];
    HANDLE Device;
    DWORD Returned;

    Device = CreateFileW(L"\\\\.\\Ndisuio",
                         GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL,
                         OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL,
                         NULL);
    if (Device == INVALID_HANDLE_VALUE)
        return NULL;

    StringCchPrintfW(Name, ARRAYSIZE(Name),
                     L"\\DEVICE\\{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                     InterfaceGuid->Data1, InterfaceGuid->Data2, InterfaceGuid->Data3,
                     InterfaceGuid->Data4[0], InterfaceGuid->Data4[1],
                     InterfaceGuid->Data4[2], InterfaceGuid->Data4[3],
                     InterfaceGuid->Data4[4], InterfaceGuid->Data4[5],
                     InterfaceGuid->Data4[6], InterfaceGuid->Data4[7]);

    /* NDISUIO matches this against the bound device name, which is a counted
       string with no terminator, so the length must not include one */
    if (!DeviceIoControl(Device,
                         IOCTL_NDISUIO_OPEN_DEVICE,
                         Name,
                         (DWORD)(wcslen(Name) * sizeof(WCHAR)),
                         NULL,
                         0,
                         &Returned,
                         NULL))
    {
        CloseHandle(Device);
        return NULL;
    }

    return Device;
}

/**
 * @brief
 * Sets one OID on the bound adapter.
 */
DWORD
WlanSetOid(
    _In_ HANDLE Interface,
    _In_ NDIS_OID Oid,
    _In_reads_bytes_opt_(Length) PVOID Data,
    _In_ ULONG Length)
{
    PNDISUIO_SET_OID Set;
    ULONG Size;
    DWORD Returned;
    DWORD Error = ERROR_SUCCESS;

    Size = FIELD_OFFSET(NDISUIO_SET_OID, Data) + Length;
    Set = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
    if (Set == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;

    Set->Oid = Oid;
    if (Length != 0 && Data != NULL)
        RtlCopyMemory(Set->Data, Data, Length);

    if (!DeviceIoControl(Interface,
                         IOCTL_NDISUIO_SET_OID_VALUE,
                         Set,
                         Size,
                         Set,
                         Size,
                         &Returned,
                         NULL))
    {
        Error = GetLastError();
    }

    HeapFree(GetProcessHeap(), 0, Set);
    return Error;
}

/**
 * @brief
 * Queries one OID from the bound adapter into a caller buffer.
 */
DWORD
WlanQueryOid(
    _In_ HANDLE Interface,
    _In_ NDIS_OID Oid,
    _Out_writes_bytes_to_(Length, *Returned) PVOID Data,
    _In_ ULONG Length,
    _Out_ PULONG Returned)
{
    PNDISUIO_QUERY_OID Query;
    ULONG Size;
    DWORD Got;
    DWORD Error = ERROR_SUCCESS;

    *Returned = 0;

    Size = FIELD_OFFSET(NDISUIO_QUERY_OID, Data) + Length;
    Query = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
    if (Query == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;

    Query->Oid = Oid;

    if (DeviceIoControl(Interface,
                        IOCTL_NDISUIO_QUERY_OID_VALUE,
                        Query,
                        Size,
                        Query,
                        Size,
                        &Got,
                        NULL))
    {
        if (Got >= FIELD_OFFSET(NDISUIO_QUERY_OID, Data))
        {
            *Returned = Got - FIELD_OFFSET(NDISUIO_QUERY_OID, Data);
            RtlCopyMemory(Data, Query->Data, min(*Returned, Length));
        }
    }
    else
    {
        Error = GetLastError();
        /* An overflow reports, past the header, the buffer size to retry with */
        if (Error == ERROR_MORE_DATA && Got > FIELD_OFFSET(NDISUIO_QUERY_OID, Data))
        {
            *Returned = Got - FIELD_OFFSET(NDISUIO_QUERY_OID, Data);
            RtlCopyMemory(Data, Query->Data, min(*Returned, Length));
        }
    }

    HeapFree(GetProcessHeap(), 0, Query);
    return Error;
}

/**
 * @brief
 * Starts a scan and waits long enough for it to settle before the caller
 * reads the results.
 */
DWORD
WlanScan(
    _In_ const GUID *InterfaceGuid)
{
    HANDLE Interface;
    DOT11_SCAN_REQUEST_V2 Request;
    DWORD Error;

    EnterCriticalSection(&WlanDeviceLock);

    Interface = WlanOpenInterface(InterfaceGuid);
    if (Interface == NULL)
    {
        LeaveCriticalSection(&WlanDeviceLock);
        return ERROR_BAD_UNIT;
    }

    RtlZeroMemory(&Request, sizeof(Request));
    Request.dot11BSSType = dot11_BSS_type_any;
    RtlFillMemory(&Request.dot11BSSID, sizeof(Request.dot11BSSID), 0xFF);
    Request.dot11ScanType = dot11_scan_type_auto;

    Error = WlanSetOid(Interface, OID_DOT11_SCAN_REQUEST, &Request, sizeof(Request));
    CloseHandle(Interface);
    LeaveCriticalSection(&WlanDeviceLock);

    if (Error == ERROR_SUCCESS)
        Sleep(WLAN_SCAN_SETTLE_MS);

    return Error;
}

/**
 * @brief
 * Switches the adapter's software radio on or off.
 */
DWORD
WlanSetRadio(
    _In_ const GUID *InterfaceGuid,
    _In_ BOOL On)
{
    HANDLE Interface;
    BOOLEAN Power = On ? TRUE : FALSE;
    DWORD Error;

    EnterCriticalSection(&WlanDeviceLock);

    Interface = WlanOpenInterface(InterfaceGuid);
    if (Interface == NULL)
    {
        LeaveCriticalSection(&WlanDeviceLock);
        return ERROR_BAD_UNIT;
    }

    Error = WlanSetOid(Interface, OID_DOT11_NIC_POWER_STATE, &Power, sizeof(Power));
    CloseHandle(Interface);
    LeaveCriticalSection(&WlanDeviceLock);
    return Error;
}

/**
 * @brief
 * Reads the adapter's software radio state. A driver that does not answer is taken as on.
 */
DWORD
WlanQueryRadio(
    _In_ const GUID *InterfaceGuid,
    _Out_ PBOOL On)
{
    HANDLE Interface;
    ULONG Power = 0;
    ULONG Returned;

    *On = TRUE;

    EnterCriticalSection(&WlanDeviceLock);

    Interface = WlanOpenInterface(InterfaceGuid);
    if (Interface == NULL)
    {
        LeaveCriticalSection(&WlanDeviceLock);
        return ERROR_BAD_UNIT;
    }

    if (WlanQueryOid(Interface, OID_DOT11_NIC_POWER_STATE, &Power, sizeof(Power), &Returned) == ERROR_SUCCESS &&
        Returned >= sizeof(BOOLEAN))
    {
        *On = Power ? TRUE : FALSE;
    }

    CloseHandle(Interface);
    LeaveCriticalSection(&WlanDeviceLock);
    return ERROR_SUCCESS;
}

/* WlanGetBssList with the device lock held by the caller */
static
DWORD
WlanReadBssList(
    _In_ const GUID *InterfaceGuid,
    _Outptr_result_maybenull_ PWLAN_DOT11_BYTE_ARRAY *BssList)
{
    HANDLE Interface;
    PWLAN_DOT11_BYTE_ARRAY Array;
    ULONG Size = 4096;
    ULONG Returned;
    DWORD Error = ERROR_GEN_FAILURE;
    ULONG Attempt;

    *BssList = NULL;

    Interface = WlanOpenInterface(InterfaceGuid);
    if (Interface == NULL)
        return ERROR_BAD_UNIT;

    /* Query into a small buffer, and if the driver reports it needs more,
       grow to that size and query again */
    for (Attempt = 0; Attempt < 13; Attempt++)
    {
        if (Size > 16 * 1024 * 1024)
        {
            Error = ERROR_INVALID_DATA;
            break;
        }
        Array = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
        if (Array == NULL)
        {
            CloseHandle(Interface);
            return ERROR_NOT_ENOUGH_MEMORY;
        }

        Returned = 0;
        Error = WlanQueryOid(Interface, OID_DOT11_ENUM_BSS_LIST, Array, Size, &Returned);

        if (Error == ERROR_SUCCESS && (Returned > Size ||
            Returned < FIELD_OFFSET(WLAN_DOT11_BYTE_ARRAY, ucBuffer) ||
            Array->uNumOfBytes > Returned - FIELD_OFFSET(WLAN_DOT11_BYTE_ARRAY, ucBuffer)))
            Error = ERROR_INVALID_DATA;
        if (Error == ERROR_SUCCESS)
        {
            CloseHandle(Interface);
            *BssList = Array;
            return ERROR_SUCCESS;
        }

        /* The overflow header carries the full list size, without it just grow */
        if (Error == ERROR_MORE_DATA)
        {
            ULONG Needed = Size * 2;

            if (Returned >= FIELD_OFFSET(WLAN_DOT11_BYTE_ARRAY, ucBuffer))
                Needed = FIELD_OFFSET(WLAN_DOT11_BYTE_ARRAY, ucBuffer) + Array->uTotalNumOfBytes;
            DPRINT1("BSS list needs %lu bytes, had %lu\n", Needed, Size);

            HeapFree(GetProcessHeap(), 0, Array);
            if (Needed <= Size)
                Needed = Size * 2;
            Size = Needed;
            continue;
        }

        HeapFree(GetProcessHeap(), 0, Array);
        break;
    }

    CloseHandle(Interface);
    return Error != ERROR_SUCCESS ? Error : ERROR_GEN_FAILURE;
}

/**
 * @brief
 * Reads the networks the last scan found as a DOT11_BYTE_ARRAY of
 * DOT11_BSS_ENTRY, returned to the caller to free.
 */
DWORD
WlanGetBssList(
    _In_ const GUID *InterfaceGuid,
    _Outptr_result_maybenull_ PWLAN_DOT11_BYTE_ARRAY *BssList)
{
    DWORD Error;

    EnterCriticalSection(&WlanDeviceLock);
    Error = WlanReadBssList(InterfaceGuid, BssList);
    LeaveCriticalSection(&WlanDeviceLock);
    return Error;
}

/* Reads the interface GUID out of a "\DEVICE\{guid}" binding name */
static
BOOLEAN
WlanGuidFromDeviceName(
    _In_ PCWSTR Name,
    _Out_ GUID *Guid)
{
    PCWSTR Open = wcschr(Name, L'{');
    unsigned long Data1;
    unsigned int Data2, Data3;
    unsigned int b[8];

    if (Open == NULL)
        return FALSE;

    if (swscanf(Open, L"{%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}",
                &Data1, &Data2, &Data3, &b[0], &b[1], &b[2], &b[3],
                &b[4], &b[5], &b[6], &b[7]) != 11)
    {
        return FALSE;
    }

    Guid->Data1 = Data1;
    Guid->Data2 = (USHORT)Data2;
    Guid->Data3 = (USHORT)Data3;
    Guid->Data4[0] = (UCHAR)b[0];
    Guid->Data4[1] = (UCHAR)b[1];
    Guid->Data4[2] = (UCHAR)b[2];
    Guid->Data4[3] = (UCHAR)b[3];
    Guid->Data4[4] = (UCHAR)b[4];
    Guid->Data4[5] = (UCHAR)b[5];
    Guid->Data4[6] = (UCHAR)b[6];
    Guid->Data4[7] = (UCHAR)b[7];
    return TRUE;
}

/* Opens NDISUIO bound to the adapter named exactly as a binding reports it.
   The name is a counted string with no terminator, so its length is passed in */
static
HANDLE
WlanOpenByName(
    _In_reads_bytes_(NameLength) PCWSTR Name,
    _In_ ULONG NameLength)
{
    HANDLE Device;
    DWORD Returned;

    Device = CreateFileW(L"\\\\.\\Ndisuio", GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (Device == INVALID_HANDLE_VALUE)
        return NULL;

    if (!DeviceIoControl(Device, IOCTL_NDISUIO_OPEN_DEVICE,
                         (PVOID)Name, NameLength,
                         NULL, 0, &Returned, NULL))
    {
        CloseHandle(Device);
        return NULL;
    }

    return Device;
}

/* Called while the service lock is held. A native miniport also appears
 * as Ethernet through DarkFire NDIS. Correlate by the address used to
 * derive the profile GUID, keeping the NDIS name for radio operations. */
static BOOL
WlanMatchNwifiBinding(HANDLE Device, const GUID *Guid)
{
    DOT11_MAC_ADDRESS Address;
    PLIST_ENTRY Entry;
    ULONG Got;

    if (WlanQueryOid(Device, OID_802_3_CURRENT_ADDRESS, &Address, sizeof(Address), &Got) != ERROR_SUCCESS ||
        Got != sizeof(Address))
        return FALSE;

    for (Entry = WlanSvcInterfaceListHead.Flink; Entry != &WlanSvcInterfaceListHead; Entry = Entry->Flink)
    {
        PWLANSVC_INTERFACE Iface = CONTAINING_RECORD(Entry, WLANSVC_INTERFACE, ListEntry);
        if (!Iface->UseNdisuio && RtlEqualMemory(&Address, &Iface->MacAddress, sizeof(Address)))
        {
            Iface->BindingGuid = *Guid;
            Iface->HasBindingGuid = TRUE;
            return TRUE;
        }
    }
    return FALSE;
}

/* WlanEnumWifiInterfaces with the device lock held by the caller */
static
DWORD
WlanReadInterfaces(
    _Outptr_result_maybenull_ PWLAN_INTERFACE_INFO_LIST *List)
{
    HANDLE Ndisuio;
    PWLAN_INTERFACE_INFO_LIST Result;
    UCHAR Buffer[1024 + sizeof(WCHAR)];
    PNDISUIO_QUERY_BINDING Binding = (PNDISUIO_QUERY_BINDING)Buffer;
    ULONG Capacity = 8;
    ULONG Count = 0;
    ULONG Index;
    DWORD Returned;

    *List = NULL;

    Ndisuio = CreateFileW(L"\\\\.\\Ndisuio",
                          GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE,
                          NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (Ndisuio == INVALID_HANDLE_VALUE)
        return ERROR_BAD_UNIT;

    Result = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                       FIELD_OFFSET(WLAN_INTERFACE_INFO_LIST, InterfaceInfo) +
                       Capacity * sizeof(WLAN_INTERFACE_INFO));
    if (Result == NULL)
    {
        CloseHandle(Ndisuio);
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    /* Let any pending protocol bindings settle before they are walked */
    DeviceIoControl(Ndisuio, IOCTL_NDISUIO_BIND_WAIT, NULL, 0, NULL, 0, &Returned, NULL);

    for (Index = 0; Count < Capacity; Index++)
    {
        PWLAN_INTERFACE_INFO Info;
        PCWSTR Name;
        GUID Guid;
        HANDLE One;
        ULONG Medium = 0;
        ULONG Got;
        ULONG Status = 0;

        RtlZeroMemory(Buffer, sizeof(Buffer));
        Binding->BindingIndex = Index;
        if (!DeviceIoControl(Ndisuio, IOCTL_NDISUIO_QUERY_BINDING,
                             Binding, sizeof(Buffer) - sizeof(WCHAR), Binding, sizeof(Buffer) - sizeof(WCHAR),
                             &Returned, NULL))
        {
            DPRINT1("WLAN enum: binding %lu ends the list (error %lu)\n", Index, GetLastError());
            break;
        }

        if (Returned < sizeof(*Binding) || Returned > sizeof(Buffer) ||
            Binding->DeviceNameOffset > Returned ||
            Binding->DeviceNameLength > Returned - Binding->DeviceNameOffset ||
            Binding->DeviceDescrOffset > Returned ||
            Binding->DeviceDescrLength > Returned - Binding->DeviceDescrOffset)
            continue;
        Name = (PCWSTR)(Buffer + Binding->DeviceNameOffset);
        DPRINT1("WLAN enum: binding %lu is %S\n", Index, Name);

        if (!WlanGuidFromDeviceName(Name, &Guid))
        {
            DPRINT1("WLAN enum: no GUID in the binding name\n");
            continue;
        }

        One = WlanOpenByName(Name, Binding->DeviceNameLength);
        if (One == NULL)
        {
            DPRINT1("WLAN enum: could not open %S (error %lu)\n", Name, GetLastError());
            continue;
        }

        Got = 0;
        if (WlanQueryOid(One, OID_GEN_PHYSICAL_MEDIUM, &Medium, sizeof(Medium), &Got) != ERROR_SUCCESS ||
            Got < sizeof(Medium) || Medium != WLAN_PHYSICAL_MEDIUM_NATIVE_80211)
        {
            DPRINT1("WLAN enum: binding %lu physical medium %lu, not native 802.11\n", Index, Medium);
            CloseHandle(One);
            continue;
        }

        DPRINT1("WLAN enum: binding %lu is a native 802.11 adapter\n", Index);

        if (WlanMatchNwifiBinding(One, &Guid))
        {
            CloseHandle(One);
            continue;
        }

        Info = &Result->InterfaceInfo[Count];
        Info->InterfaceGuid = Guid;

        if (Binding->DeviceDescrLength != 0)
            StringCchCopyW(Info->strInterfaceDescription,
                           ARRAYSIZE(Info->strInterfaceDescription),
                           (PCWSTR)(Buffer + Binding->DeviceDescrOffset));
        else
            StringCchCopyW(Info->strInterfaceDescription,
                           ARRAYSIZE(Info->strInterfaceDescription),
                           L"Wireless Network Adapter");

        if (WlanQueryOid(One, OID_GEN_MEDIA_CONNECT_STATUS, &Status, sizeof(Status), &Got) == ERROR_SUCCESS &&
            Got >= sizeof(Status) && Status == NdisMediaStateConnected)
        {
            Info->isState = wlan_interface_state_connected;
        }
        else
        {
            Info->isState = wlan_interface_state_disconnected;
        }

        Count++;
        CloseHandle(One);
    }

    CloseHandle(Ndisuio);

    DPRINT1("WLAN enum: %lu native 802.11 adapter(s)\n", Count);

    Result->dwNumberOfItems = Count;
    Result->dwIndex = 0;
    *List = Result;
    return ERROR_SUCCESS;
}

/**
 * @brief
 * Enumerates the native 802.11 adapters as a WLAN_INTERFACE_INFO_LIST, returned
 * to the caller to free.
 */
DWORD
WlanEnumWifiInterfaces(
    _Outptr_result_maybenull_ PWLAN_INTERFACE_INFO_LIST *List)
{
    DWORD Error;

    EnterCriticalSection(&WlanDeviceLock);
    Error = WlanReadInterfaces(List);
    LeaveCriticalSection(&WlanDeviceLock);
    return Error;
}

/* Finds one information element by id in a beacon or probe response body */
static
const UCHAR *
WlanIeFind(
    _In_reads_bytes_(Length) const UCHAR *Ies,
    _In_ ULONG Length,
    _In_ UCHAR Id,
    _Out_ PUCHAR IeLength)
{
    ULONG Offset = 0;

    *IeLength = 0;
    while (Offset + 2 <= Length)
    {
        UCHAR ElementId = Ies[Offset];
        UCHAR ElementLength = Ies[Offset + 1];

        if (Offset + 2 + ElementLength > Length)
            break;
        if (ElementId == Id)
        {
            *IeLength = ElementLength;
            return Ies + Offset + 2;
        }
        Offset += 2 + ElementLength;
    }
    return NULL;
}

/* Finds the link record of one adapter, the caller holds WlanLinkLock */
static
PWLAN_LINK
WlanFindLink(
    _In_ const GUID *InterfaceGuid,
    _In_ BOOLEAN Create)
{
    PWLAN_LINK Link;
    ULONG i;

    for (i = 0; i < WlanLinkCount; i++)
    {
        if (RtlEqualMemory(&WlanLinks[i].InterfaceGuid, InterfaceGuid, sizeof(*InterfaceGuid)))
            return &WlanLinks[i];
    }

    if (!Create || WlanLinkCount == WLAN_MAX_LINKS)
        return NULL;

    Link = &WlanLinks[WlanLinkCount++];
    RtlZeroMemory(Link, sizeof(*Link));
    Link->InterfaceGuid = *InterfaceGuid;
    Link->State = wlan_interface_state_disconnected;
    Link->Auth = DOT11_AUTH_ALGO_80211_OPEN;
    Link->Cipher = DOT11_CIPHER_ALGO_NONE;
    return Link;
}

/* Copies the link record of one adapter, a disconnected one if there is none */
static
VOID
WlanGetLink(
    _In_ const GUID *InterfaceGuid,
    _Out_ PWLAN_LINK Snapshot)
{
    PWLAN_LINK Link;

    EnterCriticalSection(&WlanLinkLock);
    Link = WlanFindLink(InterfaceGuid, FALSE);
    if (Link != NULL)
    {
        *Snapshot = *Link;
    }
    else
    {
        RtlZeroMemory(Snapshot, sizeof(*Snapshot));
        Snapshot->InterfaceGuid = *InterfaceGuid;
        Snapshot->State = wlan_interface_state_disconnected;
        Snapshot->Auth = DOT11_AUTH_ALGO_80211_OPEN;
        Snapshot->Cipher = DOT11_CIPHER_ALGO_NONE;
    }
    LeaveCriticalSection(&WlanLinkLock);
}

/* Records a new link state, taking the network from Network when one is given.
   Going disconnected without one forgets the network. */
static
VOID
WlanSetLink(
    _In_ const GUID *InterfaceGuid,
    _In_ WLAN_INTERFACE_STATE State,
    _In_opt_ const WLAN_LINK *Network)
{
    PWLAN_LINK Link;

    EnterCriticalSection(&WlanLinkLock);
    Link = WlanFindLink(InterfaceGuid, TRUE);
    if (Link != NULL)
    {
        if (Network != NULL)
        {
            *Link = *Network;
        }
        else if (State == wlan_interface_state_disconnected)
        {
            RtlZeroMemory(&Link->Ssid, sizeof(Link->Ssid));
            Link->ProfileName[0] = UNICODE_NULL;
            Link->Auth = DOT11_AUTH_ALGO_80211_OPEN;
            Link->Cipher = DOT11_CIPHER_ALGO_NONE;
        }

        Link->InterfaceGuid = *InterfaceGuid;
        Link->State = State;
    }
    LeaveCriticalSection(&WlanLinkLock);
}

/* Reads the link record and, when the adapter is free, checks it against the
   media state. A link that dropped on its own is forgotten here. */
static
VOID
WlanRefreshLink(
    _In_ const GUID *InterfaceGuid,
    _Out_ PWLAN_LINK Snapshot)
{
    HANDLE Interface;
    ULONG Status = 0;
    ULONG Got = 0;

    WlanGetLink(InterfaceGuid, Snapshot);

    /* A connect in progress owns the adapter and keeps the record current */
    if (Snapshot->State != wlan_interface_state_connected &&
        Snapshot->State != wlan_interface_state_disconnected)
    {
        return;
    }

    if (!TryEnterCriticalSection(&WlanDeviceLock))
        return;

    Interface = WlanOpenInterface(InterfaceGuid);
    if (Interface != NULL)
    {
        if (WlanQueryOid(Interface, OID_GEN_MEDIA_CONNECT_STATUS, &Status, sizeof(Status), &Got) == ERROR_SUCCESS &&
            Got >= sizeof(Status))
        {
            if (Status == NdisMediaStateConnected && Snapshot->State != wlan_interface_state_connected)
            {
                Snapshot->State = wlan_interface_state_connected;
                WlanSetLink(InterfaceGuid, wlan_interface_state_connected, Snapshot);
            }
            else if (Status != NdisMediaStateConnected && Snapshot->State == wlan_interface_state_connected)
            {
                WlanSetLink(InterfaceGuid, wlan_interface_state_disconnected, NULL);
                WlanGetLink(InterfaceGuid, Snapshot);
            }
        }
        CloseHandle(Interface);
    }

    LeaveCriticalSection(&WlanDeviceLock);
}

static
BOOLEAN
WlanSameSsid(
    _In_ const DOT11_SSID *Ssid,
    _In_reads_bytes_opt_(Length) const UCHAR *Other,
    _In_ ULONG Length)
{
    if (Ssid->uSSIDLength != Length)
        return FALSE;

    return (Length == 0 || RtlEqualMemory(Ssid->ucSSID, Other, Length));
}

/* SSIDs are raw bytes, most are UTF-8 and the rest are read as ANSI */
static
VOID
WlanSsidToText(
    _In_ const DOT11_SSID *Ssid,
    _Out_writes_(Count) PWSTR Text,
    _In_ int Count)
{
    int Length;

    Length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCSTR)Ssid->ucSSID,
                                 (int)Ssid->uSSIDLength, Text, Count - 1);
    if (Length <= 0)
    {
        Length = MultiByteToWideChar(CP_ACP, 0, (LPCSTR)Ssid->ucSSID,
                                     (int)Ssid->uSSIDLength, Text, Count - 1);
    }

    if (Length < 0)
        Length = 0;
    Text[Length] = UNICODE_NULL;
}

/* Fills the BSSID, PHY and signal of the strongest BSS of the connected SSID,
   when the adapter is free to be read */
static
VOID
WlanFillAssociation(
    _In_ const GUID *InterfaceGuid,
    _Inout_ PWLAN_ASSOCIATION_ATTRIBUTES Association)
{
    PWLAN_DOT11_BYTE_ARRAY Bss = NULL;
    ULONG Offset = 0;
    ULONG Total;
    DWORD Error;

    if (!TryEnterCriticalSection(&WlanDeviceLock))
        return;
    Error = WlanReadBssList(InterfaceGuid, &Bss);
    LeaveCriticalSection(&WlanDeviceLock);

    if (Error != ERROR_SUCCESS)
        return;

    Total = Bss->uNumOfBytes;
    while (Offset + FIELD_OFFSET(DOT11_BSS_ENTRY, ucBuffer) <= Total)
    {
        PDOT11_BSS_ENTRY Entry = (PDOT11_BSS_ENTRY)(Bss->ucBuffer + Offset);
        const UCHAR *Ssid;
        UCHAR SsidLength;

        if (Entry->uBufferLength > Total - Offset - FIELD_OFFSET(DOT11_BSS_ENTRY, ucBuffer))
            break;

        Ssid = WlanIeFind(Entry->ucBuffer, Entry->uBufferLength, WLAN_IE_SSID, &SsidLength);
        if (WlanSameSsid(&Association->dot11Ssid, Ssid, SsidLength) &&
            Entry->uLinkQuality >= Association->wlanSignalQuality)
        {
            RtlCopyMemory(&Association->dot11Bssid, &Entry->dot11BSSID, sizeof(Association->dot11Bssid));
            Association->uDot11PhyIndex = Entry->uPhyId;
            Association->wlanSignalQuality = Entry->uLinkQuality;
        }

        Offset += (FIELD_OFFSET(DOT11_BSS_ENTRY, ucBuffer) + Entry->uBufferLength + 3) & ~3u;
    }

    HeapFree(GetProcessHeap(), 0, Bss);
}

/**
 * @brief
 * Reports the link state of one adapter.
 */
DWORD
WlanQueryInterfaceState(
    _In_ const GUID *InterfaceGuid,
    _Out_ WLAN_INTERFACE_STATE *State)
{
    WLAN_LINK Link;

    WlanRefreshLink(InterfaceGuid, &Link);
    *State = Link.State;
    return ERROR_SUCCESS;
}

/**
 * @brief
 * Describes the network one adapter is connected to.
 *
 * @return
 * ERROR_INVALID_STATE when the adapter is not connected.
 */
DWORD
WlanQueryConnection(
    _In_ const GUID *InterfaceGuid,
    _Out_ PWLAN_CONNECTION_ATTRIBUTES Attributes)
{
    PWLAN_ASSOCIATION_ATTRIBUTES Association = &Attributes->wlanAssociationAttributes;
    PWLAN_SECURITY_ATTRIBUTES Security = &Attributes->wlanSecurityAttributes;
    WLAN_LINK Link;

    RtlZeroMemory(Attributes, sizeof(*Attributes));

    WlanRefreshLink(InterfaceGuid, &Link);
    if (Link.State != wlan_interface_state_connected)
        return ERROR_INVALID_STATE;

    Attributes->isState = Link.State;
    Attributes->wlanConnectionMode = Link.Mode;
    StringCchCopyW(Attributes->strProfileName, ARRAYSIZE(Attributes->strProfileName), Link.ProfileName);

    Association->dot11Ssid = Link.Ssid;
    Association->dot11BssType = dot11_BSS_type_infrastructure;
    Association->dot11PhyType = dot11_phy_type_erp;
    if (Link.Ssid.uSSIDLength != 0)
        WlanFillAssociation(InterfaceGuid, Association);

    Security->bSecurityEnabled = (Link.Auth != DOT11_AUTH_ALGO_80211_OPEN);
    Security->bOneXEnabled = FALSE;
    Security->dot11AuthAlgorithm = Link.Auth;
    Security->dot11CipherAlgorithm = Link.Cipher;
    return ERROR_SUCCESS;
}

/**
 * @brief
 * Connects to a network by SSID as an open station, then polls the link until
 * it comes up or the attempt times out.
 */
DWORD
WlanConnect(
    _In_ const GUID *InterfaceGuid,
    _In_ PDOT11_SSID Ssid)
{
    HANDLE Interface;
    DOT11_CURRENT_OPERATION_MODE Mode;
    UCHAR ListBuffer[FIELD_OFFSET(WLAN_DOT11_SSID_LIST, SSIDs) + sizeof(DOT11_SSID)];
    PWLAN_DOT11_SSID_LIST List = (PWLAN_DOT11_SSID_LIST)ListBuffer;
    ULONG Connect = 0;
    ULONG Elapsed;
    DWORD Error;

    Interface = WlanOpenInterface(InterfaceGuid);
    if (Interface == NULL)
        return ERROR_BAD_UNIT;

    RtlZeroMemory(&Mode, sizeof(Mode));
    Mode.uCurrentOpMode = DOT11_OPERATION_MODE_EXTENSIBLE_STATION;
    WlanSetOid(Interface, OID_DOT11_CURRENT_OPERATION_MODE, &Mode, sizeof(Mode));

    RtlZeroMemory(ListBuffer, sizeof(ListBuffer));
    List->Header.Type = NDIS_WLAN_OBJECT_TYPE_DEFAULT;
    List->Header.Revision = DOT11_SSID_LIST_REVISION_1;
    List->Header.Size = sizeof(ListBuffer);
    List->uNumOfEntries = 1;
    List->uTotalNumOfEntries = 1;
    List->SSIDs[0] = *Ssid;
    Error = WlanSetOid(Interface, OID_DOT11_DESIRED_SSID_LIST, List, sizeof(ListBuffer));
    if (Error != ERROR_SUCCESS)
    {
        CloseHandle(Interface);
        return Error;
    }

    Error = WlanSetOid(Interface, OID_DOT11_CONNECT_REQUEST, &Connect, sizeof(Connect));
    if (Error != ERROR_SUCCESS)
    {
        CloseHandle(Interface);
        return Error;
    }

    /* Wait for the link, which comes up once the association is done */
    for (Elapsed = 0; Elapsed < WLAN_CONNECT_TIMEOUT_MS; Elapsed += WLAN_CONNECT_POLL_MS)
    {
        ULONG Status = 0;
        ULONG Got;

        if (WlanQueryOid(Interface, OID_GEN_MEDIA_CONNECT_STATUS, &Status, sizeof(Status), &Got) == ERROR_SUCCESS &&
            Got >= sizeof(Status) && Status == NdisMediaStateConnected)
        {
            CloseHandle(Interface);
            return ERROR_SUCCESS;
        }
        Sleep(WLAN_CONNECT_POLL_MS);
    }

    CloseHandle(Interface);
    return ERROR_TIMEOUT;
}

/* Turns the predefined XML entities in a value back into the characters */
static
VOID
WlanXmlUnescape(
    _Inout_ PWSTR Value)
{
    static const struct
    {
        PCWSTR Entity;
        WCHAR Character;
    } Entities[] =
    {
        { L"&amp;", L'&' },
        { L"&lt;", L'<' },
        { L"&gt;", L'>' },
        { L"&quot;", L'"' },
        { L"&apos;", L'\'' },
    };
    PWSTR Read = Value;
    PWSTR Write = Value;
    ULONG i;

    while (*Read != UNICODE_NULL)
    {
        if (*Read == L'&')
        {
            for (i = 0; i < ARRAYSIZE(Entities); i++)
            {
                SIZE_T Length = wcslen(Entities[i].Entity);

                if (wcsncmp(Read, Entities[i].Entity, Length) == 0)
                {
                    *Write++ = Entities[i].Character;
                    Read += Length;
                    break;
                }
            }

            if (i < ARRAYSIZE(Entities))
                continue;
        }

        *Write++ = *Read++;
    }

    *Write = UNICODE_NULL;
}

/* Copies the text between two tags out of a profile, if it is there */
static
BOOL
WlanProfileTag(
    _In_ PCWSTR Xml,
    _In_ PCWSTR Open,
    _In_ PCWSTR Close,
    _Out_writes_(Count) PWSTR Value,
    _In_ int Count)
{
    PCWSTR Start = wcsstr(Xml, Open);
    PCWSTR End;
    SIZE_T Length;

    if (Start == NULL)
        return FALSE;
    Start += wcslen(Open);
    End = wcsstr(Start, Close);
    if (End == NULL)
        return FALSE;

    Length = (SIZE_T)(End - Start);
    if (Length >= (SIZE_T)Count)
        return FALSE;
    RtlCopyMemory(Value, Start, Length * sizeof(WCHAR));
    Value[Length] = L'\0';
    WlanXmlUnescape(Value);
    return TRUE;
}

/**
 * @brief
 * Connects using a temporary profile: a secured one runs the WPA handshake, an
 * open one connects directly. The link record follows the attempt.
 */
DWORD
WlanConnectProfile(
    _In_ const GUID *InterfaceGuid,
    _In_ PDOT11_SSID Ssid,
    _In_opt_ PCWSTR Profile)
{
    WLAN_LINK Network;
    WCHAR Authentication[32];
    WCHAR Key[128];
    BOOLEAN Wpa = FALSE;
    DWORD Error;

    RtlZeroMemory(&Network, sizeof(Network));
    Network.InterfaceGuid = *InterfaceGuid;
    Network.Ssid = *Ssid;
    Network.Mode = (Profile != NULL) ? wlan_connection_mode_temporary_profile
                                     : wlan_connection_mode_discovery_unsecure;
    Network.Auth = DOT11_AUTH_ALGO_80211_OPEN;
    Network.Cipher = DOT11_CIPHER_ALGO_NONE;

    if (Profile == NULL ||
        !WlanProfileTag(Profile, L"<name>", L"</name>", Network.ProfileName, ARRAYSIZE(Network.ProfileName)))
    {
        WlanSsidToText(Ssid, Network.ProfileName, ARRAYSIZE(Network.ProfileName));
    }

    /* Never turn an unsupported or incomplete secured profile into an
     * open connection attempt. The host supplicant supports WPA2-PSK. */
    if (Profile)
    {
        if (!WlanProfileTag(Profile, L"<authentication>", L"</authentication>",
                            Authentication, ARRAYSIZE(Authentication)))
            return ERROR_INVALID_DATA;

        if (_wcsicmp(Authentication, L"WPA2PSK") == 0)
        {
            if (!WlanProfileTag(Profile, L"<keyMaterial>", L"</keyMaterial>", Key, ARRAYSIZE(Key)))
                return ERROR_INVALID_DATA;
            Wpa = TRUE;
            Network.Auth = DOT11_AUTH_ALGO_RSNA_PSK;
            Network.Cipher = DOT11_CIPHER_ALGO_CCMP;
        }
        else if (_wcsicmp(Authentication, L"open") != 0)
            return ERROR_NOT_SUPPORTED;
    }

    EnterCriticalSection(&WlanDeviceLock);
    WlanSetLink(InterfaceGuid, wlan_interface_state_associating, &Network);

    if (Wpa)
        Error = WlanConnectWpa(InterfaceGuid, Ssid, Key);
    else
        Error = WlanConnect(InterfaceGuid, Ssid);

    if (Error == ERROR_SUCCESS)
        WlanSetLink(InterfaceGuid, wlan_interface_state_connected, &Network);
    else
        WlanSetLink(InterfaceGuid, wlan_interface_state_disconnected, NULL);
    LeaveCriticalSection(&WlanDeviceLock);

    RtlSecureZeroMemory(Key, sizeof(Key));
    return Error;
}

/**
 * @brief
 * Disconnects the adapter from its current network.
 */
DWORD
WlanDisconnect(
    _In_ const GUID *InterfaceGuid)
{
    HANDLE Interface;
    ULONG Reason = 0;
    DWORD Error;

    EnterCriticalSection(&WlanDeviceLock);

    Interface = WlanOpenInterface(InterfaceGuid);
    if (Interface == NULL)
    {
        LeaveCriticalSection(&WlanDeviceLock);
        return ERROR_BAD_UNIT;
    }

    Error = WlanSetOid(Interface, OID_DOT11_DISCONNECT_REQUEST, &Reason, sizeof(Reason));
    CloseHandle(Interface);

    if (Error == ERROR_SUCCESS)
        WlanSetLink(InterfaceGuid, wlan_interface_state_disconnected, NULL);
    LeaveCriticalSection(&WlanDeviceLock);
    return Error;
}

VOID
WlanCleanupDevices(VOID)
{
    DeleteCriticalSection(&WlanDeviceLock);
    DeleteCriticalSection(&WlanLinkLock);
    WlanLinkCount = 0;
}

/* Called with WlanSvcLock held. Preserve the profile store and cached BSSes
 * across enumeration, even when NDIS reorders its bindings. */
VOID
WlanRefreshDevices(VOID)
{
    static ULONG NextIndex;
    PWLAN_INTERFACE_INFO_LIST List;
    PLIST_ENTRY Entry, Next;
    ULONG i;

    if (WlanEnumWifiInterfaces(&List) != ERROR_SUCCESS || !List)
        return;

    for (Entry = WlanSvcInterfaceListHead.Flink; Entry != &WlanSvcInterfaceListHead; Entry = Next)
    {
        PWLANSVC_INTERFACE Iface = CONTAINING_RECORD(Entry, WLANSVC_INTERFACE, ListEntry);
        Next = Entry->Flink;
        if (!Iface->UseNdisuio)
            continue;
        for (i = 0; i < List->dwNumberOfItems; ++i)
            if (IsEqualGUID(&Iface->InterfaceGuid, &List->InterfaceInfo[i].InterfaceGuid))
                break;
        if (i != List->dwNumberOfItems)
            continue;
        RemoveEntryList(Entry);
        WlanSvcFlushBssList(Iface);
        while (!IsListEmpty(&Iface->ProfileListHead))
        {
            PLIST_ENTRY Profile = RemoveHeadList(&Iface->ProfileListHead);
            WlanSvcFreeProfile(CONTAINING_RECORD(Profile, WLANSVC_PROFILE, ListEntry));
        }
        CloseHandle(Iface->ScanCompleteEvent);
        HeapFree(GetProcessHeap(), 0, Iface);
    }

    for (i = 0; i < List->dwNumberOfItems; ++i)
    {
        PWLAN_INTERFACE_INFO Info = &List->InterfaceInfo[i];
        PWLANSVC_INTERFACE Iface = WlanSvcFindInterface(&Info->InterfaceGuid);
        if (Iface && !Iface->UseNdisuio)
            continue;
        if (!Iface)
        {
            Iface = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Iface));
            if (!Iface)
                break;
            Iface->ScanCompleteEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
            if (!Iface->ScanCompleteEvent)
            {
                HeapFree(GetProcessHeap(), 0, Iface);
                break;
            }
            Iface->InterfaceGuid = Info->InterfaceGuid;
            Iface->UseNdisuio = TRUE;
            Iface->BindingGuid = Info->InterfaceGuid;
            Iface->HasBindingGuid = TRUE;
            /* ACM indexes both lists. Keep fallback IDs outside the range
             * of the small, zero-based indices allocated by nwifi.sys. */
            Iface->NwifiIndex = 0x80000000u | ++NextIndex;
            Iface->AutoConfigEnabled = TRUE;
            Iface->RadioOn = TRUE;
            Iface->PhyType = dot11_phy_type_erp;
            InitializeListHead(&Iface->BssListHead);
            InitializeListHead(&Iface->ProfileListHead);
            WlanSvcStoreLoadProfiles(Iface);
            InsertTailList(&WlanSvcInterfaceListHead, &Iface->ListEntry);
        }
        StringCchCopyW(Iface->Description, ARRAYSIZE(Iface->Description), Info->strInterfaceDescription);
        Iface->State = Info->isState;
        Iface->Connected = Info->isState == wlan_interface_state_connected;
    }
    HeapFree(GetProcessHeap(), 0, List);
}

/* Feed the existing BSS and available-network RPCs from one scan. */
DWORD
WlanImportScan(PWLANSVC_INTERFACE Iface)
{
    PWLAN_DOT11_BYTE_ARRAY Array;
    ULONG Offset = 0, Header = FIELD_OFFSET(DOT11_BSS_ENTRY, ucBuffer);
    DWORD Error = WlanGetBssList(&Iface->InterfaceGuid, &Array);
    if (Error != ERROR_SUCCESS)
        return Error;
    WlanSvcFlushBssList(Iface);
    while (Offset < Array->uNumOfBytes && Iface->BssCount < NWIFI_MAX_BSS_ENTRIES)
    {
        PDOT11_BSS_ENTRY Source = (PDOT11_BSS_ENTRY)(Array->ucBuffer + Offset);
        ULONG Remaining = Array->uNumOfBytes - Offset;
        PWLANSVC_BSS_ENTRY Bss;
        const UCHAR *Name;
        UCHAR Length = 0;
        if (Header > Remaining || Source->uBufferLength > Remaining - Header)
        {
            Error = ERROR_INVALID_DATA;
            break;
        }
        Bss = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Bss));
        if (!Bss)
        {
            Error = ERROR_NOT_ENOUGH_MEMORY;
            break;
        }
        Bss->Bssid = Source->dot11BSSID;
        Bss->BssType = Source->dot11BSSType;
        Bss->PhyType = Iface->PhyType;
        Bss->Rssi = Source->lRSSI;
        Bss->LinkQuality = min(100, Source->uLinkQuality);
        Bss->BeaconPeriod = Source->usBeaconPeriod;
        Bss->CapabilityInformation = Source->usCapabilityInformation;
        Bss->ChCenterFrequency = Source->PhySpecificInfo.uChCenterFrequency;
        Bss->HostTimestamp = Source->ullHostTimestamp;
        Bss->BeaconTimestamp = Source->ullTimestamp;
        Bss->IeLength = min(sizeof(Bss->IeData), Source->uBufferLength);
        CopyMemory(Bss->IeData, Source->ucBuffer, Bss->IeLength);
        Name = WlanIeFind(Bss->IeData, Bss->IeLength, WLAN_IE_SSID, &Length);
        if (Name && Length <= sizeof(Bss->Ssid.ucSSID))
        {
            Bss->Ssid.uSSIDLength = Length;
            CopyMemory(Bss->Ssid.ucSSID, Name, Length);
        }
        WlanSvcParseBssIes(Bss, Bss->IeData, Bss->IeLength);
        InsertTailList(&Iface->BssListHead, &Bss->ListEntry);
        ++Iface->BssCount;
        Offset += (Header + Source->uBufferLength + 3) & ~3u;
    }
    HeapFree(GetProcessHeap(), 0, Array);
    return Error;
}

DWORD
WlanNativeConnect(PWLANSVC_INTERFACE Iface, PWLAN_CONNECTION_PARAMETERS Params)
{
    PWLANSVC_PROFILE Profile = NULL, Temporary = NULL;
    PDOT11_SSID Ssid = Params->pDot11Ssid;
    DWORD Error;

    switch (Params->wlanConnectionMode)
    {
        case wlan_connection_mode_profile:
            Profile = WlanSvcFindProfile(Iface, Params->strProfile);
            if (!Profile)
                return ERROR_NOT_FOUND;
            break;
        case wlan_connection_mode_temporary_profile:
            if (!Params->strProfile)
                return ERROR_INVALID_PARAMETER;
            Error = WlanSvcParseProfileXml(Params->strProfile, &Temporary);
            if (Error != ERROR_SUCCESS)
                return Error;
            Profile = Temporary;
            break;
        case wlan_connection_mode_discovery_unsecure:
            if (!Ssid || !Ssid->uSSIDLength || Ssid->uSSIDLength > sizeof(Ssid->ucSSID))
                return ERROR_INVALID_PARAMETER;
            break;
        default:
            return ERROR_NOT_SUPPORTED;
    }
    if (Profile)
    {
        if (!Profile->Xml ||
            !((Profile->Auth == DOT11_AUTH_ALGO_80211_OPEN && Profile->Cipher == DOT11_CIPHER_ALGO_NONE) ||
              (Profile->Auth == DOT11_AUTH_ALGO_RSNA_PSK && Profile->Cipher == DOT11_CIPHER_ALGO_CCMP)))
        {
            Error = ERROR_NOT_SUPPORTED;
            goto Exit;
        }
        Ssid = &Profile->Ssid;
    }

    Iface->UserDisconnected = FALSE;
    Iface->ConnectRequested = TRUE;
    Iface->LastConnectTick = GetTickCount();
    Iface->State = wlan_interface_state_associating;
    WlanSvcIndicateAcm(Iface, wlan_notification_acm_connection_start);
    Error = WlanConnectProfile(&Iface->InterfaceGuid, Ssid, Profile ? Profile->Xml : NULL);
    Iface->Connected = Error == ERROR_SUCCESS;
    Iface->State = Iface->Connected ? wlan_interface_state_connected : wlan_interface_state_disconnected;
    if (Iface->Connected)
    {
        Iface->ConnectedSsid = *Ssid;
        Iface->ConnectedBssType = dot11_BSS_type_infrastructure;
        StringCchCopyW(Iface->ConnectedProfile, ARRAYSIZE(Iface->ConnectedProfile),
                       Profile ? Profile->Name : L"");
        WlanSvcAcmConnectionUp(Iface);
    }
    WlanSvcIndicateAcm(Iface, Iface->Connected ? wlan_notification_acm_connection_complete :
                                               wlan_notification_acm_connection_attempt_fail);
Exit:
    if (Temporary)
        WlanSvcFreeProfile(Temporary);
    return Error;
}
