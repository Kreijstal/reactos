/*
 * PROJECT:     ReactOS Security Support Provider Interface
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     NTLMv2 messages of the client and the server (MS-NLMP)
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "precomp.h"

#include <ntsecapi.h>

#include "ntlmcli.h"

#include <wine/debug.h>
WINE_DEFAULT_DEBUG_CHANNEL(ntlm);

/* advapi32 / ntdll exports */
typedef struct
{
    unsigned int buf[4];
    unsigned int i[2];
    unsigned char in[64];
    unsigned char digest[16];
} NTLMCLI_MD4_CTX;

VOID WINAPI MD4Init(NTLMCLI_MD4_CTX *ctx);
VOID WINAPI MD4Update(NTLMCLI_MD4_CTX *ctx, const unsigned char *buf, unsigned int len);
VOID WINAPI MD4Final(NTLMCLI_MD4_CTX *ctx);

#define NTLMSSP_NEGOTIATE_VERSION                   0x02000000

#define NTLM_MESSAGE_NEGOTIATE      1
#define NTLM_MESSAGE_CHALLENGE      2
#define NTLM_MESSAGE_AUTHENTICATE   3

#define NTLM_NEGOTIATE_SIZE         40  /* with Version */
#define NTLM_CHALLENGE_MIN_SIZE     32
#define NTLM_AUTHENTICATE_SIZE      88  /* with Version and MIC */
#define NTLM_AUTHENTICATE_MIC       72

#define NTLM_CHALLENGE_SIZE         56  /* with TargetInfo and Version */

#define MsvAvEOL                0
#define MsvAvNbComputerName     1
#define MsvAvNbDomainName       2
#define MsvAvDnsComputerName    3
#define MsvAvDnsDomainName      4
#define MsvAvFlags              6
#define MsvAvTimestamp          7
#define MsvAvTargetName         9
#define MsvAvChannelBindings    10

#define MSV_AV_FLAG_MIC_PRESENT 0x00000002

static const BYTE NtlmSignature[8] = { 'N','T','L','M','S','S','P',0 };

static void
PutUShort(PBYTE p, USHORT v)
{
    p[0] = (BYTE)v;
    p[1] = (BYTE)(v >> 8);
}

static void
PutULong(PBYTE p, ULONG v)
{
    p[0] = (BYTE)v;
    p[1] = (BYTE)(v >> 8);
    p[2] = (BYTE)(v >> 16);
    p[3] = (BYTE)(v >> 24);
}

static USHORT
GetUShort(const BYTE *p)
{
    return (USHORT)(p[0] | (p[1] << 8));
}

static ULONG
GetULong(const BYTE *p)
{
    return (ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) | ((ULONG)p[3] << 24);
}

static void
PutFields(PBYTE p, USHORT Length, ULONG Offset)
{
    PutUShort(p, Length);
    PutUShort(p + 2, Length);
    PutULong(p + 4, Offset);
}

static void
PutVersion(PBYTE p)
{
    RTL_OSVERSIONINFOW Version;

    Version.dwOSVersionInfoSize = sizeof(Version);
    if (!NT_SUCCESS(RtlGetVersion(&Version)))
        ZeroMemory(&Version, sizeof(Version));

    p[0] = (BYTE)Version.dwMajorVersion;
    p[1] = (BYTE)Version.dwMinorVersion;
    PutUShort(p + 2, (USHORT)Version.dwBuildNumber);
    p[4] = p[5] = p[6] = 0;
    p[7] = 0x0F; /* NTLMSSP_REVISION_W2K3 */
}

static void
HmacMd5(const BYTE *Key, ULONG KeyLength,
        const BYTE *Data1, ULONG Length1,
        const BYTE *Data2, ULONG Length2,
        PBYTE Digest)
{
    HMAC_MD5_CTX Ctx;

    HMACMD5Init(&Ctx, Key, KeyLength);
    if (Length1)
        HMACMD5Update(&Ctx, Data1, Length1);
    if (Length2)
        HMACMD5Update(&Ctx, Data2, Length2);
    HMACMD5Final(&Ctx, Digest);
}

ULONG
NtlmCliNegotiateFlags(
    _In_ ULONG ContextReq)
{
    ULONG Flags;

    Flags = NTLMSSP_NEGOTIATE_UNICODE |
            NTLMSSP_NEGOTIATE_OEM |
            NTLMSSP_REQUEST_TARGET |
            NTLMSSP_NEGOTIATE_NTLM |
            NTLMSSP_NEGOTIATE_ALWAYS_SIGN |
            NTLMSSP_NEGOTIATE_NTLM2 |
            NTLMSSP_NEGOTIATE_VERSION |
            NTLMSSP_NEGOTIATE_128 |
            NTLMSSP_NEGOTIATE_KEY_EXCHANGE |
            NTLMSSP_NEGOTIATE_56;

    if (ContextReq & (ISC_REQ_INTEGRITY | ISC_REQ_REPLAY_DETECT |
                      ISC_REQ_SEQUENCE_DETECT | ISC_REQ_CONFIDENTIALITY))
    {
        Flags |= NTLMSSP_NEGOTIATE_SIGN;
    }
    if (ContextReq & ISC_REQ_CONFIDENTIALITY)
        Flags |= NTLMSSP_NEGOTIATE_SEAL;
    if (ContextReq & ISC_REQ_DATAGRAM)
        Flags |= NTLMSSP_NEGOTIATE_DATAGRAM_STYLE;

    return Flags;
}

SECURITY_STATUS
NtlmCliBuildNegotiate(
    _In_ ULONG Flags,
    _Out_writes_bytes_to_(*OutLength, *OutLength) PBYTE Out,
    _Inout_ PULONG OutLength)
{
    if (*OutLength < NTLM_NEGOTIATE_SIZE)
        return SEC_E_BUFFER_TOO_SMALL;

    ZeroMemory(Out, NTLM_NEGOTIATE_SIZE);
    memcpy(Out, NtlmSignature, sizeof(NtlmSignature));
    PutULong(Out + 8, NTLM_MESSAGE_NEGOTIATE);
    PutULong(Out + 12, Flags);
    PutFields(Out + 16, 0, NTLM_NEGOTIATE_SIZE); /* DomainNameFields */
    PutFields(Out + 24, 0, NTLM_NEGOTIATE_SIZE); /* WorkstationFields */
    PutVersion(Out + 32);

    *OutLength = NTLM_NEGOTIATE_SIZE;
    return SEC_I_CONTINUE_NEEDED;
}

/* Validates a (Len, MaxLen, Offset) field against the message bounds */
static BOOL
GetPayload(const BYTE *Msg, ULONG MsgLength, ULONG FieldOffset,
           const BYTE **Data, ULONG *DataLength)
{
    ULONG Length = GetUShort(Msg + FieldOffset);
    ULONG Offset = GetULong(Msg + FieldOffset + 4);

    if (Length == 0)
    {
        *Data = NULL;
        *DataLength = 0;
        return TRUE;
    }
    if (Offset > MsgLength || Length > MsgLength - Offset)
        return FALSE;

    *Data = Msg + Offset;
    *DataLength = Length;
    return TRUE;
}

/* Copies a UTF-16 string into the payload in the negotiated encoding */
static ULONG
EncodeString(PCWSTR Str, ULONG Length, BOOL Unicode, PBYTE Out)
{
    ULONG i;

    if (!Length)
        return 0;

    if (Unicode)
    {
        if (Out)
        {
            for (i = 0; i < Length; i++)
                PutUShort(Out + i * 2, Str[i]);
        }
        return Length * sizeof(WCHAR);
    }

    return WideCharToMultiByte(CP_OEMCP, 0, Str, Length, (LPSTR)Out,
                               Out ? 0x7FFFFFFF : 0, NULL, NULL);
}

/* NTOWFv2: HMAC_MD5(MD4(UNICODE(Passwd)), UNICODE(Uppercase(User) + UserDom)) */
static SECURITY_STATUS
ComputeNtowfV2(const NTLMCLI_CREDS *Creds, PBYTE ResponseKey)
{
    NTLMCLI_MD4_CTX Md4;
    PBYTE Buffer;
    ULONG i, Size;

    Size = (Creds->UserLength + Creds->DomainLength) * sizeof(WCHAR);
    Buffer = HeapAlloc(GetProcessHeap(), 0, Size + sizeof(WCHAR));
    if (!Buffer)
        return SEC_E_INSUFFICIENT_MEMORY;

    MD4Init(&Md4);
    for (i = 0; i < Creds->PasswordLength; i++)
    {
        BYTE Ch[2];
        PutUShort(Ch, Creds->Password[i]);
        MD4Update(&Md4, Ch, 2);
    }
    MD4Final(&Md4);

    for (i = 0; i < Creds->UserLength; i++)
        PutUShort(Buffer + i * 2, RtlUpcaseUnicodeChar(Creds->User[i]));
    for (i = 0; i < Creds->DomainLength; i++)
        PutUShort(Buffer + (Creds->UserLength + i) * 2, Creds->Domain[i]);

    HmacMd5(Md4.digest, 16, Buffer, Size, NULL, 0, ResponseKey);

    SecureZeroMemory(&Md4, sizeof(Md4));
    HeapFree(GetProcessHeap(), 0, Buffer);
    return SEC_E_OK;
}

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
    _Out_writes_bytes_(16) PBYTE ExportedSessionKey)
{
    SECURITY_STATUS Status;
    ULONG ServerFlags, Flags;
    const BYTE *ServerChallenge;
    const BYTE *TargetInfo;
    ULONG TargetInfoLength;
    const BYTE *Timestamp = NULL;
    ULONG AvFlags = 0;
    BOOL HaveTimestamp, Unicode;
    BYTE ResponseKey[16], NtProofStr[16], SessionBaseKey[16];
    BYTE ClientChallenge[8], TimeBuffer[8];
    PBYTE Blob = NULL, p;
    ULONG BlobLength, TargetNameLength, Pos;
    ULONG LmLength, NtLength, DomainLength, UserLength, WksLength, KeyLength;
    ULONG Offset, Total;
    WCHAR Workstation[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD WorkstationLength = ARRAYSIZE(Workstation);
    FILETIME Now;
    arc4_info Rc4;

    *NegotiatedFlags = 0;

    /* Parse the CHALLENGE_MESSAGE */
    if (ChallengeLength < NTLM_CHALLENGE_MIN_SIZE ||
        memcmp(Challenge, NtlmSignature, sizeof(NtlmSignature)) ||
        GetULong(Challenge + 8) != NTLM_MESSAGE_CHALLENGE)
    {
        WARN("Not a CHALLENGE_MESSAGE\n");
        return SEC_E_INVALID_TOKEN;
    }

    ServerFlags = GetULong(Challenge + 20);
    ServerChallenge = Challenge + 24;

    TargetInfo = NULL;
    TargetInfoLength = 0;
    if ((ServerFlags & NTLMSSP_NEGOTIATE_TARGET_INFO) && ChallengeLength >= 48)
    {
        if (!GetPayload(Challenge, ChallengeLength, 40, &TargetInfo, &TargetInfoLength))
            return SEC_E_INVALID_TOKEN;
    }

    /* Walk the AV pairs; they must be well formed and end with MsvAvEOL */
    for (Pos = 0; Pos + 4 <= TargetInfoLength; )
    {
        USHORT AvId = GetUShort(TargetInfo + Pos);
        USHORT AvLen = GetUShort(TargetInfo + Pos + 2);

        if (Pos + 4 + AvLen > TargetInfoLength)
            return SEC_E_INVALID_TOKEN;
        if (AvId == MsvAvEOL)
            break;
        if (AvId == MsvAvTimestamp && AvLen == 8)
            Timestamp = TargetInfo + Pos + 4;
        if (AvId == MsvAvFlags && AvLen == 4)
            AvFlags = GetULong(TargetInfo + Pos + 4);
        Pos += 4 + AvLen;
    }
    /* Only the pairs before MsvAvEOL are kept */
    TargetInfoLength = min(Pos, TargetInfoLength);
    HaveTimestamp = (Timestamp != NULL);

    /* The client keeps only what it asked for, plus the server's target information */
    Flags = ServerFlags & (ClientFlags |
                           NTLMSSP_NEGOTIATE_TARGET_INFO |
                           NTLMSSP_NEGOTIATE_TARGET_TYPE_DOMAIN |
                           NTLMSSP_NEGOTIATE_TARGET_TYPE_SERVER);
    if (Flags & NTLMSSP_NEGOTIATE_UNICODE)
        Flags &= ~NTLMSSP_NEGOTIATE_OEM;
    Unicode = (Flags & NTLMSSP_NEGOTIATE_UNICODE) != 0;
    /* Version is always sent by this client */
    Flags |= NTLMSSP_NEGOTIATE_VERSION;

    /* Time stamp: the server's if it sent one, else ours */
    if (Timestamp)
    {
        memcpy(TimeBuffer, Timestamp, 8);
    }
    else
    {
        GetSystemTimeAsFileTime(&Now);
        PutULong(TimeBuffer, Now.dwLowDateTime);
        PutULong(TimeBuffer + 4, Now.dwHighDateTime);
    }

    if (!RtlGenRandom(ClientChallenge, sizeof(ClientChallenge)))
        return SEC_E_INTERNAL_ERROR;

    TargetNameLength = TargetName ? (ULONG)wcslen(TargetName) : 0;

    /*
     * NTLMv2_CLIENT_CHALLENGE:
     * RespType(1) HiRespType(1) Reserved(6) TimeStamp(8) ChallengeFromClient(8)
     * Reserved(4) AvPairs ... MsvAvEOL, then Z(4).
     * AvPairs = the server's pairs (minus MsvAvFlags/EOL) + MsvAvFlags
     *         + MsvAvChannelBindings + MsvAvTargetName + MsvAvEOL
     */
    BlobLength = 28 + TargetInfoLength + (4 + 4) + (4 + 16) +
                 (TargetNameLength ? 4 + TargetNameLength * sizeof(WCHAR) : 0) +
                 4 + 4;
    Blob = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, BlobLength);
    if (!Blob)
        return SEC_E_INSUFFICIENT_MEMORY;

    Blob[0] = 1;
    Blob[1] = 1;
    memcpy(Blob + 8, TimeBuffer, 8);
    memcpy(Blob + 16, ClientChallenge, 8);
    p = Blob + 28;

    for (Pos = 0; Pos + 4 <= TargetInfoLength; )
    {
        USHORT AvId = GetUShort(TargetInfo + Pos);
        USHORT AvLen = GetUShort(TargetInfo + Pos + 2);

        if (AvId != MsvAvFlags && AvId != MsvAvChannelBindings && AvId != MsvAvTargetName)
        {
            memcpy(p, TargetInfo + Pos, 4 + AvLen);
            p += 4 + AvLen;
        }
        Pos += 4 + AvLen;
    }

    if (HaveTimestamp)
        AvFlags |= MSV_AV_FLAG_MIC_PRESENT;
    PutUShort(p, MsvAvFlags);
    PutUShort(p + 2, 4);
    PutULong(p + 4, AvFlags);
    p += 8;

    /* No channel bindings: all zeros */
    PutUShort(p, MsvAvChannelBindings);
    PutUShort(p + 2, 16);
    p += 4 + 16;

    if (TargetNameLength)
    {
        ULONG i;
        PutUShort(p, MsvAvTargetName);
        PutUShort(p + 2, (USHORT)(TargetNameLength * sizeof(WCHAR)));
        p += 4;
        for (i = 0; i < TargetNameLength; i++)
            PutUShort(p + i * 2, TargetName[i]);
        p += TargetNameLength * sizeof(WCHAR);
    }

    /* MsvAvEOL and the trailing Z(4) are already zero */
    p += 4 + 4;
    BlobLength = (ULONG)(p - Blob);

    /* NTLMv2 response */
    Status = ComputeNtowfV2(Creds, ResponseKey);
    if (Status != SEC_E_OK)
        goto Quit;

    HmacMd5(ResponseKey, 16, ServerChallenge, 8, Blob, BlobLength, NtProofStr);
    HmacMd5(ResponseKey, 16, NtProofStr, 16, NULL, 0, SessionBaseKey);

    /* KeyExchangeKey is SessionBaseKey for NTLMv2 */
    if (Flags & NTLMSSP_NEGOTIATE_KEY_EXCHANGE)
    {
        if (!RtlGenRandom(ExportedSessionKey, 16))
        {
            Status = SEC_E_INTERNAL_ERROR;
            goto Quit;
        }
    }
    else
    {
        memcpy(ExportedSessionKey, SessionBaseKey, 16);
    }

    if (!GetComputerNameW(Workstation, &WorkstationLength))
        WorkstationLength = 0;

    LmLength = 24;
    NtLength = 16 + BlobLength;
    DomainLength = EncodeString(Creds->Domain, Creds->DomainLength, Unicode, NULL);
    UserLength = EncodeString(Creds->User, Creds->UserLength, Unicode, NULL);
    WksLength = EncodeString(Workstation, WorkstationLength, Unicode, NULL);
    KeyLength = (Flags & NTLMSSP_NEGOTIATE_KEY_EXCHANGE) ? 16 : 0;

    Total = NTLM_AUTHENTICATE_SIZE + LmLength + NtLength + DomainLength +
            UserLength + WksLength + KeyLength;
    if (NtLength > 0xFFFF || Total > *OutLength)
    {
        Status = SEC_E_BUFFER_TOO_SMALL;
        goto Quit;
    }

    ZeroMemory(Out, Total);
    memcpy(Out, NtlmSignature, sizeof(NtlmSignature));
    PutULong(Out + 8, NTLM_MESSAGE_AUTHENTICATE);
    Offset = NTLM_AUTHENTICATE_SIZE;

    /* Payload order as Windows: domain, user, workstation, LM, NT, key */
    PutFields(Out + 28, (USHORT)DomainLength, Offset);
    EncodeString(Creds->Domain, Creds->DomainLength, Unicode, Out + Offset);
    Offset += DomainLength;

    PutFields(Out + 36, (USHORT)UserLength, Offset);
    EncodeString(Creds->User, Creds->UserLength, Unicode, Out + Offset);
    Offset += UserLength;

    PutFields(Out + 44, (USHORT)WksLength, Offset);
    EncodeString(Workstation, WorkstationLength, Unicode, Out + Offset);
    Offset += WksLength;

    /*
     * LmChallengeResponse: Z(24) when the server sent MsvAvTimestamp,
     * else LMv2 = HMAC_MD5(ResponseKeyLM, ServerChallenge + ClientChallenge) + ClientChallenge
     */
    PutFields(Out + 12, (USHORT)LmLength, Offset);
    if (!HaveTimestamp)
    {
        HmacMd5(ResponseKey, 16, ServerChallenge, 8, ClientChallenge, 8, Out + Offset);
        memcpy(Out + Offset + 16, ClientChallenge, 8);
    }
    Offset += LmLength;

    PutFields(Out + 20, (USHORT)NtLength, Offset);
    memcpy(Out + Offset, NtProofStr, 16);
    memcpy(Out + Offset + 16, Blob, BlobLength);
    Offset += NtLength;

    PutFields(Out + 52, (USHORT)KeyLength, Offset);
    if (KeyLength)
    {
        memcpy(Out + Offset, ExportedSessionKey, 16);
        SECUR32_arc4Init(&Rc4, SessionBaseKey, 16);
        SECUR32_arc4Process(&Rc4, Out + Offset, 16);
        SecureZeroMemory(&Rc4, sizeof(Rc4));
    }
    Offset += KeyLength;

    PutULong(Out + 60, Flags);
    PutVersion(Out + 64);

    /* MIC = HMAC_MD5(ExportedSessionKey, NEGOTIATE + CHALLENGE + AUTHENTICATE) */
    if (HaveTimestamp)
    {
        HMAC_MD5_CTX Ctx;

        HMACMD5Init(&Ctx, ExportedSessionKey, 16);
        HMACMD5Update(&Ctx, Negotiate, NegotiateLength);
        HMACMD5Update(&Ctx, Challenge, ChallengeLength);
        HMACMD5Update(&Ctx, Out, Total);
        HMACMD5Final(&Ctx, Out + NTLM_AUTHENTICATE_MIC);
    }

    *OutLength = Total;
    *NegotiatedFlags = Flags;
    Status = SEC_E_OK;

Quit:
    SecureZeroMemory(ResponseKey, sizeof(ResponseKey));
    SecureZeroMemory(SessionBaseKey, sizeof(SessionBaseKey));
    HeapFree(GetProcessHeap(), 0, Blob);
    return Status;
}

/* Server side ***************************************************************/

/* Appends an AV pair holding a string */
static PBYTE
PutAvString(PBYTE p, USHORT AvId, PCWSTR Str, ULONG Length)
{
    PutUShort(p, AvId);
    PutUShort(p + 2, (USHORT)(Length * sizeof(WCHAR)));
    EncodeString(Str, Length, TRUE, p + 4);
    return p + 4 + Length * sizeof(WCHAR);
}

SECURITY_STATUS
NtlmSrvBuildChallenge(
    _In_reads_bytes_(NegotiateLength) const BYTE *Negotiate,
    _In_ ULONG NegotiateLength,
    _In_reads_bytes_(8) const BYTE *ServerChallenge,
    _Out_writes_bytes_to_(*OutLength, *OutLength) PBYTE Out,
    _Inout_ PULONG OutLength,
    _Out_ PULONG Flags)
{
    WCHAR Computer[MAX_COMPUTERNAME_LENGTH + 1], Dns[256];
    DWORD ComputerLength = ARRAYSIZE(Computer), DnsLength = ARRAYSIZE(Dns);
    ULONG ClientFlags, ServerFlags, InfoLength, NameLength, Total;
    FILETIME Now;
    PBYTE p;

    *Flags = 0;
    if (NegotiateLength < 16 ||
        memcmp(Negotiate, NtlmSignature, sizeof(NtlmSignature)) ||
        GetULong(Negotiate + 8) != NTLM_MESSAGE_NEGOTIATE)
    {
        WARN("Not a NEGOTIATE_MESSAGE\n");
        return SEC_E_INVALID_TOKEN;
    }
    ClientFlags = GetULong(Negotiate + 12);

    /* A stand-alone server: its domain is the computer */
    if (!GetComputerNameW(Computer, &ComputerLength))
        ComputerLength = 0;
    if (!GetComputerNameExW(ComputerNameDnsFullyQualified, Dns, &DnsLength))
        DnsLength = 0;

    /* What the client asked for and the server has, as Windows answers */
    ServerFlags = NTLMSSP_REQUEST_TARGET |
                  NTLMSSP_NEGOTIATE_NTLM |
                  NTLMSSP_NEGOTIATE_ALWAYS_SIGN |
                  NTLMSSP_NEGOTIATE_TARGET_TYPE_SERVER |
                  NTLMSSP_NEGOTIATE_TARGET_INFO |
                  NTLMSSP_NEGOTIATE_VERSION;
    ServerFlags |= ClientFlags & (NTLMSSP_NEGOTIATE_SIGN |
                                  NTLMSSP_NEGOTIATE_SEAL |
                                  NTLMSSP_NEGOTIATE_DATAGRAM_STYLE |
                                  NTLMSSP_NEGOTIATE_NTLM2 |
                                  NTLMSSP_NEGOTIATE_128 |
                                  NTLMSSP_NEGOTIATE_KEY_EXCHANGE |
                                  NTLMSSP_NEGOTIATE_56);
    if (ClientFlags & NTLMSSP_NEGOTIATE_UNICODE)
        ServerFlags |= NTLMSSP_NEGOTIATE_UNICODE;
    else if (ClientFlags & NTLMSSP_NEGOTIATE_OEM)
        ServerFlags |= NTLMSSP_NEGOTIATE_OEM;
    else
        return SEC_E_INVALID_TOKEN;

    /* NbDomainName, NbComputerName, DnsDomainName, DnsComputerName, Timestamp, EOL */
    InfoLength = 2 * (4 + ComputerLength * sizeof(WCHAR)) +
                 2 * (4 + DnsLength * sizeof(WCHAR)) +
                 (4 + 8) + 4;
    NameLength = EncodeString(Computer, ComputerLength,
                              (ServerFlags & NTLMSSP_NEGOTIATE_UNICODE) != 0, NULL);
    Total = NTLM_CHALLENGE_SIZE + NameLength + InfoLength;
    if (Total > *OutLength)
        return SEC_E_BUFFER_TOO_SMALL;

    ZeroMemory(Out, Total);
    memcpy(Out, NtlmSignature, sizeof(NtlmSignature));
    PutULong(Out + 8, NTLM_MESSAGE_CHALLENGE);
    PutFields(Out + 12, (USHORT)NameLength, NTLM_CHALLENGE_SIZE);
    EncodeString(Computer, ComputerLength, (ServerFlags & NTLMSSP_NEGOTIATE_UNICODE) != 0,
                 Out + NTLM_CHALLENGE_SIZE);
    PutULong(Out + 20, ServerFlags);
    memcpy(Out + 24, ServerChallenge, 8);
    PutFields(Out + 40, (USHORT)InfoLength, NTLM_CHALLENGE_SIZE + NameLength);
    PutVersion(Out + 48);

    p = Out + NTLM_CHALLENGE_SIZE + NameLength;
    p = PutAvString(p, MsvAvNbDomainName, Computer, ComputerLength);
    p = PutAvString(p, MsvAvNbComputerName, Computer, ComputerLength);
    p = PutAvString(p, MsvAvDnsDomainName, Dns, DnsLength);
    p = PutAvString(p, MsvAvDnsComputerName, Dns, DnsLength);
    GetSystemTimeAsFileTime(&Now);
    PutUShort(p, MsvAvTimestamp);
    PutUShort(p + 2, 8);
    PutULong(p + 4, Now.dwLowDateTime);
    PutULong(p + 8, Now.dwHighDateTime);
    /* MsvAvEOL is zero */

    *OutLength = Total;
    *Flags = ServerFlags;
    return SEC_I_CONTINUE_NEEDED;
}

/* Copies a name of the AUTHENTICATE_MESSAGE as UTF-16 */
static BOOL
DecodeName(const BYTE *Msg, ULONG MsgLength, ULONG FieldOffset, BOOL Unicode,
           PWSTR Out, ULONG OutChars, PULONG Chars)
{
    const BYTE *Data;
    ULONG Length, i;
    INT Converted;

    if (!GetPayload(Msg, MsgLength, FieldOffset, &Data, &Length))
        return FALSE;
    if (Unicode)
    {
        if ((Length & 1) || Length / sizeof(WCHAR) >= OutChars)
            return FALSE;
        for (i = 0; i < Length / sizeof(WCHAR); i++)
            Out[i] = GetUShort(Data + i * 2);
        *Chars = Length / sizeof(WCHAR);
    }
    else if (Length == 0)
    {
        *Chars = 0;
    }
    else
    {
        Converted = MultiByteToWideChar(CP_OEMCP, 0, (LPCSTR)Data, Length, Out, OutChars - 1);
        if (Converted <= 0)
            return FALSE;
        *Chars = Converted;
    }
    Out[*Chars] = UNICODE_NULL;
    return TRUE;
}

SECURITY_STATUS
NtlmSrvParseAuthenticate(
    _In_reads_bytes_(Length) const BYTE *Msg,
    _In_ ULONG Length,
    _In_ ULONG ServerFlags,
    _Out_ PNTLMSRV_AUTHENTICATE Auth)
{
    BOOL Unicode;

    ZeroMemory(Auth, sizeof(*Auth));
    if (Length < 64 ||
        memcmp(Msg, NtlmSignature, sizeof(NtlmSignature)) ||
        GetULong(Msg + 8) != NTLM_MESSAGE_AUTHENTICATE)
    {
        WARN("Not an AUTHENTICATE_MESSAGE\n");
        return SEC_E_INVALID_TOKEN;
    }

    Auth->Flags = GetULong(Msg + 60);
    Unicode = (ServerFlags & NTLMSSP_NEGOTIATE_UNICODE) != 0;
    if (!GetPayload(Msg, Length, 12, &Auth->LmResponse, &Auth->LmLength) ||
        !GetPayload(Msg, Length, 20, &Auth->NtResponse, &Auth->NtLength) ||
        !GetPayload(Msg, Length, 52, &Auth->EncryptedKey, &Auth->EncryptedKeyLength) ||
        !DecodeName(Msg, Length, 28, Unicode, Auth->Domain, ARRAYSIZE(Auth->Domain), &Auth->DomainLength) ||
        !DecodeName(Msg, Length, 36, Unicode, Auth->User, ARRAYSIZE(Auth->User), &Auth->UserLength) ||
        !DecodeName(Msg, Length, 44, Unicode, Auth->Workstation, ARRAYSIZE(Auth->Workstation),
                    &Auth->WorkstationLength))
    {
        return SEC_E_INVALID_TOKEN;
    }

    /* An NTLMv2 response says whether the message carries a MIC */
    if (Auth->NtLength > 16 + 28)
    {
        const BYTE *Pairs = Auth->NtResponse + 16 + 28;
        ULONG PairsLength = Auth->NtLength - 16 - 28, Pos;

        for (Pos = 0; Pos + 4 <= PairsLength; )
        {
            USHORT AvId = GetUShort(Pairs + Pos);
            USHORT AvLen = GetUShort(Pairs + Pos + 2);

            if (AvId == MsvAvEOL || Pos + 4 + AvLen > PairsLength)
                break;
            if (AvId == MsvAvFlags && AvLen == 4 &&
                (GetULong(Pairs + Pos + 4) & MSV_AV_FLAG_MIC_PRESENT))
            {
                Auth->HasMic = TRUE;
            }
            Pos += 4 + AvLen;
        }
    }
    if (Auth->HasMic && (Length < NTLM_AUTHENTICATE_SIZE ||
                         GetULong(Msg + 12 + 4) < NTLM_AUTHENTICATE_SIZE))
    {
        return SEC_E_INVALID_TOKEN;
    }

    if (Auth->UserLength == 0 && Auth->NtLength == 0 && Auth->LmLength <= 1)
        Auth->Anonymous = TRUE;
    return SEC_E_OK;
}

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
    _Out_writes_bytes_(16) PBYTE ExportedSessionKey)
{
    BYTE KeyExchangeKey[16], Mic[16];
    static const BYTE Zero[16] = { 0 };
    HMAC_MD5_CTX Ctx;
    arc4_info Rc4;

    /* KXKEY: SessionBaseKey for NTLMv2; for NTLMv1 with extended session
     * security HMAC_MD5(SessionBaseKey, ServerChallenge + LmChallengeResponse[0..7]) */
    if (Auth->NtLength == 24 && (Auth->Flags & NTLMSSP_NEGOTIATE_NTLM2) && Auth->LmLength >= 8)
        HmacMd5(SessionBaseKey, 16, ServerChallenge, 8, Auth->LmResponse, 8, KeyExchangeKey);
    else
        memcpy(KeyExchangeKey, SessionBaseKey, 16);

    if ((Auth->Flags & NTLMSSP_NEGOTIATE_KEY_EXCHANGE) && Auth->EncryptedKeyLength == 16)
    {
        memcpy(ExportedSessionKey, Auth->EncryptedKey, 16);
        SECUR32_arc4Init(&Rc4, KeyExchangeKey, 16);
        SECUR32_arc4Process(&Rc4, ExportedSessionKey, 16);
        SecureZeroMemory(&Rc4, sizeof(Rc4));
    }
    else
    {
        memcpy(ExportedSessionKey, KeyExchangeKey, 16);
    }
    SecureZeroMemory(KeyExchangeKey, sizeof(KeyExchangeKey));

    /* MIC = HMAC_MD5(ExportedSessionKey, NEGOTIATE + CHALLENGE + AUTHENTICATE
     * with the MIC zeroed) */
    if (Auth->HasMic)
    {
        HMACMD5Init(&Ctx, ExportedSessionKey, 16);
        HMACMD5Update(&Ctx, Negotiate, NegotiateLength);
        HMACMD5Update(&Ctx, Challenge, ChallengeLength);
        HMACMD5Update(&Ctx, Authenticate, NTLM_AUTHENTICATE_MIC);
        HMACMD5Update(&Ctx, Zero, 16);
        HMACMD5Update(&Ctx, Authenticate + NTLM_AUTHENTICATE_MIC + 16,
                      AuthenticateLength - NTLM_AUTHENTICATE_MIC - 16);
        HMACMD5Final(&Ctx, Mic);
        if (memcmp(Mic, Authenticate + NTLM_AUTHENTICATE_MIC, 16))
        {
            WARN("MIC mismatch\n");
            SecureZeroMemory(ExportedSessionKey, 16);
            return SEC_E_MESSAGE_ALTERED;
        }
    }
    return SEC_E_OK;
}
