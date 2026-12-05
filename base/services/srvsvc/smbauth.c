/*
 * PROJECT:     ReactOS Server Service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SMB session authentication through the LSA (MSV1_0 network logon)
 * COPYRIGHT:   Copyright 2026 Kreijstal
 *
 * libsmb2 parses the NTLMSSP messages; the challenge/response itself is
 * checked by msv1_0 against the SAM, the way the Windows NTLM package does
 * for srv2.sys.  The logon yields a network token, which the engine
 * impersonates for file access, and the NTLM session base key, from which
 * the SMB2 signing keys are derived.
 */

#include "smbsrv.h"

BOOLEAN WINAPI SystemFunction036(PVOID Buffer, ULONG Length);

int
SmbAuthChallenge(uint8_t Challenge[8])
{
    return SystemFunction036(Challenge, 8) ? 0 : -1;
}

/* The ANONYMOUS LOGON token a null session runs under */
NTSTATUS
SmbAuthAnonymous(PHANDLE Token)
{
    HANDLE Saved = NULL;
    NTSTATUS Status = STATUS_SUCCESS;

    *Token = NULL;
    OpenThreadToken(GetCurrentThread(), TOKEN_IMPERSONATE, TRUE, &Saved);
    if (!ImpersonateAnonymousToken(GetCurrentThread()))
    {
        if (Saved != NULL)
            CloseHandle(Saved);
        return STATUS_ACCESS_DENIED;
    }
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_ALL_ACCESS, TRUE, Token))
        Status = STATUS_ACCESS_DENIED;
    /* back to the caller's identity */
    SetThreadToken(NULL, Saved);
    if (Saved != NULL)
        CloseHandle(Saved);
    return Status;
}

#ifdef SMBSRV_HOST_TEST

NTSTATUS
SmbAuthNetworkLogon(const char *User, const char *Domain, const char *Workstation,
                    const uint8_t Challenge[8],
                    const uint8_t *LmResponse, uint32_t LmLength,
                    const uint8_t *NtResponse, uint32_t NtLength,
                    uint8_t SessionKey[16], PHANDLE Token)
{
    return STATUS_NOT_IMPLEMENTED;
}

#else

static HANDLE LsaHandle;
static ULONG Msv1_0PackageId;
static BOOL LsaConnected;

static NTSTATUS
SmbAuthConnect(VOID)
{
    LSA_STRING ProcessName, PackageName;
    LSA_OPERATIONAL_MODE Mode;
    NTSTATUS Status;

    if (LsaConnected)
        return STATUS_SUCCESS;

    RtlInitAnsiString((PANSI_STRING)&ProcessName, "LanmanServer");
    Status = LsaRegisterLogonProcess(&ProcessName, &LsaHandle, &Mode);
    if (!NT_SUCCESS(Status))
        return Status;

    RtlInitAnsiString((PANSI_STRING)&PackageName, MSV1_0_PACKAGE_NAME);
    Status = LsaLookupAuthenticationPackage(LsaHandle, &PackageName, &Msv1_0PackageId);
    if (!NT_SUCCESS(Status))
    {
        LsaDeregisterLogonProcess(LsaHandle);
        LsaHandle = NULL;
        return Status;
    }
    LsaConnected = TRUE;
    return STATUS_SUCCESS;
}

/* Append a UTF-8 string as UTF-16 to the logon buffer */
static void
SmbAuthPutString(PUNICODE_STRING String, const char *Utf8, PBYTE *Cursor)
{
    int Chars = MultiByteToWideChar(CP_UTF8, 0, Utf8, -1, (PWSTR)*Cursor, 256);

    if (Chars <= 0)
    {
        ((PWSTR)*Cursor)[0] = UNICODE_NULL;
        Chars = 1;
    }
    String->Buffer = (PWSTR)*Cursor;
    String->Length = (USHORT)((Chars - 1) * sizeof(WCHAR));
    String->MaximumLength = (USHORT)(Chars * sizeof(WCHAR));
    *Cursor += Chars * sizeof(WCHAR);
}

NTSTATUS
SmbAuthNetworkLogon(const char *User, const char *Domain, const char *Workstation,
                    const uint8_t Challenge[8],
                    const uint8_t *LmResponse, uint32_t LmLength,
                    const uint8_t *NtResponse, uint32_t NtLength,
                    uint8_t SessionKey[16], PHANDLE Token)
{
    PMSV1_0_LM20_LOGON Logon;
    PMSV1_0_LM20_LOGON_PROFILE Profile = NULL;
    LSA_STRING Origin;
    TOKEN_SOURCE Source;
    QUOTA_LIMITS Quotas;
    LUID LogonId;
    ULONG ProfileLength = 0, Size;
    NTSTATUS Status, SubStatus = STATUS_SUCCESS;
    static const uint8_t Zero[16] = { 0 };
    BOOL ClientChallenge;
    PBYTE Cursor;

    *Token = NULL;
    if (*User == '\0')
        return STATUS_LOGON_FAILURE;    /* no anonymous sessions */
    if (NtLength > 0xFFFF || LmLength > 0xFFFF)
        return STATUS_INVALID_PARAMETER;

    Status = SmbAuthConnect();
    if (!NT_SUCCESS(Status))
        return Status;

    Size = sizeof(MSV1_0_LM20_LOGON) + 3 * 256 * sizeof(WCHAR) + NtLength + LmLength;
    Logon = calloc(1, Size);
    if (Logon == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Cursor = (PBYTE)(Logon + 1);
    Logon->MessageType = MsV1_0NetworkLogon;
    SmbAuthPutString(&Logon->LogonDomainName, Domain, &Cursor);
    SmbAuthPutString(&Logon->UserName, User, &Cursor);
    SmbAuthPutString(&Logon->Workstation, Workstation, &Cursor);
    memcpy(Logon->ChallengeToClient, Challenge, MSV1_0_CHALLENGE_LENGTH);

    Logon->CaseSensitiveChallengeResponse.Buffer = (PCHAR)Cursor;
    Logon->CaseSensitiveChallengeResponse.Length = (USHORT)NtLength;
    Logon->CaseSensitiveChallengeResponse.MaximumLength = (USHORT)NtLength;
    memcpy(Cursor, NtResponse, NtLength);
    Cursor += NtLength;

    Logon->CaseInsensitiveChallengeResponse.Buffer = (PCHAR)Cursor;
    Logon->CaseInsensitiveChallengeResponse.Length = (USHORT)LmLength;
    Logon->CaseInsensitiveChallengeResponse.MaximumLength = (USHORT)LmLength;
    memcpy(Cursor, LmResponse, LmLength);
    Cursor += LmLength;

    Logon->ParameterControl = MSV1_0_ALLOW_SERVER_TRUST_ACCOUNT |
                              MSV1_0_ALLOW_WORKSTATION_TRUST_ACCOUNT;
    /* NTLMv1 with extended session security: the LM field is the client
     * challenge padded with zeros [MS-NLMP 3.3.1] */
    ClientChallenge = NtLength == 24 && LmLength == 24 &&
                      !memcmp(LmResponse + 8, Zero, sizeof(Zero));
    if (ClientChallenge)
        Logon->ParameterControl |= MSV1_0_USE_CLIENT_CHALLENGE;

    RtlInitAnsiString((PANSI_STRING)&Origin, "LanmanServer");
    memcpy(Source.SourceName, "LmServer", TOKEN_SOURCE_LENGTH);
    AllocateLocallyUniqueId(&Source.SourceIdentifier);

    Status = LsaLogonUser(LsaHandle, &Origin, Network, Msv1_0PackageId,
                          Logon, (ULONG)(Cursor - (PBYTE)Logon), NULL, &Source,
                          (PVOID *)&Profile, &ProfileLength, &LogonId, Token,
                          &Quotas, &SubStatus);
    free(Logon);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Profile == NULL || ProfileLength < sizeof(MSV1_0_LM20_LOGON_PROFILE) ||
        Profile->MessageType != MsV1_0Lm20LogonProfile)
    {
        /* no session key, so no signing: refuse rather than half-work */
        if (Profile != NULL)
            LsaFreeReturnBuffer(Profile);
        CloseHandle(*Token);
        *Token = NULL;
        return STATUS_NO_USER_SESSION_KEY;
    }

    memcpy(SessionKey, Profile->UserSessionKey, MSV1_0_USER_SESSION_KEY_LENGTH);
    LsaFreeReturnBuffer(Profile);
    if (ClientChallenge)
    {
        /* KXKEY = HMAC_MD5(SessionBaseKey, ServerChallenge || LmChallengeResponse[0..7]) */
        uint8_t Data[16], Key[16];

        memcpy(Data, Challenge, 8);
        memcpy(Data + 8, LmResponse, 8);
        memcpy(Key, SessionKey, 16);
        smb2_hmac_md5(Data, sizeof(Data), Key, sizeof(Key), SessionKey);
    }
    return STATUS_SUCCESS;
}

#endif /* SMBSRV_HOST_TEST */
