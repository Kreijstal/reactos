/*
 * PROJECT:     ReactOS Credential Security Support Provider
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     CredSSP client (MS-CSSP): TLS through Schannel, then the
 *              TSRequest exchange authenticated with SPNEGO/NTLM
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <stdarg.h>
#include <windef.h>
#include <winbase.h>
#include <winnls.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <ntsecapi.h>
#define SECURITY_WIN32
#include <security.h>
#include <schannel.h>
#include <credssp.h>

#include <wine/debug.h>
WINE_DEFAULT_DEBUG_CHANNEL(credssp);

#ifndef STATUS_LOGON_FAILURE
#define STATUS_LOGON_FAILURE        ((LONG)0xC000006D)
#define STATUS_ACCOUNT_RESTRICTION  ((LONG)0xC000006E)
#define STATUS_PASSWORD_EXPIRED     ((LONG)0xC0000071)
#define STATUS_ACCOUNT_DISABLED     ((LONG)0xC0000072)
#define STATUS_ACCOUNT_LOCKED_OUT   ((LONG)0xC0000234)
#define STATUS_PASSWORD_MUST_CHANGE ((LONG)0xC0000224)
#endif

/* The highest TSRequest version this client speaks */
#define CSSP_VERSION            6
#define CSSP_NONCE_SIZE         32
#define CSSP_MAX_TOKEN          90567

static const char ClientServerHashMagic[] = "CredSSP Client-To-Server Binding Hash";
static const char ServerClientHashMagic[] = "CredSSP Server-To-Client Binding Hash";

typedef struct _CSSP_CRED
{
    CredHandle Tls;
    BOOL HaveIdentity;
    WCHAR *User;
    WCHAR *Domain;
    WCHAR *Password;
    ULONG UserLength;
    ULONG DomainLength;
    ULONG PasswordLength;
} CSSP_CRED, *PCSSP_CRED;

typedef enum _CSSP_STATE
{
    CsspTls,            /* Schannel handshake */
    CsspNego,           /* SPNEGO tokens in TSRequest.negoTokens */
    CsspPubKeyAuth,     /* waiting for the server's pubKeyAuth */
    CsspDone,
    CsspFailed
} CSSP_STATE;

typedef struct _CSSP_CONTEXT
{
    CSSP_STATE State;
    PCSSP_CRED Cred;
    CtxtHandle Tls;
    BOOL HaveTls;
    CredHandle NegoCred;
    BOOL HaveNegoCred;
    CtxtHandle Nego;
    BOOL HaveNego;
    WCHAR *TargetName;      /* SPN given to SPNEGO */
    WCHAR *HostName;        /* name given to Schannel */
    ULONG ContextReq;
    ULONG TlsAttributes;
    SecPkgContext_StreamSizes TlsSizes;
    BYTE *PublicKey;        /* SubjectPublicKey of the server certificate */
    ULONG PublicKeyLength;
    BYTE Nonce[CSSP_NONCE_SIZE];
    ULONG PeerVersion;
    BYTE *Rx;               /* decrypted TLS data not yet parsed */
    ULONG RxLength;
} CSSP_CONTEXT, *PCSSP_CONTEXT;

typedef struct _BLOB_BUILDER
{
    BYTE *Data;
    ULONG Length;
    ULONG Size;
    BOOL Failed;
} BLOB_BUILDER;

/* ----------------------------------------------------------------------- */
/* Memory helpers                                                          */

static PVOID
CsspAlloc(SIZE_T Size)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
}

static VOID
CsspFree(PVOID Ptr)
{
    if (Ptr)
        HeapFree(GetProcessHeap(), 0, Ptr);
}

static VOID
CsspFreeSecret(PVOID Ptr, SIZE_T Size)
{
    if (Ptr)
    {
        SecureZeroMemory(Ptr, Size);
        HeapFree(GetProcessHeap(), 0, Ptr);
    }
}

static WCHAR *
CsspDupW(const WCHAR *Str, ULONG Length)
{
    WCHAR *Ret = CsspAlloc((Length + 1) * sizeof(WCHAR));
    if (Ret && Length)
        memcpy(Ret, Str, Length * sizeof(WCHAR));
    return Ret;
}

static WCHAR *
CsspDupA(const char *Str, ULONG Length, ULONG *OutLength)
{
    int Count = Length ? MultiByteToWideChar(CP_ACP, 0, Str, Length, NULL, 0) : 0;
    WCHAR *Ret = CsspAlloc((Count + 1) * sizeof(WCHAR));
    if (Ret && Count)
        MultiByteToWideChar(CP_ACP, 0, Str, Length, Ret, Count);
    *OutLength = Count;
    return Ret;
}

static VOID
BlobAppend(BLOB_BUILDER *Blob, const VOID *Data, ULONG Length)
{
    if (Blob->Failed)
        return;
    if (Blob->Length + Length > Blob->Size)
    {
        ULONG NewSize = max(Blob->Size * 2, Blob->Length + Length + 64);
        BYTE *New = CsspAlloc(NewSize);
        if (!New)
        {
            Blob->Failed = TRUE;
            return;
        }
        if (Blob->Length)
            memcpy(New, Blob->Data, Blob->Length);
        CsspFreeSecret(Blob->Data, Blob->Size);
        Blob->Data = New;
        Blob->Size = NewSize;
    }
    if (Length)
        memcpy(Blob->Data + Blob->Length, Data, Length);
    Blob->Length += Length;
}

static VOID
BlobFree(BLOB_BUILDER *Blob)
{
    CsspFreeSecret(Blob->Data, Blob->Size);
    ZeroMemory(Blob, sizeof(*Blob));
}

/* ----------------------------------------------------------------------- */
/* DER (MS-CSSP 2.2.1)                                                     */

static VOID
DerAppendTlv(BLOB_BUILDER *Out, BYTE Tag, const BYTE *Content, ULONG Length)
{
    BYTE Header[6];
    ULONG n = 0;

    Header[n++] = Tag;
    if (Length < 0x80)
    {
        Header[n++] = (BYTE)Length;
    }
    else if (Length < 0x100)
    {
        Header[n++] = 0x81;
        Header[n++] = (BYTE)Length;
    }
    else if (Length < 0x10000)
    {
        Header[n++] = 0x82;
        Header[n++] = (BYTE)(Length >> 8);
        Header[n++] = (BYTE)Length;
    }
    else
    {
        Header[n++] = 0x83;
        Header[n++] = (BYTE)(Length >> 16);
        Header[n++] = (BYTE)(Length >> 8);
        Header[n++] = (BYTE)Length;
    }
    BlobAppend(Out, Header, n);
    BlobAppend(Out, Content, Length);
}

/* Appends [Tag] EXPLICIT wrapping of an already encoded element */
static VOID
DerAppendWrapped(BLOB_BUILDER *Out, BYTE Tag, BLOB_BUILDER *Inner)
{
    if (Inner->Failed)
        Out->Failed = TRUE;
    else
        DerAppendTlv(Out, Tag, Inner->Data, Inner->Length);
    BlobFree(Inner);
}

static VOID
DerAppendInteger(BLOB_BUILDER *Out, BYTE ContextTag, ULONG Value)
{
    BLOB_BUILDER Int = { 0 };
    BYTE Bytes[5];
    ULONG n = 0, i;

    /* Minimal two's complement, big endian */
    Bytes[n++] = 0;
    for (i = 0; i < 4; i++)
        Bytes[n++] = (BYTE)(Value >> (24 - i * 8));
    i = 0;
    while (i < 4 && Bytes[i] == 0 && !(Bytes[i + 1] & 0x80))
        i++;
    DerAppendTlv(&Int, 0x02, Bytes + i, n - i);
    DerAppendWrapped(Out, ContextTag, &Int);
}

static VOID
DerAppendOctets(BLOB_BUILDER *Out, BYTE ContextTag, const BYTE *Data, ULONG Length)
{
    BLOB_BUILDER Oct = { 0 };
    DerAppendTlv(&Oct, 0x04, Data, Length);
    DerAppendWrapped(Out, ContextTag, &Oct);
}

/* Reads one TLV; returns the end of it or NULL */
static const BYTE *
DerRead(const BYTE *p, const BYTE *End, BYTE *Tag, const BYTE **Content, ULONG *Length)
{
    ULONG Len, n;

    if (End - p < 2)
        return NULL;
    *Tag = *p++;
    Len = *p++;
    if (Len & 0x80)
    {
        n = Len & 0x7F;
        if (n == 0 || n > 3 || (ULONG)(End - p) < n)
            return NULL;
        for (Len = 0; n; n--)
            Len = (Len << 8) | *p++;
    }
    if ((ULONG)(End - p) < Len)
        return NULL;
    *Content = p;
    *Length = Len;
    return p + Len;
}

/* Total size of the TLV at p, or 0 if it is not complete yet */
static ULONG
DerCompleteLength(const BYTE *p, ULONG Available)
{
    ULONG Len, n, Header;

    if (Available < 2)
        return 0;
    Len = p[1];
    Header = 2;
    if (Len & 0x80)
    {
        n = Len & 0x7F;
        if (Available < 2 + n)
            return 0;
        for (Len = 0, Header = 2; n; n--)
            Len = (Len << 8) | p[Header++];
    }
    if (Available - Header < Len)
        return 0;
    return Header + Len;
}

static BOOL
DerReadInteger(const BYTE *Content, ULONG Length, LONG *Value)
{
    BYTE Tag;
    const BYTE *Int;
    ULONG IntLength, i;
    LONG v;

    if (!DerRead(Content, Content + Length, &Tag, &Int, &IntLength) ||
        Tag != 0x02 || IntLength == 0 || IntLength > 5)
    {
        return FALSE;
    }
    v = (Int[0] & 0x80) ? -1 : 0;
    for (i = 0; i < IntLength; i++)
        v = (LONG)(((ULONG)v << 8) | Int[i]);
    *Value = v;
    return TRUE;
}

static BOOL
DerReadOctets(const BYTE *Content, ULONG Length, const BYTE **Data, ULONG *DataLength)
{
    BYTE Tag;
    return DerRead(Content, Content + Length, &Tag, Data, DataLength) && Tag == 0x04;
}

typedef struct _TS_REQUEST
{
    LONG Version;
    const BYTE *NegoToken;
    ULONG NegoTokenLength;
    const BYTE *PubKeyAuth;
    ULONG PubKeyAuthLength;
    BOOL HaveErrorCode;
    LONG ErrorCode;
} TS_REQUEST;

static BOOL
ParseTsRequest(const BYTE *Data, ULONG Length, TS_REQUEST *Req)
{
    const BYTE *p, *End, *Content, *Seq, *Item;
    ULONG ContentLength, SeqLength, ItemLength;
    BYTE Tag;

    ZeroMemory(Req, sizeof(*Req));
    if (!DerRead(Data, Data + Length, &Tag, &p, &ContentLength) || Tag != 0x30)
        return FALSE;
    End = p + ContentLength;

    while (p < End)
    {
        p = DerRead(p, End, &Tag, &Content, &ContentLength);
        if (!p)
            return FALSE;

        switch (Tag)
        {
            case 0xA0:
                if (!DerReadInteger(Content, ContentLength, &Req->Version))
                    return FALSE;
                break;

            case 0xA1:
                /* NegoData: SEQUENCE OF SEQUENCE { negoToken [0] OCTET STRING } */
                if (!DerRead(Content, Content + ContentLength, &Tag, &Seq, &SeqLength) || Tag != 0x30)
                    return FALSE;
                if (!DerRead(Seq, Seq + SeqLength, &Tag, &Item, &ItemLength) || Tag != 0x30)
                    return FALSE;
                if (!DerRead(Item, Item + ItemLength, &Tag, &Seq, &SeqLength) || Tag != 0xA0)
                    return FALSE;
                if (!DerReadOctets(Seq, SeqLength, &Req->NegoToken, &Req->NegoTokenLength))
                    return FALSE;
                break;

            case 0xA3:
                if (!DerReadOctets(Content, ContentLength, &Req->PubKeyAuth, &Req->PubKeyAuthLength))
                    return FALSE;
                break;

            case 0xA4:
                if (!DerReadInteger(Content, ContentLength, &Req->ErrorCode))
                    return FALSE;
                Req->HaveErrorCode = TRUE;
                break;

            default:
                /* authInfo and clientNonce are not sent by servers; skip what we do not know */
                break;
        }
    }
    return TRUE;
}

/* ----------------------------------------------------------------------- */
/* Crypto helpers                                                          */

static BOOL
Sha256(const BYTE *d1, ULONG l1, const BYTE *d2, ULONG l2, const BYTE *d3, ULONG l3, BYTE *Out)
{
    BCRYPT_ALG_HANDLE Alg;
    BCRYPT_HASH_HANDLE Hash;
    NTSTATUS Status;

    Status = BCryptOpenAlgorithmProvider(&Alg, BCRYPT_SHA256_ALGORITHM, NULL, 0);
    if (Status < 0)
        return FALSE;
    Status = BCryptCreateHash(Alg, &Hash, NULL, 0, NULL, 0, 0);
    if (Status >= 0)
    {
        if (Status >= 0) Status = BCryptHashData(Hash, (PUCHAR)d1, l1, 0);
        if (Status >= 0) Status = BCryptHashData(Hash, (PUCHAR)d2, l2, 0);
        if (Status >= 0) Status = BCryptHashData(Hash, (PUCHAR)d3, l3, 0);
        if (Status >= 0) Status = BCryptFinishHash(Hash, Out, 32, 0);
        BCryptDestroyHash(Hash);
    }
    BCryptCloseAlgorithmProvider(Alg, 0);
    return Status >= 0;
}

/* Seals with the SPNEGO context: the result is the signature followed by the data */
static SECURITY_STATUS
NegoEncrypt(PCSSP_CONTEXT Ctx, const BYTE *Data, ULONG Length, BLOB_BUILDER *Out)
{
    SecPkgContext_Sizes Sizes;
    SecBuffer Bufs[2];
    SecBufferDesc Desc;
    SECURITY_STATUS Status;
    BYTE *Buffer;

    Status = QueryContextAttributesW(&Ctx->Nego, SECPKG_ATTR_SIZES, &Sizes);
    if (Status != SEC_E_OK)
        return Status;

    Buffer = CsspAlloc(Sizes.cbSecurityTrailer + Length);
    if (!Buffer)
        return SEC_E_INSUFFICIENT_MEMORY;
    memcpy(Buffer + Sizes.cbSecurityTrailer, Data, Length);

    Bufs[0].BufferType = SECBUFFER_TOKEN;
    Bufs[0].cbBuffer = Sizes.cbSecurityTrailer;
    Bufs[0].pvBuffer = Buffer;
    Bufs[1].BufferType = SECBUFFER_DATA;
    Bufs[1].cbBuffer = Length;
    Bufs[1].pvBuffer = Buffer + Sizes.cbSecurityTrailer;
    Desc.ulVersion = SECBUFFER_VERSION;
    Desc.cBuffers = 2;
    Desc.pBuffers = Bufs;

    Status = EncryptMessage(&Ctx->Nego, 0, &Desc, 0);
    if (Status == SEC_E_OK)
    {
        BlobAppend(Out, Bufs[0].pvBuffer, Bufs[0].cbBuffer);
        BlobAppend(Out, Bufs[1].pvBuffer, Bufs[1].cbBuffer);
        if (Out->Failed)
            Status = SEC_E_INSUFFICIENT_MEMORY;
    }
    CsspFreeSecret(Buffer, Sizes.cbSecurityTrailer + Length);
    return Status;
}

static SECURITY_STATUS
NegoDecrypt(PCSSP_CONTEXT Ctx, const BYTE *Data, ULONG Length, BYTE **Plain, ULONG *PlainLength)
{
    SecPkgContext_Sizes Sizes;
    SecBuffer Bufs[2];
    SecBufferDesc Desc;
    SECURITY_STATUS Status;
    BYTE *Buffer;
    ULONG Qop = 0;

    Status = QueryContextAttributesW(&Ctx->Nego, SECPKG_ATTR_SIZES, &Sizes);
    if (Status != SEC_E_OK)
        return Status;
    if (Length < Sizes.cbSecurityTrailer)
        return SEC_E_INVALID_TOKEN;

    Buffer = CsspAlloc(Length);
    if (!Buffer)
        return SEC_E_INSUFFICIENT_MEMORY;
    memcpy(Buffer, Data, Length);

    Bufs[0].BufferType = SECBUFFER_TOKEN;
    Bufs[0].cbBuffer = Sizes.cbSecurityTrailer;
    Bufs[0].pvBuffer = Buffer;
    Bufs[1].BufferType = SECBUFFER_DATA;
    Bufs[1].cbBuffer = Length - Sizes.cbSecurityTrailer;
    Bufs[1].pvBuffer = Buffer + Sizes.cbSecurityTrailer;
    Desc.ulVersion = SECBUFFER_VERSION;
    Desc.cBuffers = 2;
    Desc.pBuffers = Bufs;

    Status = DecryptMessage(&Ctx->Nego, &Desc, 0, &Qop);
    if (Status != SEC_E_OK)
    {
        CsspFree(Buffer);
        return Status;
    }

    memmove(Buffer, Bufs[1].pvBuffer, Bufs[1].cbBuffer);
    *Plain = Buffer;
    *PlainLength = Bufs[1].cbBuffer;
    return SEC_E_OK;
}

/* Wraps plaintext in TLS records */
static SECURITY_STATUS
TlsEncrypt(PCSSP_CONTEXT Ctx, const BYTE *Data, ULONG Length, BLOB_BUILDER *Out)
{
    SecPkgContext_StreamSizes *Sizes = &Ctx->TlsSizes;
    SecBuffer Bufs[4];
    SecBufferDesc Desc;
    SECURITY_STATUS Status = SEC_E_OK;
    BYTE *Record;
    ULONG Chunk, RecordSize;

    RecordSize = Sizes->cbHeader + Sizes->cbMaximumMessage + Sizes->cbTrailer;
    Record = CsspAlloc(RecordSize);
    if (!Record)
        return SEC_E_INSUFFICIENT_MEMORY;

    while (Length)
    {
        Chunk = min(Length, Sizes->cbMaximumMessage);
        memcpy(Record + Sizes->cbHeader, Data, Chunk);

        Bufs[0].BufferType = SECBUFFER_STREAM_HEADER;
        Bufs[0].cbBuffer = Sizes->cbHeader;
        Bufs[0].pvBuffer = Record;
        Bufs[1].BufferType = SECBUFFER_DATA;
        Bufs[1].cbBuffer = Chunk;
        Bufs[1].pvBuffer = Record + Sizes->cbHeader;
        Bufs[2].BufferType = SECBUFFER_STREAM_TRAILER;
        Bufs[2].cbBuffer = Sizes->cbTrailer;
        Bufs[2].pvBuffer = Record + Sizes->cbHeader + Chunk;
        Bufs[3].BufferType = SECBUFFER_EMPTY;
        Bufs[3].cbBuffer = 0;
        Bufs[3].pvBuffer = NULL;
        Desc.ulVersion = SECBUFFER_VERSION;
        Desc.cBuffers = 4;
        Desc.pBuffers = Bufs;

        Status = EncryptMessage(&Ctx->Tls, 0, &Desc, 0);
        if (Status != SEC_E_OK)
            break;

        BlobAppend(Out, Bufs[0].pvBuffer, Bufs[0].cbBuffer);
        BlobAppend(Out, Bufs[1].pvBuffer, Bufs[1].cbBuffer);
        BlobAppend(Out, Bufs[2].pvBuffer, Bufs[2].cbBuffer);
        if (Out->Failed)
        {
            Status = SEC_E_INSUFFICIENT_MEMORY;
            break;
        }
        Data += Chunk;
        Length -= Chunk;
    }

    CsspFreeSecret(Record, RecordSize);
    return Status;
}

/*
 * Decrypts the complete TLS records of the input into Ctx->Rx.
 * *Consumed tells how many input bytes were used.
 */
static SECURITY_STATUS
TlsDecrypt(PCSSP_CONTEXT Ctx, const BYTE *Data, ULONG Length, ULONG *Consumed)
{
    SecBuffer Bufs[4];
    SecBufferDesc Desc;
    SECURITY_STATUS Status;
    BYTE *Work;
    ULONG Offset = 0, i;
    BLOB_BUILDER Rx = { Ctx->Rx, Ctx->RxLength, Ctx->RxLength, FALSE };

    *Consumed = 0;
    Work = CsspAlloc(Length ? Length : 1);
    if (!Work)
        return SEC_E_INSUFFICIENT_MEMORY;

    Status = SEC_E_OK;
    while (Offset < Length)
    {
        memcpy(Work, Data + Offset, Length - Offset);
        Bufs[0].BufferType = SECBUFFER_DATA;
        Bufs[0].cbBuffer = Length - Offset;
        Bufs[0].pvBuffer = Work;
        for (i = 1; i < 4; i++)
        {
            Bufs[i].BufferType = SECBUFFER_EMPTY;
            Bufs[i].cbBuffer = 0;
            Bufs[i].pvBuffer = NULL;
        }
        Desc.ulVersion = SECBUFFER_VERSION;
        Desc.cBuffers = 4;
        Desc.pBuffers = Bufs;

        Status = DecryptMessage(&Ctx->Tls, &Desc, 0, NULL);
        if (Status == SEC_E_INCOMPLETE_MESSAGE)
            break;
        if (Status != SEC_E_OK)
        {
            ERR("DecryptMessage failed 0x%lx\n", Status);
            break;
        }

        Offset = Length;
        for (i = 0; i < 4; i++)
        {
            if (Bufs[i].BufferType == SECBUFFER_DATA)
                BlobAppend(&Rx, Bufs[i].pvBuffer, Bufs[i].cbBuffer);
            else if (Bufs[i].BufferType == SECBUFFER_EXTRA)
                Offset = Length - Bufs[i].cbBuffer;
        }
        if (Rx.Failed)
        {
            Status = SEC_E_INSUFFICIENT_MEMORY;
            break;
        }
    }

    Ctx->Rx = Rx.Data;
    Ctx->RxLength = Rx.Length;
    *Consumed = Offset;
    CsspFreeSecret(Work, Length ? Length : 1);

    if (Status == SEC_E_INCOMPLETE_MESSAGE)
        return Offset ? SEC_E_OK : SEC_E_INCOMPLETE_MESSAGE;
    return Status;
}

/* ----------------------------------------------------------------------- */
/* TSRequest construction                                                  */

static SECURITY_STATUS
BuildTsRequest(PCSSP_CONTEXT Ctx,
               const BYTE *NegoToken, ULONG NegoTokenLength,
               const BYTE *AuthInfo, ULONG AuthInfoLength,
               const BYTE *PubKeyAuth, ULONG PubKeyAuthLength,
               BOOL SendNonce,
               BLOB_BUILDER *Out)
{
    BLOB_BUILDER Fields = { 0 };

    DerAppendInteger(&Fields, 0xA0, CSSP_VERSION);

    if (NegoToken)
    {
        BLOB_BUILDER Tok = { 0 }, Seq1 = { 0 }, Seq2 = { 0 };

        DerAppendOctets(&Tok, 0xA0, NegoToken, NegoTokenLength);
        DerAppendWrapped(&Seq1, 0x30, &Tok);
        DerAppendWrapped(&Seq2, 0x30, &Seq1);
        DerAppendWrapped(&Fields, 0xA1, &Seq2);
    }
    if (AuthInfo)
        DerAppendOctets(&Fields, 0xA2, AuthInfo, AuthInfoLength);
    if (PubKeyAuth)
        DerAppendOctets(&Fields, 0xA3, PubKeyAuth, PubKeyAuthLength);
    if (SendNonce)
        DerAppendOctets(&Fields, 0xA5, Ctx->Nonce, sizeof(Ctx->Nonce));

    DerAppendWrapped(Out, 0x30, &Fields);
    return Out->Failed ? SEC_E_INSUFFICIENT_MEMORY : SEC_E_OK;
}

static VOID
AppendUtf16(BLOB_BUILDER *Out, const WCHAR *Str, ULONG Length)
{
    ULONG i;
    BYTE Ch[2];

    for (i = 0; i < Length; i++)
    {
        Ch[0] = (BYTE)Str[i];
        Ch[1] = (BYTE)(Str[i] >> 8);
        BlobAppend(Out, Ch, 2);
    }
}

/* TSCredentials { credType 1, credentials TSPasswordCreds } */
static SECURITY_STATUS
BuildTsCredentials(PCSSP_CRED Cred, BLOB_BUILDER *Out)
{
    BLOB_BUILDER Domain = { 0 }, User = { 0 }, Password = { 0 };
    BLOB_BUILDER Fields = { 0 }, PasswordCreds = { 0 }, CredFields = { 0 };

    AppendUtf16(&Domain, Cred->Domain, Cred->DomainLength);
    AppendUtf16(&User, Cred->User, Cred->UserLength);
    AppendUtf16(&Password, Cred->Password, Cred->PasswordLength);

    DerAppendOctets(&Fields, 0xA0, Domain.Data, Domain.Length);
    DerAppendOctets(&Fields, 0xA1, User.Data, User.Length);
    DerAppendOctets(&Fields, 0xA2, Password.Data, Password.Length);
    if (Domain.Failed || User.Failed || Password.Failed)
        Fields.Failed = TRUE;
    BlobFree(&Domain);
    BlobFree(&User);
    BlobFree(&Password);
    DerAppendWrapped(&PasswordCreds, 0x30, &Fields);

    DerAppendInteger(&CredFields, 0xA0, 1);
    if (PasswordCreds.Failed)
        CredFields.Failed = TRUE;
    else
        DerAppendOctets(&CredFields, 0xA1, PasswordCreds.Data, PasswordCreds.Length);
    BlobFree(&PasswordCreds);
    DerAppendWrapped(Out, 0x30, &CredFields);

    return Out->Failed ? SEC_E_INSUFFICIENT_MEMORY : SEC_E_OK;
}

/* ----------------------------------------------------------------------- */
/* Handshake steps                                                         */

static SECURITY_STATUS
MapErrorCode(LONG ErrorCode)
{
    switch (ErrorCode)
    {
        case STATUS_LOGON_FAILURE:
        case STATUS_ACCOUNT_RESTRICTION:
        case STATUS_ACCOUNT_DISABLED:
        case STATUS_ACCOUNT_LOCKED_OUT:
            return SEC_E_LOGON_DENIED;
        case STATUS_PASSWORD_EXPIRED:
        case STATUS_PASSWORD_MUST_CHANGE:
            return SEC_E_LOGON_DENIED;
        default:
            if ((ErrorCode & 0xFFFF0000) == 0x80090000)
                return (SECURITY_STATUS)ErrorCode;
            return SEC_E_INTERNAL_ERROR;
    }
}

static SECURITY_STATUS
StartNego(PCSSP_CONTEXT Ctx, BLOB_BUILDER *Out)
{
    SEC_WINNT_AUTH_IDENTITY_W Identity;
    const CERT_CONTEXT *Cert = NULL;
    SECURITY_STATUS Status;
    SecBuffer OutBuf;
    SecBufferDesc OutDesc;
    BLOB_BUILDER Req = { 0 };
    ULONG Attrs;
    TimeStamp Expiry;

    Status = QueryContextAttributesW(&Ctx->Tls, SECPKG_ATTR_STREAM_SIZES, &Ctx->TlsSizes);
    if (Status != SEC_E_OK)
        return Status;

    /* The server's public key, which pubKeyAuth binds to the authentication */
    Status = QueryContextAttributesW(&Ctx->Tls, SECPKG_ATTR_REMOTE_CERT_CONTEXT, (PVOID)&Cert);
    if (Status != SEC_E_OK || !Cert)
    {
        ERR("no server certificate: 0x%lx\n", Status);
        return Status != SEC_E_OK ? Status : SEC_E_INTERNAL_ERROR;
    }
    Ctx->PublicKeyLength = Cert->pCertInfo->SubjectPublicKeyInfo.PublicKey.cbData;
    Ctx->PublicKey = CsspAlloc(Ctx->PublicKeyLength);
    if (Ctx->PublicKey)
        memcpy(Ctx->PublicKey, Cert->pCertInfo->SubjectPublicKeyInfo.PublicKey.pbData, Ctx->PublicKeyLength);
    CertFreeCertificateContext(Cert);
    if (!Ctx->PublicKey)
        return SEC_E_INSUFFICIENT_MEMORY;

    if (!RtlGenRandom(Ctx->Nonce, sizeof(Ctx->Nonce)))
        return SEC_E_INTERNAL_ERROR;

    Identity.User = (unsigned short *)Ctx->Cred->User;
    Identity.UserLength = Ctx->Cred->UserLength;
    Identity.Domain = (unsigned short *)Ctx->Cred->Domain;
    Identity.DomainLength = Ctx->Cred->DomainLength;
    Identity.Password = (unsigned short *)Ctx->Cred->Password;
    Identity.PasswordLength = Ctx->Cred->PasswordLength;
    Identity.Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;

    Status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"Negotiate", SECPKG_CRED_OUTBOUND, NULL,
                                       Ctx->Cred->HaveIdentity ? &Identity : NULL,
                                       NULL, NULL, &Ctx->NegoCred, &Expiry);
    if (Status != SEC_E_OK)
        return Status;
    Ctx->HaveNegoCred = TRUE;

    OutBuf.BufferType = SECBUFFER_TOKEN;
    OutBuf.cbBuffer = 0;
    OutBuf.pvBuffer = NULL;
    OutDesc.ulVersion = SECBUFFER_VERSION;
    OutDesc.cBuffers = 1;
    OutDesc.pBuffers = &OutBuf;

    Status = InitializeSecurityContextW(&Ctx->NegoCred, NULL, Ctx->TargetName,
                                        ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_MUTUAL_AUTH |
                                        ISC_REQ_CONFIDENTIALITY | ISC_REQ_INTEGRITY |
                                        ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
                                        ISC_REQ_CONNECTION | ISC_REQ_DELEGATE,
                                        0, SECURITY_NATIVE_DREP, NULL, 0, &Ctx->Nego,
                                        &OutDesc, &Attrs, &Expiry);
    if (Status != SEC_I_CONTINUE_NEEDED && Status != SEC_E_OK)
    {
        ERR("SPNEGO InitializeSecurityContext failed 0x%lx\n", Status);
        return Status;
    }
    Ctx->HaveNego = TRUE;

    Status = BuildTsRequest(Ctx, OutBuf.pvBuffer, OutBuf.cbBuffer, NULL, 0, NULL, 0, TRUE, &Req);
    FreeContextBuffer(OutBuf.pvBuffer);
    if (Status == SEC_E_OK)
        Status = TlsEncrypt(Ctx, Req.Data, Req.Length, Out);
    BlobFree(&Req);
    if (Status != SEC_E_OK)
        return Status;

    Ctx->State = CsspNego;
    return SEC_I_CONTINUE_NEEDED;
}

/* pubKeyAuth for the client: hash (version 5+) or the public key itself */
static SECURITY_STATUS
BuildPubKeyAuth(PCSSP_CONTEXT Ctx, BLOB_BUILDER *Out)
{
    BYTE Hash[32];

    if (Ctx->PeerVersion >= 5)
    {
        if (!Sha256((const BYTE *)ClientServerHashMagic, sizeof(ClientServerHashMagic),
                    Ctx->Nonce, sizeof(Ctx->Nonce),
                    Ctx->PublicKey, Ctx->PublicKeyLength, Hash))
        {
            return SEC_E_INTERNAL_ERROR;
        }
        return NegoEncrypt(Ctx, Hash, sizeof(Hash), Out);
    }

    return NegoEncrypt(Ctx, Ctx->PublicKey, Ctx->PublicKeyLength, Out);
}

static SECURITY_STATUS
VerifyServerPubKeyAuth(PCSSP_CONTEXT Ctx, const BYTE *Data, ULONG Length)
{
    SECURITY_STATUS Status;
    BYTE *Plain;
    ULONG PlainLength;
    BYTE Hash[32];
    BOOL Match;

    Status = NegoDecrypt(Ctx, Data, Length, &Plain, &PlainLength);
    if (Status != SEC_E_OK)
        return Status;

    if (Ctx->PeerVersion >= 5)
    {
        if (!Sha256((const BYTE *)ServerClientHashMagic, sizeof(ServerClientHashMagic),
                    Ctx->Nonce, sizeof(Ctx->Nonce),
                    Ctx->PublicKey, Ctx->PublicKeyLength, Hash))
        {
            CsspFree(Plain);
            return SEC_E_INTERNAL_ERROR;
        }
        Match = (PlainLength == sizeof(Hash) && !memcmp(Plain, Hash, sizeof(Hash)));
    }
    else
    {
        /* The server returns the key with its first byte incremented */
        Match = (PlainLength == Ctx->PublicKeyLength && PlainLength > 0 &&
                 Plain[0] == (BYTE)(Ctx->PublicKey[0] + 1) &&
                 !memcmp(Plain + 1, Ctx->PublicKey + 1, PlainLength - 1));
    }
    CsspFree(Plain);

    if (!Match)
    {
        ERR("the server's pubKeyAuth does not match its certificate\n");
        return SEC_E_MESSAGE_ALTERED;
    }
    return SEC_E_OK;
}

/* One complete TSRequest from the server */
static SECURITY_STATUS
HandleTsRequest(PCSSP_CONTEXT Ctx, const TS_REQUEST *Req, BLOB_BUILDER *Out)
{
    SECURITY_STATUS Status;
    BLOB_BUILDER Msg = { 0 };

    if (Req->HaveErrorCode)
    {
        ERR("the server failed the authentication: 0x%08lx\n", Req->ErrorCode);
        return MapErrorCode(Req->ErrorCode);
    }
    if (Req->Version <= 0)
        return SEC_E_INVALID_TOKEN;
    Ctx->PeerVersion = (ULONG)Req->Version;

    if (Ctx->State == CsspNego)
    {
        SecBuffer InBuf, OutBuf;
        SecBufferDesc InDesc, OutDesc;
        ULONG Attrs;
        TimeStamp Expiry;
        BLOB_BUILDER PubKeyAuth = { 0 };

        if (!Req->NegoToken)
            return SEC_E_INVALID_TOKEN;

        InBuf.BufferType = SECBUFFER_TOKEN;
        InBuf.cbBuffer = Req->NegoTokenLength;
        InBuf.pvBuffer = (PVOID)Req->NegoToken;
        InDesc.ulVersion = SECBUFFER_VERSION;
        InDesc.cBuffers = 1;
        InDesc.pBuffers = &InBuf;
        OutBuf.BufferType = SECBUFFER_TOKEN;
        OutBuf.cbBuffer = 0;
        OutBuf.pvBuffer = NULL;
        OutDesc.ulVersion = SECBUFFER_VERSION;
        OutDesc.cBuffers = 1;
        OutDesc.pBuffers = &OutBuf;

        Status = InitializeSecurityContextW(&Ctx->NegoCred, &Ctx->Nego, Ctx->TargetName,
                                            ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_MUTUAL_AUTH |
                                            ISC_REQ_CONFIDENTIALITY | ISC_REQ_INTEGRITY |
                                            ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
                                            ISC_REQ_CONNECTION | ISC_REQ_DELEGATE,
                                            0, SECURITY_NATIVE_DREP, &InDesc, 0, &Ctx->Nego,
                                            &OutDesc, &Attrs, &Expiry);
        if (Status != SEC_E_OK && Status != SEC_I_CONTINUE_NEEDED)
        {
            ERR("SPNEGO InitializeSecurityContext failed 0x%lx\n", Status);
            return Status;
        }

        if (Status == SEC_E_OK)
        {
            /* Authentication done on our side: bind it to the TLS channel */
            Status = BuildPubKeyAuth(Ctx, &PubKeyAuth);
            if (Status == SEC_E_OK)
            {
                Status = BuildTsRequest(Ctx, OutBuf.pvBuffer, OutBuf.cbBuffer, NULL, 0,
                                        PubKeyAuth.Data, PubKeyAuth.Length, TRUE, &Msg);
            }
            BlobFree(&PubKeyAuth);
            Ctx->State = CsspPubKeyAuth;
        }
        else
        {
            Status = BuildTsRequest(Ctx, OutBuf.pvBuffer, OutBuf.cbBuffer, NULL, 0, NULL, 0, TRUE, &Msg);
        }
        FreeContextBuffer(OutBuf.pvBuffer);

        if (Status == SEC_E_OK)
            Status = TlsEncrypt(Ctx, Msg.Data, Msg.Length, Out);
        BlobFree(&Msg);
        return Status == SEC_E_OK ? SEC_I_CONTINUE_NEEDED : Status;
    }

    if (Ctx->State == CsspPubKeyAuth)
    {
        BLOB_BUILDER Creds = { 0 }, AuthInfo = { 0 };

        if (!Req->PubKeyAuth)
            return SEC_E_INVALID_TOKEN;

        Status = VerifyServerPubKeyAuth(Ctx, Req->PubKeyAuth, Req->PubKeyAuthLength);
        if (Status != SEC_E_OK)
            return Status;

        /* Delegate the credentials */
        if (!Ctx->Cred->HaveIdentity)
        {
            FIXME("delegating the logon session's credentials is not supported\n");
            return SEC_E_NO_CREDENTIALS;
        }
        Status = BuildTsCredentials(Ctx->Cred, &Creds);
        if (Status == SEC_E_OK)
            Status = NegoEncrypt(Ctx, Creds.Data, Creds.Length, &AuthInfo);
        BlobFree(&Creds);
        if (Status == SEC_E_OK)
            Status = BuildTsRequest(Ctx, NULL, 0, AuthInfo.Data, AuthInfo.Length, NULL, 0, FALSE, &Msg);
        BlobFree(&AuthInfo);
        if (Status == SEC_E_OK)
            Status = TlsEncrypt(Ctx, Msg.Data, Msg.Length, Out);
        BlobFree(&Msg);
        if (Status != SEC_E_OK)
            return Status;

        Ctx->State = CsspDone;
        return SEC_E_OK;
    }

    return SEC_E_INVALID_TOKEN;
}

/* ----------------------------------------------------------------------- */
/* SSPI entry points                                                       */

static SecPkgInfoW CsspPackageInfo =
{
    0x00810733,                 /* as Windows 8.1 reports */
    1,
    0xFFFF,
    CSSP_MAX_TOKEN,
    (SEC_WCHAR *)CREDSSP_NAME,
    (SEC_WCHAR *)L"Microsoft CredSSP Security Provider"
};

static int
FindBuffer(PSecBufferDesc Desc, ULONG Type)
{
    ULONG i;

    if (!Desc)
        return -1;
    for (i = 0; i < Desc->cBuffers; i++)
    {
        if ((Desc->pBuffers[i].BufferType & ~SECBUFFER_ATTRMASK) == Type)
            return i;
    }
    return -1;
}

SECURITY_STATUS SEC_ENTRY
SpEnumerateSecurityPackagesW(PULONG pcPackages, PSecPkgInfoW *ppPackageInfo)
{
    SIZE_T NameSize = (wcslen(CsspPackageInfo.Name) + 1) * sizeof(WCHAR);
    SIZE_T CommentSize = (wcslen(CsspPackageInfo.Comment) + 1) * sizeof(WCHAR);
    PSecPkgInfoW Info;

    Info = CsspAlloc(sizeof(*Info) + NameSize + CommentSize);
    if (!Info)
        return SEC_E_INSUFFICIENT_MEMORY;

    *Info = CsspPackageInfo;
    Info->Name = (SEC_WCHAR *)(Info + 1);
    memcpy(Info->Name, CsspPackageInfo.Name, NameSize);
    Info->Comment = (SEC_WCHAR *)((BYTE *)Info->Name + NameSize);
    memcpy(Info->Comment, CsspPackageInfo.Comment, CommentSize);

    *pcPackages = 1;
    *ppPackageInfo = Info;
    return SEC_E_OK;
}

SECURITY_STATUS SEC_ENTRY
SpQuerySecurityPackageInfoW(SEC_WCHAR *pszPackageName, PSecPkgInfoW *ppPackageInfo)
{
    ULONG Count;

    if (!pszPackageName || _wcsicmp(pszPackageName, CREDSSP_NAME))
        return SEC_E_SECPKG_NOT_FOUND;
    return SpEnumerateSecurityPackagesW(&Count, ppPackageInfo);
}

SECURITY_STATUS SEC_ENTRY
SpFreeContextBuffer(PVOID pvContextBuffer)
{
    CsspFree(pvContextBuffer);
    return SEC_E_OK;
}

static VOID
FreeCred(PCSSP_CRED Cred)
{
    if (!Cred)
        return;
    if (SecIsValidHandle(&Cred->Tls))
        FreeCredentialsHandle(&Cred->Tls);
    CsspFree(Cred->User);
    CsspFree(Cred->Domain);
    CsspFreeSecret(Cred->Password, (Cred->PasswordLength + 1) * sizeof(WCHAR));
    CsspFree(Cred);
}

SECURITY_STATUS SEC_ENTRY
SpAcquireCredentialsHandleW(SEC_WCHAR *pszPrincipal, SEC_WCHAR *pszPackage,
                            ULONG fCredentialUse, PLUID pvLogonID, PVOID pAuthData,
                            SEC_GET_KEY_FN pGetKeyFn, PVOID pvGetKeyArgument,
                            PCredHandle phCredential, PTimeStamp ptsExpiry)
{
    PCREDSSP_CRED CredsspCred = pAuthData;
    PSEC_WINNT_AUTH_IDENTITY_W Identity;
    SCHANNEL_CRED DefaultTls;
    PCSSP_CRED Cred;
    SECURITY_STATUS Status;

    TRACE("(%s %s 0x%lx %p %p)\n", debugstr_w(pszPrincipal), debugstr_w(pszPackage),
          fCredentialUse, pvLogonID, pAuthData);

    if (!phCredential)
        return SEC_E_INVALID_HANDLE;
    if (fCredentialUse != SECPKG_CRED_OUTBOUND)
    {
        FIXME("only the client side is implemented\n");
        return SEC_E_UNSUPPORTED_FUNCTION;
    }
    if (!CredsspCred)
        return SEC_E_NO_CREDENTIALS;
    if (CredsspCred->Type == CredsspCredEx)
        CredsspCred = &((PCREDSSP_CRED_EX)pAuthData)->Cred;

    /*
     * Like Windows 8.1: CredsspSubmitBufferBoth carries optional SCHANNEL_CRED
     * and SEC_WINNT_AUTH_IDENTITY, CredsspSchannelCreds only the former.
     * Missing SPNEGO credentials mean the caller's logon session.
     */
    switch (CredsspCred->Type)
    {
        case CredsspSubmitBufferBoth:
        case CredsspSubmitBufferBothOld:
            Identity = CredsspCred->pSpnegoCred;
            break;
        case CredsspSchannelCreds:
            Identity = NULL;
            break;
        default:
            FIXME("credential type %d is not supported\n", CredsspCred->Type);
            return SEC_E_UNKNOWN_CREDENTIALS;
    }

    Cred = CsspAlloc(sizeof(*Cred));
    if (!Cred)
        return SEC_E_INSUFFICIENT_MEMORY;
    SecInvalidateHandle(&Cred->Tls);

    if (!Identity)
    {
        Cred->HaveIdentity = FALSE;
    }
    else if (Identity->Flags & SEC_WINNT_AUTH_IDENTITY_ANSI)
    {
        Cred->User = CsspDupA((char *)Identity->User, Identity->UserLength, &Cred->UserLength);
        Cred->Domain = CsspDupA((char *)Identity->Domain, Identity->DomainLength, &Cred->DomainLength);
        Cred->Password = CsspDupA((char *)Identity->Password, Identity->PasswordLength, &Cred->PasswordLength);
    }
    else
    {
        Cred->User = CsspDupW(Identity->User, Identity->UserLength);
        Cred->Domain = CsspDupW(Identity->Domain, Identity->DomainLength);
        Cred->Password = CsspDupW(Identity->Password, Identity->PasswordLength);
        Cred->UserLength = Identity->UserLength;
        Cred->DomainLength = Identity->DomainLength;
        Cred->PasswordLength = Identity->PasswordLength;
    }
    if (Identity)
        Cred->HaveIdentity = TRUE;
    if (Identity && (!Cred->User || !Cred->Domain || !Cred->Password))
    {
        FreeCred(Cred);
        return SEC_E_INSUFFICIENT_MEMORY;
    }

    /* The TLS side: the caller's Schannel credentials, else the defaults */
    if (!CredsspCred->pSchannelCred)
    {
        ZeroMemory(&DefaultTls, sizeof(DefaultTls));
        DefaultTls.dwVersion = SCHANNEL_CRED_VERSION;
        DefaultTls.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION;
    }
    Status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)UNISP_NAME_W, SECPKG_CRED_OUTBOUND, NULL,
                                       CredsspCred->pSchannelCred ? CredsspCred->pSchannelCred : &DefaultTls,
                                       NULL, NULL, &Cred->Tls, ptsExpiry);
    if (Status != SEC_E_OK)
    {
        SecInvalidateHandle(&Cred->Tls);
        FreeCred(Cred);
        return Status;
    }

    phCredential->dwLower = (ULONG_PTR)Cred;
    phCredential->dwUpper = 0;
    return SEC_E_OK;
}

SECURITY_STATUS SEC_ENTRY
SpFreeCredentialsHandle(PCredHandle phCredential)
{
    if (!phCredential)
        return SEC_E_INVALID_HANDLE;
    FreeCred((PCSSP_CRED)phCredential->dwLower);
    SecInvalidateHandle(phCredential);
    return SEC_E_OK;
}

static VOID
FreeContext(PCSSP_CONTEXT Ctx)
{
    if (!Ctx)
        return;
    if (Ctx->HaveNego)
        DeleteSecurityContext(&Ctx->Nego);
    if (Ctx->HaveNegoCred)
        FreeCredentialsHandle(&Ctx->NegoCred);
    if (Ctx->HaveTls)
        DeleteSecurityContext(&Ctx->Tls);
    CsspFree(Ctx->TargetName);
    CsspFree(Ctx->HostName);
    CsspFree(Ctx->PublicKey);
    CsspFreeSecret(Ctx->Rx, Ctx->RxLength);
    CsspFree(Ctx);
}

/* "TERMSRV/host:port" -> "host" for Schannel */
static WCHAR *
HostFromTarget(const WCHAR *Target)
{
    const WCHAR *Start, *End;

    if (!Target)
        return NULL;
    Start = wcschr(Target, L'/');
    Start = Start ? Start + 1 : Target;
    End = wcschr(Start, L':');
    if (!End)
        End = Start + wcslen(Start);
    return CsspDupW(Start, (ULONG)(End - Start));
}

static SECURITY_STATUS
HandOut(PSecBufferDesc pOutput, ULONG fContextReq, BLOB_BUILDER *Out)
{
    int Index = FindBuffer(pOutput, SECBUFFER_TOKEN);
    PSecBuffer Buf;

    if (Index < 0)
        return Out->Length ? SEC_E_BUFFER_TOO_SMALL : SEC_E_OK;
    Buf = &pOutput->pBuffers[Index];

    if (!Out->Length)
    {
        Buf->cbBuffer = 0;
        if (fContextReq & ISC_REQ_ALLOCATE_MEMORY)
            Buf->pvBuffer = NULL;
        return SEC_E_OK;
    }

    if (fContextReq & ISC_REQ_ALLOCATE_MEMORY)
    {
        Buf->pvBuffer = HeapAlloc(GetProcessHeap(), 0, Out->Length);
        if (!Buf->pvBuffer)
            return SEC_E_INSUFFICIENT_MEMORY;
    }
    else if (!Buf->pvBuffer || Buf->cbBuffer < Out->Length)
    {
        return SEC_E_BUFFER_TOO_SMALL;
    }
    memcpy(Buf->pvBuffer, Out->Data, Out->Length);
    Buf->cbBuffer = Out->Length;
    return SEC_E_OK;
}

static ULONG
ContextAttributes(PCSSP_CONTEXT Ctx, ULONG fContextReq)
{
    ULONG Attrs = Ctx->TlsAttributes & ~ISC_RET_ALLOCATED_MEMORY;
    if (fContextReq & ISC_REQ_ALLOCATE_MEMORY)
        Attrs |= ISC_RET_ALLOCATED_MEMORY;
    return Attrs;
}

SECURITY_STATUS SEC_ENTRY
SpInitializeSecurityContextW(PCredHandle phCredential, PCtxtHandle phContext,
                             SEC_WCHAR *pszTargetName, ULONG fContextReq,
                             ULONG Reserved1, ULONG TargetDataRep,
                             PSecBufferDesc pInput, ULONG Reserved2,
                             PCtxtHandle phNewContext, PSecBufferDesc pOutput,
                             ULONG *pfContextAttr, PTimeStamp ptsExpiry)
{
    PCSSP_CONTEXT Ctx;
    SECURITY_STATUS Status;
    BLOB_BUILDER Out = { 0 };
    int InIndex;

    TRACE("(%p %p %s 0x%lx %p %p)\n", phCredential, phContext, debugstr_w(pszTargetName),
          fContextReq, pInput, pOutput);

    if (!phContext)
    {
        if (!phCredential || !phCredential->dwLower || !phNewContext)
            return SEC_E_INVALID_HANDLE;

        Ctx = CsspAlloc(sizeof(*Ctx));
        if (!Ctx)
            return SEC_E_INSUFFICIENT_MEMORY;
        Ctx->Cred = (PCSSP_CRED)phCredential->dwLower;
        Ctx->ContextReq = fContextReq;
        Ctx->State = CsspTls;
        if (pszTargetName)
        {
            Ctx->TargetName = CsspDupW(pszTargetName, (ULONG)wcslen(pszTargetName));
            Ctx->HostName = HostFromTarget(pszTargetName);
            if (!Ctx->TargetName || !Ctx->HostName)
            {
                FreeContext(Ctx);
                return SEC_E_INSUFFICIENT_MEMORY;
            }
        }
        phNewContext->dwLower = (ULONG_PTR)Ctx;
        phNewContext->dwUpper = 0;
    }
    else
    {
        Ctx = (PCSSP_CONTEXT)phContext->dwLower;
        if (!Ctx)
            return SEC_E_INVALID_HANDLE;
        if (phNewContext)
            *phNewContext = *phContext;
    }

    switch (Ctx->State)
    {
        case CsspTls:
        {
            SecBuffer OutBuf;
            SecBufferDesc OutDesc;
            ULONG Attrs;

            OutBuf.BufferType = SECBUFFER_TOKEN;
            OutBuf.cbBuffer = 0;
            OutBuf.pvBuffer = NULL;
            OutDesc.ulVersion = SECBUFFER_VERSION;
            OutDesc.cBuffers = 1;
            OutDesc.pBuffers = &OutBuf;

            Status = InitializeSecurityContextW(&Ctx->Cred->Tls, Ctx->HaveTls ? &Ctx->Tls : NULL,
                                                Ctx->HostName,
                                                ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_CONFIDENTIALITY |
                                                ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
                                                ISC_REQ_STREAM | ISC_REQ_MANUAL_CRED_VALIDATION,
                                                0, 0, Ctx->HaveTls ? pInput : NULL, 0, &Ctx->Tls,
                                                &OutDesc, &Attrs, ptsExpiry);
            if (Status == SEC_I_CONTINUE_NEEDED || Status == SEC_E_OK ||
                Status == SEC_E_INCOMPLETE_MESSAGE)
            {
                Ctx->HaveTls = TRUE;
                if (Status != SEC_E_INCOMPLETE_MESSAGE)
                    Ctx->TlsAttributes = Attrs;
            }
            if (OutBuf.pvBuffer)
            {
                BlobAppend(&Out, OutBuf.pvBuffer, OutBuf.cbBuffer);
                FreeContextBuffer(OutBuf.pvBuffer);
            }

            if (Status == SEC_E_OK)
            {
                /* TLS is up: the TSRequest exchange starts right away */
                Status = StartNego(Ctx, &Out);
            }
            break;
        }

        case CsspNego:
        case CsspPubKeyAuth:
        {
            ULONG Consumed = 0, Total;
            TS_REQUEST Req;

            InIndex = FindBuffer(pInput, SECBUFFER_TOKEN);
            if (InIndex < 0)
            {
                Status = SEC_E_INVALID_TOKEN;
                break;
            }

            Status = TlsDecrypt(Ctx, pInput->pBuffers[InIndex].pvBuffer,
                                pInput->pBuffers[InIndex].cbBuffer, &Consumed);
            if (Status != SEC_E_OK)
                break;

            /* Tell the caller about the bytes that belong to the next record */
            if (pInput->cBuffers > (ULONG)InIndex + 1)
            {
                PSecBuffer Extra = &pInput->pBuffers[InIndex + 1];
                ULONG Left = pInput->pBuffers[InIndex].cbBuffer - Consumed;

                if (Left)
                {
                    Extra->BufferType = SECBUFFER_EXTRA;
                    Extra->cbBuffer = Left;
                }
                else
                {
                    Extra->BufferType = SECBUFFER_EMPTY;
                    Extra->cbBuffer = 0;
                }
            }

            Total = DerCompleteLength(Ctx->Rx, Ctx->RxLength);
            if (!Total)
            {
                /* The TSRequest continues in the next record */
                Status = SEC_I_CONTINUE_NEEDED;
                break;
            }

            if (!ParseTsRequest(Ctx->Rx, Total, &Req))
            {
                ERR("malformed TSRequest\n");
                Status = SEC_E_INVALID_TOKEN;
                break;
            }
            Status = HandleTsRequest(Ctx, &Req, &Out);

            memmove(Ctx->Rx, Ctx->Rx + Total, Ctx->RxLength - Total);
            Ctx->RxLength -= Total;
            break;
        }

        default:
            Status = SEC_E_INVALID_HANDLE;
            break;
    }

    if (Status == SEC_E_OK || Status == SEC_I_CONTINUE_NEEDED)
    {
        SECURITY_STATUS HandStatus = HandOut(pOutput, fContextReq, &Out);
        if (HandStatus != SEC_E_OK)
            Status = HandStatus;
    }
    else if (Status != SEC_E_INCOMPLETE_MESSAGE)
    {
        Ctx->State = CsspFailed;
    }
    BlobFree(&Out);

    if (pfContextAttr)
        *pfContextAttr = ContextAttributes(Ctx, fContextReq);

    if (!phContext && Status != SEC_E_OK && Status != SEC_I_CONTINUE_NEEDED &&
        Status != SEC_E_INCOMPLETE_MESSAGE)
    {
        FreeContext(Ctx);
        phNewContext->dwLower = 0;
    }

    TRACE("returning 0x%lx\n", Status);
    return Status;
}

SECURITY_STATUS SEC_ENTRY
SpDeleteSecurityContext(PCtxtHandle phContext)
{
    if (!phContext)
        return SEC_E_INVALID_HANDLE;
    FreeContext((PCSSP_CONTEXT)phContext->dwLower);
    SecInvalidateHandle(phContext);
    return SEC_E_OK;
}

SECURITY_STATUS SEC_ENTRY
SpQueryContextAttributesW(PCtxtHandle phContext, ULONG ulAttribute, PVOID pBuffer)
{
    PCSSP_CONTEXT Ctx;

    if (!phContext || !(Ctx = (PCSSP_CONTEXT)phContext->dwLower))
        return SEC_E_INVALID_HANDLE;

    if (ulAttribute == SECPKG_ATTR_PACKAGE_INFO)
    {
        PSecPkgContext_PackageInfoW Info = pBuffer;
        ULONG Count;
        return SpEnumerateSecurityPackagesW(&Count, &Info->PackageInfo);
    }

    /* The established context is the TLS channel */
    if (!Ctx->HaveTls)
        return SEC_E_INVALID_HANDLE;
    return QueryContextAttributesW(&Ctx->Tls, ulAttribute, pBuffer);
}

SECURITY_STATUS SEC_ENTRY
SpEncryptMessage(PCtxtHandle phContext, ULONG fQOP, PSecBufferDesc pMessage, ULONG MessageSeqNo)
{
    PCSSP_CONTEXT Ctx;

    if (!phContext || !(Ctx = (PCSSP_CONTEXT)phContext->dwLower) || Ctx->State != CsspDone)
        return SEC_E_INVALID_HANDLE;
    return EncryptMessage(&Ctx->Tls, fQOP, pMessage, MessageSeqNo);
}

SECURITY_STATUS SEC_ENTRY
SpDecryptMessage(PCtxtHandle phContext, PSecBufferDesc pMessage, ULONG MessageSeqNo, PULONG pfQOP)
{
    PCSSP_CONTEXT Ctx;

    if (!phContext || !(Ctx = (PCSSP_CONTEXT)phContext->dwLower) || Ctx->State != CsspDone)
        return SEC_E_INVALID_HANDLE;
    return DecryptMessage(&Ctx->Tls, pMessage, MessageSeqNo, pfQOP);
}

SECURITY_STATUS SEC_ENTRY
SpApplyControlToken(PCtxtHandle phContext, PSecBufferDesc pInput)
{
    PCSSP_CONTEXT Ctx;

    if (!phContext || !(Ctx = (PCSSP_CONTEXT)phContext->dwLower) || !Ctx->HaveTls)
        return SEC_E_INVALID_HANDLE;
    return ApplyControlToken(&Ctx->Tls, pInput);
}

SECURITY_STATUS SEC_ENTRY
SpQueryCredentialsAttributesW(PCredHandle phCredential, ULONG ulAttribute, PVOID pBuffer)
{
    PCSSP_CRED Cred;

    if (!phCredential || !(Cred = (PCSSP_CRED)phCredential->dwLower))
        return SEC_E_INVALID_HANDLE;
    return QueryCredentialsAttributesW(&Cred->Tls, ulAttribute, pBuffer);
}

static SecurityFunctionTableW CsspFunctionTableW =
{
    SECURITY_SUPPORT_PROVIDER_INTERFACE_VERSION,
    SpEnumerateSecurityPackagesW,
    SpQueryCredentialsAttributesW,
    SpAcquireCredentialsHandleW,
    SpFreeCredentialsHandle,
    NULL,                               /* Reserved2 */
    SpInitializeSecurityContextW,
    NULL,                               /* AcceptSecurityContext */
    NULL,                               /* CompleteAuthToken */
    SpDeleteSecurityContext,
    SpApplyControlToken,
    SpQueryContextAttributesW,
    NULL,                               /* ImpersonateSecurityContext */
    NULL,                               /* RevertSecurityContext */
    NULL,                               /* MakeSignature */
    NULL,                               /* VerifySignature */
    SpFreeContextBuffer,
    SpQuerySecurityPackageInfoW,
    NULL,                               /* Reserved3 */
    NULL,                               /* Reserved4 */
    NULL,                               /* ExportSecurityContext */
    NULL,                               /* ImportSecurityContextW */
    NULL,                               /* AddCredentialsW */
    NULL,                               /* Reserved8 */
    NULL,                               /* QuerySecurityContextToken */
    SpEncryptMessage,
    SpDecryptMessage,
    NULL,                               /* SetContextAttributesW */
};

PSecurityFunctionTableW SEC_ENTRY
InitSecurityInterfaceW(VOID)
{
    return &CsspFunctionTableW;
}

BOOL WINAPI
DllMain(HINSTANCE hInstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
    if (fdwReason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(hInstDLL);
    return TRUE;
}
