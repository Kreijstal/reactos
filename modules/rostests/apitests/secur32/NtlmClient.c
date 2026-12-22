/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for the NTLM client side (MS-NLMP) of InitializeSecurityContext,
 *              EncryptMessage and DecryptMessage
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>
#include <windef.h>
#include <winbase.h>
#define SECURITY_WIN32
#include <security.h>

/*
 * The test plays the server: it answers the client's NEGOTIATE_MESSAGE with a
 * CHALLENGE_MESSAGE of its own and checks the AUTHENTICATE_MESSAGE with the
 * password it knows. All the crypto is recomputed here from MS-NLMP, so the
 * test holds for any correct client, Windows' included.
 */

/* advapi32 exports */
typedef struct
{
    unsigned int buf[4];
    unsigned int i[2];
    unsigned char in[64];
    unsigned char digest[16];
} MD4_CTX;

typedef struct
{
    unsigned int i[2];
    unsigned int buf[4];
    unsigned char in[64];
    unsigned char digest[16];
} MD5_CTX;

VOID WINAPI MD4Init(MD4_CTX *ctx);
VOID WINAPI MD4Update(MD4_CTX *ctx, const unsigned char *buf, unsigned int len);
VOID WINAPI MD4Final(MD4_CTX *ctx);
VOID WINAPI MD5Init(MD5_CTX *ctx);
VOID WINAPI MD5Update(MD5_CTX *ctx, const unsigned char *buf, unsigned int len);
VOID WINAPI MD5Final(MD5_CTX *ctx);

struct ustring
{
    DWORD Length;
    DWORD MaximumLength;
    unsigned char *Buffer;
};
NTSTATUS WINAPI SystemFunction032(struct ustring *data, const struct ustring *key);

#define NTLMSSP_NEGOTIATE_UNICODE       0x00000001
#define NTLMSSP_REQUEST_TARGET          0x00000004
#define NTLMSSP_NEGOTIATE_SIGN          0x00000010
#define NTLMSSP_NEGOTIATE_SEAL          0x00000020
#define NTLMSSP_NEGOTIATE_NTLM          0x00000200
#define NTLMSSP_NEGOTIATE_ALWAYS_SIGN   0x00008000
#define NTLMSSP_TARGET_TYPE_SERVER      0x00020000
#define NTLMSSP_NEGOTIATE_EXTENDED_SESSIONSECURITY 0x00080000
#define NTLMSSP_NEGOTIATE_TARGET_INFO   0x00800000
#define NTLMSSP_NEGOTIATE_VERSION       0x02000000
#define NTLMSSP_NEGOTIATE_128           0x20000000
#define NTLMSSP_NEGOTIATE_KEY_EXCH      0x40000000
#define NTLMSSP_NEGOTIATE_56            0x80000000

#define MsvAvEOL                0
#define MsvAvNbComputerName     1
#define MsvAvNbDomainName       2
#define MsvAvDnsComputerName    3
#define MsvAvFlags              6
#define MsvAvTimestamp          7
#define MsvAvTargetName         9

static const WCHAR TestUser[] = L"User";
static const WCHAR TestDomain[] = L"Domain";
static const WCHAR TestPassword[] = L"Password";
static const WCHAR TestTarget[] = L"TERMSRV/server.example";
static const BYTE ServerChallenge[8] = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef };
static const BYTE ServerTimestamp[8] = { 0x00, 0x80, 0x3e, 0xd5, 0xde, 0xb1, 0x9d, 0x01 };

static USHORT GetU16(const BYTE *p) { return (USHORT)(p[0] | (p[1] << 8)); }
static ULONG GetU32(const BYTE *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((ULONG)p[3] << 24); }
static void PutU16(BYTE *p, USHORT v) { p[0] = (BYTE)v; p[1] = (BYTE)(v >> 8); }
static void PutU32(BYTE *p, ULONG v) { PutU16(p, (USHORT)v); PutU16(p + 2, (USHORT)(v >> 16)); }

static void Md5(const BYTE *d1, ULONG l1, const BYTE *d2, ULONG l2, BYTE *out)
{
    MD5_CTX ctx;
    MD5Init(&ctx);
    MD5Update(&ctx, d1, l1);
    if (l2)
        MD5Update(&ctx, d2, l2);
    MD5Final(&ctx);
    memcpy(out, ctx.digest, 16);
}

/* HMAC_MD5(Key, d1 + d2 + d3) */
static void HmacMd5(const BYTE *key, ULONG keylen,
                    const BYTE *d1, ULONG l1, const BYTE *d2, ULONG l2,
                    const BYTE *d3, ULONG l3, BYTE *out)
{
    BYTE k[64], pad[64], inner[16];
    MD5_CTX ctx;
    ULONG i;

    memset(k, 0, sizeof(k));
    memcpy(k, key, keylen); /* all keys here are 16 bytes */

    for (i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x36;
    MD5Init(&ctx);
    MD5Update(&ctx, pad, 64);
    if (l1) MD5Update(&ctx, d1, l1);
    if (l2) MD5Update(&ctx, d2, l2);
    if (l3) MD5Update(&ctx, d3, l3);
    MD5Final(&ctx);
    memcpy(inner, ctx.digest, 16);

    for (i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x5c;
    MD5Init(&ctx);
    MD5Update(&ctx, pad, 64);
    MD5Update(&ctx, inner, 16);
    MD5Final(&ctx);
    memcpy(out, ctx.digest, 16);
}

static void Rc4(const BYTE *key, BYTE *data, ULONG len)
{
    struct ustring k, d;
    BYTE keycopy[16];

    memcpy(keycopy, key, 16);
    k.Length = k.MaximumLength = 16;
    k.Buffer = keycopy;
    d.Length = d.MaximumLength = len;
    d.Buffer = data;
    SystemFunction032(&d, &k);
}

static void Ntowfv2(BYTE *out)
{
    WCHAR userdom[64];
    MD4_CTX md4;
    ULONG i;

    MD4Init(&md4);
    MD4Update(&md4, (const BYTE *)TestPassword, (ULONG)wcslen(TestPassword) * sizeof(WCHAR));
    MD4Final(&md4);

    for (i = 0; TestUser[i]; i++)
        userdom[i] = (WCHAR)(ULONG_PTR)CharUpperW((LPWSTR)(ULONG_PTR)TestUser[i]);
    wcscpy(userdom + i, TestDomain);
    HmacMd5(md4.digest, 16, (const BYTE *)userdom, (ULONG)wcslen(userdom) * sizeof(WCHAR),
            NULL, 0, NULL, 0, out);
}

static ULONG PutAv(BYTE *p, USHORT id, const void *data, USHORT len)
{
    PutU16(p, id);
    PutU16(p + 2, len);
    if (len)
        memcpy(p + 4, data, len);
    return 4 + len;
}

static ULONG BuildChallenge(BYTE *msg, ULONG flags)
{
    static const WCHAR Nb[] = L"SERVER";
    static const WCHAR Dns[] = L"server.example";
    BYTE *p;
    ULONG info_off, info_len;

    memset(msg, 0, 512);
    memcpy(msg, "NTLMSSP", 8);
    PutU32(msg + 8, 2);
    /* TargetName */
    PutU16(msg + 12, 12);
    PutU16(msg + 14, 12);
    PutU32(msg + 16, 56);
    memcpy(msg + 56, Nb, 12);
    PutU32(msg + 20, flags);
    memcpy(msg + 24, ServerChallenge, 8);
    /* Version 6.3.9600 */
    msg[48] = 6;
    msg[49] = 3;
    PutU16(msg + 50, 9600);
    msg[55] = 15;

    info_off = 56 + 12;
    p = msg + info_off;
    p += PutAv(p, MsvAvNbDomainName, Nb, 12);
    p += PutAv(p, MsvAvNbComputerName, Nb, 12);
    p += PutAv(p, MsvAvDnsComputerName, Dns, 28);
    p += PutAv(p, MsvAvTimestamp, ServerTimestamp, 8);
    p += PutAv(p, MsvAvEOL, NULL, 0);
    info_len = (ULONG)(p - (msg + info_off));
    PutU16(msg + 40, (USHORT)info_len);
    PutU16(msg + 42, (USHORT)info_len);
    PutU32(msg + 44, info_off);

    return info_off + info_len;
}

static BOOL GetField(const BYTE *msg, ULONG len, ULONG field, const BYTE **data, ULONG *dlen)
{
    ULONG l = GetU16(msg + field), off = GetU32(msg + field + 4);
    if (off > len || l > len - off)
        return FALSE;
    *data = msg + off;
    *dlen = l;
    return TRUE;
}

/* Finds an AV pair in the NTLMv2_CLIENT_CHALLENGE */
static const BYTE *FindAv(const BYTE *blob, ULONG bloblen, USHORT id, USHORT *avlen)
{
    ULONG pos = 28;

    while (pos + 4 <= bloblen)
    {
        USHORT aid = GetU16(blob + pos), alen = GetU16(blob + pos + 2);
        if (pos + 4 + alen > bloblen)
            return NULL;
        if (aid == id)
        {
            *avlen = alen;
            return blob + pos + 4;
        }
        if (aid == MsvAvEOL)
            break;
        pos += 4 + alen;
    }
    return NULL;
}

static void SubKey(const BYTE *session_key, const char *magic, BYTE *out)
{
    Md5(session_key, 16, (const BYTE *)magic, (ULONG)strlen(magic) + 1, out);
}

START_TEST(NtlmClient)
{
    static const char CliSign[] = "session key to client-to-server signing key magic constant";
    static const char CliSeal[] = "session key to client-to-server sealing key magic constant";
    static const char SrvSign[] = "session key to server-to-client signing key magic constant";
    static const char SrvSeal[] = "session key to server-to-client sealing key magic constant";
    SEC_WINNT_AUTH_IDENTITY_W id;
    CredHandle cred;
    CtxtHandle ctx;
    TimeStamp expiry;
    SECURITY_STATUS status;
    BYTE nego[256], chal[512], auth[4096];
    ULONG nego_len, chal_len, auth_len, flags, auth_flags, attrs;
    SecBuffer in_buf, out_buf;
    SecBufferDesc in_desc, out_desc;
    const BYTE *lm, *nt, *field, *av;
    ULONG lm_len, nt_len, field_len;
    USHORT av_len;
    BYTE ntowf[16], proof[16], base_key[16], exported[16], mic[16], zero[24], mic_msg[4096];
    BYTE key[16], digest[16];
    BOOL key_exch;

    memset(zero, 0, sizeof(zero));

    id.User = (unsigned short *)TestUser;
    id.UserLength = (ULONG)wcslen(TestUser);
    id.Domain = (unsigned short *)TestDomain;
    id.DomainLength = (ULONG)wcslen(TestDomain);
    id.Password = (unsigned short *)TestPassword;
    id.PasswordLength = (ULONG)wcslen(TestPassword);
    id.Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;

    status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"NTLM", SECPKG_CRED_OUTBOUND,
                                       NULL, &id, NULL, NULL, &cred, &expiry);
    ok(status == SEC_E_OK, "AcquireCredentialsHandleW returned 0x%lx\n", status);
    if (status != SEC_E_OK)
        return;

    /* NEGOTIATE_MESSAGE */
    out_buf.BufferType = SECBUFFER_TOKEN;
    out_buf.cbBuffer = sizeof(nego);
    out_buf.pvBuffer = nego;
    out_desc.ulVersion = SECBUFFER_VERSION;
    out_desc.cBuffers = 1;
    out_desc.pBuffers = &out_buf;
    attrs = 0;
    status = InitializeSecurityContextW(&cred, NULL, (SEC_WCHAR *)TestTarget,
                                        ISC_REQ_CONFIDENTIALITY | ISC_REQ_INTEGRITY |
                                        ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
                                        ISC_REQ_CONNECTION,
                                        0, SECURITY_NATIVE_DREP, NULL, 0, &ctx,
                                        &out_desc, &attrs, &expiry);
    ok(status == SEC_I_CONTINUE_NEEDED, "first InitializeSecurityContextW returned 0x%lx\n", status);
    if (status != SEC_I_CONTINUE_NEEDED)
    {
        FreeCredentialsHandle(&cred);
        return;
    }
    nego_len = out_buf.cbBuffer;
    ok(nego_len >= 32, "NEGOTIATE_MESSAGE is %lu bytes\n", nego_len);
    ok(!memcmp(nego, "NTLMSSP", 8), "bad signature\n");
    ok(GetU32(nego + 8) == 1, "MessageType %lu\n", GetU32(nego + 8));
    flags = GetU32(nego + 12);
    ok((flags & (NTLMSSP_NEGOTIATE_UNICODE | NTLMSSP_NEGOTIATE_NTLM |
                 NTLMSSP_NEGOTIATE_EXTENDED_SESSIONSECURITY | NTLMSSP_NEGOTIATE_SIGN |
                 NTLMSSP_NEGOTIATE_SEAL | NTLMSSP_NEGOTIATE_128)) ==
       (NTLMSSP_NEGOTIATE_UNICODE | NTLMSSP_NEGOTIATE_NTLM |
        NTLMSSP_NEGOTIATE_EXTENDED_SESSIONSECURITY | NTLMSSP_NEGOTIATE_SIGN |
        NTLMSSP_NEGOTIATE_SEAL | NTLMSSP_NEGOTIATE_128),
       "NEGOTIATE flags 0x%08lx\n", flags);

    /* CHALLENGE_MESSAGE: what a Windows server answers */
    chal_len = BuildChallenge(chal, (flags & (NTLMSSP_NEGOTIATE_KEY_EXCH | NTLMSSP_NEGOTIATE_56 |
                                              NTLMSSP_NEGOTIATE_VERSION)) |
                                    NTLMSSP_NEGOTIATE_UNICODE | NTLMSSP_REQUEST_TARGET |
                                    NTLMSSP_NEGOTIATE_SIGN | NTLMSSP_NEGOTIATE_SEAL |
                                    NTLMSSP_NEGOTIATE_NTLM | NTLMSSP_NEGOTIATE_ALWAYS_SIGN |
                                    NTLMSSP_TARGET_TYPE_SERVER |
                                    NTLMSSP_NEGOTIATE_EXTENDED_SESSIONSECURITY |
                                    NTLMSSP_NEGOTIATE_TARGET_INFO | NTLMSSP_NEGOTIATE_128);

    in_buf.BufferType = SECBUFFER_TOKEN;
    in_buf.cbBuffer = chal_len;
    in_buf.pvBuffer = chal;
    in_desc.ulVersion = SECBUFFER_VERSION;
    in_desc.cBuffers = 1;
    in_desc.pBuffers = &in_buf;
    out_buf.cbBuffer = sizeof(auth);
    out_buf.pvBuffer = auth;
    status = InitializeSecurityContextW(&cred, &ctx, (SEC_WCHAR *)TestTarget,
                                        ISC_REQ_CONFIDENTIALITY | ISC_REQ_INTEGRITY |
                                        ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
                                        ISC_REQ_CONNECTION,
                                        0, SECURITY_NATIVE_DREP, &in_desc, 0, &ctx,
                                        &out_desc, &attrs, &expiry);
    ok(status == SEC_E_OK, "second InitializeSecurityContextW returned 0x%lx\n", status);
    if (status != SEC_E_OK)
        goto done;
    ok(attrs & ISC_RET_CONFIDENTIALITY, "attributes 0x%lx\n", attrs);
    ok(attrs & ISC_RET_INTEGRITY, "attributes 0x%lx\n", attrs);

    /* AUTHENTICATE_MESSAGE */
    auth_len = out_buf.cbBuffer;
    ok(auth_len > 88, "AUTHENTICATE_MESSAGE is %lu bytes\n", auth_len);
    if (auth_len <= 88)
        goto done;
    ok(!memcmp(auth, "NTLMSSP", 8), "bad signature\n");
    ok(GetU32(auth + 8) == 3, "MessageType %lu\n", GetU32(auth + 8));
    auth_flags = GetU32(auth + 60);
    ok(auth_flags & NTLMSSP_NEGOTIATE_EXTENDED_SESSIONSECURITY, "flags 0x%08lx\n", auth_flags);
    ok(auth_flags & NTLMSSP_NEGOTIATE_SEAL, "flags 0x%08lx\n", auth_flags);
    ok(auth_flags & NTLMSSP_NEGOTIATE_UNICODE, "flags 0x%08lx\n", auth_flags);
    key_exch = (auth_flags & NTLMSSP_NEGOTIATE_KEY_EXCH) != 0;

    ok(GetField(auth, auth_len, 36, &field, &field_len) &&
       field_len == wcslen(TestUser) * sizeof(WCHAR) && !memcmp(field, TestUser, field_len),
       "bad UserName\n");
    ok(GetField(auth, auth_len, 28, &field, &field_len) &&
       field_len == wcslen(TestDomain) * sizeof(WCHAR) && !memcmp(field, TestDomain, field_len),
       "bad DomainName\n");

    /* The server sent MsvAvTimestamp: no LMv2 response */
    ok(GetField(auth, auth_len, 12, &lm, &lm_len), "bad LmChallengeResponse field\n");
    ok(lm_len == 0 || (lm_len == 24 && !memcmp(lm, zero, 24)), "LmChallengeResponse is not Z(24)\n");

    ok(GetField(auth, auth_len, 20, &nt, &nt_len) && nt_len > 16 + 28,
       "bad NtChallengeResponse field\n");
    if (nt_len <= 16 + 28)
        goto done;

    /* NTLMv2_CLIENT_CHALLENGE */
    ok(nt[16] == 1 && nt[17] == 1, "RespType %u HiRespType %u\n", nt[16], nt[17]);
    ok(!memcmp(nt + 16 + 8, ServerTimestamp, 8), "TimeStamp is not the server's\n");
    av = FindAv(nt + 16, nt_len - 16, MsvAvFlags, &av_len);
    ok(av && av_len == 4 && (GetU32(av) & 2), "MsvAvFlags lacks the MIC bit\n");
    av = FindAv(nt + 16, nt_len - 16, MsvAvTargetName, &av_len);
    ok(av && av_len == wcslen(TestTarget) * sizeof(WCHAR) && !memcmp(av, TestTarget, av_len),
       "MsvAvTargetName is not the SPN\n");
    av = FindAv(nt + 16, nt_len - 16, MsvAvDnsComputerName, &av_len);
    ok(av && av_len == 28, "the server's AV pairs were not copied\n");

    /* NTProofStr = HMAC_MD5(NTOWFv2, ServerChallenge + temp) */
    Ntowfv2(ntowf);
    HmacMd5(ntowf, 16, ServerChallenge, 8, nt + 16, nt_len - 16, NULL, 0, proof);
    ok(!memcmp(proof, nt, 16), "NTProofStr does not match the password\n");

    /* ExportedSessionKey */
    HmacMd5(ntowf, 16, proof, 16, NULL, 0, NULL, 0, base_key);
    if (key_exch)
    {
        ok(GetField(auth, auth_len, 52, &field, &field_len) && field_len == 16,
           "bad EncryptedRandomSessionKey\n");
        memcpy(exported, field, 16);
        Rc4(base_key, exported, 16);
    }
    else
    {
        memcpy(exported, base_key, 16);
    }

    /* MIC */
    memcpy(mic, auth + 72, 16);
    memcpy(mic_msg, auth, auth_len);
    memset(mic_msg + 72, 0, 16);
    HmacMd5(exported, 16, nego, nego_len, chal, chal_len, mic_msg, auth_len, digest);
    ok(!memcmp(mic, digest, 16), "MIC does not match\n");

    /* EncryptMessage: sealed data, then the checksum with the same RC4 stream */
    {
        static const char plain[] = "ReactOS NTLM sealing";
        BYTE data[sizeof(plain)], sig[16], expect[sizeof(plain) + 8], seq[4] = { 0 };
        SecBuffer bufs[2];
        SecBufferDesc desc;

        memcpy(data, plain, sizeof(plain));
        bufs[0].BufferType = SECBUFFER_TOKEN;
        bufs[0].cbBuffer = sizeof(sig);
        bufs[0].pvBuffer = sig;
        bufs[1].BufferType = SECBUFFER_DATA;
        bufs[1].cbBuffer = sizeof(data);
        bufs[1].pvBuffer = data;
        desc.ulVersion = SECBUFFER_VERSION;
        desc.cBuffers = 2;
        desc.pBuffers = bufs;
        status = EncryptMessage(&ctx, 0, &desc, 0);
        ok(status == SEC_E_OK, "EncryptMessage returned 0x%lx\n", status);

        SubKey(exported, CliSign, key);
        HmacMd5(key, 16, seq, 4, (const BYTE *)plain, sizeof(plain), NULL, 0, digest);
        memcpy(expect, plain, sizeof(plain));
        memcpy(expect + sizeof(plain), digest, 8);
        SubKey(exported, CliSeal, key);
        Rc4(key, expect, sizeof(expect));

        ok(bufs[0].cbBuffer == 16, "signature is %lu bytes\n", bufs[0].cbBuffer);
        ok(GetU32(sig) == 1, "signature version %lu\n", GetU32(sig));
        ok(!memcmp(data, expect, sizeof(plain)), "sealed data does not match\n");
        ok(!memcmp(sig + 4, expect + sizeof(plain), 8), "checksum does not match\n");
        ok(GetU32(sig + 12) == 0, "SeqNum %lu\n", GetU32(sig + 12));
    }

    /* DecryptMessage of what the server seals */
    {
        static const char plain[] = "Answer from the server";
        BYTE data[sizeof(plain) + 8], sig[16], seq[4] = { 0 };
        SecBuffer bufs[2];
        SecBufferDesc desc;
        ULONG qop = 0;

        SubKey(exported, SrvSign, key);
        HmacMd5(key, 16, seq, 4, (const BYTE *)plain, sizeof(plain), NULL, 0, digest);
        memcpy(data, plain, sizeof(plain));
        memcpy(data + sizeof(plain), digest, 8);
        SubKey(exported, SrvSeal, key);
        Rc4(key, data, sizeof(data));
        PutU32(sig, 1);
        memcpy(sig + 4, data + sizeof(plain), 8);
        PutU32(sig + 12, 0);

        bufs[0].BufferType = SECBUFFER_TOKEN;
        bufs[0].cbBuffer = sizeof(sig);
        bufs[0].pvBuffer = sig;
        bufs[1].BufferType = SECBUFFER_DATA;
        bufs[1].cbBuffer = sizeof(plain);
        bufs[1].pvBuffer = data;
        desc.ulVersion = SECBUFFER_VERSION;
        desc.cBuffers = 2;
        desc.pBuffers = bufs;
        status = DecryptMessage(&ctx, &desc, 0, &qop);
        ok(status == SEC_E_OK, "DecryptMessage returned 0x%lx\n", status);
        ok(!memcmp(data, plain, sizeof(plain)), "unsealed data does not match\n");
    }

done:
    DeleteSecurityContext(&ctx);
    FreeCredentialsHandle(&cred);
}
