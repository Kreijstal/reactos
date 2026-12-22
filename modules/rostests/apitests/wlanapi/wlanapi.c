/*
 * Wlanapi - tests
 *
 * Copyright 2009 Christoph von Wittich
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include <apitest.h>

#include <wlanapi.h>

static const GUID InterfaceGuid = {0x439b20af, 0x8955, 0x405b, {0x99, 0xf0, 0xa6, 0x2a, 0xf0, 0xc6, 0x8d, 0x43}};

static void WlanOpenHandle_test(void)
{
    DWORD ret;
    DWORD dwNegotiatedVersion;
    HANDLE hClientHandle;

    /* correct call to determine if WlanSvc is running */
    ret = WlanOpenHandle(1, NULL, &dwNegotiatedVersion, &hClientHandle);
    if (ret == ERROR_SERVICE_EXISTS)
    {
        skip("Skipping wlanapi tests, WlanSvc is not running\n");
        return;
    }
    ok(ret == ERROR_SUCCESS, "WlanOpenHandle failed, error %ld\n", ret);
    WlanCloseHandle(hClientHandle, NULL);

    /* invalid pdwNegotiatedVersion */
    ret = WlanOpenHandle(1, NULL, NULL, &hClientHandle);
    ok(ret == ERROR_INVALID_PARAMETER, "expected ERROR_INVALID_PARAMETER, got %ld\n", GetLastError());

    /* invalid hClientHandle */
    ret = WlanOpenHandle(1, NULL, &dwNegotiatedVersion, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected ERROR_INVALID_PARAMETER, got %ld\n", GetLastError());

    /* invalid pReserved */
    ret = WlanOpenHandle(1, (PVOID) 1, &dwNegotiatedVersion, &hClientHandle);
    ok(ret == ERROR_INVALID_PARAMETER, "expected ERROR_INVALID_PARAMETER, got %ld\n", GetLastError());
}

static void WlanCloseHandle_test(void)
{
    DWORD ret;
    HANDLE hClientHandle = (HANDLE)(ULONG_PTR)0xdeadbeefdeadbeef;

    /* invalid pReserved */
    ret = WlanCloseHandle(hClientHandle, (PVOID) 1);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid hClientHandle */
    ret = WlanCloseHandle(NULL, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid hClientHandle */
    ret = WlanCloseHandle(hClientHandle, NULL);
    ok(ret == ERROR_INVALID_HANDLE, "expected ERROR_INVALID_HANDLE, got %lu\n", ret);
}

/* A handle that is not open is refused with ERROR_INVALID_HANDLE by every call
 * that takes one, once its other parameters are valid. */
static void WlanInvalidHandle_test(void)
{
    HANDLE hBogus = (HANDLE)(ULONG_PTR)0xdeadbeefdeadbeef;
    HANDLE hClient = NULL;
    PWLAN_INTERFACE_INFO_LIST pIfList = NULL;
    PWLAN_PROFILE_INFO_LIST pList = NULL;
    DWORD ret, dwNegotiated = 0;

    WLAN_PHY_RADIO_STATE radio = {0, dot11_radio_state_on, dot11_radio_state_unknown};

    ret = WlanSetInterface(hBogus, &InterfaceGuid, wlan_intf_opcode_radio_state,
                           sizeof(radio), &radio, NULL);
    ok(ret == ERROR_INVALID_HANDLE, "WlanSetInterface invalid handle returned %lu\n", ret);
    ret = WlanSetInterface(hBogus, &InterfaceGuid, wlan_intf_opcode_radio_state,
                           0, &radio, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "WlanSetInterface zero size returned %lu\n", ret);
    ret = WlanEnumInterfaces(hBogus, NULL, &pIfList);
    ok(ret == ERROR_INVALID_HANDLE, "WlanEnumInterfaces: expected ERROR_INVALID_HANDLE, got %lu\n", ret);
    ret = WlanGetProfileList(hBogus, &InterfaceGuid, NULL, &pList);
    ok(ret == ERROR_INVALID_HANDLE, "WlanGetProfileList: expected ERROR_INVALID_HANDLE, got %lu\n", ret);
    ret = WlanDeleteProfile(hBogus, &InterfaceGuid, L"test", NULL);
    ok(ret == ERROR_INVALID_HANDLE, "WlanDeleteProfile: expected ERROR_INVALID_HANDLE, got %lu\n", ret);

    ret = WlanOpenHandle(2, NULL, &dwNegotiated, &hClient);
    if (ret != ERROR_SUCCESS)
    {
        skip("WlanSvc not running (WlanOpenHandle=%lu); closed handle not tested\n", ret);
        return;
    }

    /* Exercise the RPC validator without changing the radio. */
    ret = WlanSetInterface(hClient, &InterfaceGuid, wlan_intf_opcode_radio_state,
                           sizeof(radio) - 1, &radio, NULL);
    ok(ret == ERROR_INVALID_PARAMETER || ret == ERROR_NOT_SUPPORTED,
       "WlanSetInterface short radio state returned %lu\n", ret);

    /* A closed handle is no longer in the table. */
    ret = WlanCloseHandle(hClient, NULL);
    ok(ret == ERROR_SUCCESS, "WlanCloseHandle returned %lu\n", ret);
    ret = WlanCloseHandle(hClient, NULL);
    ok(ret == ERROR_INVALID_HANDLE, "Second WlanCloseHandle: expected ERROR_INVALID_HANDLE, got %lu\n", ret);
    ret = WlanEnumInterfaces(hClient, NULL, &pIfList);
    ok(ret == ERROR_INVALID_HANDLE, "WlanEnumInterfaces(closed): expected ERROR_INVALID_HANDLE, got %lu\n", ret);
}

static void WlanConnect_test(void)
{
    DWORD ret;
    WLAN_CONNECTION_PARAMETERS pConnectParams;

    /* invalid pReserved */
    ret = WlanConnect((HANDLE) -1, &InterfaceGuid, &pConnectParams, (PVOID) 1);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid InterfaceGuid */
    ret = WlanConnect((HANDLE) -1, NULL, &pConnectParams, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid hClientHandle */
    ret = WlanConnect(NULL, &InterfaceGuid, &pConnectParams, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid connection parameters */
    ret = WlanConnect((HANDLE) -1, &InterfaceGuid, NULL, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");
}

static void WlanDisconnect_test(void)
{
    DWORD ret;

    /* invalid pReserved */
    ret = WlanDisconnect((HANDLE) -1, &InterfaceGuid, (PVOID) 1);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid InterfaceGuid */
    ret = WlanDisconnect((HANDLE) -1, NULL, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid hClientHandle */
    ret = WlanDisconnect(NULL, &InterfaceGuid, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");
}

static void WlanScan_test(void)
{
    DWORD ret;
    DOT11_SSID Ssid;
    WLAN_RAW_DATA RawData;

    /* invalid pReserved */
    ret = WlanScan((HANDLE) -1, &InterfaceGuid, &Ssid, &RawData, (PVOID) 1);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid InterfaceGuid */
    ret = WlanScan((HANDLE) -1, NULL, &Ssid, &RawData, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid hClientHandle */
    ret = WlanScan(NULL, &InterfaceGuid, &Ssid, &RawData, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");
}

static void WlanRenameProfile_test(void)
{
    DWORD ret;

    /* invalid pReserved */
    ret = WlanRenameProfile((HANDLE) -1, &InterfaceGuid, L"test", L"test1", (PVOID) 1);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid InterfaceGuid */
    ret = WlanRenameProfile((HANDLE) -1, NULL, L"test", L"test1", NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid strOldProfileName */
    ret = WlanRenameProfile((HANDLE) -1, &InterfaceGuid, NULL, L"test1", NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid strNewProfileName */
    ret = WlanRenameProfile((HANDLE) -1, &InterfaceGuid, L"test", NULL, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");
}

static void WlanDeleteProfile_test(void)
{
    DWORD ret;

    /* invalid pReserved */
    ret = WlanDeleteProfile((HANDLE) -1, &InterfaceGuid, L"test", (PVOID) 1);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid InterfaceGuid */
    ret = WlanDeleteProfile((HANDLE) -1, NULL, L"test", NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid strProfileName */
    ret = WlanDeleteProfile((HANDLE) -1, &InterfaceGuid, NULL, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");
}

static void WlanGetProfile_test(void)
{
    DWORD ret;
    WCHAR *strProfileXml;

    /* invalid pReserved */
    ret = WlanGetProfile((HANDLE) -1, &InterfaceGuid, L"", (PVOID) 1, &strProfileXml, NULL, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid InterfaceGuid */
    ret = WlanGetProfile((HANDLE) -1, NULL, L"test", NULL, &strProfileXml, NULL, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid pstrProfileXml */
    ret = WlanGetProfile((HANDLE) -1, &InterfaceGuid, L"test", NULL, NULL, NULL, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");
}

static void WlanEnumInterfaces_test(void)
{
    DWORD ret;
    PWLAN_INTERFACE_INFO_LIST pInterfaceList;

    /* invalid pReserved */
    ret = WlanEnumInterfaces((HANDLE) -1, (PVOID) 1, &pInterfaceList);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid pInterfaceList */
    ret = WlanEnumInterfaces((HANDLE) -1, NULL, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");
}

static void WlanGetInterfaceCapability_test(void)
{
    DWORD ret;
    PWLAN_INTERFACE_CAPABILITY pInterfaceCapability;

    /* invalid pReserved */
    ret = WlanGetInterfaceCapability((HANDLE) -1, &InterfaceGuid, (PVOID) 1, &pInterfaceCapability);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid InterfaceGuid */
    ret = WlanGetInterfaceCapability((HANDLE) -1, NULL, NULL, &pInterfaceCapability);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");

    /* invalid pInterfaceCapability */
    ret = WlanGetInterfaceCapability((HANDLE) -1, &InterfaceGuid, NULL, NULL);
    ok(ret == ERROR_INVALID_PARAMETER, "expected failure\n");
}

/*
 * Round-trip the profile store: open a real WlanSvc handle, write a profile
 * to the first wireless interface, list profiles, fetch the just-written XML
 * back, then delete it.  Profiles belong to an interface, so this needs one;
 * skipped when WlanSvc is not running or there is no wireless interface.
 */
static void Wlan_Profile_RoundTrip(void)
{
    static const WCHAR kProfileXml[] =
        L"<?xml version=\"1.0\"?>"
        L"<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">"
        L"<name>WlanapiApitestProfile</name>"
        L"<SSIDConfig><SSID><name>apitest-ssid</name></SSID></SSIDConfig>"
        L"<connectionType>ESS</connectionType>"
        L"<connectionMode>manual</connectionMode>"
        L"<MSM><security><authEncryption>"
        L"<authentication>open</authentication><encryption>none</encryption>"
        L"<useOneX>false</useOneX>"
        L"</authEncryption></security></MSM>"
        L"</WLANProfile>";
    static const WCHAR kProfileName[] = L"WlanapiApitestProfile";

    HANDLE hClient = NULL;
    DWORD ret, dwNegotiated = 0, dwReasonCode = 0, dwFlags = 0, dwGranted = 0;
    LPWSTR pXmlOut = NULL;
    PWLAN_PROFILE_INFO_LIST pList = NULL;
    PWLAN_INTERFACE_INFO_LIST pIfList = NULL;
    GUID Interface;
    DWORD i;
    BOOL Found;

    ret = WlanOpenHandle(2, NULL, &dwNegotiated, &hClient);
    if (ret != ERROR_SUCCESS)
    {
        skip("WlanSvc not running (WlanOpenHandle=%lu); profile round-trip skipped\n", ret);
        return;
    }

    /* Interface enumeration: must succeed even with no Wi-Fi adapter
     * present (empty list, dwNumberOfItems == 0). */
    ret = WlanEnumInterfaces(hClient, NULL, &pIfList);
    ok(ret == ERROR_SUCCESS, "WlanEnumInterfaces=%lu (expected ERROR_SUCCESS)\n", ret);

    /* An interface that does not exist is not found, and holds no profiles. */
    {
        DOT11_SSID Ssid = {0};
        DWORD ret2 = WlanScan(hClient, &InterfaceGuid, &Ssid, NULL, NULL);
        ok(ret2 == ERROR_NOT_FOUND,
           "WlanScan on an unknown interface=%lu (expected ERROR_NOT_FOUND)\n", ret2);
        ret2 = WlanGetProfile(hClient, &InterfaceGuid, kProfileName, NULL,
                              &pXmlOut, &dwFlags, &dwGranted);
        ok(ret2 != ERROR_SUCCESS, "WlanGetProfile on an unknown interface succeeded\n");
        if (ret2 == ERROR_SUCCESS && pXmlOut != NULL)
            WlanFreeMemory(pXmlOut);
        pXmlOut = NULL;
    }

    if (ret != ERROR_SUCCESS || pIfList == NULL || pIfList->dwNumberOfItems == 0)
    {
        skip("No wireless interface; profile round-trip skipped\n");
        if (pIfList)
            WlanFreeMemory(pIfList);
        WlanCloseHandle(hClient, NULL);
        return;
    }
    Interface = pIfList->InterfaceInfo[0].InterfaceGuid;
    WlanFreeMemory(pIfList);

    /* Delete any leftover from a previous failed run. */
    WlanDeleteProfile(hClient, &Interface, kProfileName, NULL);

    /* Save a profile. */
    ret = WlanSetProfile(hClient, &Interface, 0, kProfileXml, NULL, TRUE,
                         NULL, &dwReasonCode);
    ok(ret == ERROR_SUCCESS,
       "WlanSetProfile=%lu (expected ERROR_SUCCESS; reason=%lu)\n",
       ret, dwReasonCode);

    /* Enumerate and confirm it shows up. */
    ret = WlanGetProfileList(hClient, &Interface, NULL, &pList);
    ok(ret == ERROR_SUCCESS, "WlanGetProfileList=%lu\n", ret);
    Found = FALSE;
    if (ret == ERROR_SUCCESS && pList != NULL)
    {
        for (i = 0; i < pList->dwNumberOfItems; i++)
        {
            if (wcscmp(pList->ProfileInfo[i].strProfileName, kProfileName) == 0)
            {
                Found = TRUE;
                break;
            }
        }
        WlanFreeMemory(pList);
    }
    ok(Found, "Profile not found in WlanGetProfileList\n");

    /* Read it back: the XML the service returns is its own rendering of the
     * profile, so check what it describes rather than the bytes. */
    ret = WlanGetProfile(hClient, &Interface, kProfileName, NULL,
                         &pXmlOut, &dwFlags, &dwGranted);
    ok(ret == ERROR_SUCCESS, "WlanGetProfile=%lu\n", ret);
    if (ret == ERROR_SUCCESS && pXmlOut != NULL)
    {
        ok(wcsstr(pXmlOut, L"<name>WlanapiApitestProfile</name>") != NULL,
           "Round-tripped XML lost the profile name\n");
        ok(wcsstr(pXmlOut, L"<name>apitest-ssid</name>") != NULL,
           "Round-tripped XML lost the SSID\n");
        WlanFreeMemory(pXmlOut);
    }

    /* Delete it; second delete should report NOT_FOUND. */
    ret = WlanDeleteProfile(hClient, &Interface, kProfileName, NULL);
    ok(ret == ERROR_SUCCESS, "WlanDeleteProfile=%lu\n", ret);

    ret = WlanDeleteProfile(hClient, &Interface, kProfileName, NULL);
    ok(ret == ERROR_NOT_FOUND,
       "WlanDeleteProfile of stale name=%lu (expected ERROR_NOT_FOUND)\n", ret);

    WlanCloseHandle(hClient, NULL);
}


START_TEST(wlanapi)
{
    WlanOpenHandle_test();
    WlanCloseHandle_test();
    WlanConnect_test();
    WlanDisconnect_test();
    WlanScan_test();
    WlanRenameProfile_test();
    WlanDeleteProfile_test();
    WlanGetProfile_test();
    WlanEnumInterfaces_test();
    WlanGetInterfaceCapability_test();
    WlanInvalidHandle_test();
    Wlan_Profile_RoundTrip();
}
