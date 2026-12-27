/*
 * PROJECT:     ReactOS Terminal Services
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Remote Desktop connection policy and logon credential checks
 */

#include <windows.h>
#include <wchar.h>
#include <debug.h>

#include "rdpauth.h"

#define TERMSRV_AUTH_DEFAULT_PORT 3389
#define TERMSRV_AUTH_LOCK_TIMEOUT_MS 15000
#define TERMSRV_AUTH_LOCK_POLL_MS 100
/* LockWorkStation only posts a request to Winlogon. When the secure desktop
 * is already showing (e.g. its Windows Security dialog), there is no desktop
 * switch to wait for, so give Winlogon this long to act on the request. */
#define TERMSRV_AUTH_LOCK_SETTLE_MS 1000

static BOOL
TermSrvAuthQueryDword(
    _In_opt_ HKEY Key,
    _In_z_ PCWSTR Name,
    _Out_ DWORD *Value)
{
    DWORD Type;
    DWORD Data;
    DWORD Size;

    if (Key == NULL)
        return FALSE;

    Size = sizeof(Data);
    if (RegQueryValueExW(Key, Name, NULL, &Type, (LPBYTE)&Data, &Size) != ERROR_SUCCESS ||
        Type != REG_DWORD ||
        Size != sizeof(Data))
    {
        return FALSE;
    }

    *Value = Data;
    return TRUE;
}

/* Policy first, then the machine setting, then the default. */
static DWORD
TermSrvAuthQuerySetting(
    _In_opt_ HKEY PolicyKey,
    _In_opt_ HKEY Key,
    _In_z_ PCWSTR Name,
    _In_ DWORD Default)
{
    DWORD Value;

    if (TermSrvAuthQueryDword(PolicyKey, Name, &Value) ||
        TermSrvAuthQueryDword(Key, Name, &Value))
    {
        return Value;
    }

    return Default;
}

VOID
TermSrvAuthReadConfig(
    _In_opt_ HKEY ServerKey,
    _In_opt_ HKEY WinStationKey,
    _In_opt_ HKEY PolicyKey,
    _Out_ TERMSRV_AUTH_CONFIG *Config)
{
    DWORD Port;

    ZeroMemory(Config, sizeof(*Config));

    Config->DenyConnections =
        TermSrvAuthQuerySetting(PolicyKey, ServerKey, L"fDenyTSConnections", 1) != 0;
    Config->PromptForPassword =
        TermSrvAuthQuerySetting(PolicyKey, WinStationKey, L"fPromptForPassword", 0) != 0;
    Config->UserAuthentication =
        TermSrvAuthQuerySetting(PolicyKey, WinStationKey, L"UserAuthentication", 0) != 0;
    Config->SecurityLayer =
        TermSrvAuthQuerySetting(PolicyKey,
                                WinStationKey,
                                L"SecurityLayer",
                                TERMSRV_AUTH_SECURITY_LAYER_NEGOTIATE);

    Port = TermSrvAuthQuerySetting(NULL, WinStationKey, L"PortNumber", TERMSRV_AUTH_DEFAULT_PORT);
    Config->PortNumber = (Port != 0 && Port <= 0xffff) ? (USHORT)Port : TERMSRV_AUTH_DEFAULT_PORT;

    Config->AllowUnauthenticated =
        TermSrvAuthQuerySetting(NULL, WinStationKey, TERMSRV_AUTH_NOAUTH_VALUE, 0) == 1;
}

VOID
TermSrvAuthLoadConfig(
    _Out_ TERMSRV_AUTH_CONFIG *Config)
{
    HKEY ServerKey = NULL;
    HKEY WinStationKey = NULL;
    HKEY PolicyKey = NULL;

    RegOpenKeyExW(HKEY_LOCAL_MACHINE, TERMSRV_AUTH_SERVER_KEY, 0, KEY_QUERY_VALUE, &ServerKey);
    RegOpenKeyExW(HKEY_LOCAL_MACHINE, TERMSRV_AUTH_WINSTATION_KEY, 0, KEY_QUERY_VALUE, &WinStationKey);
    RegOpenKeyExW(HKEY_LOCAL_MACHINE, TERMSRV_AUTH_POLICY_KEY, 0, KEY_QUERY_VALUE, &PolicyKey);

    TermSrvAuthReadConfig(ServerKey, WinStationKey, PolicyKey, Config);

    if (PolicyKey != NULL)
        RegCloseKey(PolicyKey);
    if (WinStationKey != NULL)
        RegCloseKey(WinStationKey);
    if (ServerKey != NULL)
        RegCloseKey(ServerKey);
}

BOOL
TermSrvAuthSelectProtocol(
    _In_ const TERMSRV_AUTH_CONFIG *Config,
    _In_ ULONG RequestedProtocols,
    _In_ ULONG AvailableProtocols,
    _Out_ ULONG *SelectedProtocol,
    _Out_ ULONG *FailureCode)
{
    ULONG Usable = RequestedProtocols & AvailableProtocols;

    *SelectedProtocol = TermSrvRdpBcgrProtocolStandard;
    *FailureCode = 0;

    /* Network Level Authentication required: CredSSP or nothing. */
    if (Config->UserAuthentication)
    {
        if (Usable & TermSrvRdpBcgrProtocolCredSsp)
        {
            *SelectedProtocol = TermSrvRdpBcgrProtocolCredSsp;
            return TRUE;
        }
        *FailureCode = TERMSRV_AUTH_HYBRID_REQUIRED_BY_SERVER;
        return FALSE;
    }

    /* "RDP Security Layer": standard RDP security whatever the client asks. */
    if (Config->SecurityLayer == TERMSRV_AUTH_SECURITY_LAYER_RDP)
        return TRUE;

    if (Usable & TermSrvRdpBcgrProtocolCredSsp)
    {
        *SelectedProtocol = TermSrvRdpBcgrProtocolCredSsp;
        return TRUE;
    }
    if (Usable & TermSrvRdpBcgrProtocolSsl)
    {
        *SelectedProtocol = TermSrvRdpBcgrProtocolSsl;
        return TRUE;
    }

    /* "Negotiate" falls back to standard RDP security, "SSL (TLS 1.0)"
     * does not. */
    if (Config->SecurityLayer >= TERMSRV_AUTH_SECURITY_LAYER_TLS)
    {
        *FailureCode = (AvailableProtocols & TermSrvRdpBcgrProtocolSsl) ?
                       TERMSRV_AUTH_SSL_REQUIRED_BY_SERVER :
                       TERMSRV_AUTH_SSL_CERT_NOT_ON_SERVER;
        return FALSE;
    }

    return TRUE;
}

TERMSRV_AUTH_DECISION
TermSrvAuthDecide(
    _In_ const TERMSRV_AUTH_CONFIG *Config,
    _In_ const TERMSRV_AUTH_EVIDENCE *Evidence)
{
    BOOL Verified;

    if (Config->AllowUnauthenticated)
        return TermSrvAuthShowDesktop;

    Verified = Evidence->CredentialsSupplied &&
               Evidence->LogonSucceeded &&
               Evidence->RemoteLogonAllowed;

    /* Nobody is logged on at a console that runs Setup (the LiveCD): its
     * desktop is no user's, so the verified credentials of a user allowed to
     * log on remotely are enough. Anybody else -- and everybody under
     * "always prompt for password" -- gets the logon screen Winlogon shows
     * there on request, which returns to the desktop only for such a user. */
    if (Evidence->ConsoleRunsSetup)
    {
        if (Verified && !Config->PromptForPassword)
            return TermSrvAuthShowDesktop;
        return TermSrvAuthShowLogonScreen;
    }

    /* "Always prompt for password": the client's credentials never log on
     * by themselves, the user types them into the logon screen. */
    if (Config->PromptForPassword)
        return TermSrvAuthShowLogonScreen;

    if (Verified && Evidence->ConsoleUserMatches)
        return TermSrvAuthShowDesktop;

    return TermSrvAuthShowLogonScreen;
}

ULONG
TermSrvAuthRefusalReason(
    _In_ const TERMSRV_AUTH_EVIDENCE *Evidence)
{
    /* A valid account without the remote logon right is told it lacks the
     * privilege; missing or wrong credentials only that it was denied. */
    if (Evidence->CredentialsSupplied &&
        Evidence->LogonSucceeded &&
        !Evidence->RemoteLogonAllowed)
    {
        return TERMSRV_AUTH_ERRINFO_SERVER_INSUFFICIENT_PRIVILEGES;
    }

    return TERMSRV_AUTH_ERRINFO_SERVER_DENIED_CONNECTION;
}

BOOL
TermSrvAuthSetupKeyRunsSetup(
    _In_opt_ HKEY SetupKey)
{
    DWORD SetupType;

    /* Winlogon's own test (GetSetupType): a missing or malformed value is 0. */
    return TermSrvAuthQueryDword(SetupKey, L"SetupType", &SetupType) && SetupType != 0;
}

BOOL
TermSrvAuthConsoleRunsSetup(VOID)
{
    HKEY SetupKey;
    BOOL RunsSetup;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, TERMSRV_AUTH_SETUP_KEY, 0,
                      KEY_QUERY_VALUE, &SetupKey) != ERROR_SUCCESS)
    {
        return FALSE;
    }

    RunsSetup = TermSrvAuthSetupKeyRunsSetup(SetupKey);
    RegCloseKey(SetupKey);
    return RunsSetup;
}

static BOOL
TermSrvAuthTokenIsMember(
    _In_ HANDLE Token,
    _In_ DWORD Rid)
{
    SID_IDENTIFIER_AUTHORITY NtAuthority = {SECURITY_NT_AUTHORITY};
    PSID Sid;
    BOOL IsMember;

    if (!AllocateAndInitializeSid(&NtAuthority, 2,
                                  SECURITY_BUILTIN_DOMAIN_RID, Rid,
                                  0, 0, 0, 0, 0, 0, &Sid))
    {
        return FALSE;
    }

    if (!CheckTokenMembership(Token, Sid, &IsMember))
        IsMember = FALSE;

    FreeSid(Sid);
    return IsMember;
}

static PTOKEN_USER
TermSrvAuthQueryTokenUser(
    _In_ HANDLE Token)
{
    PTOKEN_USER User;
    DWORD Length = 0;

    GetTokenInformation(Token, TokenUser, NULL, 0, &Length);
    if (Length == 0)
        return NULL;

    User = HeapAlloc(GetProcessHeap(), 0, Length);
    if (User == NULL)
        return NULL;

    if (!GetTokenInformation(Token, TokenUser, User, Length, &Length))
    {
        HeapFree(GetProcessHeap(), 0, User);
        return NULL;
    }

    return User;
}

/* The desktop and window station helpers below run on a thread of their own:
 * SetThreadDesktop refuses a thread that already owns windows, and the
 * connection thread owns the clipboard window. */
typedef struct _TERMSRV_AUTH_CONSOLE_QUERY
{
    PSID UserSid;
    BOOL Matches;
} TERMSRV_AUTH_CONSOLE_QUERY;

static BOOL
TermSrvAuthUseInteractiveWindowStation(VOID)
{
    static HWINSTA WindowStation = NULL;
    HWINSTA Opened;

    /* Connections are authorized on threads of their own. */
    if (WindowStation == NULL)
    {
        Opened = OpenWindowStationW(L"WinSta0",
                                    FALSE,
                                    WINSTA_ACCESSCLIPBOARD |
                                    WINSTA_READATTRIBUTES |
                                    WINSTA_ENUMDESKTOPS);
        if (Opened == NULL)
            return FALSE;
        if (InterlockedCompareExchangePointer((PVOID *)&WindowStation, Opened, NULL) != NULL)
            CloseWindowStation(Opened);
    }

    return SetProcessWindowStation(WindowStation);
}

static DWORD WINAPI
TermSrvAuthConsoleUserThread(
    _In_ LPVOID Parameter)
{
    TERMSRV_AUTH_CONSOLE_QUERY *Query = Parameter;
    HDESK Desktop;
    HWND Shell;
    DWORD ProcessId = 0;
    HANDLE Process;
    HANDLE Token;
    PTOKEN_USER User;

    Desktop = OpenDesktopW(L"Default", 0, FALSE, DESKTOP_READOBJECTS);
    if (Desktop == NULL)
        return 0;

    if (SetThreadDesktop(Desktop))
    {
        Shell = GetShellWindow();
        if (Shell != NULL)
            GetWindowThreadProcessId(Shell, &ProcessId);
    }

    if (ProcessId != 0)
    {
        Process = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, ProcessId);
        if (Process != NULL)
        {
            if (OpenProcessToken(Process, TOKEN_QUERY, &Token))
            {
                User = TermSrvAuthQueryTokenUser(Token);
                if (User != NULL)
                {
                    Query->Matches = EqualSid(User->User.Sid, Query->UserSid);
                    HeapFree(GetProcessHeap(), 0, User);
                }
                CloseHandle(Token);
            }
            CloseHandle(Process);
        }
    }

    CloseDesktop(Desktop);
    return 0;
}

/* TRUE when the console is unlocked and its shell runs as the token's user. */
static BOOL
TermSrvAuthConsoleBelongsTo(
    _In_ HANDLE Token)
{
    TERMSRV_AUTH_CONSOLE_QUERY Query;
    PTOKEN_USER User;
    HANDLE Thread;

    if (!TermSrvAuthConsoleIsUnlocked())
        return FALSE;

    User = TermSrvAuthQueryTokenUser(Token);
    if (User == NULL)
        return FALSE;

    Query.UserSid = User->User.Sid;
    Query.Matches = FALSE;
    Thread = CreateThread(NULL, 0, TermSrvAuthConsoleUserThread, &Query, 0, NULL);
    if (Thread != NULL)
    {
        WaitForSingleObject(Thread, INFINITE);
        CloseHandle(Thread);
    }

    HeapFree(GetProcessHeap(), 0, User);
    return Query.Matches;
}

VOID
TermSrvAuthCheckCredentials(
    _In_ const TERMSRV_RDPBCGR_INFO_PACKET *InfoPacket,
    _Out_ TERMSRV_AUTH_EVIDENCE *Evidence)
{
    WCHAR UserName[TERMSRV_RDPBCGR_INFO_MAX_FIELD_CHARS];
    WCHAR Domain[TERMSRV_RDPBCGR_INFO_MAX_FIELD_CHARS];
    WCHAR Password[TERMSRV_RDPBCGR_INFO_MAX_FIELD_CHARS];
    HANDLE Token;
    HANDLE ImpersonationToken;

    ZeroMemory(Evidence, sizeof(*Evidence));

    /* Accounts with a blank password cannot log on remotely
     * (LimitBlankPasswordUse), so an empty password is no credential. */
    if (InfoPacket->UserName[0] == UNICODE_NULL ||
        InfoPacket->Password[0] == UNICODE_NULL)
    {
        return;
    }

    Evidence->CredentialsSupplied = TRUE;

    CopyMemory(UserName, InfoPacket->UserName, sizeof(UserName));
    CopyMemory(Domain, InfoPacket->Domain, sizeof(Domain));
    CopyMemory(Password, InfoPacket->Password, sizeof(Password));
    UserName[ARRAYSIZE(UserName) - 1] = UNICODE_NULL;
    Domain[ARRAYSIZE(Domain) - 1] = UNICODE_NULL;
    Password[ARRAYSIZE(Password) - 1] = UNICODE_NULL;

    /* No domain: a local account, unless the user name is a UPN. */
    if (LogonUserW(UserName,
                   Domain[0] != UNICODE_NULL ? Domain :
                       (wcschr(UserName, L'@') != NULL ? NULL : L"."),
                   Password,
                   LOGON32_LOGON_INTERACTIVE,
                   LOGON32_PROVIDER_DEFAULT,
                   &Token))
    {
        Evidence->LogonSucceeded = TRUE;

        /* Remote logon is for Administrators and Remote Desktop Users, the
         * holders of SeRemoteInteractiveLogonRight on a default Windows. */
        if (DuplicateToken(Token, SecurityIdentification, &ImpersonationToken))
        {
            Evidence->RemoteLogonAllowed =
                TermSrvAuthTokenIsMember(ImpersonationToken, DOMAIN_ALIAS_RID_ADMINS) ||
                TermSrvAuthTokenIsMember(ImpersonationToken, DOMAIN_ALIAS_RID_REMOTE_DESKTOP_USERS);
            CloseHandle(ImpersonationToken);
        }

        Evidence->ConsoleUserMatches = TermSrvAuthConsoleBelongsTo(Token);
        CloseHandle(Token);
    }

    SecureZeroMemory(Password, sizeof(Password));
}

static BOOL
TermSrvAuthQueryInputDesktopName(
    _Out_writes_(NameChars) PWSTR Name,
    _In_ DWORD NameChars)
{
    HDESK Desktop;
    DWORD Needed;
    BOOL Ret;

    Name[0] = UNICODE_NULL;
    if (!TermSrvAuthUseInteractiveWindowStation())
        return FALSE;

    Desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (Desktop == NULL)
        return FALSE;

    Ret = GetUserObjectInformationW(Desktop, UOI_NAME, Name, NameChars * sizeof(WCHAR), &Needed);
    Name[NameChars - 1] = UNICODE_NULL;
    CloseDesktop(Desktop);
    return Ret;
}

BOOL
TermSrvAuthConsoleIsUnlocked(VOID)
{
    WCHAR Name[64];

    return TermSrvAuthQueryInputDesktopName(Name, ARRAYSIZE(Name)) &&
           _wcsicmp(Name, L"Default") == 0;
}

static DWORD WINAPI
TermSrvAuthLockThread(
    _In_ LPVOID Parameter)
{
    HDESK Desktop;
    BOOL *Locked = Parameter;

    /* LockWorkStation acts only for a thread on the input desktop. */
    Desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS);
    if (Desktop == NULL)
        return 0;

    if (SetThreadDesktop(Desktop))
        *Locked = LockWorkStation();

    CloseDesktop(Desktop);
    return 0;
}

BOOL
TermSrvAuthSecureConsole(VOID)
{
    WCHAR Name[64];
    HANDLE Thread;
    BOOL Requested = FALSE;
    BOOL WasSecure;
    DWORD Waited;

    if (!TermSrvAuthQueryInputDesktopName(Name, ARRAYSIZE(Name)))
        return FALSE;

    WasSecure = (_wcsicmp(Name, L"Winlogon") == 0);

    /* Lock whatever the input desktop is: Winlogon ignores the request while
     * nobody is logged on or the console is already locked, and it locks
     * the console when the Windows Security dialog of a logged-on user is
     * showing (whose Cancel would otherwise return to the desktop). */
    Thread = CreateThread(NULL, 0, TermSrvAuthLockThread, &Requested, 0, NULL);
    if (Thread == NULL)
        return FALSE;
    WaitForSingleObject(Thread, INFINITE);
    CloseHandle(Thread);

    if (WasSecure)
    {
        Sleep(TERMSRV_AUTH_LOCK_SETTLE_MS);
        return TermSrvAuthQueryInputDesktopName(Name, ARRAYSIZE(Name)) &&
               _wcsicmp(Name, L"Winlogon") == 0;
    }

    if (!Requested)
        return FALSE;

    for (Waited = 0; Waited < TERMSRV_AUTH_LOCK_TIMEOUT_MS; Waited += TERMSRV_AUTH_LOCK_POLL_MS)
    {
        if (TermSrvAuthQueryInputDesktopName(Name, ARRAYSIZE(Name)) &&
            _wcsicmp(Name, L"Winlogon") == 0)
        {
            return TRUE;
        }
        Sleep(TERMSRV_AUTH_LOCK_POLL_MS);
    }

    return FALSE;
}

static CRITICAL_SECTION TermSrvAuthSessionLock;
static HANDLE TermSrvAuthSessionReleased;
static TERMSRV_AUTH_SESSION_CLAIM *TermSrvAuthSessionHolder;

BOOL
TermSrvAuthSessionInitialize(VOID)
{
    ASSERT(TermSrvAuthSessionReleased == NULL);

    TermSrvAuthSessionReleased = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (TermSrvAuthSessionReleased == NULL)
        return FALSE;

    InitializeCriticalSection(&TermSrvAuthSessionLock);
    return TRUE;
}

BOOL
TermSrvAuthClaimSession(
    _Inout_ TERMSRV_AUTH_SESSION_CLAIM *Claim,
    _In_ HANDLE StopEvent)
{
    HANDLE Handles[2];

    ASSERT(TermSrvAuthSessionReleased != NULL);
    ASSERT(Claim->TakeoverEvent != NULL);
    ASSERT(!Claim->Held);

    Handles[0] = TermSrvAuthSessionReleased;
    Handles[1] = StopEvent;

    for (;;)
    {
        EnterCriticalSection(&TermSrvAuthSessionLock);

        if (TermSrvAuthSessionHolder == NULL)
        {
            ResetEvent(Claim->TakeoverEvent);
            Claim->Held = TRUE;
            TermSrvAuthSessionHolder = Claim;
            LeaveCriticalSection(&TermSrvAuthSessionLock);
            return TRUE;
        }

        if (!Claim->Authenticated)
        {
            LeaveCriticalSection(&TermSrvAuthSessionLock);
            return FALSE;
        }

        /* The holder releases under the lock, so the event cannot be set
         * for it before this reset. Several waiters may race for the
         * session once it is free; the losers ask the winner in turn, so
         * the connection that authenticated last ends up with it. */
        ResetEvent(TermSrvAuthSessionReleased);
        SetEvent(TermSrvAuthSessionHolder->TakeoverEvent);
        LeaveCriticalSection(&TermSrvAuthSessionLock);

        if (WaitForMultipleObjects(2, Handles, FALSE, INFINITE) != WAIT_OBJECT_0)
            return FALSE;
    }
}

BOOL
TermSrvAuthSessionWanted(
    _In_ const TERMSRV_AUTH_SESSION_CLAIM *Claim)
{
    ASSERT(Claim->Held);
    return WaitForSingleObject(Claim->TakeoverEvent, 0) == WAIT_OBJECT_0;
}

VOID
TermSrvAuthReleaseSession(
    _Inout_ TERMSRV_AUTH_SESSION_CLAIM *Claim)
{
    EnterCriticalSection(&TermSrvAuthSessionLock);
    ASSERT(Claim->Held && TermSrvAuthSessionHolder == Claim);
    TermSrvAuthSessionHolder = NULL;
    Claim->Held = FALSE;
    SetEvent(TermSrvAuthSessionReleased);
    LeaveCriticalSection(&TermSrvAuthSessionLock);
}
