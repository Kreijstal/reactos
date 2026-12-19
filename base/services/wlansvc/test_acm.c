/*
 * PROJECT:     ReactOS WLAN Service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host test of when auto-configuration connects (acm.c, profile.c)
 *
 * Not built by CMake.  The real acm.c and profile.c run against stubs of
 * the driver and the rest of the service; build with MinGW and run with
 * Wine from the source tree root:
 *     x86_64-w64-mingw32-gcc -Wall -Isdk/include -Isdk/include/reactos \
 *         -o test_acm.exe base/services/wlansvc/test_acm.c && wine test_acm.exe
 *
 * Like the Windows ACM, a disconnected interface connects to an
 * auto-connect profile in range as soon as there is one: when the service
 * starts (WinPE, a LiveCD: the interface is there before anyone logs on)
 * and when `netsh wlan add profile` adds one.  The service used to look
 * only once a minute, so either took up to 60 seconds.
 */

/* The service's precompiled header needs the MIDL stub header; this test
 * includes the SDK headers itself. */
#define _WLANSVC_PCH_
#include <stdio.h>
#include <windows.h>
#include <winioctl.h>
#include <wlanapi.h>

typedef PVOID WLANSVC_RPC_HANDLE;
#include "wlansvc.h"

/* What the ReactOS headers have and MinGW's lack. */
#ifndef __analysis_noreturn
#define __analysis_noreturn
#endif
#ifndef DOT11_AUTH_ALGO_WPA3_SAE
#define DOT11_AUTH_ALGO_WPA3_SAE 9
#endif

static VOID InitializeListHead(PLIST_ENTRY Head)
{
    Head->Flink = Head->Blink = Head;
}

static BOOL IsListEmpty(const LIST_ENTRY *Head)
{
    return Head->Flink == Head;
}

static VOID InsertTailList(PLIST_ENTRY Head, PLIST_ENTRY Entry)
{
    Entry->Flink = Head;
    Entry->Blink = Head->Blink;
    Head->Blink->Flink = Entry;
    Head->Blink = Entry;
}

static BOOL RemoveEntryList(PLIST_ENTRY Entry)
{
    Entry->Blink->Flink = Entry->Flink;
    Entry->Flink->Blink = Entry->Blink;
    return Entry->Flink == Entry->Blink;
}

static PLIST_ENTRY RemoveHeadList(PLIST_ENTRY Head)
{
    PLIST_ENTRY Entry = Head->Flink;
    RemoveEntryList(Entry);
    return Entry;
}

/* The tick count is the time since boot: a test can boot the machine. */
static DWORD g_TickBase;
static DWORD TestGetTickCount(VOID)
{
    return (GetTickCount)() - g_TickBase;
}
#define GetTickCount TestGetTickCount

#include "acm.c"
#include "profile.c"

/* How long a test waits for the ACM: well under its 60 s retry tick. */
#define ACM_PROMPT_MS 5000

LIST_ENTRY       WlanSvcInterfaceListHead;
CRITICAL_SECTION WlanSvcLock;

static WLANSVC_INTERFACE g_Iface;
static WLANSVC_BSS_ENTRY g_Bss;
static volatile LONG     g_Connects;
static WCHAR             g_ConnectedTo[WLAN_MAX_NAME_LENGTH];
static int               g_Fail;

/* Stubs: the rest of the service and nwifi. */

ULONG __cdecl DbgPrint(PCCH Format, ...)
{
    return 0;
}

void * __RPC_USER midl_user_allocate(SIZE_T Size)
{
    return HeapAlloc(GetProcessHeap(), 0, Size);
}

PWLANSVC_INTERFACE
WlanSvcFindInterfaceByIndex(ULONG NwifiIndex)
{
    return (NwifiIndex == g_Iface.NwifiIndex) ? &g_Iface : NULL;
}

DWORD
WlanSvcDoScan(PWLANSVC_INTERFACE Iface, PDOT11_SSID pSsid)
{
    /* The network is in range: g_Bss stays in the cache. */
    return ERROR_SUCCESS;
}

DWORD
WlanSvcConnect(PWLANSVC_INTERFACE Iface, const PWLAN_CONNECTION_PARAMETERS pParams)
{
    wcsncpy(g_ConnectedTo, pParams->strProfile, WLAN_MAX_NAME_LENGTH - 1);
    Iface->State = wlan_interface_state_associating;
    Iface->ConnectRequested = TRUE;
    Iface->LastConnectTick = GetTickCount();
    InterlockedIncrement(&g_Connects);
    return ERROR_SUCCESS;
}

DWORD
NwifiQueryState(ULONG InterfaceIndex, ULONG64 UpperLuid,
                const DOT11_MAC_ADDRESS *pMac, PNWIFI_LINK_STATE pState)
{
    ZeroMemory(pState, sizeof(*pState));
    pState->Status = NwifiLinkDisconnected;
    return ERROR_SUCCESS;
}

VOID WlanSvcStoreSaveProfile(PWLANSVC_INTERFACE Iface, PWLANSVC_PROFILE Profile) {}
VOID WlanSvcStoreDeleteProfile(PWLANSVC_INTERFACE Iface, PWLANSVC_PROFILE Profile) {}
VOID WlanSvcStoreSaveOrder(PWLANSVC_INTERFACE Iface) {}
VOID WlanSvcIndicateAcm(PWLANSVC_INTERFACE Iface, DWORD NotificationCode) {}

/* The test. */

static const WCHAR ProfileFmt[] =
    L"<?xml version=\"1.0\"?>"
    L"<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">"
    L"<name>TestNet</name>"
    L"<SSIDConfig><SSID><name>TestNet</name></SSID></SSIDConfig>"
    L"<connectionType>ESS</connectionType>"
    L"<connectionMode>%s</connectionMode>"
    L"<MSM><security><authEncryption><authentication>WPA2PSK</authentication>"
    L"<encryption>AES</encryption><useOneX>false</useOneX></authEncryption>"
    L"<sharedKey><keyType>passPhrase</keyType><protected>false</protected>"
    L"<keyMaterial>not-a-real-key</keyMaterial></sharedKey></security></MSM>"
    L"</WLANProfile>";

/* A disconnected interface in range of TestNet, without profiles. */
static VOID
ResetInterface(VOID)
{
    ZeroMemory(&g_Iface, sizeof(g_Iface));
    ZeroMemory(&g_Bss, sizeof(g_Bss));
    InitializeListHead(&g_Iface.BssListHead);
    InitializeListHead(&g_Iface.ProfileListHead);
    g_Iface.NwifiIndex = 1;
    g_Iface.AutoConfigEnabled = TRUE;
    g_Iface.RadioOn = TRUE;
    g_Iface.State = wlan_interface_state_disconnected;
    g_Iface.LastConnectTick = GetTickCount() - 2 * WLANSVC_ACM_CONNECT_GRACE_MS;

    g_Bss.Ssid.uSSIDLength = 7;
    memcpy(g_Bss.Ssid.ucSSID, "TestNet", 7);
    g_Bss.BssType = dot11_BSS_type_infrastructure;
    InsertTailList(&g_Iface.BssListHead, &g_Bss.ListEntry);
    g_Iface.BssCount = 1;

    InitializeListHead(&WlanSvcInterfaceListHead);
    InsertTailList(&WlanSvcInterfaceListHead, &g_Iface.ListEntry);

    g_Connects = 0;
    g_ConnectedTo[0] = UNICODE_NULL;
}

static DWORD
AddProfile(PCWSTR Mode)
{
    WCHAR Xml[2048];
    DWORD Reason, Ret;

    _snwprintf(Xml, ARRAYSIZE(Xml), ProfileFmt, Mode);
    EnterCriticalSection(&WlanSvcLock);
    Ret = WlanSvcSetProfile(&g_Iface, 0, Xml, TRUE, &Reason);
    LeaveCriticalSection(&WlanSvcLock);
    return Ret;
}

static VOID
DropProfiles(VOID)
{
    while (!IsListEmpty(&g_Iface.ProfileListHead))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&g_Iface.ProfileListHead);
        WlanSvcFreeProfile(CONTAINING_RECORD(Entry, WLANSVC_PROFILE, ListEntry));
    }
    g_Iface.ProfileCount = 0;
}

/* Milliseconds until the ACM connected, or MAXDWORD after Limit. */
static DWORD
WaitConnect(DWORD Limit)
{
    DWORD Start = GetTickCount();

    while (GetTickCount() - Start < Limit)
    {
        if (g_Connects != 0)
            return GetTickCount() - Start;
        Sleep(20);
    }
    return MAXDWORD;
}

static VOID
Check(const char *What, BOOL Ok)
{
    printf("%s %s\n", Ok ? "ok  " : "FAIL", What);
    if (!Ok)
        g_Fail++;
}

static VOID
TestServiceStart(VOID)
{
    DWORD Ms;

    /* The profile is there when the service starts (it was in the store). */
    ResetInterface();
    Check("auto profile added", AddProfile(L"auto") == ERROR_SUCCESS);
    WlanSvcAcmStart();
    Ms = WaitConnect(ACM_PROMPT_MS);
    printf("     service start: connect after %ld ms\n", (LONG)Ms);
    Check("service start connects at once", Ms != MAXDWORD);
    Check("...to the auto profile", wcscmp(g_ConnectedTo, L"TestNet") == 0);
    WlanSvcAcmStop();
    DropProfiles();
}

static VOID
TestEarlyInBoot(VOID)
{
    DWORD Ms;

    /* The service starts 5 s after boot, the interface never connected:
     * there is no connect request of ours to give time to. */
    g_TickBase = (GetTickCount)() - 5000;
    ResetInterface();
    g_Iface.LastConnectTick = 0;
    Check("auto profile added", AddProfile(L"auto") == ERROR_SUCCESS);
    WlanSvcAcmStart();
    Ms = WaitConnect(ACM_PROMPT_MS);
    printf("     early in boot: connect after %ld ms\n", (LONG)Ms);
    Check("early in boot connects at once", Ms != MAXDWORD);
    WlanSvcAcmStop();
    DropProfiles();
    g_TickBase = 0;
}

static VOID
TestConnectGrace(VOID)
{
    /* A connect request of ours owns the interface for a while: the
     * disconnect it raises tearing down the old link must not count. */
    ResetInterface();
    g_Iface.ConnectRequested = TRUE;
    g_Iface.LastConnectTick = GetTickCount();
    Check("auto profile added", AddProfile(L"auto") == ERROR_SUCCESS);
    WlanSvcAcmStart();
    Check("a pending connect request is given its time",
          WaitConnect(2000) == MAXDWORD);
    WlanSvcAcmStop();
    DropProfiles();
}

static VOID
TestProfileAdded(VOID)
{
    DWORD Ms;

    /* The service runs, the interface is down, nothing to connect to... */
    ResetInterface();
    WlanSvcAcmStart();
    Sleep(1000);
    Check("no profile: no connect", g_Connects == 0);

    /* ...until `netsh wlan add profile` adds one. */
    Check("auto profile added", AddProfile(L"auto") == ERROR_SUCCESS);
    Ms = WaitConnect(ACM_PROMPT_MS);
    printf("     profile added: connect after %ld ms\n", (LONG)Ms);
    Check("adding an auto profile connects at once", Ms != MAXDWORD);
    Check("...to that profile", wcscmp(g_ConnectedTo, L"TestNet") == 0);
    WlanSvcAcmStop();
    DropProfiles();
}

static VOID
TestManualProfileAdded(VOID)
{
    ResetInterface();
    WlanSvcAcmStart();
    Sleep(500);
    Check("manual profile added", AddProfile(L"manual") == ERROR_SUCCESS);
    Check("a manual profile is not auto-connected",
          WaitConnect(2000) == MAXDWORD);
    WlanSvcAcmStop();
    DropProfiles();
}

static VOID
TestUserDisconnected(VOID)
{
    /* WlanDisconnect keeps the ACM away until the next WlanConnect. */
    ResetInterface();
    g_Iface.UserDisconnected = TRUE;
    WlanSvcAcmStart();
    Sleep(500);
    Check("auto profile added", AddProfile(L"auto") == ERROR_SUCCESS);
    Check("a user disconnect is respected", WaitConnect(2000) == MAXDWORD);
    WlanSvcAcmStop();
    DropProfiles();
}

int main(void)
{
    InitializeCriticalSection(&WlanSvcLock);

    TestServiceStart();
    TestEarlyInBoot();
    TestConnectGrace();
    TestProfileAdded();
    TestManualProfileAdded();
    TestUserDisconnected();

    printf("%d failure(s)\n", g_Fail);
    return g_Fail != 0;
}
