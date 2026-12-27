/*
 * PROJECT:     ReactOS Terminal Services
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Remote Desktop connection policy and logon credential checks
 */

#pragma once

#include <windef.h>
#include <winreg.h>

#include "rdpbcgr.h"

#define TERMSRV_AUTH_SERVER_KEY \
    L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server"
#define TERMSRV_AUTH_WINSTATION_KEY \
    L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server\\WinStations\\RDP-Tcp"
#define TERMSRV_AUTH_POLICY_KEY \
    L"SOFTWARE\\Policies\\Microsoft\\Windows NT\\Terminal Services"

/* ReactOS only, under WinStations\RDP-Tcp: a REG_DWORD that, when 1, gives
 * every client the console without checking its credentials. Off when the
 * value is missing; meant for automated tests on throwaway machines. */
#define TERMSRV_AUTH_NOAUTH_VALUE L"ReactOSAllowUnauthenticated"

/* SecurityLayer values (same as Windows). */
#define TERMSRV_AUTH_SECURITY_LAYER_RDP 0
#define TERMSRV_AUTH_SECURITY_LAYER_NEGOTIATE 1
#define TERMSRV_AUTH_SECURITY_LAYER_TLS 2

/* RDP_NEG_FAILURE failureCode values (MS-RDPBCGR 2.2.1.2.2). */
#define TERMSRV_AUTH_SSL_REQUIRED_BY_SERVER 0x00000001
#define TERMSRV_AUTH_SSL_CERT_NOT_ON_SERVER 0x00000003
#define TERMSRV_AUTH_HYBRID_REQUIRED_BY_SERVER 0x00000005

typedef struct _TERMSRV_AUTH_CONFIG
{
    BOOL DenyConnections;       /* fDenyTSConnections */
    BOOL PromptForPassword;     /* fPromptForPassword */
    BOOL UserAuthentication;    /* UserAuthentication (NLA required) */
    DWORD SecurityLayer;        /* SecurityLayer */
    USHORT PortNumber;          /* PortNumber */
    BOOL AllowUnauthenticated;  /* TERMSRV_AUTH_NOAUTH_VALUE */
} TERMSRV_AUTH_CONFIG;

/* What the server learnt about the client's credentials. */
typedef struct _TERMSRV_AUTH_EVIDENCE
{
    BOOL CredentialsSupplied;   /* a user name and a non-empty password */
    BOOL LogonSucceeded;        /* LogonUser accepted them */
    BOOL RemoteLogonAllowed;    /* Administrators or Remote Desktop Users */
    BOOL ConsoleUserMatches;    /* the unlocked console belongs to that user */
    BOOL ConsoleRunsSetup;      /* nobody is logged on at the console: Winlogon
                                 * runs Setup or the LiveCD shell there */
} TERMSRV_AUTH_EVIDENCE;

typedef enum _TERMSRV_AUTH_DECISION
{
    TermSrvAuthShowLogonScreen = 0,
    TermSrvAuthShowDesktop
} TERMSRV_AUTH_DECISION;

/* Set Error Info PDU reasons (MS-RDPBCGR 2.2.5.1.1) for a refused client
 * (the logon screen could not be shown). */
#define TERMSRV_AUTH_ERRINFO_SERVER_DENIED_CONNECTION 0x00000007
#define TERMSRV_AUTH_ERRINFO_SERVER_INSUFFICIENT_PRIVILEGES 0x00000009
#define TERMSRV_AUTH_SETUP_KEY L"SYSTEM\\Setup"

/* Fills Config from the given keys; each key may be NULL (value missing).
 * Policy values override the server/winstation ones, as on Windows. A
 * missing fDenyTSConnections means connections are denied. */
VOID
TermSrvAuthReadConfig(
    _In_opt_ HKEY ServerKey,
    _In_opt_ HKEY WinStationKey,
    _In_opt_ HKEY PolicyKey,
    _Out_ TERMSRV_AUTH_CONFIG *Config);

/* Reads Config from HKLM. */
VOID
TermSrvAuthLoadConfig(
    _Out_ TERMSRV_AUTH_CONFIG *Config);

/* Picks the security protocol for a Connection Request from those the client
 * requested and the server can provide (AvailableProtocols: PROTOCOL_SSL
 * once it has a certificate, PROTOCOL_HYBRID with CredSSP), like Windows
 * does for its SecurityLayer and UserAuthentication settings: the strongest
 * one both sides have. Returns FALSE when the configuration requires what
 * the client did not offer; *FailureCode is then the RDP_NEG_FAILURE code. */
BOOL
TermSrvAuthSelectProtocol(
    _In_ const TERMSRV_AUTH_CONFIG *Config,
    _In_ ULONG RequestedProtocols,
    _In_ ULONG AvailableProtocols,
    _Out_ ULONG *SelectedProtocol,
    _Out_ ULONG *FailureCode);

TERMSRV_AUTH_DECISION
TermSrvAuthDecide(
    _In_ const TERMSRV_AUTH_CONFIG *Config,
    _In_ const TERMSRV_AUTH_EVIDENCE *Evidence);

/* Verifies the Client Info credentials against the local accounts and checks
 * them against the user logged on at the console. */
VOID
TermSrvAuthCheckCredentials(
    _In_ const TERMSRV_RDPBCGR_INFO_PACKET *InfoPacket,
    _Out_ TERMSRV_AUTH_EVIDENCE *Evidence);

/* TRUE when SetupType under the given SYSTEM\Setup key is nonzero: Winlogon
 * then runs the Setup command line (the LiveCD shell, or GUI setup) as
 * LocalSystem instead of logging anybody on, and cannot lock the console. */
BOOL
TermSrvAuthSetupKeyRunsSetup(
    _In_opt_ HKEY SetupKey);

/* TermSrvAuthSetupKeyRunsSetup for HKLM\SYSTEM\Setup. */
BOOL
TermSrvAuthConsoleRunsSetup(VOID);

/* The Set Error Info reason that tells a refused client why. */
ULONG
TermSrvAuthRefusalReason(
    _In_ const TERMSRV_AUTH_EVIDENCE *Evidence);

/* TRUE when the input desktop of WinSta0 is the user's "Default" desktop,
 * that is, the console is logged on and not locked. */
BOOL
TermSrvAuthConsoleIsUnlocked(VOID);

/* Locks the console (as Win+L does) and waits until the secure desktop is
 * shown. FALSE if the console could not be secured. */
BOOL
TermSrvAuthSecureConsole(VOID);

/* The one session this server shows belongs to one connection at a time.
 * Like Windows, a connection may only take it away from the connection that
 * holds it once its user is authenticated (TermSrvAuthShowDesktop); a
 * connection that has not authenticated gets the session only while nobody
 * holds it, so it can never drop or lock out the user who is connected. */
typedef struct _TERMSRV_AUTH_SESSION_CLAIM
{
    HANDLE TakeoverEvent;       /* manual-reset; set when the session is wanted elsewhere */
    BOOL Authenticated;         /* the connection's user is authenticated */
    BOOL Held;                  /* this connection holds the session */
} TERMSRV_AUTH_SESSION_CLAIM;

/* Called once per process before any claim. */
BOOL
TermSrvAuthSessionInitialize(VOID);

/* Gets the session for Claim. An authenticated claim asks the holder to let
 * go (sets its TakeoverEvent) and waits for it to call
 * TermSrvAuthReleaseSession. FALSE when the claim is not authenticated and
 * another connection holds the session, or when StopEvent is set. */
BOOL
TermSrvAuthClaimSession(
    _Inout_ TERMSRV_AUTH_SESSION_CLAIM *Claim,
    _In_ HANDLE StopEvent);

/* TRUE when another connection is waiting to take the session from Claim. */
BOOL
TermSrvAuthSessionWanted(
    _In_ const TERMSRV_AUTH_SESSION_CLAIM *Claim);

/* Gives the session up (the connection is gone). */
VOID
TermSrvAuthReleaseSession(
    _Inout_ TERMSRV_AUTH_SESSION_CLAIM *Claim);
