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
                                 * runs Setup or the LiveCD shell there and has
                                 * no logon screen it could show */
} TERMSRV_AUTH_EVIDENCE;

typedef enum _TERMSRV_AUTH_DECISION
{
    TermSrvAuthShowLogonScreen = 0,
    TermSrvAuthShowDesktop,
    TermSrvAuthRefuse           /* no logon screen to show: disconnect */
} TERMSRV_AUTH_DECISION;

/* Set Error Info PDU reasons (MS-RDPBCGR 2.2.5.1.1) for a refused client. */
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
