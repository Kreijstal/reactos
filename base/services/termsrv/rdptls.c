/*
 * PROJECT:     ReactOS Terminal Services
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     TLS security layer (Enhanced RDP Security) through Schannel
 */

#include "rdptls.h"

#include <stdio.h>
#include <debug.h>

#define TERMSRV_TLS_SELECT_SLICE_MS 500

/* --- Certificate ------------------------------------------------------- */

static BOOL
TermSrvTlsEncode(
    _In_ LPCSTR StructType,
    _In_ const VOID *Structure,
    _Out_ CERT_EXTENSION *Extension,
    _In_ LPSTR ObjectId)
{
    Extension->pszObjId = ObjectId;
    Extension->fCritical = FALSE;
    Extension->Value.pbData = NULL;
    Extension->Value.cbData = 0;
    return CryptEncodeObjectEx(X509_ASN_ENCODING, StructType, Structure,
                               CRYPT_ENCODE_ALLOC_FLAG, NULL,
                               &Extension->Value.pbData, &Extension->Value.cbData);
}

PCCERT_CONTEXT
TermSrvTlsCreateCertificate(
    _In_z_ PCWSTR SubjectName,
    _In_z_ PCWSTR Container,
    _In_ DWORD KeySetFlags,
    _In_ DWORD ValidityDays)
{
    LPSTR ServerAuth = szOID_PKIX_KP_SERVER_AUTH;
    CERT_ENHKEY_USAGE Usage = { 1, &ServerAuth };
    BYTE KeyUsageBits = CERT_KEY_ENCIPHERMENT_KEY_USAGE | CERT_DATA_ENCIPHERMENT_KEY_USAGE;
    CRYPT_BIT_BLOB KeyUsage = { 1, &KeyUsageBits, 0 };
    CRYPT_ALGORITHM_IDENTIFIER Sha256Rsa = { szOID_RSA_SHA256RSA };
    CERT_EXTENSION Extension[2];
    CERT_EXTENSIONS Extensions = { 0, Extension };
    CRYPT_KEY_PROV_INFO KeyProvInfo;
    CERT_NAME_BLOB Subject;
    PCCERT_CONTEXT Certificate = NULL;
    HCRYPTPROV Provider;
    HCRYPTKEY Key;
    WCHAR X500[MAX_COMPUTERNAME_LENGTH + 300];
    BYTE Name[1024];
    SYSTEMTIME Start, End;
    FILETIME Time;
    ULARGE_INTEGER Ticks;

    /* A new key every time: an old certificate's key is not reused. */
    CryptAcquireContextW(&Provider, Container, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES,
                         KeySetFlags | CRYPT_DELETEKEYSET);
    if (!CryptAcquireContextW(&Provider, Container, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES,
                              KeySetFlags | CRYPT_NEWKEYSET | CRYPT_SILENT))
    {
        DPRINT1("termsrv: cannot create key container %S (%lu)\n", Container, GetLastError());
        return NULL;
    }

    /* Schannel hands the key to the TLS library, so it must be exportable. */
    if (!CryptGenKey(Provider, AT_KEYEXCHANGE, (2048 << 16) | CRYPT_EXPORTABLE, &Key))
    {
        DPRINT1("termsrv: cannot create the certificate key (%lu)\n", GetLastError());
        goto Cleanup;
    }
    CryptDestroyKey(Key);

    _snwprintf(X500, ARRAYSIZE(X500), L"CN=\"%s\"", SubjectName);
    X500[ARRAYSIZE(X500) - 1] = UNICODE_NULL;
    Subject.pbData = Name;
    Subject.cbData = sizeof(Name);
    if (!CertStrToNameW(X509_ASN_ENCODING, X500, CERT_X500_NAME_STR, NULL,
                        Name, &Subject.cbData, NULL))
    {
        DPRINT1("termsrv: bad certificate subject %S (%lu)\n", X500, GetLastError());
        goto Cleanup;
    }

    /* Server authentication, RSA key exchange */
    if (!TermSrvTlsEncode(X509_ENHANCED_KEY_USAGE, &Usage, &Extension[0], szOID_ENHANCED_KEY_USAGE))
        goto Cleanup;
    Extensions.cExtension = 1;
    if (!TermSrvTlsEncode(X509_KEY_USAGE, &KeyUsage, &Extension[1], szOID_KEY_USAGE))
        goto Cleanup;
    Extensions.cExtension = 2;

    /* Valid from an hour ago (clocks differ) */
    GetSystemTimeAsFileTime(&Time);
    Ticks.LowPart = Time.dwLowDateTime;
    Ticks.HighPart = Time.dwHighDateTime;
    Ticks.QuadPart -= 3600ULL * 10000000ULL;
    Time.dwLowDateTime = Ticks.LowPart;
    Time.dwHighDateTime = Ticks.HighPart;
    FileTimeToSystemTime(&Time, &Start);
    Ticks.QuadPart += (ULONGLONG)ValidityDays * 24 * 3600 * 10000000ULL;
    Time.dwLowDateTime = Ticks.LowPart;
    Time.dwHighDateTime = Ticks.HighPart;
    FileTimeToSystemTime(&Time, &End);

    ZeroMemory(&KeyProvInfo, sizeof(KeyProvInfo));
    KeyProvInfo.pwszContainerName = (LPWSTR)Container;
    KeyProvInfo.pwszProvName = (LPWSTR)MS_ENH_RSA_AES_PROV_W;
    KeyProvInfo.dwProvType = PROV_RSA_AES;
    KeyProvInfo.dwFlags = KeySetFlags;
    KeyProvInfo.dwKeySpec = AT_KEYEXCHANGE;

    Certificate = CertCreateSelfSignCertificate(Provider, &Subject, 0, &KeyProvInfo,
                                                &Sha256Rsa, &Start, &End, &Extensions);
    if (Certificate == NULL)
    {
        /* A provider without SHA-256 signs with the default (SHA-1) */
        Certificate = CertCreateSelfSignCertificate(Provider, &Subject, 0, &KeyProvInfo,
                                                    NULL, &Start, &End, &Extensions);
    }
    if (Certificate == NULL)
        DPRINT1("termsrv: CertCreateSelfSignCertificate failed (%lu)\n", GetLastError());

Cleanup:
    while (Extensions.cExtension > 0)
        LocalFree(Extension[--Extensions.cExtension].Value.pbData);
    CryptReleaseContext(Provider, 0);
    if (Certificate == NULL)
    {
        CryptAcquireContextW(&Provider, Container, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES,
                             KeySetFlags | CRYPT_DELETEKEYSET);
    }
    return Certificate;
}

static BOOL
TermSrvTlsHasPrivateKey(
    _In_ PCCERT_CONTEXT Certificate)
{
    HCRYPTPROV Provider;
    DWORD KeySpec;
    BOOL Free;

    if (!CryptAcquireCertificatePrivateKey(Certificate, CRYPT_ACQUIRE_SILENT_FLAG, NULL,
                                           &Provider, &KeySpec, &Free))
    {
        return FALSE;
    }
    if (Free)
        CryptReleaseContext(Provider, 0);
    return TRUE;
}

static BOOL
TermSrvTlsIsIssuedTo(
    _In_ PCCERT_CONTEXT Certificate,
    _In_z_ PCWSTR SubjectName)
{
    WCHAR Name[MAX_COMPUTERNAME_LENGTH + 256];

    if (CertGetNameStringW(Certificate, CERT_NAME_ATTR_TYPE, 0, szOID_COMMON_NAME,
                           Name, ARRAYSIZE(Name)) <= 1)
    {
        return FALSE;
    }
    return _wcsicmp(Name, SubjectName) == 0;
}

PCCERT_CONTEXT
TermSrvTlsFindCertificate(
    _In_ HCERTSTORE Store,
    _In_z_ PCWSTR SubjectName)
{
    PCCERT_CONTEXT Certificate = NULL;

    while ((Certificate = CertEnumCertificatesInStore(Store, Certificate)) != NULL)
    {
        if (TermSrvTlsIsIssuedTo(Certificate, SubjectName) &&
            CertVerifyTimeValidity(NULL, Certificate->pCertInfo) == 0 &&
            TermSrvTlsHasPrivateKey(Certificate))
        {
            return CertDuplicateCertificateContext(Certificate);
        }
    }
    return NULL;
}

/* The certificate an administrator configured, like Windows does through
 * SSLCertificateSHA1Hash: from the local machine's personal store. */
static PCCERT_CONTEXT
TermSrvTlsGetConfiguredCertificate(
    _In_opt_ HKEY WinStationKey)
{
    CRYPT_HASH_BLOB Hash;
    PCCERT_CONTEXT Certificate = NULL;
    HCERTSTORE Store;
    BYTE Sha1[20];
    DWORD Type, Size = sizeof(Sha1);

    if (WinStationKey == NULL ||
        RegQueryValueExW(WinStationKey, TERMSRV_TLS_CERT_HASH_VALUE, NULL, &Type, Sha1, &Size) != ERROR_SUCCESS ||
        Type != REG_BINARY || Size != sizeof(Sha1))
    {
        return NULL;
    }

    Store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                          CERT_SYSTEM_STORE_LOCAL_MACHINE | CERT_STORE_OPEN_EXISTING_FLAG |
                          CERT_STORE_READONLY_FLAG, L"MY");
    if (Store == NULL)
        return NULL;

    Hash.pbData = Sha1;
    Hash.cbData = sizeof(Sha1);
    Certificate = CertFindCertificateInStore(Store, X509_ASN_ENCODING, 0, CERT_FIND_SHA1_HASH, &Hash, NULL);
    if (Certificate != NULL && !TermSrvTlsHasPrivateKey(Certificate))
    {
        CertFreeCertificateContext(Certificate);
        Certificate = NULL;
    }
    if (Certificate == NULL)
        DPRINT1("termsrv: the certificate named by %S is not usable, using the self-signed one\n",
                TERMSRV_TLS_CERT_HASH_VALUE);
    CertCloseStore(Store, 0);
    return Certificate;
}

PCCERT_CONTEXT
TermSrvTlsGetServerCertificate(
    _In_opt_ HKEY WinStationKey)
{
    PCCERT_CONTEXT Certificate, Created, Old;
    HCERTSTORE Store;
    WCHAR ComputerName[MAX_COMPUTERNAME_LENGTH + 256];
    DWORD Length = ARRAYSIZE(ComputerName);

    Certificate = TermSrvTlsGetConfiguredCertificate(WinStationKey);
    if (Certificate != NULL)
        return Certificate;

    if (!GetComputerNameExW(ComputerNameDnsFullyQualified, ComputerName, &Length) || Length == 0)
    {
        Length = ARRAYSIZE(ComputerName);
        if (!GetComputerNameW(ComputerName, &Length))
            return NULL;
    }

    Store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_LOCAL_MACHINE,
                          TERMSRV_TLS_STORE_NAME);
    if (Store == NULL)
    {
        DPRINT1("termsrv: cannot open the %S certificate store (%lu)\n",
                TERMSRV_TLS_STORE_NAME, GetLastError());
        return NULL;
    }

    Certificate = TermSrvTlsFindCertificate(Store, ComputerName);
    if (Certificate == NULL)
    {
        Created = TermSrvTlsCreateCertificate(ComputerName, TERMSRV_TLS_KEY_CONTAINER,
                                              CRYPT_MACHINE_KEYSET, TERMSRV_TLS_CERT_VALIDITY_DAYS);
        if (Created != NULL)
        {
            /* The new key replaced the one of any older certificate. */
            Old = NULL;
            while ((Old = CertEnumCertificatesInStore(Store, Old)) != NULL)
            {
                if (TermSrvTlsIsIssuedTo(Old, ComputerName))
                {
                    CertDeleteCertificateFromStore(CertDuplicateCertificateContext(Old));
                }
            }

            if (!CertAddCertificateContextToStore(Store, Created, CERT_STORE_ADD_REPLACE_EXISTING,
                                                  &Certificate))
            {
                DPRINT1("termsrv: cannot store the certificate (%lu)\n", GetLastError());
                Certificate = CertDuplicateCertificateContext(Created);
            }
            CertFreeCertificateContext(Created);
            DPRINT1("termsrv: made a self-signed certificate for %S\n", ComputerName);
        }
    }

    CertCloseStore(Store, 0);
    return Certificate;
}

/* --- Socket helpers ---------------------------------------------------- */

/* Waits until Socket is readable (or writable). FALSE on timeout, stop or
 * socket error. */
static BOOL
TermSrvTlsWait(
    _In_ SOCKET Socket,
    _In_opt_ HANDLE StopEvent,
    _In_ BOOL Write,
    _Inout_ DWORD *RemainingMs)
{
    fd_set Set;
    TIMEVAL Timeout;
    DWORD Slice;
    INT Result;

    while (*RemainingMs > 0)
    {
        if (StopEvent != NULL && WaitForSingleObject(StopEvent, 0) == WAIT_OBJECT_0)
            return FALSE;

        Slice = min(*RemainingMs, TERMSRV_TLS_SELECT_SLICE_MS);
        FD_ZERO(&Set);
        FD_SET(Socket, &Set);
        Timeout.tv_sec = Slice / 1000;
        Timeout.tv_usec = (Slice % 1000) * 1000;
        Result = select(0, Write ? NULL : &Set, Write ? &Set : NULL, NULL, &Timeout);
        if (Result == SOCKET_ERROR)
            return FALSE;
        *RemainingMs -= Slice;
        if (Result > 0)
            return TRUE;
    }
    return FALSE;
}

static BOOL
TermSrvTlsSendRaw(
    _In_ SOCKET Socket,
    _In_reads_bytes_(Length) const UCHAR *Buffer,
    _In_ SIZE_T Length)
{
    DWORD Remaining;

    while (Length > 0)
    {
        INT Sent = send(Socket, (const char *)Buffer, (INT)min(Length, (SIZE_T)INT_MAX), 0);

        if (Sent == SOCKET_ERROR)
        {
            Remaining = 30000;
            if (WSAGetLastError() == WSAEWOULDBLOCK &&
                TermSrvTlsWait(Socket, NULL, TRUE, &Remaining))
            {
                continue;
            }
            return FALSE;
        }
        if (Sent == 0)
            return FALSE;
        Buffer += Sent;
        Length -= (SIZE_T)Sent;
    }
    return TRUE;
}

/* --- Handshake and records --------------------------------------------- */

BOOL
TermSrvTlsAccept(
    _Out_ TERMSRV_TLS *Tls,
    _In_ PCCERT_CONTEXT Certificate,
    _In_ BOOL CredSsp,
    _In_ SOCKET Socket,
    _In_opt_ HANDLE StopEvent,
    _In_ DWORD TimeoutMs)
{
    SCHANNEL_CRED Cred;
    CREDSSP_CRED CredSspCred;
    SecBuffer InBuffers[2], OutBuffer;
    SecBufferDesc InDesc, OutDesc;
    SECURITY_STATUS Status;
    TimeStamp Expiry;
    ULONG Attributes;
    UCHAR Output[TERMSRV_TLS_RECORD_BUFFER];
    BOOL NeedInput = TRUE;
    INT Received;

    ZeroMemory(Tls, sizeof(*Tls));

    ZeroMemory(&Cred, sizeof(Cred));
    Cred.dwVersion = SCHANNEL_CRED_VERSION;
    Cred.cCreds = 1;
    Cred.paCred = &Certificate;
    /* CredSSP runs the TLS handshake itself, with these Schannel credentials */
    CredSspCred.Type = CredsspSchannelCreds;
    CredSspCred.pSchannelCred = &Cred;
    CredSspCred.pSpnegoCred = NULL;
    Status = AcquireCredentialsHandleW(NULL,
                                       (SEC_WCHAR *)(CredSsp ? CREDSSP_NAME : UNISP_NAME_W),
                                       SECPKG_CRED_INBOUND, NULL,
                                       CredSsp ? (PVOID)&CredSspCred : (PVOID)&Cred,
                                       NULL, NULL, &Tls->Credentials, &Expiry);
    if (Status != SEC_E_OK)
    {
        DPRINT1("termsrv: %s server credentials refused (0x%lx)\n", CredSsp ? "CredSSP" : "TLS", Status);
        return FALSE;
    }
    Tls->HaveCredentials = TRUE;

    for (;;)
    {
        if (NeedInput)
        {
            if (Tls->IncomingLength == sizeof(Tls->Incoming))
                break;
            Received = recv(Socket, (char *)&Tls->Incoming[Tls->IncomingLength],
                            (INT)(sizeof(Tls->Incoming) - Tls->IncomingLength), 0);
            if (Received == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
            {
                if (!TermSrvTlsWait(Socket, StopEvent, FALSE, &TimeoutMs))
                    break;
                continue;
            }
            if (Received <= 0)
                break;
            Tls->IncomingLength += (SIZE_T)Received;
        }

        InBuffers[0].BufferType = SECBUFFER_TOKEN;
        InBuffers[0].pvBuffer = Tls->Incoming;
        InBuffers[0].cbBuffer = (ULONG)Tls->IncomingLength;
        InBuffers[1].BufferType = SECBUFFER_EMPTY;
        InBuffers[1].pvBuffer = NULL;
        InBuffers[1].cbBuffer = 0;
        InDesc.ulVersion = SECBUFFER_VERSION;
        InDesc.cBuffers = 2;
        InDesc.pBuffers = InBuffers;

        OutBuffer.BufferType = SECBUFFER_TOKEN;
        OutBuffer.pvBuffer = Output;
        OutBuffer.cbBuffer = sizeof(Output);
        OutDesc.ulVersion = SECBUFFER_VERSION;
        OutDesc.cBuffers = 1;
        OutDesc.pBuffers = &OutBuffer;

        Status = AcceptSecurityContext(&Tls->Credentials,
                                       Tls->HaveContext ? &Tls->Context : NULL,
                                       &InDesc,
                                       ASC_REQ_CONFIDENTIALITY | ASC_REQ_STREAM |
                                       ASC_REQ_REPLAY_DETECT | ASC_REQ_SEQUENCE_DETECT |
                                       ASC_REQ_EXTENDED_ERROR,
                                       0, &Tls->Context, &OutDesc, &Attributes, NULL);
        if (Status == SEC_E_INCOMPLETE_MESSAGE)
        {
            NeedInput = TRUE;
            continue;
        }
        if (Status == SEC_E_OK || Status == SEC_I_CONTINUE_NEEDED)
            Tls->HaveContext = TRUE;

        /* The answer goes out even when the handshake failed (an alert) */
        if (OutBuffer.cbBuffer != 0 && OutBuffer.cbBuffer <= sizeof(Output) &&
            !TermSrvTlsSendRaw(Socket, Output, OutBuffer.cbBuffer))
        {
            break;
        }

        if (Status != SEC_E_OK && Status != SEC_I_CONTINUE_NEEDED)
        {
            DPRINT1("termsrv: %s handshake failed (0x%lx)\n", CredSsp ? "CredSSP" : "TLS", Status);
            break;
        }

        if (InBuffers[1].BufferType == SECBUFFER_EXTRA && InBuffers[1].cbBuffer <= Tls->IncomingLength)
        {
            MoveMemory(Tls->Incoming, &Tls->Incoming[Tls->IncomingLength - InBuffers[1].cbBuffer],
                       InBuffers[1].cbBuffer);
            Tls->IncomingLength = InBuffers[1].cbBuffer;
        }
        else
        {
            Tls->IncomingLength = 0;
        }

        if (Status == SEC_E_OK)
        {
            Status = QueryContextAttributesW(&Tls->Context, SECPKG_ATTR_STREAM_SIZES, &Tls->Sizes);
            if (Status != SEC_E_OK || Tls->Sizes.cbMaximumMessage == 0)
            {
                DPRINT1("termsrv: no TLS stream sizes (0x%lx)\n", Status);
                break;
            }
            Tls->Sizes.cbMaximumMessage = min(Tls->Sizes.cbMaximumMessage, 16384);
            Tls->Established = TRUE;
            return TRUE;
        }

        NeedInput = (Tls->IncomingLength == 0);
    }

    TermSrvTlsClose(Tls);
    return FALSE;
}

/* TRUE when Incoming starts with a complete record */
static BOOL
TermSrvTlsHaveRecord(
    _In_ const TERMSRV_TLS *Tls)
{
    return Tls->IncomingLength >= 5 &&
           Tls->IncomingLength >= 5 + (((SIZE_T)Tls->Incoming[3] << 8) | Tls->Incoming[4]);
}

BOOL
TermSrvTlsPending(
    _In_ const TERMSRV_TLS *Tls)
{
    return Tls->PlainLength != 0 || TermSrvTlsHaveRecord(Tls);
}

INT
TermSrvTlsReceive(
    _Inout_ TERMSRV_TLS *Tls,
    _In_ SOCKET Socket,
    _Out_writes_bytes_to_(Length, return) UCHAR *Buffer,
    _In_ INT Length)
{
    SecBuffer Buffers[4];
    SecBufferDesc Desc;
    SECURITY_STATUS Status;
    INT Received;
    ULONG i, Extra;

    for (;;)
    {
        if (Tls->PlainLength != 0)
        {
            SIZE_T Count = min(Tls->PlainLength, (SIZE_T)Length);

            CopyMemory(Buffer, &Tls->Plain[Tls->PlainOffset], Count);
            Tls->PlainOffset += Count;
            Tls->PlainLength -= Count;
            return (INT)Count;
        }

        if (TermSrvTlsHaveRecord(Tls))
        {
            Buffers[0].BufferType = SECBUFFER_DATA;
            Buffers[0].pvBuffer = Tls->Incoming;
            Buffers[0].cbBuffer = (ULONG)Tls->IncomingLength;
            for (i = 1; i < 4; i++)
            {
                Buffers[i].BufferType = SECBUFFER_EMPTY;
                Buffers[i].pvBuffer = NULL;
                Buffers[i].cbBuffer = 0;
            }
            Desc.ulVersion = SECBUFFER_VERSION;
            Desc.cBuffers = 4;
            Desc.pBuffers = Buffers;

            Status = DecryptMessage(&Tls->Context, &Desc, 0, NULL);
            if (Status == SEC_I_CONTEXT_EXPIRED)
                return 0;   /* close_notify */
            if (Status != SEC_E_OK)
            {
                DPRINT1("termsrv: TLS record rejected (0x%lx)\n", Status);
                WSASetLastError(WSAECONNABORTED);
                return SOCKET_ERROR;
            }

            Extra = 0;
            Tls->PlainOffset = 0;
            Tls->PlainLength = 0;
            for (i = 0; i < 4; i++)
            {
                if (Buffers[i].BufferType == SECBUFFER_DATA && Buffers[i].cbBuffer != 0 &&
                    Buffers[i].cbBuffer <= sizeof(Tls->Plain))
                {
                    CopyMemory(Tls->Plain, Buffers[i].pvBuffer, Buffers[i].cbBuffer);
                    Tls->PlainLength = Buffers[i].cbBuffer;
                }
                else if (Buffers[i].BufferType == SECBUFFER_EXTRA)
                {
                    Extra = Buffers[i].cbBuffer;
                }
            }

            if (Extra != 0 && Extra <= Tls->IncomingLength)
            {
                MoveMemory(Tls->Incoming, &Tls->Incoming[Tls->IncomingLength - Extra], Extra);
                Tls->IncomingLength = Extra;
            }
            else
            {
                Tls->IncomingLength = 0;
            }
            continue;
        }

        if (Tls->IncomingLength == sizeof(Tls->Incoming))
        {
            WSASetLastError(WSAEMSGSIZE);
            return SOCKET_ERROR;
        }

        Received = recv(Socket, (char *)&Tls->Incoming[Tls->IncomingLength],
                        (INT)(sizeof(Tls->Incoming) - Tls->IncomingLength), 0);
        if (Received <= 0)
            return Received;
        Tls->IncomingLength += (SIZE_T)Received;
    }
}

BOOL
TermSrvTlsSend(
    _Inout_ TERMSRV_TLS *Tls,
    _In_ SOCKET Socket,
    _In_reads_bytes_(Length) const UCHAR *Buffer,
    _In_ SIZE_T Length)
{
    UCHAR Record[TERMSRV_TLS_RECORD_BUFFER + 1024];
    SecBuffer Buffers[4];
    SecBufferDesc Desc;
    SECURITY_STATUS Status;
    SIZE_T Chunk;

    while (Length > 0)
    {
        Chunk = min(Length, (SIZE_T)Tls->Sizes.cbMaximumMessage);
        if (Tls->Sizes.cbHeader + Chunk + Tls->Sizes.cbTrailer > sizeof(Record))
            Chunk = sizeof(Record) - Tls->Sizes.cbHeader - Tls->Sizes.cbTrailer;

        CopyMemory(&Record[Tls->Sizes.cbHeader], Buffer, Chunk);
        Buffers[0].BufferType = SECBUFFER_STREAM_HEADER;
        Buffers[0].pvBuffer = Record;
        Buffers[0].cbBuffer = Tls->Sizes.cbHeader;
        Buffers[1].BufferType = SECBUFFER_DATA;
        Buffers[1].pvBuffer = &Record[Tls->Sizes.cbHeader];
        Buffers[1].cbBuffer = (ULONG)Chunk;
        Buffers[2].BufferType = SECBUFFER_STREAM_TRAILER;
        Buffers[2].pvBuffer = &Record[Tls->Sizes.cbHeader + Chunk];
        Buffers[2].cbBuffer = Tls->Sizes.cbTrailer;
        Buffers[3].BufferType = SECBUFFER_EMPTY;
        Buffers[3].pvBuffer = NULL;
        Buffers[3].cbBuffer = 0;
        Desc.ulVersion = SECBUFFER_VERSION;
        Desc.cBuffers = 4;
        Desc.pBuffers = Buffers;

        Status = EncryptMessage(&Tls->Context, 0, &Desc, 0);
        if (Status != SEC_E_OK)
        {
            DPRINT1("termsrv: TLS encryption failed (0x%lx)\n", Status);
            return FALSE;
        }

        /* The record is header, data and the trailer actually used */
        if (!TermSrvTlsSendRaw(Socket, Record,
                               Buffers[0].cbBuffer + Buffers[1].cbBuffer + Buffers[2].cbBuffer))
        {
            return FALSE;
        }

        Buffer += Chunk;
        Length -= Chunk;
    }
    return TRUE;
}

VOID
TermSrvTlsClose(
    _Inout_ TERMSRV_TLS *Tls)
{
    if (Tls->HaveContext)
        DeleteSecurityContext(&Tls->Context);
    if (Tls->HaveCredentials)
        FreeCredentialsHandle(&Tls->Credentials);
    SecureZeroMemory(Tls->Plain, sizeof(Tls->Plain));
    Tls->HaveContext = FALSE;
    Tls->HaveCredentials = FALSE;
    Tls->Established = FALSE;
    Tls->IncomingLength = 0;
    Tls->PlainLength = 0;
}

PCSSP_CREDENTIALS
TermSrvTlsGetCredentials(
    _In_ TERMSRV_TLS *Tls)
{
    PCSSP_CREDENTIALS Credentials = NULL;

    if (!Tls->Established ||
        QueryContextAttributesW(&Tls->Context, SECPKG_ATTR_REACTOS_CREDSSP_CREDENTIALS,
                                &Credentials) != SEC_E_OK)
    {
        return NULL;
    }
    return Credentials;
}

VOID
TermSrvTlsFreeCredentials(
    _In_ PCSSP_CREDENTIALS Credentials)
{
    SecureZeroMemory(Credentials->Password, Credentials->PasswordLength * sizeof(WCHAR));
    FreeContextBuffer(Credentials);
}
