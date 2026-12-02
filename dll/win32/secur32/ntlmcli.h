/*
 * PROJECT:     ReactOS Security Support Provider Interface
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     NTLMv2 client message construction (MS-NLMP)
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
