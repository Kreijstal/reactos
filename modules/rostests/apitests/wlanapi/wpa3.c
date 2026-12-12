/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WPA3-Personal end to end against vwifi's simulated AP
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * vwifi.sys (installed as ROOT\VWIFI) shows "ReactOS-WPA3", a WPA3-only
 * access point: SAE with hash-to-element, management frame protection
 * required, CCMP, a 4-way handshake that hands out a GTK and an IGTK.  A
 * Windows-style WPA3SAE profile must connect to it, the connection must
 * report WPA3-SAE, a reconnection must work (PMKSA caching), and a wrong
 * password must not get a link.
 */

#include <apitest.h>
#include <wlanapi.h>
#include <stdio.h>

#define WPA3_SSID       L"ReactOS-WPA3"
#define WPA3_PASSWORD   L"ReactOS-WPA3-pass"

static const WCHAR ProfileName[] = L"rostest-wpa3";

/* WlanSvcSynthesizeGuid uses the vwifi station MAC, independent of
 * enumeration order and of the NDIS binding name. */
static const GUID VWifiGuid = {0, 0, 0x11EC, {'W', 'i', 0x02, 0x52, 0x4F, 0x53, 0x57, 0x31}};

static BOOL
FindTestInterface(HANDLE Client, GUID *Interface)
{
    PWLAN_INTERFACE_INFO_LIST List = NULL;
    BOOL Found = FALSE;

    if (WlanEnumInterfaces(Client, NULL, &List) == ERROR_SUCCESS &&
        List != NULL && List->dwNumberOfItems != 0)
    {
        DWORD i;
        for (i = 0; i < List->dwNumberOfItems; ++i)
        {
            if (IsEqualGUID(&List->InterfaceInfo[i].InterfaceGuid, &VWifiGuid))
            {
                ok(!Found, "Duplicate vwifi interface\n");
                *Interface = VWifiGuid;
                Found = TRUE;
            }
        }
        /* Still exercise a lone fallback adapter so a missing nwifi
         * binding on the test image is visible as a failure. */
        if (!Found && List->dwNumberOfItems == 1)
        {
            *Interface = List->InterfaceInfo[0].InterfaceGuid;
            Found = TRUE;
        }
    }
    if (List != NULL)
        WlanFreeMemory(List);
    return Found;
}

static BOOL
SeesWpa3Network(HANDLE Client, const GUID *Interface)
{
    PWLAN_AVAILABLE_NETWORK_LIST List = NULL;
    BOOL Found = FALSE;
    DWORD i, Try;

    for (Try = 0; Try < 10 && !Found; Try++)
    {
        WlanScan(Client, Interface, NULL, NULL, NULL);
        Sleep(1500);
        if (WlanGetAvailableNetworkList(Client, Interface, 0, NULL, &List) != ERROR_SUCCESS)
            continue;
        for (i = 0; i < List->dwNumberOfItems; i++)
        {
            PWLAN_AVAILABLE_NETWORK N = &List->Network[i];
            if (N->dot11Ssid.uSSIDLength == 12 &&
                memcmp(N->dot11Ssid.ucSSID, "ReactOS-WPA3", 12) == 0)
            {
                Found = TRUE;
                ok(N->dot11DefaultAuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE,
                   "ReactOS-WPA3 listed with auth %u, expected WPA3-SAE\n",
                   N->dot11DefaultAuthAlgorithm);
                ok(N->bSecurityEnabled, "ReactOS-WPA3 listed as insecure\n");
            }
        }
        WlanFreeMemory(List);
        List = NULL;
    }
    return Found;
}

static DWORD
SetWpa3Profile(HANDLE Client, const GUID *Interface, PCWSTR Password)
{
    WCHAR Xml[2048];
    DWORD Reason = 0;

    /* The shape Windows exports a WPA3 profile in. */
    _snwprintf(Xml, ARRAYSIZE(Xml),
        L"<?xml version=\"1.0\"?>"
        L"<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">"
        L"<name>%s</name>"
        L"<SSIDConfig><SSID><name>%s</name></SSID></SSIDConfig>"
        L"<connectionType>ESS</connectionType>"
        L"<connectionMode>manual</connectionMode>"
        L"<MSM><security><authEncryption>"
        L"<authentication>WPA3SAE</authentication><encryption>AES</encryption>"
        L"<useOneX>false</useOneX>"
        L"<transitionMode xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v4\">false</transitionMode>"
        L"</authEncryption>"
        L"<sharedKey><keyType>passPhrase</keyType><protected>false</protected>"
        L"<keyMaterial>%s</keyMaterial></sharedKey>"
        L"</security></MSM>"
        L"</WLANProfile>",
        ProfileName, WPA3_SSID, Password);
    Xml[ARRAYSIZE(Xml) - 1] = UNICODE_NULL;
    return WlanSetProfile(Client, Interface, 0, Xml, NULL, TRUE, NULL, &Reason);
}

/* Connect with the profile; TRUE once connected, with the attributes. */
static BOOL
Connect(HANDLE Client, const GUID *Interface, DWORD Seconds,
        PWLAN_SECURITY_ATTRIBUTES Security)
{
    WLAN_CONNECTION_PARAMETERS Params;
    PWLAN_CONNECTION_ATTRIBUTES Attributes;
    DWORD Size, i;

    ZeroMemory(&Params, sizeof(Params));
    Params.wlanConnectionMode = wlan_connection_mode_profile;
    Params.strProfile = ProfileName;
    Params.dot11BssType = dot11_BSS_type_infrastructure;
    if (WlanConnect(Client, Interface, &Params, NULL) != ERROR_SUCCESS)
        return FALSE;

    for (i = 0; i < Seconds; i++)
    {
        Attributes = NULL;
        if (WlanQueryInterface(Client, Interface, wlan_intf_opcode_current_connection,
                               NULL, &Size, (PVOID *)&Attributes, NULL) == ERROR_SUCCESS &&
            Attributes != NULL)
        {
            BOOL Connected = (Attributes->isState == wlan_interface_state_connected);
            if (Connected && Security != NULL)
                *Security = Attributes->wlanSecurityAttributes;
            WlanFreeMemory(Attributes);
            if (Connected)
                return TRUE;
        }
        Sleep(1000);
    }
    return FALSE;
}

START_TEST(wpa3)
{
    HANDLE Client;
    DWORD Negotiated, i;
    GUID Interface;
    WLAN_SECURITY_ATTRIBUTES Security;

    if (WlanOpenHandle(2, NULL, &Negotiated, &Client) != ERROR_SUCCESS)
    {
        skip("WlanSvc is not running\n");
        return;
    }
    for (i = 0; i < 50 && !FindTestInterface(Client, &Interface); i++)
        Sleep(200);
    if (i == 50)
    {
        skip("No unambiguous vwifi test interface\n");
        WlanCloseHandle(Client, NULL);
        return;
    }
    if (!SeesWpa3Network(Client, &Interface))
    {
        skip("No ReactOS-WPA3 network (vwifi not installed?)\n");
        WlanCloseHandle(Client, NULL);
        return;
    }

    ok(IsEqualGUID(&Interface, &VWifiGuid), "vwifi lost its nwifi profile identity\n");

    /* The right password: SAE, association with MFP, 4-way handshake. */
    ok(SetWpa3Profile(Client, &Interface, WPA3_PASSWORD) == ERROR_SUCCESS,
       "WlanSetProfile failed\n");
    ZeroMemory(&Security, sizeof(Security));
    ok(Connect(Client, &Interface, 40, &Security), "No WPA3 connection\n");
    ok(Security.bSecurityEnabled, "Connection reports no security\n");
    ok(Security.dot11AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE,
       "Connection auth %u, expected WPA3-SAE\n", Security.dot11AuthAlgorithm);
    ok(Security.dot11CipherAlgorithm == DOT11_CIPHER_ALGO_CCMP,
       "Connection cipher %u, expected CCMP\n", Security.dot11CipherAlgorithm);

    /* Again: the PMKSA from the first SAE is reused. */
    WlanDisconnect(Client, &Interface, NULL);
    Sleep(2000);
    ok(Connect(Client, &Interface, 40, NULL), "No WPA3 reconnection\n");

    /* A wrong password must not bring a link up. */
    WlanDisconnect(Client, &Interface, NULL);
    Sleep(2000);
    ok(SetWpa3Profile(Client, &Interface, L"not-the-password") == ERROR_SUCCESS,
       "WlanSetProfile failed\n");
    ok(!Connect(Client, &Interface, 25, NULL), "Connected with a wrong password\n");

    WlanDisconnect(Client, &Interface, NULL);
    WlanDeleteProfile(Client, &Interface, ProfileName, NULL);
    WlanCloseHandle(Client, NULL);
}
