/*
 * PROJECT:     ReactOS Terminal Services unit tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Remote Desktop credential parsing and connection policy
 */

#include <apitest.h>
#include <windows.h>

#include "rdpauth.h"

#define TEST_KEY L"Software\\ReactOS\\TermSrvRdpAuthTest"

/* TS_INFO_PACKET, INFO_UNICODE | INFO_AUTOLOGON | INFO_MOUSE (0x1b),
 * domain "", user "Admin", password "p4ss", shell "", dir "",
 * then the start of TS_EXTENDED_INFO_PACKET (not parsed). */
static const UCHAR UnicodeInfo[] =
{
    0x09, 0x04, 0x09, 0x04, 0x1b, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x0a, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00,
    'A', 0, 'd', 0, 'm', 0, 'i', 0, 'n', 0, 0x00, 0x00,
    'p', 0, '4', 0, 's', 0, 's', 0, 0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x02, 0x00, 0x1c, 0x00
};

/* ANSI client: domain "DOM", user "bob", password "" (1-byte terminators). */
static const UCHAR AnsiInfo[] =
{
    0xe4, 0x04, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    'D', 'O', 'M', 0x00,
    'b', 'o', 'b', 0x00,
    0x00,
    0x00,
    0x00
};

static VOID
TestParseInfoPacket(VOID)
{
    TERMSRV_RDPBCGR_INFO_PACKET Info;
    UCHAR Bad[sizeof(UnicodeInfo)];

    ok(TermSrvRdpBcgrParseInfoPacket(UnicodeInfo, sizeof(UnicodeInfo), &Info) == TermSrvRdpBcgrSuccess,
       "Unicode info packet did not parse\n");
    ok(Info.Flags == 0x1b, "Flags 0x%lx\n", Info.Flags);
    ok(Info.CodePage == 0x04090409, "CodePage 0x%lx\n", Info.CodePage);
    ok(wcscmp(Info.Domain, L"") == 0, "Domain '%S'\n", Info.Domain);
    ok(wcscmp(Info.UserName, L"Admin") == 0, "UserName '%S'\n", Info.UserName);
    ok(wcscmp(Info.Password, L"p4ss") == 0, "Password not parsed\n");

    ok(TermSrvRdpBcgrParseInfoPacket(AnsiInfo, sizeof(AnsiInfo), &Info) == TermSrvRdpBcgrSuccess,
       "ANSI info packet did not parse\n");
    ok(wcscmp(Info.Domain, L"DOM") == 0, "Domain '%S'\n", Info.Domain);
    ok(wcscmp(Info.UserName, L"bob") == 0, "UserName '%S'\n", Info.UserName);
    ok(Info.Password[0] == UNICODE_NULL, "Password not empty\n");

    /* Every field and its terminator must be present. */
    ok(TermSrvRdpBcgrParseInfoPacket(UnicodeInfo, 17, &Info) == TermSrvRdpBcgrNeedMoreData,
       "Short fixed part accepted\n");
    ok(TermSrvRdpBcgrParseInfoPacket(UnicodeInfo, 18 + 2 + 12 + 4, &Info) == TermSrvRdpBcgrInvalidLength,
       "Truncated password accepted\n");
    ok(Info.UserName[0] == UNICODE_NULL && Info.Password[0] == UNICODE_NULL,
       "Failed parse left credentials behind\n");
    ok(TermSrvRdpBcgrParseInfoPacket(UnicodeInfo, sizeof(UnicodeInfo) - 4 - 2, &Info) == TermSrvRdpBcgrInvalidLength,
       "Missing working directory accepted\n");

    /* Odd Unicode length, and a length over the 512-byte limit. */
    CopyMemory(Bad, UnicodeInfo, sizeof(Bad));
    Bad[10] = 0x09;
    ok(TermSrvRdpBcgrParseInfoPacket(Bad, sizeof(Bad), &Info) == TermSrvRdpBcgrInvalidLength,
       "Odd Unicode user name length accepted\n");
    CopyMemory(Bad, UnicodeInfo, sizeof(Bad));
    Bad[12] = 0x02;
    Bad[13] = 0x02;
    ok(TermSrvRdpBcgrParseInfoPacket(Bad, sizeof(Bad), &Info) == TermSrvRdpBcgrInvalidLength,
       "Oversized password length accepted\n");

    ok(TermSrvRdpBcgrParseInfoPacket(NULL, 0, &Info) == TermSrvRdpBcgrInvalidHeader,
       "NULL buffer accepted\n");
}

static VOID
SetDword(
    _In_ HKEY Key,
    _In_z_ PCWSTR Name,
    _In_ DWORD Value)
{
    ok(RegSetValueExW(Key, Name, 0, REG_DWORD, (const BYTE *)&Value, sizeof(Value)) == ERROR_SUCCESS,
       "RegSetValueExW(%S) failed\n", Name);
}

/* RegDeleteTreeW is not available before NT 6: delete the known leaves. */
static VOID
DeleteTestKey(VOID)
{
    HKEY Root;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, TEST_KEY, 0, KEY_ALL_ACCESS, &Root) == ERROR_SUCCESS)
    {
        RegDeleteKeyW(Root, L"Server");
        RegDeleteKeyW(Root, L"WinStation");
        RegDeleteKeyW(Root, L"Policy");
        RegCloseKey(Root);
    }
    RegDeleteKeyW(HKEY_CURRENT_USER, TEST_KEY);
}

static VOID
TestConfig(VOID)
{
    TERMSRV_AUTH_CONFIG Config;
    HKEY Root, Server, WinStation, Policy;

    /* Nothing configured: Remote Desktop is off, credentials are required. */
    TermSrvAuthReadConfig(NULL, NULL, NULL, &Config);
    ok(Config.DenyConnections, "Connections allowed without fDenyTSConnections\n");
    ok(!Config.AllowUnauthenticated, "Unauthenticated access on by default\n");
    ok(!Config.PromptForPassword, "fPromptForPassword on by default\n");
    ok(!Config.UserAuthentication, "UserAuthentication on by default\n");
    ok(Config.SecurityLayer == TERMSRV_AUTH_SECURITY_LAYER_NEGOTIATE, "SecurityLayer %lu\n", Config.SecurityLayer);
    ok(Config.PortNumber == 3389, "PortNumber %u\n", Config.PortNumber);

    DeleteTestKey();
    if (RegCreateKeyExW(HKEY_CURRENT_USER, TEST_KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Root, NULL) != ERROR_SUCCESS)
    {
        skip("Cannot create %S\n", TEST_KEY);
        return;
    }
    RegCreateKeyExW(Root, L"Server", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Server, NULL);
    RegCreateKeyExW(Root, L"WinStation", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &WinStation, NULL);
    RegCreateKeyExW(Root, L"Policy", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Policy, NULL);

    /* Empty keys behave like missing ones. */
    TermSrvAuthReadConfig(Server, WinStation, Policy, &Config);
    ok(Config.DenyConnections && !Config.AllowUnauthenticated, "Empty keys changed the defaults\n");

    SetDword(Server, L"fDenyTSConnections", 0);
    SetDword(WinStation, L"PortNumber", 3390);
    SetDword(WinStation, L"SecurityLayer", 0);
    TermSrvAuthReadConfig(Server, WinStation, Policy, &Config);
    ok(!Config.DenyConnections, "fDenyTSConnections=0 ignored\n");
    ok(Config.PortNumber == 3390, "PortNumber %u\n", Config.PortNumber);
    ok(Config.SecurityLayer == TERMSRV_AUTH_SECURITY_LAYER_RDP, "SecurityLayer %lu\n", Config.SecurityLayer);
    ok(!Config.AllowUnauthenticated, "Enabling RDP enabled unauthenticated access\n");

    /* Group Policy wins over the machine settings. */
    SetDword(Policy, L"fDenyTSConnections", 1);
    SetDword(Policy, L"fPromptForPassword", 1);
    SetDword(WinStation, L"fPromptForPassword", 0);
    TermSrvAuthReadConfig(Server, WinStation, Policy, &Config);
    ok(Config.DenyConnections, "Policy fDenyTSConnections=1 ignored\n");
    ok(Config.PromptForPassword, "Policy fPromptForPassword=1 ignored\n");

    /* The no-authentication switch is opt-in, takes exactly 1, and is not a policy. */
    SetDword(Policy, TERMSRV_AUTH_NOAUTH_VALUE, 1);
    TermSrvAuthReadConfig(Server, WinStation, Policy, &Config);
    ok(!Config.AllowUnauthenticated, "%S read from the policy key\n", TERMSRV_AUTH_NOAUTH_VALUE);
    SetDword(WinStation, TERMSRV_AUTH_NOAUTH_VALUE, 2);
    TermSrvAuthReadConfig(Server, WinStation, Policy, &Config);
    ok(!Config.AllowUnauthenticated, "%S=2 enabled unauthenticated access\n", TERMSRV_AUTH_NOAUTH_VALUE);
    SetDword(WinStation, TERMSRV_AUTH_NOAUTH_VALUE, 1);
    TermSrvAuthReadConfig(Server, WinStation, Policy, &Config);
    ok(Config.AllowUnauthenticated, "%S=1 ignored\n", TERMSRV_AUTH_NOAUTH_VALUE);

    /* A value of the wrong type is ignored. */
    RegDeleteValueW(Policy, L"fDenyTSConnections");
    RegSetValueExW(Server, L"fDenyTSConnections", 0, REG_SZ, (const BYTE *)L"0", sizeof(L"0"));
    TermSrvAuthReadConfig(Server, WinStation, Policy, &Config);
    ok(Config.DenyConnections, "REG_SZ fDenyTSConnections allowed connections\n");

    RegCloseKey(Policy);
    RegCloseKey(WinStation);
    RegCloseKey(Server);
    RegCloseKey(Root);
    DeleteTestKey();
}

static VOID
TestSelectProtocol(VOID)
{
    static const struct
    {
        DWORD SecurityLayer;
        BOOL UserAuthentication;
        ULONG Requested;
        ULONG Available;
        BOOL Accepted;
        ULONG Result;   /* the selected protocol, or the failure code */
    } Tests[] =
    {
        /* Negotiate: the strongest protocol both sides have */
        { 1, FALSE, 0x0, 0x3, TRUE, 0x0 },
        { 1, FALSE, 0x1, 0x3, TRUE, 0x1 },
        { 1, FALSE, 0x3, 0x3, TRUE, 0x2 },
        { 1, FALSE, 0xb, 0x3, TRUE, 0x2 },
        { 1, FALSE, 0xb, 0x1, TRUE, 0x1 },
        { 1, FALSE, 0xb, 0x0, TRUE, 0x0 },
        { 1, FALSE, 0x2, 0x1, TRUE, 0x0 },
        /* RDP Security Layer */
        { 0, FALSE, 0xb, 0x3, TRUE, 0x0 },
        /* SSL: no standard RDP security */
        { 2, FALSE, 0x1, 0x1, TRUE, 0x1 },
        { 2, FALSE, 0x3, 0x3, TRUE, 0x2 },
        { 2, FALSE, 0x0, 0x3, FALSE, TERMSRV_AUTH_SSL_REQUIRED_BY_SERVER },
        { 2, FALSE, 0x1, 0x0, FALSE, TERMSRV_AUTH_SSL_CERT_NOT_ON_SERVER },
        /* Network Level Authentication required */
        { 1, TRUE, 0x3, 0x3, TRUE, 0x2 },
        { 2, TRUE, 0xb, 0x3, TRUE, 0x2 },
        { 1, TRUE, 0x1, 0x3, FALSE, TERMSRV_AUTH_HYBRID_REQUIRED_BY_SERVER },
        { 1, TRUE, 0x3, 0x1, FALSE, TERMSRV_AUTH_HYBRID_REQUIRED_BY_SERVER },
        { 0, TRUE, 0x0, 0x3, FALSE, TERMSRV_AUTH_HYBRID_REQUIRED_BY_SERVER },
    };
    TERMSRV_AUTH_CONFIG Config;
    ULONG Selected, Failure, i;
    BOOL Accepted;

    TermSrvAuthReadConfig(NULL, NULL, NULL, &Config);
    for (i = 0; i < ARRAYSIZE(Tests); i++)
    {
        Config.SecurityLayer = Tests[i].SecurityLayer;
        Config.UserAuthentication = Tests[i].UserAuthentication;
        Selected = Failure = 0xdead;
        Accepted = TermSrvAuthSelectProtocol(&Config, Tests[i].Requested, Tests[i].Available,
                                             &Selected, &Failure);
        ok(Accepted == Tests[i].Accepted, "%lu: accepted %d\n", i, Accepted);
        if (Accepted)
            ok(Selected == Tests[i].Result, "%lu: selected 0x%lx\n", i, Selected);
        else
            ok(Failure == Tests[i].Result, "%lu: failure 0x%lx\n", i, Failure);
    }
}

static VOID
TestDecide(VOID)
{
    TERMSRV_AUTH_CONFIG Config;
    TERMSRV_AUTH_EVIDENCE Evidence;
    ULONG Bits;
    ULONG Desktops = 0;

    TermSrvAuthReadConfig(NULL, NULL, NULL, &Config);
    ZeroMemory(&Evidence, sizeof(Evidence));

    /* Only verified credentials of the console user, who may log on
     * remotely, show the desktop; nothing else is refused. */
    for (Bits = 0; Bits < 16; Bits++)
    {
        Evidence.CredentialsSupplied = (Bits & 1) != 0;
        Evidence.LogonSucceeded = (Bits & 2) != 0;
        Evidence.RemoteLogonAllowed = (Bits & 4) != 0;
        Evidence.ConsoleUserMatches = (Bits & 8) != 0;
        if (TermSrvAuthDecide(&Config, &Evidence) == TermSrvAuthShowDesktop)
        {
            Desktops++;
            ok(Bits == 15, "Evidence 0x%lx showed the desktop\n", Bits);
        }
        else
        {
            ok(TermSrvAuthDecide(&Config, &Evidence) == TermSrvAuthShowLogonScreen,
               "Evidence 0x%lx was refused\n", Bits);
        }
    }
    ok(Desktops == 1, "%lu evidence sets showed the desktop\n", Desktops);

    Config.PromptForPassword = TRUE;
    ok(TermSrvAuthDecide(&Config, &Evidence) == TermSrvAuthShowLogonScreen,
       "fPromptForPassword did not force the logon screen\n");

    ZeroMemory(&Evidence, sizeof(Evidence));
    Config.PromptForPassword = FALSE;
    Config.AllowUnauthenticated = TRUE;
    ok(TermSrvAuthDecide(&Config, &Evidence) == TermSrvAuthShowDesktop,
       "Opt-in unauthenticated access did not show the desktop\n");
}

/* The LiveCD (and GUI setup): Winlogon runs the Setup command line as
 * LocalSystem and nobody is logged on; locking shows its logon screen. */
static VOID
TestSetupConsole(VOID)
{
    TERMSRV_AUTH_CONFIG Config;
    TERMSRV_AUTH_EVIDENCE Evidence;
    HKEY Root;
    ULONG Bits;

    TermSrvAuthReadConfig(NULL, NULL, NULL, &Config);
    ZeroMemory(&Evidence, sizeof(Evidence));
    Evidence.ConsoleRunsSetup = TRUE;

    /* The console user cannot match (the shell is LocalSystem's), so
     * verified credentials of a remote user are enough; anything less gets
     * the logon screen, never the desktop. */
    for (Bits = 0; Bits < 16; Bits++)
    {
        TERMSRV_AUTH_DECISION Decision;

        Evidence.CredentialsSupplied = (Bits & 1) != 0;
        Evidence.LogonSucceeded = (Bits & 2) != 0;
        Evidence.RemoteLogonAllowed = (Bits & 4) != 0;
        Evidence.ConsoleUserMatches = (Bits & 8) != 0;
        Decision = TermSrvAuthDecide(&Config, &Evidence);
        if ((Bits & 7) == 7)
            ok(Decision == TermSrvAuthShowDesktop, "Evidence 0x%lx: decision %d\n", Bits, Decision);
        else
            ok(Decision == TermSrvAuthShowLogonScreen, "Evidence 0x%lx: decision %d\n", Bits, Decision);
    }

    /* "Always prompt for password" needs the logon screen. */
    Evidence.ConsoleUserMatches = FALSE;
    Config.PromptForPassword = TRUE;
    Evidence.CredentialsSupplied = Evidence.LogonSucceeded = Evidence.RemoteLogonAllowed = TRUE;
    ok(TermSrvAuthDecide(&Config, &Evidence) == TermSrvAuthShowLogonScreen,
       "fPromptForPassword on a Setup console did not show the logon screen\n");
    Config.PromptForPassword = FALSE;

    Config.AllowUnauthenticated = TRUE;
    ZeroMemory(&Evidence, sizeof(Evidence));
    Evidence.ConsoleRunsSetup = TRUE;
    ok(TermSrvAuthDecide(&Config, &Evidence) == TermSrvAuthShowDesktop,
       "Opt-in unauthenticated access refused on a Setup console\n");

    /* Why: a valid account without the right, or anything else. */
    Evidence.CredentialsSupplied = TRUE;
    Evidence.LogonSucceeded = TRUE;
    ok(TermSrvAuthRefusalReason(&Evidence) == TERMSRV_AUTH_ERRINFO_SERVER_INSUFFICIENT_PRIVILEGES,
       "Reason 0x%lx for a user without the remote logon right\n", TermSrvAuthRefusalReason(&Evidence));
    Evidence.LogonSucceeded = FALSE;
    ok(TermSrvAuthRefusalReason(&Evidence) == TERMSRV_AUTH_ERRINFO_SERVER_DENIED_CONNECTION,
       "Reason 0x%lx for wrong credentials\n", TermSrvAuthRefusalReason(&Evidence));
    Evidence.CredentialsSupplied = FALSE;
    ok(TermSrvAuthRefusalReason(&Evidence) == TERMSRV_AUTH_ERRINFO_SERVER_DENIED_CONNECTION,
       "Reason 0x%lx without credentials\n", TermSrvAuthRefusalReason(&Evidence));

    /* Winlogon's test of SYSTEM\Setup: SetupType nonzero, as a REG_DWORD. */
    ok(!TermSrvAuthSetupKeyRunsSetup(NULL), "Missing key runs Setup\n");
    DeleteTestKey();
    if (RegCreateKeyExW(HKEY_CURRENT_USER, TEST_KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Root, NULL) != ERROR_SUCCESS)
    {
        skip("Cannot create %S\n", TEST_KEY);
        return;
    }
    ok(!TermSrvAuthSetupKeyRunsSetup(Root), "Missing SetupType runs Setup\n");
    SetDword(Root, L"SetupType", 0);
    ok(!TermSrvAuthSetupKeyRunsSetup(Root), "SetupType 0 runs Setup\n");
    SetDword(Root, L"SetupType", 1);
    ok(TermSrvAuthSetupKeyRunsSetup(Root), "SetupType 1 (LiveCD) does not run Setup\n");
    SetDword(Root, L"SetupType", 2);
    ok(TermSrvAuthSetupKeyRunsSetup(Root), "SetupType 2 does not run Setup\n");
    RegSetValueExW(Root, L"SetupType", 0, REG_SZ, (const BYTE *)L"1", sizeof(L"1"));
    ok(!TermSrvAuthSetupKeyRunsSetup(Root), "REG_SZ SetupType runs Setup\n");
    RegCloseKey(Root);
    DeleteTestKey();
}

static VOID
TestCheckCredentials(VOID)
{
    TERMSRV_RDPBCGR_INFO_PACKET Info;
    TERMSRV_AUTH_EVIDENCE Evidence;
    HANDLE Token;

    ZeroMemory(&Info, sizeof(Info));
    TermSrvAuthCheckCredentials(&Info, &Evidence);
    ok(!Evidence.CredentialsSupplied && !Evidence.LogonSucceeded, "No credentials logged on\n");

    /* A blank password is no credential (LimitBlankPasswordUse). */
    wcscpy(Info.UserName, L"Administrator");
    TermSrvAuthCheckCredentials(&Info, &Evidence);
    ok(!Evidence.CredentialsSupplied && !Evidence.LogonSucceeded, "Blank password logged on\n");

    wcscpy(Info.UserName, L"termsrv_no_such_user");
    wcscpy(Info.Password, L"wrong-password");
    if (LogonUserW(Info.UserName, L".", Info.Password, LOGON32_LOGON_INTERACTIVE,
                   LOGON32_PROVIDER_DEFAULT, &Token))
    {
        CloseHandle(Token);
        skip("LogonUserW accepts any credentials on this platform\n");
        return;
    }
    TermSrvAuthCheckCredentials(&Info, &Evidence);
    ok(Evidence.CredentialsSupplied, "Credentials not seen\n");
    ok(!Evidence.LogonSucceeded && !Evidence.RemoteLogonAllowed && !Evidence.ConsoleUserMatches,
       "Unknown user logged on\n");
}

typedef struct _CLAIM_THREAD
{
    TERMSRV_AUTH_SESSION_CLAIM *Claim;
    HANDLE StopEvent;
    BOOL Result;
} CLAIM_THREAD;

static DWORD WINAPI
ClaimThread(
    _In_ LPVOID Parameter)
{
    CLAIM_THREAD *Data = Parameter;

    Data->Result = TermSrvAuthClaimSession(Data->Claim, Data->StopEvent);
    return 0;
}

static HANDLE
StartClaim(
    _Inout_ CLAIM_THREAD *Data,
    _In_ TERMSRV_AUTH_SESSION_CLAIM *Claim,
    _In_ HANDLE StopEvent)
{
    Data->Claim = Claim;
    Data->StopEvent = StopEvent;
    Data->Result = -1;
    return CreateThread(NULL, 0, ClaimThread, Data, 0, NULL);
}

/* #1630: a connection that has not authenticated must never take the session
 * from the connection that holds it; an authenticated one asks the holder to
 * go and gets the session only once the holder let go of it. */
static VOID
TestSessionClaim(VOID)
{
    TERMSRV_AUTH_SESSION_CLAIM A, B, C, D;
    CLAIM_THREAD Data;
    HANDLE Stop, Thread;

    ok(TermSrvAuthSessionInitialize(), "Initialize failed\n");
    Stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    ZeroMemory(&A, sizeof(A));
    ZeroMemory(&B, sizeof(B));
    ZeroMemory(&C, sizeof(C));
    ZeroMemory(&D, sizeof(D));
    A.TakeoverEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    B.TakeoverEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    C.TakeoverEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    D.TakeoverEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    A.Authenticated = TRUE;
    C.Authenticated = TRUE;
    D.Authenticated = TRUE;

    /* Free session: the first client gets it. */
    ok(TermSrvAuthClaimSession(&A, Stop), "A did not get the free session\n");
    ok(A.Held, "A.Held not set\n");
    ok(!TermSrvAuthSessionWanted(&A), "A asked to leave with nobody waiting\n");

    /* An unauthenticated newcomer is refused and leaves the holder alone. */
    ok(!TermSrvAuthClaimSession(&B, Stop), "Unauthenticated B took A's session\n");
    ok(!B.Held, "B.Held set\n");
    ok(!TermSrvAuthSessionWanted(&A), "Unauthenticated B asked A to leave\n");

    /* An authenticated newcomer asks the holder to leave and waits for it. */
    Thread = StartClaim(&Data, &C, Stop);
    ok(WaitForSingleObject(A.TakeoverEvent, 5000) == WAIT_OBJECT_0, "A was not asked to leave\n");
    ok(TermSrvAuthSessionWanted(&A), "A not told the session is wanted\n");
    ok(WaitForSingleObject(Thread, 300) == WAIT_TIMEOUT, "C got the session while A held it\n");
    TermSrvAuthReleaseSession(&A);
    ok(!A.Held, "A.Held still set\n");
    ok(WaitForSingleObject(Thread, 5000) == WAIT_OBJECT_0, "C did not get the released session\n");
    CloseHandle(Thread);
    ok(Data.Result == TRUE && C.Held, "C claim %d, held %d\n", Data.Result, C.Held);
    ok(!TermSrvAuthSessionWanted(&C), "C asked to leave with nobody waiting\n");

    ok(!TermSrvAuthClaimSession(&B, Stop), "Unauthenticated B took C's session\n");
    ok(!TermSrvAuthSessionWanted(&C), "Unauthenticated B asked C to leave\n");

    /* A waiter gives up when the service stops. */
    Thread = StartClaim(&Data, &D, Stop);
    ok(WaitForSingleObject(C.TakeoverEvent, 5000) == WAIT_OBJECT_0, "C was not asked to leave\n");
    SetEvent(Stop);
    ok(WaitForSingleObject(Thread, 5000) == WAIT_OBJECT_0, "D did not give up on stop\n");
    CloseHandle(Thread);
    ok(Data.Result == FALSE && !D.Held, "D claim %d, held %d\n", Data.Result, D.Held);
    ResetEvent(Stop);
    TermSrvAuthReleaseSession(&C);

    /* With nobody connected, an unauthenticated client gets the session
     * (to log on through the logon screen). */
    ok(TermSrvAuthClaimSession(&B, Stop), "Unauthenticated B did not get the free session\n");
    ok(!TermSrvAuthSessionWanted(&B), "B asked to leave with nobody waiting\n");
    TermSrvAuthReleaseSession(&B);

    CloseHandle(A.TakeoverEvent);
    CloseHandle(B.TakeoverEvent);
    CloseHandle(C.TakeoverEvent);
    CloseHandle(D.TakeoverEvent);
    CloseHandle(Stop);
}

START_TEST(RdpAuth)
{
    TestParseInfoPacket();
    TestConfig();
    TestSelectProtocol();
    TestDecide();
    TestSetupConsole();
    TestCheckCredentials();
    TestSessionClaim();
}
