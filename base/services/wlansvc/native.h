#pragma once

/* device.c: driving a native 802.11 adapter through NDISUIO */

struct _DOT11_SSID;
struct _WLAN_DOT11_BYTE_ARRAY;

VOID
WlanInitializeDevices(VOID);

DWORD
WlanQueryInterfaceState(
    _In_ const GUID *InterfaceGuid,
    _Out_ WLAN_INTERFACE_STATE *State);

DWORD
WlanQueryConnection(
    _In_ const GUID *InterfaceGuid,
    _Out_ PWLAN_CONNECTION_ATTRIBUTES Attributes);

DWORD
WlanEnumWifiInterfaces(
    _Outptr_result_maybenull_ PWLAN_INTERFACE_INFO_LIST *List);

DWORD
WlanScan(
    _In_ const GUID *InterfaceGuid);

DWORD
WlanSetRadio(
    _In_ const GUID *InterfaceGuid,
    _In_ BOOL On);

DWORD
WlanQueryRadio(
    _In_ const GUID *InterfaceGuid,
    _Out_ PBOOL On);

DWORD
WlanGetBssList(
    _In_ const GUID *InterfaceGuid,
    _Outptr_result_maybenull_ struct _WLAN_DOT11_BYTE_ARRAY **BssList);

DWORD
WlanConnect(
    _In_ const GUID *InterfaceGuid,
    _In_ struct _DOT11_SSID *Ssid);

DWORD
WlanConnectProfile(
    _In_ const GUID *InterfaceGuid,
    _In_ struct _DOT11_SSID *Ssid,
    _In_opt_ PCWSTR Profile);

DWORD
WlanDisconnect(
    _In_ const GUID *InterfaceGuid);

/* supplicant.c: the host WPA2-PSK 4-way handshake */

DWORD
WlanConnectWpa(
    _In_ const GUID *InterfaceGuid,
    _In_ struct _DOT11_SSID *Ssid,
    _In_ PCWSTR Passphrase);

VOID WlanCleanupDevices(VOID);
VOID WlanRefreshDevices(VOID);
VOID WlanSvcParseBssIes(PWLANSVC_BSS_ENTRY Bss, const UCHAR *Ie, ULONG Length);
DWORD WlanImportScan(PWLANSVC_INTERFACE Iface);
DWORD WlanNativeConnect(PWLANSVC_INTERFACE Iface, PWLAN_CONNECTION_PARAMETERS Params);
