/*
 * PROJECT:     ReactOS Security Support Provider Interface
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     NTLMv2 messages of the client and the server (MS-NLMP)
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#pragma once

typedef struct _NTLMCLI_CREDS
{
    PCWSTR User;
    ULONG UserLength;       /* in characters */
    PCWSTR Domain;
    ULONG DomainLength;     /* in characters */
    PCWSTR Password;
    ULONG PasswordLength;   /* in characters */
} NTLMCLI_CREDS, *PNTLMCLI_CREDS;

ULONG
NtlmCliNegotiateFlags(
    _In_ ULONG ContextReq);

SECURITY_STATUS
NtlmCliBuildNegotiate(
    _In_ ULONG Flags,
    _Out_writes_bytes_to_(*OutLength, *OutLength) PBYTE Out,
    _Inout_ PULONG OutLength);

SECURITY_STATUS
NtlmCliBuildAuthenticate(
    _In_ const NTLMCLI_CREDS *Creds,
    _In_opt_ PCWSTR TargetName,
    _In_ ULONG ClientFlags,
    _In_reads_bytes_(NegotiateLength) const BYTE *Negotiate,
    _In_ ULONG NegotiateLength,
    _In_reads_bytes_(ChallengeLength) const BYTE *Challenge,
    _In_ ULONG ChallengeLength,
    _Out_writes_bytes_to_(*OutLength, *OutLength) PBYTE Out,
    _Inout_ PULONG OutLength,
    _Out_ PULONG NegotiatedFlags,
    _Out_writes_bytes_(16) PBYTE ExportedSessionKey);

/* Server side: the CHALLENGE_MESSAGE answering a NEGOTIATE_MESSAGE, for a
 * stand-alone server (the computer is the target). */
SECURITY_STATUS
NtlmSrvBuildChallenge(
    _In_reads_bytes_(NegotiateLength) const BYTE *Negotiate,
    _In_ ULONG NegotiateLength,
    _In_reads_bytes_(8) const BYTE *ServerChallenge,
    _Out_writes_bytes_to_(*OutLength, *OutLength) PBYTE Out,
    _Inout_ PULONG OutLength,
    _Out_ PULONG Flags);

typedef struct _NTLMSRV_AUTHENTICATE
{
    ULONG Flags;
    WCHAR User[257];
    WCHAR Domain[257];
    WCHAR Workstation[257];
    ULONG UserLength;           /* in characters */
    ULONG DomainLength;
    ULONG WorkstationLength;
    const BYTE *LmResponse;
    ULONG LmLength;
    const BYTE *NtResponse;
    ULONG NtLength;
    const BYTE *EncryptedKey;
    ULONG EncryptedKeyLength;
    BOOL HasMic;
    BOOL Anonymous;
} NTLMSRV_AUTHENTICATE, *PNTLMSRV_AUTHENTICATE;

/* The fields of an AUTHENTICATE_MESSAGE; the pointers point into Msg */
SECURITY_STATUS
NtlmSrvParseAuthenticate(
    _In_reads_bytes_(Length) const BYTE *Msg,
    _In_ ULONG Length,
    _In_ ULONG ServerFlags,
    _Out_ PNTLMSRV_AUTHENTICATE Auth);

/* Once the LSA checked the response and gave its session base key: the
 * exported session key, after checking the MIC of the three messages */
SECURITY_STATUS
NtlmSrvFinishAuthenticate(
    _In_ const NTLMSRV_AUTHENTICATE *Auth,
    _In_reads_bytes_(8) const BYTE *ServerChallenge,
    _In_reads_bytes_(16) const BYTE *SessionBaseKey,
    _In_reads_bytes_(NegotiateLength) const BYTE *Negotiate,
    _In_ ULONG NegotiateLength,
    _In_reads_bytes_(ChallengeLength) const BYTE *Challenge,
    _In_ ULONG ChallengeLength,
    _In_reads_bytes_(AuthenticateLength) const BYTE *Authenticate,
    _In_ ULONG AuthenticateLength,
    _Out_writes_bytes_(16) PBYTE ExportedSessionKey);
