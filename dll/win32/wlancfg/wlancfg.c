/*
 * PROJECT:     ReactOS WLAN NetSh Helper
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The "netsh wlan" context: profiles, connect, show interfaces
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * The subset of the Windows "netsh wlan" commands that a WinPE-style setup
 * script uses to bring up Wi-Fi without a user:
 *
 *     netsh wlan add profile filename=<xml> [interface=<name>] [user=all]
 *     netsh wlan connect name=<profile> [ssid=<ssid>] [interface=<name>]
 *     netsh wlan disconnect [interface=<name>]
 *     netsh wlan delete profile name=<profile> [interface=<name>]
 *     netsh wlan show interfaces
 *     netsh wlan show profiles [name=<profile>] [interface=<name>]
 *
 * All of it goes through wlanapi, as the Windows helper does.  A profile
 * whose connectionMode is auto is then connected by the service on its own.
 * The key material of a profile is never shown.
 */

#define WIN32_NO_STATUS
#include <stdarg.h>
#include <windef.h>
#include <winbase.h>
#include <winnls.h>
#include <wlanapi.h>
#include <iphlpapi.h>
#include <iphlpapi_undoc.h>
#include <netsh.h>
#include <strsafe.h>

#define NDEBUG
#include <debug.h>

#include "resource.h"

/* The helper GUID of the Windows wlancfg.dll. */
static const GUID GUID_WLANCFG =
    { 0xd424e730, 0x1db7, 0x4287, { 0x8c, 0x9b, 0x07, 0x74, 0xf5, 0xad, 0x05, 0x76 } };


/* The largest profile file read (Windows profiles are a few KB). */
#define MAX_PROFILE_FILE (256 * 1024)

static HINSTANCE hDllInstance;

/* Helpers ******************************************************************/

/* xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx, without braces, as netsh shows it. */
static VOID
GuidText(const GUID *pGuid, PWSTR pszText, DWORD cchText)
{
    StringCchPrintfW(pszText, cchText,
                     L"%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                     pGuid->Data1, pGuid->Data2, pGuid->Data3,
                     pGuid->Data4[0], pGuid->Data4[1], pGuid->Data4[2],
                     pGuid->Data4[3], pGuid->Data4[4], pGuid->Data4[5],
                     pGuid->Data4[6], pGuid->Data4[7]);
}

static VOID
GetErrorText(DWORD dwError, PWSTR pszText, DWORD cchText)
{
    DWORD cch;

    cch = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                         NULL, dwError, 0, pszText, cchText, NULL);
    if (cch == 0)
    {
        StringCchPrintfW(pszText, cchText, L"Error %lu.", dwError);
        return;
    }
    while (cch > 0 && (pszText[cch - 1] == L'\n' || pszText[cch - 1] == L'\r'))
        pszText[--cch] = UNICODE_NULL;
}

/* Opens the service, or says why it cannot. */
static DWORD
OpenClient(PHANDLE phClient)
{
    DWORD dwVersion, dwError;

    dwError = WlanOpenHandle(2, NULL, &dwVersion, phClient);
    if (dwError != ERROR_SUCCESS)
    {
        DPRINT("WlanOpenHandle failed (Error %lu)\n", dwError);
        PrintMessageFromModule(hDllInstance, IDS_NO_SERVICE);
    }
    return dwError;
}

/* The name of an interface: its connection name, else its description. */
static VOID
GetInterfaceName(const WLAN_INTERFACE_INFO *pInfo, PWSTR pszName, DWORD cchName)
{
    ULONG cbName = cchName * sizeof(WCHAR);

    if (NhGetInterfaceNameFromDeviceGuid(&pInfo->InterfaceGuid, pszName,
                                         &cbName, 0, 0) == ERROR_SUCCESS &&
        pszName[0] != UNICODE_NULL)
    {
        return;
    }
    StringCchCopyW(pszName, cchName, pInfo->strInterfaceDescription);
}

static BOOL
MatchInterface(const WLAN_INTERFACE_INFO *pInfo, PCWSTR pszWanted)
{
    WCHAR szName[256], szGuid[40];

    GetInterfaceName(pInfo, szName, ARRAYSIZE(szName));
    if (_wcsicmp(szName, pszWanted) == 0 ||
        _wcsicmp(pInfo->strInterfaceDescription, pszWanted) == 0)
    {
        return TRUE;
    }
    GuidText(&pInfo->InterfaceGuid, szGuid, ARRAYSIZE(szGuid));
    if (pszWanted[0] == L'{')
        pszWanted++;
    return _wcsnicmp(szGuid, pszWanted, 36) == 0 &&
           (pszWanted[36] == UNICODE_NULL ||
            (pszWanted[36] == L'}' && pszWanted[37] == UNICODE_NULL));
}

/*
 * The interfaces a command applies to: the one named, or all of them
 * (bAll), or the only one there is.  Prints why there is none.
 */
static DWORD
GetInterfaces(HANDLE hClient, PCWSTR pszWanted, BOOL bAll,
              PWLAN_INTERFACE_INFO_LIST *ppList)
{
    PWLAN_INTERFACE_INFO_LIST pList = NULL;
    DWORD dwError, i, n;

    *ppList = NULL;
    dwError = WlanEnumInterfaces(hClient, NULL, &pList);
    if (dwError != ERROR_SUCCESS)
    {
        PrintMessageFromModule(hDllInstance, IDS_NO_SERVICE);
        return dwError;
    }

    if (pList->dwNumberOfItems == 0)
    {
        PrintMessageFromModule(hDllInstance, IDS_NO_INTERFACE);
        WlanFreeMemory(pList);
        return ERROR_NOT_FOUND;
    }

    if (pszWanted != NULL)
    {
        /* Keep only the interface that was asked for. */
        for (i = 0, n = 0; i < pList->dwNumberOfItems; i++)
        {
            if (MatchInterface(&pList->InterfaceInfo[i], pszWanted))
                pList->InterfaceInfo[n++] = pList->InterfaceInfo[i];
        }
        if (n == 0)
        {
            PrintMessageFromModule(hDllInstance, IDS_INTERFACE_NOT_FOUND);
            WlanFreeMemory(pList);
            return ERROR_NOT_FOUND;
        }
        pList->dwNumberOfItems = n;
    }
    else if (!bAll && pList->dwNumberOfItems > 1)
    {
        PrintMessageFromModule(hDllInstance, IDS_MULTIPLE_INTERFACES);
        WlanFreeMemory(pList);
        return ERROR_INVALID_PARAMETER;
    }

    *ppList = pList;
    return ERROR_SUCCESS;
}

/* Parses the arguments of a command into pszValues[tag]. */
static DWORD
ParseArguments(LPWSTR *argv, DWORD dwCurrentIndex, DWORD dwArgCount,
               TAG_TYPE *pTags, DWORD dwTagCount, DWORD dwMinArgs,
               PWSTR *pszValues)
{
    DWORD dwTagType[8];
    DWORD dwError, i;

    for (i = 0; i < dwTagCount; i++)
        pszValues[i] = NULL;

    if (dwArgCount - dwCurrentIndex > ARRAYSIZE(dwTagType))
        return ERROR_SHOW_USAGE;

    dwError = PreprocessCommand(hDllInstance, argv, dwCurrentIndex, dwArgCount,
                                pTags, dwTagCount, dwMinArgs, dwTagCount,
                                dwTagType);
    if (dwError != ERROR_SUCCESS)
        return ERROR_SHOW_USAGE;

    for (i = 0; i < dwArgCount - dwCurrentIndex; i++)
    {
        if (dwTagType[i] >= dwTagCount || pszValues[dwTagType[i]] != NULL)
            return ERROR_SHOW_USAGE;
        pszValues[dwTagType[i]] = argv[dwCurrentIndex + i];
    }
    return ERROR_SUCCESS;
}

/*
 * The text of a profile file: UTF-16 with a byte order mark, or UTF-8.
 * The caller wipes and frees it: it holds the key.
 */
static DWORD
ReadProfileFile(PCWSTR pszFileName, PWSTR *ppszXml, PSIZE_T pcbXml)
{
    HANDLE hFile;
    LARGE_INTEGER Size;
    PBYTE pData = NULL;
    PWSTR pszXml = NULL;
    DWORD cbRead, dwError = ERROR_SUCCESS;
    SIZE_T cbXml = 0;
    INT cch;

    *ppszXml = NULL;
    hFile = CreateFileW(pszFileName, GENERIC_READ, FILE_SHARE_READ, NULL,
                        OPEN_EXISTING, 0, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return GetLastError();

    if (!GetFileSizeEx(hFile, &Size))
    {
        dwError = GetLastError();
        goto done;
    }
    if (Size.QuadPart == 0 || Size.QuadPart > MAX_PROFILE_FILE)
    {
        dwError = ERROR_BAD_PROFILE;
        goto done;
    }

    pData = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size.LowPart + sizeof(WCHAR));
    if (pData == NULL)
    {
        dwError = ERROR_NOT_ENOUGH_MEMORY;
        goto done;
    }
    if (!ReadFile(hFile, pData, Size.LowPart, &cbRead, NULL) || cbRead != Size.LowPart)
    {
        dwError = ERROR_READ_FAULT;
        goto done;
    }

    if (cbRead >= 2 && pData[0] == 0xFF && pData[1] == 0xFE)
    {
        /* UTF-16LE: already terminated by the zeroed tail. */
        cbXml = cbRead - 2 + sizeof(WCHAR);
        pszXml = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cbXml);
        if (pszXml == NULL)
        {
            dwError = ERROR_NOT_ENOUGH_MEMORY;
            goto done;
        }
        CopyMemory(pszXml, pData + 2, cbRead - 2);
    }
    else
    {
        PCSTR pszText = (PCSTR)pData;
        INT cbText = (INT)cbRead;

        if (cbText >= 3 && pData[0] == 0xEF && pData[1] == 0xBB && pData[2] == 0xBF)
        {
            pszText += 3;
            cbText -= 3;
        }
        cch = MultiByteToWideChar(CP_UTF8, 0, pszText, cbText, NULL, 0);
        if (cch <= 0)
        {
            dwError = ERROR_BAD_PROFILE;
            goto done;
        }
        cbXml = (cch + 1) * sizeof(WCHAR);
        pszXml = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cbXml);
        if (pszXml == NULL)
        {
            dwError = ERROR_NOT_ENOUGH_MEMORY;
            goto done;
        }
        MultiByteToWideChar(CP_UTF8, 0, pszText, cbText, pszXml, cch);
    }

done:
    if (pData != NULL)
    {
        SecureZeroMemory(pData, Size.LowPart);
        HeapFree(GetProcessHeap(), 0, pData);
    }
    CloseHandle(hFile);
    if (dwError == ERROR_SUCCESS)
    {
        *ppszXml = pszXml;
        *pcbXml = cbXml;
    }
    return dwError;
}

/* The text of the first <Tag> element from pszFrom on, as it stands. */
static BOOL
GetXmlText(PCWSTR pszXml, PCWSTR pszFrom, PCWSTR pszTag, PWSTR pszText, DWORD cchText)
{
    WCHAR szOpen[64], szClose[64];
    PCWSTR pszStart, pszEnd;

    StringCchPrintfW(szOpen, ARRAYSIZE(szOpen), L"<%s>", pszTag);
    StringCchPrintfW(szClose, ARRAYSIZE(szClose), L"</%s>", pszTag);
    pszStart = wcsstr(pszFrom ? pszFrom : pszXml, szOpen);
    if (pszStart == NULL)
        return FALSE;
    pszStart += wcslen(szOpen);
    pszEnd = wcsstr(pszStart, szClose);
    if (pszEnd == NULL || (DWORD)(pszEnd - pszStart) >= cchText)
        return FALSE;
    CopyMemory(pszText, pszStart, (pszEnd - pszStart) * sizeof(WCHAR));
    pszText[pszEnd - pszStart] = UNICODE_NULL;
    return TRUE;
}

/* The profile <name>: the first <name> that is not inside <SSIDConfig>. */
static BOOL
GetProfileName(PCWSTR pszXml, PWSTR pszName, DWORD cchName)
{
    PCWSTR pszSsid = wcsstr(pszXml, L"<SSIDConfig");
    PCWSTR pszName1 = wcsstr(pszXml, L"<name>");

    if (pszName1 == NULL || (pszSsid != NULL && pszSsid < pszName1))
        return FALSE;
    return GetXmlText(pszXml, NULL, L"name", pszName, cchName);
}

static PCWSTR
StateText(WLAN_INTERFACE_STATE State)
{
    switch (State)
    {
        case wlan_interface_state_not_ready: return L"not ready";
        case wlan_interface_state_connected: return L"connected";
        case wlan_interface_state_ad_hoc_network_formed: return L"ad hoc network formed";
        case wlan_interface_state_disconnecting: return L"disconnecting";
        case wlan_interface_state_disconnected: return L"disconnected";
        case wlan_interface_state_associating: return L"associating";
        case wlan_interface_state_discovering: return L"discovering";
        case wlan_interface_state_authenticating: return L"authenticating";
        default: return L"unknown";
    }
}

static PCWSTR
AuthText(DOT11_AUTH_ALGORITHM Auth)
{
    switch ((ULONG)Auth)
    {
        case DOT11_AUTH_ALGO_80211_OPEN: return L"Open";
        case DOT11_AUTH_ALGO_80211_SHARED_KEY: return L"Shared";
        case DOT11_AUTH_ALGO_WPA: return L"WPA-Enterprise";
        case DOT11_AUTH_ALGO_WPA_PSK: return L"WPA-Personal";
        case DOT11_AUTH_ALGO_RSNA: return L"WPA2-Enterprise";
        case DOT11_AUTH_ALGO_RSNA_PSK: return L"WPA2-Personal";
        case DOT11_AUTH_ALGO_WPA3_SAE: return L"WPA3-Personal";
        default: return L"Unknown";
    }
}

static PCWSTR
CipherText(DOT11_CIPHER_ALGORITHM Cipher)
{
    switch ((ULONG)Cipher)
    {
        case DOT11_CIPHER_ALGO_NONE: return L"None";
        case DOT11_CIPHER_ALGO_WEP40:
        case DOT11_CIPHER_ALGO_WEP104:
        case DOT11_CIPHER_ALGO_WEP: return L"WEP";
        case DOT11_CIPHER_ALGO_TKIP: return L"TKIP";
        case DOT11_CIPHER_ALGO_CCMP: return L"CCMP";
        default: return L"Unknown";
    }
}

static PCWSTR
PhyText(DOT11_PHY_TYPE Phy)
{
    switch (Phy)
    {
        case dot11_phy_type_ofdm: return L"802.11a";
        case dot11_phy_type_hrdsss: return L"802.11b";
        case dot11_phy_type_erp: return L"802.11g";
        case dot11_phy_type_ht: return L"802.11n";
        default: return L"Unknown";
    }
}

static PCWSTR
ModeText(WLAN_CONNECTION_MODE Mode)
{
    switch (Mode)
    {
        case wlan_connection_mode_profile: return L"Profile";
        case wlan_connection_mode_temporary_profile: return L"Temporary Profile";
        case wlan_connection_mode_discovery_secure: return L"Discovery (secure)";
        case wlan_connection_mode_discovery_unsecure: return L"Discovery (unsecure)";
        case wlan_connection_mode_auto: return L"Auto Connect";
        default: return L"Unknown";
    }
}

static VOID
SsidText(const DOT11_SSID *pSsid, PWSTR pszText, DWORD cchText)
{
    INT cch;

    cch = MultiByteToWideChar(CP_UTF8, 0, (PCSTR)pSsid->ucSSID,
                              min(pSsid->uSSIDLength, DOT11_SSID_MAX_LENGTH),
                              pszText, cchText - 1);
    pszText[(cch > 0) ? cch : 0] = UNICODE_NULL;
}

/* Commands *****************************************************************/

static
DWORD
WINAPI
WlanAddProfile(
    LPCWSTR pwszMachine,
    LPWSTR *argv,
    DWORD dwCurrentIndex,
    DWORD dwArgCount,
    DWORD dwFlags,
    LPCVOID pvData,
    BOOL *pbDone)
{
    TAG_TYPE Tags[] = {{L"filename", NS_REQ_PRESENT, FALSE},
                       {L"interface", NS_REQ_ZERO, FALSE},
                       {L"user", NS_REQ_ZERO, FALSE}};
    PWSTR pszValues[ARRAYSIZE(Tags)];
    PWLAN_INTERFACE_INFO_LIST pList = NULL;
    HANDLE hClient = NULL;
    PWSTR pszXml = NULL;
    SIZE_T cbXml = 0;
    WCHAR szProfile[WLAN_MAX_NAME_LENGTH], szIfName[256], szError[256];
    PWLAN_PROFILE_INFO_LIST pProfiles;
    DWORD dwError, dwReason, i, j, dwFailed = 0;
    BOOL bExists;

    dwError = ParseArguments(argv, dwCurrentIndex, dwArgCount, Tags,
                             ARRAYSIZE(Tags), 1, pszValues);
    if (dwError != ERROR_SUCCESS)
        return dwError;

    /* Every profile is an all-user profile here. */
    if (pszValues[2] != NULL &&
        _wcsicmp(pszValues[2], L"all") != 0 && _wcsicmp(pszValues[2], L"current") != 0)
    {
        return ERROR_SHOW_USAGE;
    }

    dwError = ReadProfileFile(pszValues[0], &pszXml, &cbXml);
    if (dwError != ERROR_SUCCESS)
    {
        GetErrorText(dwError, szError, ARRAYSIZE(szError));
        PrintMessageFromModule(hDllInstance, IDS_FILE_ERROR, pszValues[0], szError);
        return ERROR_SUPPRESS_OUTPUT;
    }
    if (!GetProfileName(pszXml, szProfile, ARRAYSIZE(szProfile)))
        szProfile[0] = UNICODE_NULL;

    dwError = OpenClient(&hClient);
    if (dwError != ERROR_SUCCESS)
        goto done;

    dwError = GetInterfaces(hClient, pszValues[1], TRUE, &pList);
    if (dwError != ERROR_SUCCESS)
        goto done;

    for (i = 0; i < pList->dwNumberOfItems; i++)
    {
        const GUID *pGuid = &pList->InterfaceInfo[i].InterfaceGuid;

        GetInterfaceName(&pList->InterfaceInfo[i], szIfName, ARRAYSIZE(szIfName));

        bExists = FALSE;
        if (WlanGetProfileList(hClient, pGuid, NULL, &pProfiles) == ERROR_SUCCESS)
        {
            for (j = 0; j < pProfiles->dwNumberOfItems; j++)
            {
                if (wcscmp(pProfiles->ProfileInfo[j].strProfileName, szProfile) == 0)
                    bExists = TRUE;
            }
            WlanFreeMemory(pProfiles);
        }

        dwReason = 0;
        dwError = WlanSetProfile(hClient, pGuid, 0, pszXml, NULL, TRUE, NULL, &dwReason);
        if (dwError == ERROR_SUCCESS)
        {
            PrintMessageFromModule(hDllInstance,
                                   bExists ? IDS_PROFILE_UPDATED : IDS_PROFILE_ADDED,
                                   szProfile, szIfName);
        }
        else
        {
            if (dwError != ERROR_BAD_PROFILE || dwReason == 0 ||
                WlanReasonCodeToString(dwReason, ARRAYSIZE(szError), szError, NULL) != ERROR_SUCCESS)
            {
                GetErrorText(dwError, szError, ARRAYSIZE(szError));
            }
            PrintMessageFromModule(hDllInstance, IDS_PROFILE_ADD_FAILED,
                                   szProfile, szIfName, szError);
            dwFailed = dwError;
        }
    }
    dwError = dwFailed;

done:
    if (pList != NULL)
        WlanFreeMemory(pList);
    if (hClient != NULL)
        WlanCloseHandle(hClient, NULL);
    SecureZeroMemory(pszXml, cbXml);
    HeapFree(GetProcessHeap(), 0, pszXml);
    return (dwError == ERROR_SUCCESS) ? ERROR_SUCCESS : ERROR_SUPPRESS_OUTPUT;
}

static
DWORD
WINAPI
WlanDeleteProfileCmd(
    LPCWSTR pwszMachine,
    LPWSTR *argv,
    DWORD dwCurrentIndex,
    DWORD dwArgCount,
    DWORD dwFlags,
    LPCVOID pvData,
    BOOL *pbDone)
{
    TAG_TYPE Tags[] = {{L"name", NS_REQ_PRESENT, FALSE},
                       {L"interface", NS_REQ_ZERO, FALSE}};
    PWSTR pszValues[ARRAYSIZE(Tags)];
    PWLAN_INTERFACE_INFO_LIST pList = NULL;
    HANDLE hClient = NULL;
    WCHAR szIfName[256];
    DWORD dwError, i;
    BOOL bDeleted = FALSE;

    dwError = ParseArguments(argv, dwCurrentIndex, dwArgCount, Tags,
                             ARRAYSIZE(Tags), 1, pszValues);
    if (dwError != ERROR_SUCCESS)
        return dwError;

    dwError = OpenClient(&hClient);
    if (dwError != ERROR_SUCCESS)
        return ERROR_SUPPRESS_OUTPUT;

    dwError = GetInterfaces(hClient, pszValues[1], TRUE, &pList);
    if (dwError == ERROR_SUCCESS)
    {
        for (i = 0; i < pList->dwNumberOfItems; i++)
        {
            GetInterfaceName(&pList->InterfaceInfo[i], szIfName, ARRAYSIZE(szIfName));
            if (WlanDeleteProfile(hClient, &pList->InterfaceInfo[i].InterfaceGuid,
                                  pszValues[0], NULL) == ERROR_SUCCESS)
            {
                PrintMessageFromModule(hDllInstance, IDS_PROFILE_DELETED,
                                       pszValues[0], szIfName);
                bDeleted = TRUE;
            }
            else if (pszValues[1] != NULL)
            {
                PrintMessageFromModule(hDllInstance, IDS_PROFILE_NOT_FOUND_ON,
                                       pszValues[0], szIfName);
            }
        }
        if (!bDeleted && pszValues[1] == NULL)
            PrintMessageFromModule(hDllInstance, IDS_PROFILE_NOT_FOUND, pszValues[0]);
        dwError = bDeleted ? ERROR_SUCCESS : ERROR_NOT_FOUND;
        WlanFreeMemory(pList);
    }

    WlanCloseHandle(hClient, NULL);
    return (dwError == ERROR_SUCCESS) ? ERROR_SUCCESS : ERROR_SUPPRESS_OUTPUT;
}

static
DWORD
WINAPI
WlanConnectCmd(
    LPCWSTR pwszMachine,
    LPWSTR *argv,
    DWORD dwCurrentIndex,
    DWORD dwArgCount,
    DWORD dwFlags,
    LPCVOID pvData,
    BOOL *pbDone)
{
    TAG_TYPE Tags[] = {{L"name", NS_REQ_PRESENT, FALSE},
                       {L"ssid", NS_REQ_ZERO, FALSE},
                       {L"interface", NS_REQ_ZERO, FALSE}};
    PWSTR pszValues[ARRAYSIZE(Tags)];
    PWLAN_INTERFACE_INFO_LIST pList = NULL;
    WLAN_CONNECTION_PARAMETERS Params;
    DOT11_SSID Ssid;
    HANDLE hClient = NULL;
    WCHAR szIfName[256], szError[256];
    DWORD dwError;
    INT cb;

    dwError = ParseArguments(argv, dwCurrentIndex, dwArgCount, Tags,
                             ARRAYSIZE(Tags), 1, pszValues);
    if (dwError != ERROR_SUCCESS)
        return dwError;

    ZeroMemory(&Params, sizeof(Params));
    Params.wlanConnectionMode = wlan_connection_mode_profile;
    Params.strProfile = pszValues[0];
    Params.dot11BssType = dot11_BSS_type_infrastructure;
    if (pszValues[1] != NULL)
    {
        ZeroMemory(&Ssid, sizeof(Ssid));
        cb = WideCharToMultiByte(CP_UTF8, 0, pszValues[1], -1, (PSTR)Ssid.ucSSID,
                                 DOT11_SSID_MAX_LENGTH + 1, NULL, NULL);
        if (cb <= 1 || cb > DOT11_SSID_MAX_LENGTH + 1)
            return ERROR_SHOW_USAGE;
        Ssid.uSSIDLength = cb - 1;
        Params.pDot11Ssid = &Ssid;
    }

    dwError = OpenClient(&hClient);
    if (dwError != ERROR_SUCCESS)
        return ERROR_SUPPRESS_OUTPUT;

    dwError = GetInterfaces(hClient, pszValues[2], FALSE, &pList);
    if (dwError == ERROR_SUCCESS)
    {
        GetInterfaceName(&pList->InterfaceInfo[0], szIfName, ARRAYSIZE(szIfName));
        dwError = WlanConnect(hClient, &pList->InterfaceInfo[0].InterfaceGuid,
                              &Params, NULL);
        if (dwError == ERROR_SUCCESS)
        {
            PrintMessageFromModule(hDllInstance, IDS_CONNECT_DONE);
        }
        else
        {
            GetErrorText(dwError, szError, ARRAYSIZE(szError));
            PrintMessageFromModule(hDllInstance, IDS_CONNECT_FAILED, szIfName, szError);
        }
        WlanFreeMemory(pList);
    }

    WlanCloseHandle(hClient, NULL);
    return (dwError == ERROR_SUCCESS) ? ERROR_SUCCESS : ERROR_SUPPRESS_OUTPUT;
}

static
DWORD
WINAPI
WlanDisconnectCmd(
    LPCWSTR pwszMachine,
    LPWSTR *argv,
    DWORD dwCurrentIndex,
    DWORD dwArgCount,
    DWORD dwFlags,
    LPCVOID pvData,
    BOOL *pbDone)
{
    TAG_TYPE Tags[] = {{L"interface", NS_REQ_ZERO, FALSE}};
    PWSTR pszValues[ARRAYSIZE(Tags)];
    PWLAN_INTERFACE_INFO_LIST pList = NULL;
    HANDLE hClient = NULL;
    WCHAR szIfName[256], szError[256];
    DWORD dwError;

    dwError = ParseArguments(argv, dwCurrentIndex, dwArgCount, Tags,
                             ARRAYSIZE(Tags), 0, pszValues);
    if (dwError != ERROR_SUCCESS)
        return dwError;

    dwError = OpenClient(&hClient);
    if (dwError != ERROR_SUCCESS)
        return ERROR_SUPPRESS_OUTPUT;

    dwError = GetInterfaces(hClient, pszValues[0], FALSE, &pList);
    if (dwError == ERROR_SUCCESS)
    {
        GetInterfaceName(&pList->InterfaceInfo[0], szIfName, ARRAYSIZE(szIfName));
        dwError = WlanDisconnect(hClient, &pList->InterfaceInfo[0].InterfaceGuid, NULL);
        if (dwError == ERROR_SUCCESS)
        {
            PrintMessageFromModule(hDllInstance, IDS_DISCONNECT_DONE, szIfName);
        }
        else
        {
            GetErrorText(dwError, szError, ARRAYSIZE(szError));
            PrintMessage(L"%s\n", szError);
        }
        WlanFreeMemory(pList);
    }

    WlanCloseHandle(hClient, NULL);
    return (dwError == ERROR_SUCCESS) ? ERROR_SUCCESS : ERROR_SUPPRESS_OUTPUT;
}

static
DWORD
WINAPI
WlanShowInterfaces(
    LPCWSTR pwszMachine,
    LPWSTR *argv,
    DWORD dwCurrentIndex,
    DWORD dwArgCount,
    DWORD dwFlags,
    LPCVOID pvData,
    BOOL *pbDone)
{
    PWLAN_INTERFACE_INFO_LIST pList = NULL;
    PWLAN_CONNECTION_ATTRIBUTES pConn;
    HANDLE hClient = NULL;
    WCHAR szIfName[256], szGuid[40], szSsid[DOT11_SSID_MAX_LENGTH + 1];
    DWORD dwError, dwSize, i;

    if (dwCurrentIndex != dwArgCount)
        return ERROR_SHOW_USAGE;

    dwError = OpenClient(&hClient);
    if (dwError != ERROR_SUCCESS)
        return ERROR_SUPPRESS_OUTPUT;

    dwError = GetInterfaces(hClient, NULL, TRUE, &pList);
    if (dwError != ERROR_SUCCESS)
    {
        WlanCloseHandle(hClient, NULL);
        return ERROR_SUPPRESS_OUTPUT;
    }

    if (pList->dwNumberOfItems == 1)
        PrintMessageFromModule(hDllInstance, IDS_INTERFACE_COUNT_ONE);
    else
        PrintMessageFromModule(hDllInstance, IDS_INTERFACE_COUNT, pList->dwNumberOfItems);

    for (i = 0; i < pList->dwNumberOfItems; i++)
    {
        PWLAN_INTERFACE_INFO pInfo = &pList->InterfaceInfo[i];

        GetInterfaceName(pInfo, szIfName, ARRAYSIZE(szIfName));
        GuidText(&pInfo->InterfaceGuid, szGuid, ARRAYSIZE(szGuid));

        PrintMessage(L"    Name                   : %s\n", szIfName);
        PrintMessage(L"    Description            : %s\n", pInfo->strInterfaceDescription);
        PrintMessage(L"    GUID                   : %s\n", szGuid);

        pConn = NULL;
        dwSize = 0;
        if (WlanQueryInterface(hClient, &pInfo->InterfaceGuid,
                               wlan_intf_opcode_current_connection, NULL,
                               &dwSize, (PVOID *)&pConn, NULL) == ERROR_SUCCESS &&
            pConn != NULL && dwSize >= sizeof(*pConn) &&
            pConn->isState != wlan_interface_state_disconnected)
        {
            const BYTE *b = pConn->wlanAssociationAttributes.dot11Bssid;

            SsidText(&pConn->wlanAssociationAttributes.dot11Ssid, szSsid, ARRAYSIZE(szSsid));
            PrintMessage(L"    State                  : %s\n", StateText(pConn->isState));
            PrintMessage(L"    SSID                   : %s\n", szSsid);
            PrintMessage(L"    BSSID                  : %02x:%02x:%02x:%02x:%02x:%02x\n",
                         b[0], b[1], b[2], b[3], b[4], b[5]);
            PrintMessage(L"    Network type           : %s\n",
                         (pConn->wlanAssociationAttributes.dot11BssType ==
                          dot11_BSS_type_independent) ? L"Adhoc" : L"Infrastructure");
            PrintMessage(L"    Radio type             : %s\n",
                         PhyText(pConn->wlanAssociationAttributes.dot11PhyType));
            PrintMessage(L"    Authentication         : %s\n",
                         AuthText(pConn->wlanSecurityAttributes.dot11AuthAlgorithm));
            PrintMessage(L"    Cipher                 : %s\n",
                         CipherText(pConn->wlanSecurityAttributes.dot11CipherAlgorithm));
            PrintMessage(L"    Connection mode        : %s\n", ModeText(pConn->wlanConnectionMode));
            PrintMessage(L"    Receive rate (Mbps)    : %lu\n",
                         pConn->wlanAssociationAttributes.ulRxRate / 1000);
            PrintMessage(L"    Transmit rate (Mbps)   : %lu\n",
                         pConn->wlanAssociationAttributes.ulTxRate / 1000);
            PrintMessage(L"    Signal                 : %lu%%\n",
                         pConn->wlanAssociationAttributes.wlanSignalQuality);
            PrintMessage(L"    Profile                : %s\n", pConn->strProfileName);
        }
        else
        {
            PrintMessage(L"    State                  : %s\n", StateText(pInfo->isState));
        }
        if (pConn != NULL)
            WlanFreeMemory(pConn);
        PrintMessage(L"\n");
    }

    WlanFreeMemory(pList);
    WlanCloseHandle(hClient, NULL);
    return ERROR_SUCCESS;
}

/* The settings of one profile; never its key. */
static VOID
ShowProfileDetail(HANDLE hClient, const WLAN_INTERFACE_INFO *pInfo,
                  PCWSTR pszIfName, PCWSTR pszProfile)
{
    PWSTR pszXml = NULL;
    PCWSTR pszSsidScope;
    DWORD dwFlags = 0, dwAccess = 0;
    WCHAR szText[256];

    if (WlanGetProfile(hClient, &pInfo->InterfaceGuid, pszProfile, NULL,
                       &pszXml, &dwFlags, &dwAccess) != ERROR_SUCCESS ||
        pszXml == NULL)
    {
        PrintMessageFromModule(hDllInstance, IDS_PROFILE_NOT_FOUND_ON, pszProfile, pszIfName);
        return;
    }

    PrintMessageFromModule(hDllInstance, IDS_PROFILE_DETAIL_HEADER, pszProfile, pszIfName);
    PrintMessage(L"=======================================================================\n\n");
    PrintMessage(L"    Type                   : Wireless LAN\n");
    PrintMessage(L"    Control options        :\n");
    PrintMessage(L"        Connection mode    : %s\n",
                 (GetXmlText(pszXml, NULL, L"connectionMode", szText, ARRAYSIZE(szText)) &&
                  _wcsicmp(szText, L"manual") == 0) ? L"Connect manually" : L"Connect automatically");
    pszSsidScope = wcsstr(pszXml, L"<SSID>");
    if (pszSsidScope != NULL &&
        GetXmlText(pszXml, pszSsidScope, L"name", szText, ARRAYSIZE(szText)))
    {
        PrintMessage(L"    SSID name              : \"%s\"\n", szText);
    }
    if (GetXmlText(pszXml, NULL, L"authentication", szText, ARRAYSIZE(szText)))
        PrintMessage(L"    Authentication         : %s\n", szText);
    if (GetXmlText(pszXml, NULL, L"encryption", szText, ARRAYSIZE(szText)))
        PrintMessage(L"    Cipher                 : %s\n", szText);
    PrintMessage(L"    Security key           : %s\n",
                 wcsstr(pszXml, L"<sharedKey>") ? L"Present" : L"Absent");
    PrintMessage(L"\n");

    SecureZeroMemory(pszXml, wcslen(pszXml) * sizeof(WCHAR));
    WlanFreeMemory(pszXml);
}

static
DWORD
WINAPI
WlanShowProfiles(
    LPCWSTR pwszMachine,
    LPWSTR *argv,
    DWORD dwCurrentIndex,
    DWORD dwArgCount,
    DWORD dwFlags,
    LPCVOID pvData,
    BOOL *pbDone)
{
    TAG_TYPE Tags[] = {{L"name", NS_REQ_ZERO, FALSE},
                       {L"interface", NS_REQ_ZERO, FALSE}};
    PWSTR pszValues[ARRAYSIZE(Tags)];
    PWLAN_INTERFACE_INFO_LIST pList = NULL;
    PWLAN_PROFILE_INFO_LIST pProfiles;
    HANDLE hClient = NULL;
    WCHAR szIfName[256];
    DWORD dwError, i, j, dwPolicy, dwUser;

    dwError = ParseArguments(argv, dwCurrentIndex, dwArgCount, Tags,
                             ARRAYSIZE(Tags), 0, pszValues);
    if (dwError != ERROR_SUCCESS)
        return dwError;

    dwError = OpenClient(&hClient);
    if (dwError != ERROR_SUCCESS)
        return ERROR_SUPPRESS_OUTPUT;

    dwError = GetInterfaces(hClient, pszValues[1], TRUE, &pList);
    if (dwError != ERROR_SUCCESS)
    {
        WlanCloseHandle(hClient, NULL);
        return ERROR_SUPPRESS_OUTPUT;
    }

    for (i = 0; i < pList->dwNumberOfItems; i++)
    {
        GetInterfaceName(&pList->InterfaceInfo[i], szIfName, ARRAYSIZE(szIfName));

        if (pszValues[0] != NULL)
        {
            ShowProfileDetail(hClient, &pList->InterfaceInfo[i], szIfName, pszValues[0]);
            continue;
        }

        if (WlanGetProfileList(hClient, &pList->InterfaceInfo[i].InterfaceGuid,
                               NULL, &pProfiles) != ERROR_SUCCESS)
        {
            continue;
        }

        PrintMessageFromModule(hDllInstance, IDS_PROFILES_HEADER, szIfName);
        PrintMessage(L"Group policy profiles (read only)\n");
        PrintMessage(L"---------------------------------\n");
        for (j = 0, dwPolicy = 0; j < pProfiles->dwNumberOfItems; j++)
        {
            if (pProfiles->ProfileInfo[j].dwFlags & WLAN_PROFILE_GROUP_POLICY)
            {
                PrintMessage(L"    %s\n", pProfiles->ProfileInfo[j].strProfileName);
                dwPolicy++;
            }
        }
        if (dwPolicy == 0)
            PrintMessage(L"    <None>\n");

        PrintMessage(L"\nUser profiles\n");
        PrintMessage(L"-------------\n");
        for (j = 0, dwUser = 0; j < pProfiles->dwNumberOfItems; j++)
        {
            if (!(pProfiles->ProfileInfo[j].dwFlags & WLAN_PROFILE_GROUP_POLICY))
            {
                PrintMessage(L"    %s : %s\n",
                             (pProfiles->ProfileInfo[j].dwFlags & WLAN_PROFILE_USER) ?
                                 L"Current User Profile" : L"All User Profile    ",
                             pProfiles->ProfileInfo[j].strProfileName);
                dwUser++;
            }
        }
        if (dwUser == 0)
            PrintMessage(L"    <None>\n");
        PrintMessage(L"\n");
        WlanFreeMemory(pProfiles);
    }

    WlanFreeMemory(pList);
    WlanCloseHandle(hClient, NULL);
    return ERROR_SUCCESS;
}

/* Registration *************************************************************/

static CMD_ENTRY WlanAddCommands[] =
{
    {L"profile", WlanAddProfile, IDS_HLP_ADD_PROFILE, IDS_HLP_ADD_PROFILE_EX, 0, NULL},
};

static CMD_ENTRY WlanDeleteCommands[] =
{
    {L"profile", WlanDeleteProfileCmd, IDS_HLP_DELETE_PROFILE, IDS_HLP_DELETE_PROFILE_EX, 0, NULL},
};

static CMD_ENTRY WlanShowCommands[] =
{
    {L"interfaces", WlanShowInterfaces, IDS_HLP_SHOW_INTERFACES, IDS_HLP_SHOW_INTERFACES_EX, 0, NULL},
    {L"profiles", WlanShowProfiles, IDS_HLP_SHOW_PROFILES, IDS_HLP_SHOW_PROFILES_EX, 0, NULL},
};

static CMD_GROUP_ENTRY WlanGroups[] =
{
    {L"add", IDS_HLP_ADD, sizeof(WlanAddCommands) / sizeof(CMD_ENTRY), 0, WlanAddCommands, NULL},
    {L"delete", IDS_HLP_DELETE, sizeof(WlanDeleteCommands) / sizeof(CMD_ENTRY), 0, WlanDeleteCommands, NULL},
    {L"show", IDS_HLP_SHOW, sizeof(WlanShowCommands) / sizeof(CMD_ENTRY), 0, WlanShowCommands, NULL},
};

static CMD_ENTRY WlanTopCommands[] =
{
    {L"connect", WlanConnectCmd, IDS_HLP_CONNECT, IDS_HLP_CONNECT_EX, 0, NULL},
    {L"disconnect", WlanDisconnectCmd, IDS_HLP_DISCONNECT, IDS_HLP_DISCONNECT_EX, 0, NULL},
};

static
DWORD
WINAPI
WlanStart(
    _In_ const GUID *pguidParent,
    _In_ DWORD dwVersion)
{
    NS_CONTEXT_ATTRIBUTES ContextAttributes;

    ZeroMemory(&ContextAttributes, sizeof(ContextAttributes));
    ContextAttributes.dwVersion = 1;
    ContextAttributes.pwszContext = L"wlan";
    ContextAttributes.guidHelper = GUID_WLANCFG;
    ContextAttributes.ulNumTopCmds = sizeof(WlanTopCommands) / sizeof(CMD_ENTRY);
    ContextAttributes.pTopCmds = WlanTopCommands;
    ContextAttributes.ulNumGroups = ARRAYSIZE(WlanGroups);
    ContextAttributes.pCmdGroups = WlanGroups;

    return RegisterContext(&ContextAttributes);
}

DWORD
WINAPI
InitHelperDll(
    _In_ DWORD dwNetshVersion,
    _Out_ PVOID pReserved)
{
    NS_HELPER_ATTRIBUTES HelperAttributes;

    ZeroMemory(&HelperAttributes, sizeof(HelperAttributes));
    HelperAttributes.dwVersion = 1;
    HelperAttributes.guidHelper = GUID_WLANCFG;
    HelperAttributes.pfnStart = WlanStart;
    HelperAttributes.pfnStop = NULL;

    return RegisterHelper(NULL, &HelperAttributes);
}

BOOL
WINAPI
DllMain(
    _In_ HINSTANCE hinstDLL,
    _In_ DWORD dwReason,
    _In_ LPVOID lpvReserved)
{
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        hDllInstance = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
    }
    return TRUE;
}
