/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Guest side of the ar9287emu test: scan, connect to an open
 *              network through the WLAN API, wait for a DHCP address.
 *
 * wlango SSID   (build: see build.sh)
 *
 * No C runtime: a mingw-w64 toolchain links the UCRT API sets, which a
 * ReactOS image need not resolve, so this talks to kernel32 and user32 only.
 */

#include <winsock2.h>
#include <windows.h>
#include <wlanapi.h>
#include <iphlpapi.h>

static HANDLE Out;

static void printf_(const char *Format, ...)
{
    char Buffer[1024];
    DWORD Written;
    va_list Args;
    int Length;

    va_start(Args, Format);
    Length = wvsprintfA(Buffer, Format, Args);
    va_end(Args);
    if (Length > 0)
        WriteFile(Out, Buffer, (DWORD)Length, &Written, NULL);
}
#define printf printf_

void *memset(void *d, int c, size_t n)
{
    unsigned char *p = d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}

void *memcpy(void *d, const void *s, size_t n)
{
    unsigned char *p = d;
    const unsigned char *q = s;
    while (n--) *p++ = *q++;
    return d;
}

static int Same(const UCHAR *a, const char *b, ULONG n)
{
    while (n--) if (*a++ != (UCHAR)*b++) return 0;
    return 1;
}

static const char *StateName(WLAN_INTERFACE_STATE s)
{
    switch (s) {
    case wlan_interface_state_not_ready: return "not ready";
    case wlan_interface_state_connected: return "connected";
    case wlan_interface_state_ad_hoc_network_formed: return "ad hoc";
    case wlan_interface_state_disconnecting: return "disconnecting";
    case wlan_interface_state_disconnected: return "disconnected";
    case wlan_interface_state_associating: return "associating";
    case wlan_interface_state_discovering: return "discovering";
    case wlan_interface_state_authenticating: return "authenticating";
    default: return "?";
    }
}

static int Run(const char *Ssid)
{
    WCHAR SsidW[64], Xml[1024];
    DWORD Version, Err, Reason = 0, i;
    HANDLE H;
    PWLAN_INTERFACE_INFO_LIST Ifs = NULL;
    PWLAN_AVAILABLE_NETWORK_LIST Nets = NULL;
    WLAN_CONNECTION_PARAMETERS Cp;
    GUID Guid;
    int t, Found = 0;

    MultiByteToWideChar(CP_ACP, 0, Ssid, -1, SsidW, 64);

    Err = WlanOpenHandle(2, NULL, &Version, &H);
    if (Err) { printf("WlanOpenHandle: %lu\n", Err); return 1; }
    for (t = 0; t < 30; t++) {
        Err = WlanEnumInterfaces(H, NULL, &Ifs);
        if (!Err && Ifs->dwNumberOfItems) break;
        if (Ifs) { WlanFreeMemory(Ifs); Ifs = NULL; }
        Sleep(1000);
    }
    if (!Ifs || !Ifs->dwNumberOfItems) { printf("no WLAN interface (%lu)\n", Err); return 1; }
    for (i = 0; i < Ifs->dwNumberOfItems; i++)
        printf("interface %lu: %ls, %s\n", i, Ifs->InterfaceInfo[i].strInterfaceDescription,
               StateName(Ifs->InterfaceInfo[i].isState));
    /* The image may carry other WLAN adapters (vwifi); take the Atheros. */
    Guid = Ifs->InterfaceInfo[0].InterfaceGuid;
    for (i = 0; i < Ifs->dwNumberOfItems; i++) {
        PCWSTR D = Ifs->InterfaceInfo[i].strInterfaceDescription;
        for (; *D; D++)
            if (D[0] == L'A' && D[1] == L't' && D[2] == L'h' && D[3] == L'e') {
                Guid = Ifs->InterfaceInfo[i].InterfaceGuid;
                printf("using interface %lu\n", i);
                i = Ifs->dwNumberOfItems - 1;
                break;
            }
    }

    for (t = 0; t < 5 && !Found; t++) {
        Err = WlanScan(H, &Guid, NULL, NULL, NULL);
        printf("WlanScan: %lu\n", Err);
        Sleep(6000);
        Err = WlanGetAvailableNetworkList(H, &Guid, 0, NULL, &Nets);
        if (Err) { printf("WlanGetAvailableNetworkList: %lu\n", Err); continue; }
        printf("scan: %lu networks\n", Nets->dwNumberOfItems);
        for (i = 0; i < Nets->dwNumberOfItems; i++) {
            PWLAN_AVAILABLE_NETWORK N = &Nets->Network[i];
            char Name[33];
            ULONG L = N->dot11Ssid.uSSIDLength > 32 ? 32 : N->dot11Ssid.uSSIDLength;
            memcpy(Name, N->dot11Ssid.ucSSID, L);
            Name[L] = 0;
            printf("  \"%s\" signal %lu%% bss %lu security %d auth %d\n",
                   Name, N->wlanSignalQuality, N->uNumberOfBssids,
                   N->bSecurityEnabled, N->dot11DefaultAuthAlgorithm);
            if (L == (ULONG)lstrlenA(Ssid) && Same(N->dot11Ssid.ucSSID, Ssid, L))
                Found = 1;
        }
        WlanFreeMemory(Nets);
    }
    if (!Found) { printf("\"%s\" not found\n", Ssid); return 2; }

    wsprintfW(Xml,
        L"<?xml version=\"1.0\"?><WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">"
        L"<name>%ls</name><SSIDConfig><SSID><name>%ls</name></SSID></SSIDConfig>"
        L"<connectionType>ESS</connectionType><connectionMode>manual</connectionMode>"
        L"<MSM><security><authEncryption><authentication>open</authentication>"
        L"<encryption>none</encryption><useOneX>false</useOneX></authEncryption></security></MSM>"
        L"</WLANProfile>", SsidW, SsidW);
    Err = WlanSetProfile(H, &Guid, 0, Xml, NULL, TRUE, NULL, &Reason);
    printf("WlanSetProfile: %lu (reason %lu)\n", Err, Reason);

    ZeroMemory(&Cp, sizeof(Cp));
    Cp.wlanConnectionMode = wlan_connection_mode_profile;
    Cp.strProfile = SsidW;
    Cp.dot11BssType = dot11_BSS_type_infrastructure;
    Err = WlanConnect(H, &Guid, &Cp, NULL);
    printf("WlanConnect: %lu\n", Err);

    for (t = 0; t < 30; t++) {
        PVOID Data = NULL;
        DWORD Size = 0;
        WLAN_OPCODE_VALUE_TYPE Type;
        Sleep(1000);
        if (WlanQueryInterface(H, &Guid, wlan_intf_opcode_interface_state, NULL,
                               &Size, &Data, &Type) == 0 && Data) {
            WLAN_INTERFACE_STATE S = *(WLAN_INTERFACE_STATE *)Data;
            WlanFreeMemory(Data);
            if (S == wlan_interface_state_connected) {
                printf("connected after %d s\n", t + 1);
                break;
            }
            if (t % 5 == 4) printf("state: %s\n", StateName(S));
        }
    }

    for (t = 0; t < 90; t++) {
        IP_ADAPTER_INFO Info[16], *A;
        ULONG Len = sizeof(Info);
        Sleep(1000);
        if (GetAdaptersInfo(Info, &Len) != NO_ERROR) continue;
        for (A = Info; A; A = A->Next) {
            if (A->AddressLength != 6 || A->Address[0] != 0x00 || A->Address[1] != 0x1d)
                continue;   /* the emulated card's MAC (ar9287test.c TestMac) */
            if (lstrcmpA(A->IpAddressList.IpAddress.String, "0.0.0.0")) {
                printf("DHCP ok after %d s: %s %s gw %s (%s)\n", t + 1,
                       A->IpAddressList.IpAddress.String, A->IpAddressList.IpMask.String,
                       A->GatewayList.IpAddress.String, A->Description);
                WlanCloseHandle(H, NULL);
                return 0;
            }
        }
    }
    printf("no DHCP address\n");
    WlanCloseHandle(H, NULL);
    return 3;
}

void __cdecl mainCRTStartup(void)
{
    char *Cmd = GetCommandLineA(), *Arg;
    char Ssid[64];
    int i = 0;

    Out = GetStdHandle(STD_OUTPUT_HANDLE);
    /* skip the program name, quoted or not */
    if (*Cmd == '"') { for (Cmd++; *Cmd && *Cmd != '"'; Cmd++); if (*Cmd) Cmd++; }
    else while (*Cmd && *Cmd != ' ') Cmd++;
    while (*Cmd == ' ') Cmd++;
    Arg = *Cmd ? Cmd : "ar9227emu";
    while (Arg[i] && Arg[i] != ' ' && i < 63) { Ssid[i] = Arg[i]; i++; }
    Ssid[i] = 0;
    ExitProcess((UINT)Run(Ssid));
}
