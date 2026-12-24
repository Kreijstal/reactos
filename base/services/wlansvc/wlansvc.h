/*
 * PROJECT:     ReactOS WLAN Service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Internal state model for the WLAN AutoConfig service
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#ifndef _WLANSVC_INTERNAL_H_
#define _WLANSVC_INTERNAL_H_

/*
 * The dot11/WLAN types and enums come from the MIDL-generated wlansvc_s.h
 * (included by precomp.h before this header).  MIDL does not emit wlanapi.h's
 * preprocessor #defines, so the few needed here are restated (guarded).
 */

#ifndef DOT11_SSID_MAX_LENGTH
#define DOT11_SSID_MAX_LENGTH 32
#endif
#ifndef DOT11_RATE_SET_MAX_LENGTH
#define DOT11_RATE_SET_MAX_LENGTH 126
#endif
#ifndef WLAN_MAX_NAME_LENGTH
#define WLAN_MAX_NAME_LENGTH 256
#endif
#ifndef WLAN_MAX_PHY_INDEX
#define WLAN_MAX_PHY_INDEX 64
#endif

#ifndef WLAN_AVAILABLE_NETWORK_CONNECTED
#define WLAN_AVAILABLE_NETWORK_CONNECTED   0x00000001
#define WLAN_AVAILABLE_NETWORK_HAS_PROFILE 0x00000002
#endif

#ifndef WLAN_READ_ACCESS
#define WLAN_READ_ACCESS    (STANDARD_RIGHTS_READ | FILE_READ_DATA)
#define WLAN_EXECUTE_ACCESS (STANDARD_RIGHTS_EXECUTE | FILE_EXECUTE | WLAN_READ_ACCESS)
#define WLAN_WRITE_ACCESS   (STANDARD_RIGHTS_WRITE | FILE_WRITE_DATA | DELETE | WRITE_DAC | WLAN_READ_ACCESS | WLAN_EXECUTE_ACCESS)
#endif

#ifndef WLAN_REASON_CODE_SUCCESS
#define WLAN_REASON_CODE_SUCCESS    0   /* == L2_REASON_CODE_SUCCESS */
#endif

/*
 * <reactos/nwifi_ioctl.h> pulls in <windot11.h>, whose dot11 types the MIDL
 * stub has already defined; predefining its include guard suppresses the
 * duplicate body.  The dot11 macros lost this way are restated above.
 */
#ifndef __WINDOT11_H__
#define __WINDOT11_H__
#endif
#include <reactos/nwifi_ioctl.h>

/*
 * Service-local working limits.  The wire structs are variable-length (IEs
 * appended after each BSS entry), so these only bound the service's own
 * cached copies, not the IOCTL buffers.
 */
#ifndef NWIFI_MAX_IE_SIZE
#define NWIFI_MAX_IE_SIZE       512
#endif
#ifndef NWIFI_MAX_PSK_BYTES
#define NWIFI_MAX_PSK_BYTES     64      /* 8..63 ASCII chars, or 64 hex */
#endif
#ifndef NWIFI_MAX_BSS_ENTRIES
#define NWIFI_MAX_BSS_ENTRIES   64
#endif

/*
 * WIDL emits only the wlanapi.h types reachable from the RPC interface into the
 * generated stub header, and drops every preprocessor #define.  The missing
 * #defines and types are restated here, identical to sdk/include/psdk/wlanapi.h.
 */

#ifndef WLAN_NOTIFICATION_SOURCE_NONE
#define WLAN_NOTIFICATION_SOURCE_NONE         0x00000000
#define WLAN_NOTIFICATION_SOURCE_ALL          0x0000FFFF
#define WLAN_NOTIFICATION_SOURCE_ACM          0x00000008
#define WLAN_NOTIFICATION_SOURCE_MSM          0x00000010
#define WLAN_NOTIFICATION_SOURCE_SECURITY     0x00000020
#define WLAN_NOTIFICATION_SOURCE_IHV          0x00000040
#endif

/* WLAN_PROFILE_INFO dwFlags (wlanapi.h; the IDL does not carry #defines). */
#ifndef WLAN_PROFILE_GROUP_POLICY
#define WLAN_PROFILE_GROUP_POLICY       0x00000001
#define WLAN_PROFILE_USER               0x00000002
#endif

/* These declarations are now emitted into wlansvc_s.h because they are part
 * of the RPC interface.  Do not duplicate wlanapi.h's definitions here: the
 * generated header is included by precomp.h first. */

/* Service-side state objects. */

/* A cached scan result for one BSS, owned by an interface. */
typedef struct _WLANSVC_BSS_ENTRY
{
    LIST_ENTRY         ListEntry;
    DOT11_SSID         Ssid;
    DOT11_MAC_ADDRESS  Bssid;
    DOT11_BSS_TYPE     BssType;
    DOT11_PHY_TYPE     PhyType;
    LONG               Rssi;
    ULONG              LinkQuality;
    USHORT             BeaconPeriod;
    USHORT             CapabilityInformation;
    ULONG              ChCenterFrequency;
    ULONGLONG          HostTimestamp;
    ULONGLONG          BeaconTimestamp;
    BOOL               SecurityEnabled;
    DOT11_AUTH_ALGORITHM   DefaultAuth;
    DOT11_CIPHER_ALGORITHM DefaultCipher;   /* pairwise cipher we would use */
    DOT11_CIPHER_ALGORITHM GroupCipher;     /* group cipher the BSS uses */
    BOOL               AkmPsk;              /* RSN AKM 00-0F-AC:2 offered */
    BOOL               AkmSae;              /* RSN AKM 00-0F-AC:8 (WPA3) offered */
    ULONG              RateCount;
    USHORT             Rates[DOT11_RATE_SET_MAX_LENGTH];
    ULONG              IeLength;
    UCHAR              IeData[NWIFI_MAX_IE_SIZE];
} WLANSVC_BSS_ENTRY, *PWLANSVC_BSS_ENTRY;

/* A WPA2-PSK / open network profile parsed from profile XML. */
typedef struct _WLANSVC_PROFILE
{
    LIST_ENTRY              ListEntry;
    WCHAR                   Name[WLAN_MAX_NAME_LENGTH];
    DOT11_SSID              Ssid;
    DOT11_BSS_TYPE          BssType;
    BOOL                    AutoConnect;
    DOT11_AUTH_ALGORITHM    Auth;
    DOT11_CIPHER_ALGORITHM  Cipher;
    BOOL                    SecurityEnabled;
    /* WPA3SAE with <transitionMode>: WPA2-PSK when the AP lacks SAE. */
    BOOL                    TransitionMode;
    /* Passphrase carried opaquely for the supplicant; not consumed here. */
    ULONG                   KeyLength;          /* bytes, 0 for open */
    UCHAR                   Key[NWIFI_MAX_PSK_BYTES];
    DWORD                   Flags;              /* WLAN_PROFILE_* */
    /* The original XML, returned verbatim by WlanGetProfile. */
    LPWSTR                  Xml;
    /* Names the profile's file in the store (store.c); GUID_NULL until
     * the profile was first written. */
    GUID                    FileGuid;
    /* The ACM's last connect with this profile never came up: it is passed
     * over until every other candidate failed too (acm.c). */
    BOOL                    AcmFailed;
} WLANSVC_PROFILE, *PWLANSVC_PROFILE;

/* One WLAN interface (one nwifi-presented dot11 adapter). */
typedef struct _WLANSVC_INTERFACE
{
    LIST_ENTRY            ListEntry;
    GUID                  InterfaceGuid;
#ifdef WLANSVC_NATIVE
    BOOL                  UseNdisuio;
    BOOL                  HasBindingGuid;
    GUID                  BindingGuid; /* NDISUIO name for radio controls */
#endif
    /* nwifi-local identity (nwifi keys interfaces by index + LUID). */
    ULONG                 NwifiIndex;
    ULONG64               UpperLuid;
    WCHAR                 Description[WLAN_MAX_NAME_LENGTH];
    WLAN_INTERFACE_STATE  State;
    DOT11_MAC_ADDRESS     MacAddress;
    DOT11_PHY_TYPE        PhyType;
    BOOL                  RadioOn;
    BOOL                  AutoConfigEnabled;

    /* Scan/BSS cache. */
    LIST_ENTRY            BssListHead;
    ULONG                 BssCount;
    /* All callers sharing a broadcast scan wake on the same completion. */
    ULONG                 InstanceId; /* Detect removal and reuse during a wait. */
    ULONG                 ScanWaiters;
    BOOL                  DirectedScan;
    HANDLE                ScanCompleteEvent;
    /* NDIS status of the last scan nwifi completed (scanresult.h). */
    ULONG                 LastScanStatus;
#define WLANSVC_SCAN_TIMEOUT_MS 15000

    /* Profile store. */
    LIST_ENTRY            ProfileListHead;
    ULONG                 ProfileCount;
    /* The directory the profiles were read from, and are written back to,
     * for as long as the interface is known (store.c); empty until it was
     * found. */
    WCHAR                 StoreDir[MAX_PATH];
    /* The files do not hold what the list does: something could not be
     * written. The list must outlive the interface then (store.c). */
    BOOL                  StoreFailed;

    /* Current connection (valid when State == connected/associating). */
    BOOL                  Connected;
    DOT11_SSID            ConnectedSsid;
    DOT11_MAC_ADDRESS     ConnectedBssid;
    DOT11_BSS_TYPE        ConnectedBssType;
    DOT11_AUTH_ALGORITHM  ConnectedAuth;
    DOT11_CIPHER_ALGORITHM ConnectedCipher;
    WCHAR                 ConnectedProfile[WLAN_MAX_NAME_LENGTH];
    /* Set by WlanDisconnect, cleared by WlanConnect: keeps the ACM off. */
    BOOL                  UserDisconnected;
    /* GetTickCount() of the last connect request, for the ACM's back-off;
     * meaningful once ConnectRequested is set. */
    BOOL                  ConnectRequested;
    DWORD                 LastConnectTick;
    /* A profile connect that has not come up yet: AttemptProfile names it
     * until the connection completes or the ACM finds the link down. */
    BOOL                  AttemptPending;
    WCHAR                 AttemptProfile[WLAN_MAX_NAME_LENGTH];
    LONG                  Rssi;
    ULONG                 LinkQuality;
} WLANSVC_INTERFACE, *PWLANSVC_INTERFACE;

/* A queued notification waiting to be drained by _RpcAsyncGetNotification. */
typedef struct _WLANSVC_NOTIFICATION
{
    LIST_ENTRY ListEntry;
    DWORD      NotificationSource;
    DWORD      NotificationCode;
    GUID       InterfaceGuid;
    DWORD      dwDataSize;
    /* Inline payload (e.g. WLAN_CONNECTION_NOTIFICATION_DATA); may be 0. */
    BYTE       Data[1];
} WLANSVC_NOTIFICATION, *PWLANSVC_NOTIFICATION;

/* Per-open-handle client context. */
typedef struct _WLANSVCHANDLE
{
    LIST_ENTRY WlanSvcHandleListEntry;
    DWORD      dwClientVersion;
    /* Notification subscription (WlanRegisterNotification). */
    DWORD      dwNotifSource;
    /* Pending notifications + a signal the async getter parks on. */
    LIST_ENTRY NotificationQueue;
    HANDLE     hNotifyEvent;
    /*
     * _RpcAsyncGetNotification parks inside this handle for an unbounded time,
     * so the handle is reference counted: one reference for the open handle
     * itself, plus one for every getter currently parked on it.  Closing is
     * set the moment the handle leaves WlanSvcHandleListHead, which is what
     * tells a waking getter to give up.  Both fields are guarded by
     * WlanSvcLock.
     */
    LONG       RefCount;
    BOOL       Closing;
} WLANSVCHANDLE, *PWLANSVCHANDLE;

/* Globals; WlanSvcLock guards all of the above. */
extern LIST_ENTRY            WlanSvcInterfaceListHead;
extern CRITICAL_SECTION      WlanSvcLock;
extern LIST_ENTRY            WlanSvcHandleListHead;

/* rpcserver.c */
DWORD WlanSvcStartRpcServer(VOID);
VOID WlanSvcStopRpcServer(VOID);

/* acm.c */
VOID WlanSvcAcmStart(VOID);
VOID WlanSvcAcmStop(VOID);
VOID WlanSvcAcmKick(VOID);
VOID WlanSvcAcmConnectionUp(PWLANSVC_INTERFACE Iface);
VOID WlanSvcAcmForgetAttempt(PWLANSVC_INTERFACE Iface, LPCWSTR ProfileName);

/* core.c */
VOID WlanSvcInitialize(VOID);
VOID WlanSvcCleanup(VOID);
PWLANSVC_INTERFACE WlanSvcFindInterface(const GUID *pInterfaceGuid);
PWLANSVC_INTERFACE WlanSvcFindInterfaceByIndex(ULONG NwifiIndex);
VOID WlanSvcRefreshInterfaces(VOID);
PWLANSVCHANDLE WlanSvcGetHandleEntry(WLANSVC_RPC_HANDLE ClientHandle);

/* scan.c */
DWORD WlanSvcDoScan(PWLANSVC_INTERFACE Iface, PDOT11_SSID pSsid);
DWORD WlanSvcRefreshBssCache(PWLANSVC_INTERFACE Iface);
VOID  WlanSvcFlushBssList(PWLANSVC_INTERFACE Iface);
DWORD WlanSvcBuildAvailableNetworkList(PWLANSVC_INTERFACE Iface,
                                       DWORD dwFlags,
                                       PWLAN_AVAILABLE_NETWORK_LIST *ppList);
DWORD WlanSvcBuildBssList(PWLANSVC_INTERFACE Iface,
                          PDOT11_SSID pSsid,
                          DOT11_BSS_TYPE BssType,
                          BOOL bSecurityEnabled,
                          PWLAN_BSS_LIST *ppList,
                          PDWORD pdwSize);

/* connect.c */
DWORD WlanSvcConnect(PWLANSVC_INTERFACE Iface,
                     const PWLAN_CONNECTION_PARAMETERS pParams);
DWORD WlanSvcDisconnect(PWLANSVC_INTERFACE Iface);
VOID  WlanSvcUpdateLinkState(PWLANSVC_INTERFACE Iface);
DWORD WlanSvcQueryInterface(PWLANSVC_INTERFACE Iface,
                            WLAN_INTF_OPCODE OpCode,
                            PDWORD pdwDataSize,
                            LPBYTE *ppData,
                            PDWORD pValueType);

/* profile.c */
DWORD WlanSvcParseProfileXml(LPCWSTR Xml, PWLANSVC_PROFILE *ppProfile);
PWLANSVC_PROFILE WlanSvcFindProfile(PWLANSVC_INTERFACE Iface, LPCWSTR Name);
DWORD WlanSvcSetProfile(PWLANSVC_INTERFACE Iface, DWORD dwFlags, LPCWSTR Xml,
                        BOOL bOverwrite, PDWORD pdwReasonCode);
DWORD WlanSvcGetProfile(PWLANSVC_INTERFACE Iface, LPCWSTR Name,
                        BOOL bPlaintextKey, LPWSTR *ppXml, PDWORD pdwFlags);
DWORD WlanSvcDeleteProfile(PWLANSVC_INTERFACE Iface, LPCWSTR Name);
DWORD WlanSvcSetProfilePosition(PWLANSVC_INTERFACE Iface, LPCWSTR Name,
                                DWORD Position);
DWORD WlanSvcSetProfileList(PWLANSVC_INTERFACE Iface, DWORD Count,
                            LPCWSTR *Names);
DWORD WlanSvcRenameProfile(PWLANSVC_INTERFACE Iface, LPCWSTR OldName,
                           LPCWSTR NewName);
VOID  WlanSvcFreeProfile(PWLANSVC_PROFILE Profile);

/* store.c */
VOID  WlanSvcStoreLoadProfiles(PWLANSVC_INTERFACE Iface);
VOID  WlanSvcStoreSaveProfile(PWLANSVC_INTERFACE Iface, PWLANSVC_PROFILE Profile);
VOID  WlanSvcStoreDeleteProfile(PWLANSVC_INTERFACE Iface, PWLANSVC_PROFILE Profile);
VOID  WlanSvcStoreSaveOrder(PWLANSVC_INTERFACE Iface);
VOID  WlanSvcStoreReleaseProfiles(PWLANSVC_INTERFACE Iface);
VOID  WlanSvcStoreCleanup(VOID);

/* notify.c */
VOID WlanSvcIndicateAcm(PWLANSVC_INTERFACE Iface, DWORD NotificationCode);
VOID WlanSvcIndicateAcmReason(PWLANSVC_INTERFACE Iface, DWORD NotificationCode,
                              WLAN_REASON_CODE Reason);
VOID WlanSvcIndicateConnection(PWLANSVC_INTERFACE Iface, DWORD NotificationCode,
                               WLAN_CONNECTION_MODE Mode, LPCWSTR ProfileName,
                               WLAN_REASON_CODE Reason);
DWORD WlanSvcDequeueNotification(PWLANSVCHANDLE Handle,
                                 PWLAN_NOTIFICATION_DATA *ppData);
VOID WlanSvcDrainHandleQueue(PWLANSVCHANDLE Handle);

/* nwifi_ioctl.c */
DWORD NwifiEnumInterfaces(PNWIFI_INTERFACE_LIST *ppList);
DWORD NwifiScan(ULONG InterfaceIndex, PDOT11_SSID pSsid, DOT11_BSS_TYPE BssType);
DWORD NwifiGetBssList(ULONG InterfaceIndex, ULONG64 UpperLuid,
                      const DOT11_MAC_ADDRESS *pMac, PNWIFI_BSS_LIST *ppList);
DWORD NwifiConnect(PNWIFI_CONNECT_REQUEST pReq);
DWORD NwifiSetKey(PNWIFI_SET_KEY pKey);
DWORD NwifiDisconnect(ULONG InterfaceIndex, ULONG64 UpperLuid,
                      const DOT11_MAC_ADDRESS *pMac);
DWORD NwifiQueryState(ULONG InterfaceIndex, ULONG64 UpperLuid,
                      const DOT11_MAC_ADDRESS *pMac, PNWIFI_LINK_STATE pState);
VOID  NwifiStartNotifyWorker(VOID);
VOID  NwifiStopNotifyWorker(VOID);
VOID  NwifiCloseControl(VOID);

#endif /* _WLANSVC_INTERNAL_H_ */
