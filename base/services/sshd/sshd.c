/*
 * PROJECT:     ReactOS SSH Server
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A minimal SSH-2 server for remote management
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Just enough of SSH-2 (RFC 4250-4254, RFC 5656) for a remote command line:
 *   key exchange    ecdh-sha2-nistp256
 *   host key        ecdsa-sha2-nistp256 (created on first start)
 *   cipher          aes128-ctr, aes256-ctr
 *   MAC             hmac-sha2-256
 *   authentication  password, checked with LogonUserW; like Windows does
 *                   for network logons (LimitBlankPasswordUse), an account
 *                   with a blank password cannot log on: set one first, on
 *                   the serial console for instance
 *   channels        one "session" channel per connection, "shell" or "exec"
 * The shell is cmd.exe on pipes.  There is no pseudo terminal: a pty request
 * is refused, so the client keeps its own line editing and echo.  This works
 * also on a system without the Windows GUI subsystem and without a console
 * server.
 */

#include <stdarg.h>
#include <windef.h>
#include <winbase.h>
#include <winnls.h>
#include <winsvc.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <ntsecapi.h>
#include <userenv.h>
#include <sddl.h>
#include <strsafe.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mbedtls/aes.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/sha256.h>
#include <mbedtls/bignum.h>

#define SSHD_PORT 22
#define SSHD_IDENT "SSH-2.0-ReactOS_sshd_1.0"

#define MSG_DISCONNECT              1
#define MSG_IGNORE                  2
#define MSG_UNIMPLEMENTED           3
#define MSG_DEBUG                   4
#define MSG_SERVICE_REQUEST         5
#define MSG_SERVICE_ACCEPT          6
#define MSG_KEXINIT                 20
#define MSG_NEWKEYS                 21
#define MSG_KEX_ECDH_INIT           30
#define MSG_KEX_ECDH_REPLY          31
#define MSG_USERAUTH_REQUEST        50
#define MSG_USERAUTH_FAILURE        51
#define MSG_USERAUTH_SUCCESS        52
#define MSG_GLOBAL_REQUEST          80
#define MSG_REQUEST_FAILURE         82
#define MSG_CHANNEL_OPEN            90
#define MSG_CHANNEL_OPEN_CONFIRMATION 91
#define MSG_CHANNEL_OPEN_FAILURE    92
#define MSG_CHANNEL_WINDOW_ADJUST   93
#define MSG_CHANNEL_DATA            94
#define MSG_CHANNEL_EXTENDED_DATA   95
#define MSG_CHANNEL_EOF             96
#define MSG_CHANNEL_CLOSE           97
#define MSG_CHANNEL_REQUEST         98
#define MSG_CHANNEL_SUCCESS         99
#define MSG_CHANNEL_FAILURE         100

#define MAX_PACKET   (35000 + 2048)
#define OUR_WINDOW   (1024 * 1024)
#define OUR_MAXPKT   32768

/* Host key */
static mbedtls_ecp_group HostGroup;
static mbedtls_mpi HostD;
static mbedtls_ecp_point HostQ;

static SOCKET ListenSocket = INVALID_SOCKET;
static HANDLE StopEvent;

static void
Log(const char *Format, ...)
{
    char Buffer[512];
    va_list Args;

    va_start(Args, Format);
    StringCbVPrintfA(Buffer, sizeof(Buffer), Format, Args);
    va_end(Args);
    OutputDebugStringA(Buffer);
}

static int
Random(void *Context, unsigned char *Output, size_t Length)
{
    UNREFERENCED_PARAMETER(Context);
    return RtlGenRandom(Output, (ULONG)Length) ? 0 : -1;
}

/* ----------------------------------------------------------------------- */
/* Buffers                                                                 */

typedef struct _BUF
{
    BYTE *Data;
    DWORD Length;
    DWORD Size;
    DWORD Offset;   /* read position */
    BOOL Error;
} BUF;

static void
BufInit(BUF *b)
{
    ZeroMemory(b, sizeof(*b));
}

static void
BufFree(BUF *b)
{
    if (b->Data)
    {
        SecureZeroMemory(b->Data, b->Size);
        HeapFree(GetProcessHeap(), 0, b->Data);
    }
    ZeroMemory(b, sizeof(*b));
}

static void
BufReset(BUF *b)
{
    b->Length = b->Offset = 0;
    b->Error = FALSE;
}

static void
BufPut(BUF *b, const void *p, DWORD n)
{
    if (b->Error)
        return;
    if (b->Length + n > b->Size)
    {
        DWORD NewSize = max(b->Size * 2, b->Length + n + 256);
        BYTE *New = b->Data ? HeapReAlloc(GetProcessHeap(), 0, b->Data, NewSize)
                            : HeapAlloc(GetProcessHeap(), 0, NewSize);
        if (!New)
        {
            b->Error = TRUE;
            return;
        }
        b->Data = New;
        b->Size = NewSize;
    }
    memcpy(b->Data + b->Length, p, n);
    b->Length += n;
}

static void
BufByte(BUF *b, BYTE v)
{
    BufPut(b, &v, 1);
}

static void
BufU32(BUF *b, DWORD v)
{
    BYTE x[4] = { (BYTE)(v >> 24), (BYTE)(v >> 16), (BYTE)(v >> 8), (BYTE)v };
    BufPut(b, x, 4);
}

static void
BufString(BUF *b, const void *p, DWORD n)
{
    BufU32(b, n);
    BufPut(b, p, n);
}

static void
BufCString(BUF *b, const char *s)
{
    BufString(b, s, (DWORD)strlen(s));
}

static void
BufMpi(BUF *b, const mbedtls_mpi *x)
{
    BYTE Tmp[80];
    size_t n = mbedtls_mpi_size(x);

    if (n + 1 > sizeof(Tmp))
    {
        b->Error = TRUE;
        return;
    }
    Tmp[0] = 0;
    mbedtls_mpi_write_binary(x, Tmp + 1, n);
    /* mpint: two's complement, a leading zero byte if the top bit is set */
    if (n && (Tmp[1] & 0x80))
        BufString(b, Tmp, (DWORD)n + 1);
    else
        BufString(b, Tmp + 1, (DWORD)n);
}

static BOOL
GetByte(BUF *b, BYTE *v)
{
    if (b->Offset + 1 > b->Length)
        return !(b->Error = TRUE);
    *v = b->Data[b->Offset++];
    return TRUE;
}

static BOOL
GetU32(BUF *b, DWORD *v)
{
    BYTE *p;
    if (b->Offset + 4 > b->Length)
        return !(b->Error = TRUE);
    p = b->Data + b->Offset;
    *v = ((DWORD)p[0] << 24) | ((DWORD)p[1] << 16) | ((DWORD)p[2] << 8) | p[3];
    b->Offset += 4;
    return TRUE;
}

static BOOL
GetString(BUF *b, const BYTE **p, DWORD *n)
{
    DWORD Len;
    if (!GetU32(b, &Len) || Len > b->Length - b->Offset)
        return !(b->Error = TRUE);
    *p = b->Data + b->Offset;
    *n = Len;
    b->Offset += Len;
    return TRUE;
}

static BOOL
StrEq(const BYTE *p, DWORD n, const char *s)
{
    return strlen(s) == n && memcmp(p, s, n) == 0;
}

/* Whether name-list p/n contains the name s */
static BOOL
NameListHas(const BYTE *p, DWORD n, const char *s)
{
    DWORD i = 0, Start = 0;
    for (i = 0; i <= n; i++)
    {
        if (i == n || p[i] == ',')
        {
            if (StrEq(p + Start, i - Start, s))
                return TRUE;
            Start = i + 1;
        }
    }
    return FALSE;
}

/* ----------------------------------------------------------------------- */
/* HMAC-SHA256                                                             */

static void
HmacSha256(const BYTE *Key, DWORD KeyLen, const BYTE *p1, DWORD n1,
           const BYTE *p2, DWORD n2, BYTE Out[32])
{
    mbedtls_sha256_context Ctx;
    BYTE K[64], Pad[64], Inner[32];
    DWORD i;

    ZeroMemory(K, sizeof(K));
    if (KeyLen > 64)
        mbedtls_sha256_ret(Key, KeyLen, K, 0);
    else
        memcpy(K, Key, KeyLen);

    mbedtls_sha256_init(&Ctx);
    for (i = 0; i < 64; i++) Pad[i] = K[i] ^ 0x36;
    mbedtls_sha256_starts_ret(&Ctx, 0);
    mbedtls_sha256_update_ret(&Ctx, Pad, 64);
    mbedtls_sha256_update_ret(&Ctx, p1, n1);
    if (n2) mbedtls_sha256_update_ret(&Ctx, p2, n2);
    mbedtls_sha256_finish_ret(&Ctx, Inner);
    for (i = 0; i < 64; i++) Pad[i] = K[i] ^ 0x5c;
    mbedtls_sha256_starts_ret(&Ctx, 0);
    mbedtls_sha256_update_ret(&Ctx, Pad, 64);
    mbedtls_sha256_update_ret(&Ctx, Inner, 32);
    mbedtls_sha256_finish_ret(&Ctx, Out);
    mbedtls_sha256_free(&Ctx);
    SecureZeroMemory(K, sizeof(K));
    SecureZeroMemory(Pad, sizeof(Pad));
}

/* ----------------------------------------------------------------------- */
/* Transport                                                               */

typedef struct _DIRECTION
{
    BOOL Keyed;
    mbedtls_aes_context Aes;
    BYTE Counter[16];
    BYTE Stream[16];
    size_t StreamOffset;
    BYTE MacKey[32];
    BYTE Key[32];       /* only in the pending keys */
    DWORD Seq;
} DIRECTION;

typedef struct _CONN
{
    SOCKET Socket;
    CRITICAL_SECTION SendLock;
    DIRECTION In, Out;
    DIRECTION PendingIn, PendingOut;
    DWORD CipherKeyLen;
    BYTE SessionId[32];
    BOOL HaveSessionId;
    char ClientIdent[256];
    BUF ClientKexInit, ServerKexInit;
    BUF Packet;         /* last received payload */

    /* Session channel */
    BOOL ChannelOpen;
    DWORD PeerChannel;
    DWORD PeerMaxPacket;
    LONG PeerWindow;
    HANDLE WindowEvent;
    LONG OurWindowUsed;
    BOOL SentClose;
    BOOL SentEof;
    HANDLE Process;
    HANDLE StdinWrite;
    HANDLE StdoutRead;
    HANDLE OutputThread;
    HANDLE Token;
    HANDLE Profile;
    WCHAR UserName[256];
} CONN;

static BOOL
SendAll(SOCKET s, const BYTE *p, int n)
{
    while (n > 0)
    {
        int r = send(s, (const char *)p, n, 0);
        if (r <= 0)
            return FALSE;
        p += r;
        n -= r;
    }
    return TRUE;
}

static BOOL
RecvAll(SOCKET s, BYTE *p, int n)
{
    while (n > 0)
    {
        int r = recv(s, (char *)p, n, 0);
        if (r <= 0)
            return FALSE;
        p += r;
        n -= r;
    }
    return TRUE;
}

static void
Crypt(DIRECTION *d, BYTE *p, DWORD n)
{
    if (d->Keyed)
        mbedtls_aes_crypt_ctr(&d->Aes, n, &d->StreamOffset, d->Counter, d->Stream, p, p);
}

/* Sends one packet with the given payload; serialized by SendLock */
static BOOL
SendPacket(CONN *c, BUF *Payload)
{
    BUF Pkt;
    BYTE Mac[32], Pad[32], Hdr[5];
    DWORD Block = c->Out.Keyed ? 16 : 8;
    DWORD PadLen;
    BOOL Ok;

    if (Payload->Error)
        return FALSE;

    PadLen = Block - ((5 + Payload->Length) % Block);
    if (PadLen < 4)
        PadLen += Block;
    Random(NULL, Pad, PadLen);

    Hdr[0] = (BYTE)((1 + Payload->Length + PadLen) >> 24);
    Hdr[1] = (BYTE)((1 + Payload->Length + PadLen) >> 16);
    Hdr[2] = (BYTE)((1 + Payload->Length + PadLen) >> 8);
    Hdr[3] = (BYTE)(1 + Payload->Length + PadLen);
    Hdr[4] = (BYTE)PadLen;

    BufInit(&Pkt);
    BufPut(&Pkt, Hdr, 5);
    BufPut(&Pkt, Payload->Data, Payload->Length);
    BufPut(&Pkt, Pad, PadLen);
    if (Pkt.Error)
    {
        BufFree(&Pkt);
        return FALSE;
    }

    EnterCriticalSection(&c->SendLock);
    if (c->Out.Keyed)
    {
        BYTE Seq[4] = { (BYTE)(c->Out.Seq >> 24), (BYTE)(c->Out.Seq >> 16),
                        (BYTE)(c->Out.Seq >> 8), (BYTE)c->Out.Seq };
        BYTE Tmp[4 + MAX_PACKET];
        if (Pkt.Length > MAX_PACKET)
        {
            LeaveCriticalSection(&c->SendLock);
            BufFree(&Pkt);
            return FALSE;
        }
        memcpy(Tmp, Seq, 4);
        memcpy(Tmp + 4, Pkt.Data, Pkt.Length);
        HmacSha256(c->Out.MacKey, 32, Tmp, 4 + Pkt.Length, NULL, 0, Mac);
        Crypt(&c->Out, Pkt.Data, Pkt.Length);
        BufPut(&Pkt, Mac, 32);
    }
    c->Out.Seq++;
    Ok = !Pkt.Error && SendAll(c->Socket, Pkt.Data, (int)Pkt.Length);
    LeaveCriticalSection(&c->SendLock);
    BufFree(&Pkt);
    return Ok;
}

/* Receives one packet into c->Packet (payload only) */
static BOOL
RecvPacket(CONN *c)
{
    BYTE First[16], Mac[32], MyMac[32];
    DWORD Block = c->In.Keyed ? 16 : 8;
    DWORD PacketLen, Rest;
    BYTE *Buf;
    BYTE PadLen;

    if (!RecvAll(c->Socket, First, Block))
        return FALSE;
    Buf = HeapAlloc(GetProcessHeap(), 0, 4 + MAX_PACKET);
    if (!Buf)
        return FALSE;
    memcpy(Buf + 4, First, Block);
    Crypt(&c->In, Buf + 4, Block);
    PacketLen = ((DWORD)Buf[4] << 24) | ((DWORD)Buf[5] << 16) | ((DWORD)Buf[6] << 8) | Buf[7];
    if (PacketLen + 4 > MAX_PACKET || PacketLen + 4 < Block || (PacketLen + 4) % Block)
    {
        Log("sshd: bad packet length %lu\n", PacketLen);
        HeapFree(GetProcessHeap(), 0, Buf);
        return FALSE;
    }
    Rest = PacketLen + 4 - Block;
    if (!RecvAll(c->Socket, Buf + 4 + Block, Rest))
    {
        HeapFree(GetProcessHeap(), 0, Buf);
        return FALSE;
    }
    Crypt(&c->In, Buf + 4 + Block, Rest);
    if (c->In.Keyed)
    {
        Buf[0] = (BYTE)(c->In.Seq >> 24);
        Buf[1] = (BYTE)(c->In.Seq >> 16);
        Buf[2] = (BYTE)(c->In.Seq >> 8);
        Buf[3] = (BYTE)c->In.Seq;
        if (!RecvAll(c->Socket, Mac, 32))
        {
            HeapFree(GetProcessHeap(), 0, Buf);
            return FALSE;
        }
        HmacSha256(c->In.MacKey, 32, Buf, 4 + 4 + PacketLen, NULL, 0, MyMac);
        if (memcmp(Mac, MyMac, 32) != 0)
        {
            Log("sshd: MAC error\n");
            HeapFree(GetProcessHeap(), 0, Buf);
            return FALSE;
        }
    }
    c->In.Seq++;
    PadLen = Buf[8];
    if (PadLen + 1 > PacketLen)
    {
        HeapFree(GetProcessHeap(), 0, Buf);
        return FALSE;
    }
    BufReset(&c->Packet);
    BufPut(&c->Packet, Buf + 9, PacketLen - PadLen - 1);
    HeapFree(GetProcessHeap(), 0, Buf);
    return !c->Packet.Error && c->Packet.Length > 0;
}

static void
SendDisconnect(CONN *c, DWORD Reason, const char *Text)
{
    BUF b;
    BufInit(&b);
    BufByte(&b, MSG_DISCONNECT);
    BufU32(&b, Reason);
    BufCString(&b, Text);
    BufCString(&b, "");
    SendPacket(c, &b);
    BufFree(&b);
}

/* ----------------------------------------------------------------------- */
/* Key exchange                                                            */

static void
SendKexInit(CONN *c)
{
    BYTE Cookie[16];
    BUF *b = &c->ServerKexInit;

    Random(NULL, Cookie, sizeof(Cookie));
    BufReset(b);
    BufByte(b, MSG_KEXINIT);
    BufPut(b, Cookie, 16);
    BufCString(b, "ecdh-sha2-nistp256");
    BufCString(b, "ecdsa-sha2-nistp256");
    BufCString(b, "aes128-ctr,aes256-ctr");
    BufCString(b, "aes128-ctr,aes256-ctr");
    BufCString(b, "hmac-sha2-256");
    BufCString(b, "hmac-sha2-256");
    BufCString(b, "none");
    BufCString(b, "none");
    BufCString(b, "");
    BufCString(b, "");
    BufByte(b, 0);
    BufU32(b, 0);
    SendPacket(c, b);
}

/* Checks the client's KEXINIT (in c->Packet) and picks the cipher */
static BOOL
CheckKexInit(CONN *c)
{
    BUF *b = &c->Packet;
    const BYTE *p;
    DWORD n, i;
    const char *Ciphers[] = { "aes128-ctr", "aes256-ctr" };
    const BYTE *CipherList[2];
    DWORD CipherLen[2];

    b->Offset = 17;
    if (!GetString(b, &p, &n) || !NameListHas(p, n, "ecdh-sha2-nistp256"))
        return FALSE;
    if (!GetString(b, &p, &n) || !NameListHas(p, n, "ecdsa-sha2-nistp256"))
        return FALSE;
    if (!GetString(b, &CipherList[0], &CipherLen[0]) || !GetString(b, &CipherList[1], &CipherLen[1]))
        return FALSE;
    /* The client's order of preference wins */
    c->CipherKeyLen = 0;
    {
        DWORD Start = 0;
        for (i = 0; i <= CipherLen[0] && !c->CipherKeyLen; i++)
        {
            if (i == CipherLen[0] || CipherList[0][i] == ',')
            {
                if (StrEq(CipherList[0] + Start, i - Start, Ciphers[0]))
                    c->CipherKeyLen = 16;
                else if (StrEq(CipherList[0] + Start, i - Start, Ciphers[1]))
                    c->CipherKeyLen = 32;
                Start = i + 1;
            }
        }
    }
    if (!c->CipherKeyLen ||
        !NameListHas(CipherList[1], CipherLen[1], c->CipherKeyLen == 16 ? Ciphers[0] : Ciphers[1]))
    {
        return FALSE;
    }
    if (!GetString(b, &p, &n) || !NameListHas(p, n, "hmac-sha2-256"))
        return FALSE;
    if (!GetString(b, &p, &n) || !NameListHas(p, n, "hmac-sha2-256"))
        return FALSE;
    if (!GetString(b, &p, &n) || !NameListHas(p, n, "none"))
        return FALSE;
    if (!GetString(b, &p, &n) || !NameListHas(p, n, "none"))
        return FALSE;

    BufReset(&c->ClientKexInit);
    BufPut(&c->ClientKexInit, c->Packet.Data, c->Packet.Length);
    return !c->ClientKexInit.Error;
}

static void
HostKeyBlob(BUF *b)
{
    BYTE Q[65];
    size_t QLen;

    mbedtls_ecp_point_write_binary(&HostGroup, &HostQ, MBEDTLS_ECP_PF_UNCOMPRESSED, &QLen, Q, sizeof(Q));
    BufCString(b, "ecdsa-sha2-nistp256");
    BufCString(b, "nistp256");
    BufString(b, Q, (DWORD)QLen);
}

static void
DeriveKey(const mbedtls_mpi *K, const BYTE H[32], char Letter, const BYTE SessionId[32],
          BYTE *Out, DWORD Needed)
{
    mbedtls_sha256_context Ctx;
    BUF KBuf;
    BYTE Digest[64];

    BufInit(&KBuf);
    BufMpi(&KBuf, K);
    mbedtls_sha256_init(&Ctx);
    mbedtls_sha256_starts_ret(&Ctx, 0);
    mbedtls_sha256_update_ret(&Ctx, KBuf.Data, KBuf.Length);
    mbedtls_sha256_update_ret(&Ctx, H, 32);
    mbedtls_sha256_update_ret(&Ctx, (const BYTE *)&Letter, 1);
    mbedtls_sha256_update_ret(&Ctx, SessionId, 32);
    mbedtls_sha256_finish_ret(&Ctx, Digest);
    if (Needed > 32)
    {
        /* K2 = HASH(K || H || K1) */
        mbedtls_sha256_starts_ret(&Ctx, 0);
        mbedtls_sha256_update_ret(&Ctx, KBuf.Data, KBuf.Length);
        mbedtls_sha256_update_ret(&Ctx, H, 32);
        mbedtls_sha256_update_ret(&Ctx, Digest, 32);
        mbedtls_sha256_finish_ret(&Ctx, Digest + 32);
    }
    memcpy(Out, Digest, Needed);
    mbedtls_sha256_free(&Ctx);
    BufFree(&KBuf);
    SecureZeroMemory(Digest, sizeof(Digest));
}

/* Puts the pending keys of one direction to use; the sequence number goes on */
static void
ActivateKeys(DIRECTION *Live, DIRECTION *Pending, DWORD KeyLen)
{
    if (Live->Keyed)
        mbedtls_aes_free(&Live->Aes);
    mbedtls_aes_init(&Live->Aes);
    mbedtls_aes_setkey_enc(&Live->Aes, Pending->Key, KeyLen * 8);
    memcpy(Live->Counter, Pending->Counter, sizeof(Live->Counter));
    memcpy(Live->MacKey, Pending->MacKey, sizeof(Live->MacKey));
    Live->StreamOffset = 0;
    Live->Keyed = TRUE;
    SecureZeroMemory(Pending, sizeof(*Pending));
}

/* Handles KEX_ECDH_INIT in c->Packet, sends KEX_ECDH_REPLY and NEWKEYS */
static BOOL
DoEcdh(CONN *c)
{
    const BYTE *Qc;
    DWORD QcLen;
    mbedtls_ecp_group Grp;
    mbedtls_mpi d, K, r, s;
    mbedtls_ecp_point Q, Peer;
    BYTE Qs[65], H[32], Hash[32];
    size_t QsLen;
    BUF Ex, Reply, Sig, KeyBlob;
    BOOL Ok = FALSE;

    c->Packet.Offset = 1;
    if (!GetString(&c->Packet, &Qc, &QcLen))
        return FALSE;

    mbedtls_ecp_group_init(&Grp);
    mbedtls_mpi_init(&d); mbedtls_mpi_init(&K); mbedtls_mpi_init(&r); mbedtls_mpi_init(&s);
    mbedtls_ecp_point_init(&Q); mbedtls_ecp_point_init(&Peer);
    BufInit(&Ex); BufInit(&Reply); BufInit(&Sig); BufInit(&KeyBlob);

    if (mbedtls_ecp_group_load(&Grp, MBEDTLS_ECP_DP_SECP256R1) ||
        mbedtls_ecp_point_read_binary(&Grp, &Peer, Qc, QcLen) ||
        mbedtls_ecp_check_pubkey(&Grp, &Peer) ||
        mbedtls_ecdh_gen_public(&Grp, &d, &Q, Random, NULL) ||
        mbedtls_ecdh_compute_shared(&Grp, &K, &Peer, &d, Random, NULL) ||
        mbedtls_ecp_point_write_binary(&Grp, &Q, MBEDTLS_ECP_PF_UNCOMPRESSED, &QsLen, Qs, sizeof(Qs)))
    {
        Log("sshd: ECDH failed\n");
        goto Done;
    }

    HostKeyBlob(&KeyBlob);

    /* H = HASH(V_C || V_S || I_C || I_S || K_S || Q_C || Q_S || K) */
    BufCString(&Ex, c->ClientIdent);
    BufCString(&Ex, SSHD_IDENT);
    BufString(&Ex, c->ClientKexInit.Data, c->ClientKexInit.Length);
    BufString(&Ex, c->ServerKexInit.Data, c->ServerKexInit.Length);
    BufString(&Ex, KeyBlob.Data, KeyBlob.Length);
    BufString(&Ex, Qc, QcLen);
    BufString(&Ex, Qs, (DWORD)QsLen);
    BufMpi(&Ex, &K);
    if (Ex.Error || KeyBlob.Error)
        goto Done;
    mbedtls_sha256_ret(Ex.Data, Ex.Length, H, 0);
    if (!c->HaveSessionId)
    {
        memcpy(c->SessionId, H, 32);
        c->HaveSessionId = TRUE;
    }

    /* The ECDSA signature is over SHA-256(H) */
    mbedtls_sha256_ret(H, 32, Hash, 0);
    if (mbedtls_ecdsa_sign(&HostGroup, &r, &s, &HostD, Hash, 32, Random, NULL))
        goto Done;
    {
        BUF Inner;
        BufInit(&Inner);
        BufMpi(&Inner, &r);
        BufMpi(&Inner, &s);
        BufCString(&Sig, "ecdsa-sha2-nistp256");
        BufString(&Sig, Inner.Data, Inner.Length);
        BufFree(&Inner);
    }

    BufByte(&Reply, MSG_KEX_ECDH_REPLY);
    BufString(&Reply, KeyBlob.Data, KeyBlob.Length);
    BufString(&Reply, Qs, (DWORD)QsLen);
    BufString(&Reply, Sig.Data, Sig.Length);
    if (!SendPacket(c, &Reply))
        goto Done;
    BufReset(&Reply);
    BufByte(&Reply, MSG_NEWKEYS);
    if (!SendPacket(c, &Reply))
        goto Done;

    /* New keys: IVs 'A'/'B', keys 'C'/'D', MAC keys 'E'/'F' */
    ZeroMemory(&c->PendingIn, sizeof(c->PendingIn));
    ZeroMemory(&c->PendingOut, sizeof(c->PendingOut));
    DeriveKey(&K, H, 'A', c->SessionId, c->PendingIn.Counter, 16);
    DeriveKey(&K, H, 'B', c->SessionId, c->PendingOut.Counter, 16);
    DeriveKey(&K, H, 'C', c->SessionId, c->PendingIn.Key, c->CipherKeyLen);
    DeriveKey(&K, H, 'D', c->SessionId, c->PendingOut.Key, c->CipherKeyLen);
    DeriveKey(&K, H, 'E', c->SessionId, c->PendingIn.MacKey, 32);
    DeriveKey(&K, H, 'F', c->SessionId, c->PendingOut.MacKey, 32);

    /* Our side switches right after our NEWKEYS */
    EnterCriticalSection(&c->SendLock);
    ActivateKeys(&c->Out, &c->PendingOut, c->CipherKeyLen);
    LeaveCriticalSection(&c->SendLock);
    Ok = TRUE;

Done:
    mbedtls_ecp_group_free(&Grp);
    mbedtls_mpi_free(&d); mbedtls_mpi_free(&K); mbedtls_mpi_free(&r); mbedtls_mpi_free(&s);
    mbedtls_ecp_point_free(&Q); mbedtls_ecp_point_free(&Peer);
    BufFree(&Ex); BufFree(&Reply); BufFree(&Sig); BufFree(&KeyBlob);
    return Ok;
}

/* ----------------------------------------------------------------------- */
/* Session channel                                                         */

static BOOL
SendChannelData(CONN *c, const BYTE *p, DWORD n)
{
    BUF b;
    BOOL Ok = TRUE;

    while (n > 0 && Ok)
    {
        DWORD Chunk = min(n, c->PeerMaxPacket);
        LONG Window;

        /* Wait for the peer to have room */
        while ((Window = InterlockedCompareExchange(&c->PeerWindow, 0, 0)) <= 0)
        {
            if (WaitForSingleObject(c->WindowEvent, 30000) != WAIT_OBJECT_0 && c->SentClose)
                return FALSE;
        }
        Chunk = min(Chunk, (DWORD)Window);
        InterlockedExchangeAdd(&c->PeerWindow, -(LONG)Chunk);

        BufInit(&b);
        BufByte(&b, MSG_CHANNEL_DATA);
        BufU32(&b, c->PeerChannel);
        BufString(&b, p, Chunk);
        Ok = SendPacket(c, &b);
        BufFree(&b);
        p += Chunk;
        n -= Chunk;
    }
    return Ok;
}

static DWORD WINAPI
OutputThread(LPVOID Param)
{
    CONN *c = Param;
    BYTE Buffer[4096];
    DWORD Read, ExitCode = 0;
    BUF b;

    while (ReadFile(c->StdoutRead, Buffer, sizeof(Buffer), &Read, NULL) && Read)
    {
        if (!SendChannelData(c, Buffer, Read))
            break;
    }

    WaitForSingleObject(c->Process, 5000);
    GetExitCodeProcess(c->Process, &ExitCode);
    Log("sshd: process exited with %lu\n", ExitCode);

    BufInit(&b);
    BufByte(&b, MSG_CHANNEL_REQUEST);
    BufU32(&b, c->PeerChannel);
    BufCString(&b, "exit-status");
    BufByte(&b, 0);
    BufU32(&b, ExitCode);
    SendPacket(c, &b);
    BufReset(&b);
    BufByte(&b, MSG_CHANNEL_EOF);
    BufU32(&b, c->PeerChannel);
    SendPacket(c, &b);
    BufReset(&b);
    BufByte(&b, MSG_CHANNEL_CLOSE);
    BufU32(&b, c->PeerChannel);
    c->SentClose = TRUE;
    SendPacket(c, &b);
    BufFree(&b);
    return 0;
}

/* Starts cmd.exe, as the logged-on user, with pipes for its standard handles */
static BOOL
StartShell(CONN *c, const BYTE *Command, DWORD CommandLen)
{
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE InRead = NULL, OutWrite = NULL;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    WCHAR CmdPath[MAX_PATH], CmdLine[4096], ProfileDir[MAX_PATH];
    DWORD ProfileDirLen = ARRAYSIZE(ProfileDir);
    PVOID Environment = NULL;
    PROFILEINFOW Profile;
    BOOL Ok;

    if (c->Process)
        return FALSE;

    if (!GetSystemDirectoryW(CmdPath, MAX_PATH - 8))
        return FALSE;
    StringCchCatW(CmdPath, ARRAYSIZE(CmdPath), L"\\cmd.exe");

    if (Command)
    {
        int n;
        StringCchPrintfW(CmdLine, ARRAYSIZE(CmdLine), L"cmd.exe /c ");
        n = MultiByteToWideChar(CP_UTF8, 0, (LPCSTR)Command, (int)CommandLen,
                                CmdLine + 11, ARRAYSIZE(CmdLine) - 12);
        if (n <= 0 && CommandLen)
            return FALSE;
        CmdLine[11 + n] = UNICODE_NULL;
    }
    else
    {
        StringCchCopyW(CmdLine, ARRAYSIZE(CmdLine), L"cmd.exe");
    }

    if (!CreatePipe(&InRead, &c->StdinWrite, &sa, 0) ||
        !CreatePipe(&c->StdoutRead, &OutWrite, &sa, 0))
    {
        return FALSE;
    }
    SetHandleInformation(c->StdinWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(c->StdoutRead, HANDLE_FLAG_INHERIT, 0);

    ZeroMemory(&Profile, sizeof(Profile));
    Profile.dwSize = sizeof(Profile);
    Profile.dwFlags = PI_NOUI;
    Profile.lpUserName = c->UserName;
    if (LoadUserProfileW(c->Token, &Profile))
        c->Profile = Profile.hProfile;
    if (!GetUserProfileDirectoryW(c->Token, ProfileDir, &ProfileDirLen))
        GetSystemDirectoryW(ProfileDir, ARRAYSIZE(ProfileDir));
    CreateEnvironmentBlock(&Environment, c->Token, FALSE);

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = InRead;
    si.hStdOutput = OutWrite;
    si.hStdError = OutWrite;

    Ok = CreateProcessAsUserW(c->Token, CmdPath, CmdLine, NULL, NULL, TRUE,
                              CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP |
                              CREATE_UNICODE_ENVIRONMENT,
                              Environment, ProfileDir, &si, &pi);
    if (!Ok)
        Log("sshd: CreateProcessAsUserW failed (%lu)\n", GetLastError());
    if (Environment)
        DestroyEnvironmentBlock(Environment);
    CloseHandle(InRead);
    CloseHandle(OutWrite);
    if (!Ok)
        return FALSE;

    CloseHandle(pi.hThread);
    c->Process = pi.hProcess;
    Log("sshd: started %S (pid %lu)\n", CmdLine, pi.dwProcessId);
    c->OutputThread = CreateThread(NULL, 0, OutputThread, c, 0, NULL);
    return c->OutputThread != NULL;
}

static void
HandleChannelRequest(CONN *c)
{
    BUF *b = &c->Packet;
    const BYTE *Type, *Command = NULL;
    DWORD Recipient, TypeLen, CommandLen = 0;
    BYTE WantReply;
    BOOL Ok = FALSE;
    BUF r;

    if (!GetU32(b, &Recipient) || !GetString(b, &Type, &TypeLen) || !GetByte(b, &WantReply))
        return;

    if (StrEq(Type, TypeLen, "shell"))
        Ok = StartShell(c, NULL, 0);
    else if (StrEq(Type, TypeLen, "exec") && GetString(b, &Command, &CommandLen))
        Ok = StartShell(c, Command, CommandLen);
    else if (StrEq(Type, TypeLen, "env"))
        Ok = TRUE; /* ignored */
    /* "pty-req" and the rest are refused: there is no pseudo terminal */

    if (WantReply)
    {
        BufInit(&r);
        BufByte(&r, Ok ? MSG_CHANNEL_SUCCESS : MSG_CHANNEL_FAILURE);
        BufU32(&r, c->PeerChannel);
        SendPacket(c, &r);
        BufFree(&r);
    }
}

/* ----------------------------------------------------------------------- */
/* Authentication                                                          */

static BOOL
Utf8ToWide(const BYTE *p, DWORD n, WCHAR *Out, DWORD cchOut)
{
    int r;
    if (n == 0)
    {
        Out[0] = UNICODE_NULL;
        return TRUE;
    }
    r = MultiByteToWideChar(CP_UTF8, 0, (LPCSTR)p, (int)n, Out, (int)cchOut - 1);
    if (r <= 0)
        return FALSE;
    Out[r] = UNICODE_NULL;
    return TRUE;
}

static BOOL
HandleUserAuth(CONN *c, BOOL *Authenticated)
{
    BUF *b = &c->Packet;
    const BYTE *User, *Service, *Method, *Password;
    DWORD UserLen, ServiceLen, MethodLen, PasswordLen;
    BYTE Change;
    WCHAR WUser[256], WPassword[256], *Domain = L".";
    WCHAR *Backslash;
    BUF r;

    if (!GetString(b, &User, &UserLen) || !GetString(b, &Service, &ServiceLen) ||
        !GetString(b, &Method, &MethodLen))
    {
        return FALSE;
    }

    if (StrEq(Method, MethodLen, "password") && StrEq(Service, ServiceLen, "ssh-connection") &&
        GetByte(b, &Change) && !Change && GetString(b, &Password, &PasswordLen) &&
        /* Like LimitBlankPasswordUse: blank passwords only at the console */
        PasswordLen != 0 &&
        Utf8ToWide(User, UserLen, WUser, ARRAYSIZE(WUser)) &&
        Utf8ToWide(Password, PasswordLen, WPassword, ARRAYSIZE(WPassword)))
    {
        WCHAR *Name = WUser;

        /* DOMAIN\user */
        Backslash = wcschr(WUser, L'\\');
        if (Backslash)
        {
            *Backslash = UNICODE_NULL;
            Domain = WUser;
            Name = Backslash + 1;
        }
        if (LogonUserW(Name, Domain, WPassword, LOGON32_LOGON_INTERACTIVE,
                       LOGON32_PROVIDER_DEFAULT, &c->Token))
        {
            Log("sshd: user %S logged on\n", Name);
            StringCchCopyW(c->UserName, ARRAYSIZE(c->UserName), Name);
            SecureZeroMemory(WPassword, sizeof(WPassword));
            BufInit(&r);
            BufByte(&r, MSG_USERAUTH_SUCCESS);
            SendPacket(c, &r);
            BufFree(&r);
            *Authenticated = TRUE;
            return TRUE;
        }
        Log("sshd: logon of %S failed (%lu)\n", Name, GetLastError());
        SecureZeroMemory(WPassword, sizeof(WPassword));
        Sleep(1000);
    }

    BufInit(&r);
    BufByte(&r, MSG_USERAUTH_FAILURE);
    BufCString(&r, "password");
    BufByte(&r, 0);
    SendPacket(c, &r);
    BufFree(&r);
    return TRUE;
}

/* ----------------------------------------------------------------------- */
/* Connection                                                              */

static BOOL
ReadIdent(CONN *c)
{
    char Line[256];
    DWORD Lines;

    /* The client may send other lines before its identification */
    for (Lines = 0; Lines < 20; Lines++)
    {
        DWORD n = 0;
        char ch;
        while (n < sizeof(Line) - 1)
        {
            if (recv(c->Socket, &ch, 1, 0) != 1)
                return FALSE;
            if (ch == '\n')
                break;
            Line[n++] = ch;
        }
        if (n && Line[n - 1] == '\r')
            n--;
        Line[n] = 0;
        if (strncmp(Line, "SSH-2.0-", 8) == 0)
        {
            StringCbCopyA(c->ClientIdent, sizeof(c->ClientIdent), Line);
            return TRUE;
        }
    }
    return FALSE;
}

static DWORD WINAPI
ConnectionThread(LPVOID Param)
{
    CONN *c = Param;
    BOOL Authenticated = FALSE, Running = TRUE, KexDone = FALSE;
    BUF r;
    BYTE Type;

    InitializeCriticalSection(&c->SendLock);
    c->WindowEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    BufInit(&c->Packet);
    BufInit(&c->ClientKexInit);
    BufInit(&c->ServerKexInit);
    BufInit(&r);

    if (!SendAll(c->Socket, (const BYTE *)SSHD_IDENT "\r\n", sizeof(SSHD_IDENT "\r\n") - 1) ||
        !ReadIdent(c))
    {
        goto Done;
    }
    SendKexInit(c);

    while (Running && RecvPacket(c))
    {
        Type = c->Packet.Data[0];
        c->Packet.Offset = 1;
        BufReset(&r);

        /* Before the first key exchange only the key exchange is allowed */
        if (!KexDone && Type != MSG_KEXINIT && Type != MSG_KEX_ECDH_INIT &&
            Type != MSG_NEWKEYS && Type != MSG_DISCONNECT)
        {
            break;
        }

        switch (Type)
        {
            case MSG_DISCONNECT:
                Running = FALSE;
                break;

            case MSG_IGNORE:
            case MSG_DEBUG:
            case MSG_UNIMPLEMENTED:
                break;

            case MSG_KEXINIT:
                if (KexDone)
                    SendKexInit(c); /* re-key */
                if (!CheckKexInit(c))
                {
                    SendDisconnect(c, 3, "no matching algorithms");
                    Running = FALSE;
                }
                break;

            case MSG_KEX_ECDH_INIT:
                if (!DoEcdh(c))
                    Running = FALSE;
                break;

            case MSG_NEWKEYS:
                ActivateKeys(&c->In, &c->PendingIn, c->CipherKeyLen);
                KexDone = TRUE;
                break;

            case MSG_SERVICE_REQUEST:
            {
                const BYTE *Name;
                DWORD NameLen;
                if (!GetString(&c->Packet, &Name, &NameLen) || !StrEq(Name, NameLen, "ssh-userauth"))
                {
                    SendDisconnect(c, 7, "service not available");
                    Running = FALSE;
                    break;
                }
                BufByte(&r, MSG_SERVICE_ACCEPT);
                BufString(&r, Name, NameLen);
                SendPacket(c, &r);
                break;
            }

            case MSG_USERAUTH_REQUEST:
                if (!Authenticated && !HandleUserAuth(c, &Authenticated))
                    Running = FALSE;
                break;

            case MSG_GLOBAL_REQUEST:
            {
                const BYTE *Name;
                DWORD NameLen;
                BYTE WantReply;
                if (GetString(&c->Packet, &Name, &NameLen) && GetByte(&c->Packet, &WantReply) && WantReply)
                {
                    BufByte(&r, MSG_REQUEST_FAILURE);
                    SendPacket(c, &r);
                }
                break;
            }

            case MSG_CHANNEL_OPEN:
            {
                const BYTE *Name;
                DWORD NameLen, Sender, Window, MaxPacket;
                if (!Authenticated ||
                    !GetString(&c->Packet, &Name, &NameLen) || !GetU32(&c->Packet, &Sender) ||
                    !GetU32(&c->Packet, &Window) || !GetU32(&c->Packet, &MaxPacket))
                {
                    Running = FALSE;
                    break;
                }
                if (!StrEq(Name, NameLen, "session") || c->ChannelOpen)
                {
                    BufByte(&r, MSG_CHANNEL_OPEN_FAILURE);
                    BufU32(&r, Sender);
                    BufU32(&r, 1); /* administratively prohibited */
                    BufCString(&r, "only one session channel");
                    BufCString(&r, "");
                    SendPacket(c, &r);
                    break;
                }
                c->ChannelOpen = TRUE;
                c->PeerChannel = Sender;
                c->PeerWindow = (LONG)min(Window, 0x7fffffff);
                c->PeerMaxPacket = max(min(MaxPacket, OUR_MAXPKT), 512);
                BufByte(&r, MSG_CHANNEL_OPEN_CONFIRMATION);
                BufU32(&r, Sender);
                BufU32(&r, 0);
                BufU32(&r, OUR_WINDOW);
                BufU32(&r, OUR_MAXPKT);
                SendPacket(c, &r);
                break;
            }

            case MSG_CHANNEL_REQUEST:
                if (c->ChannelOpen)
                    HandleChannelRequest(c);
                break;

            case MSG_CHANNEL_WINDOW_ADJUST:
            {
                DWORD Recipient, Add;
                if (GetU32(&c->Packet, &Recipient) && GetU32(&c->Packet, &Add))
                {
                    InterlockedExchangeAdd(&c->PeerWindow, (LONG)min(Add, 0x7fffffff));
                    SetEvent(c->WindowEvent);
                }
                break;
            }

            case MSG_CHANNEL_DATA:
            {
                DWORD Recipient, Len, Written;
                const BYTE *Data;
                if (GetU32(&c->Packet, &Recipient) && GetString(&c->Packet, &Data, &Len))
                {
                    if (c->StdinWrite)
                        WriteFile(c->StdinWrite, Data, Len, &Written, NULL);
                    /* Give the window back right away */
                    BufByte(&r, MSG_CHANNEL_WINDOW_ADJUST);
                    BufU32(&r, c->PeerChannel);
                    BufU32(&r, Len);
                    SendPacket(c, &r);
                }
                break;
            }

            case MSG_CHANNEL_EOF:
                if (c->StdinWrite)
                {
                    CloseHandle(c->StdinWrite);
                    c->StdinWrite = NULL;
                }
                break;

            case MSG_CHANNEL_CLOSE:
                if (!c->SentClose)
                {
                    c->SentClose = TRUE;
                    BufByte(&r, MSG_CHANNEL_CLOSE);
                    BufU32(&r, c->PeerChannel);
                    SendPacket(c, &r);
                }
                Running = FALSE;
                break;

            default:
                BufByte(&r, MSG_UNIMPLEMENTED);
                BufU32(&r, c->In.Seq - 1);
                SendPacket(c, &r);
                break;
        }
    }

Done:
    shutdown(c->Socket, SD_BOTH);
    if (c->Process)
        TerminateProcess(c->Process, 1);
    if (c->StdinWrite)
        CloseHandle(c->StdinWrite);
    c->SentClose = TRUE;
    SetEvent(c->WindowEvent);
    if (c->OutputThread)
    {
        WaitForSingleObject(c->OutputThread, INFINITE);
        CloseHandle(c->OutputThread);
    }
    if (c->StdoutRead)
        CloseHandle(c->StdoutRead);
    if (c->Process)
        CloseHandle(c->Process);
    if (c->Profile)
        UnloadUserProfile(c->Token, c->Profile);
    if (c->Token)
        CloseHandle(c->Token);
    closesocket(c->Socket);
    Log("sshd: connection closed\n");
    CloseHandle(c->WindowEvent);
    BufFree(&r);
    BufFree(&c->Packet);
    BufFree(&c->ClientKexInit);
    BufFree(&c->ServerKexInit);
    DeleteCriticalSection(&c->SendLock);
    SecureZeroMemory(c, sizeof(*c));
    HeapFree(GetProcessHeap(), 0, c);
    return 0;
}

/* ----------------------------------------------------------------------- */
/* Host key                                                                */

/* %SystemRoot%\System32\config\sshd_host_ecdsa_key: the private scalar,
 * readable by SYSTEM and the Administrators only */
static BOOL
LoadOrCreateHostKey(void)
{
    WCHAR Path[MAX_PATH];
    BYTE D[32];
    DWORD Done;
    HANDLE File;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, FALSE };
    BOOL Ok = FALSE;

    mbedtls_ecp_group_init(&HostGroup);
    mbedtls_mpi_init(&HostD);
    mbedtls_ecp_point_init(&HostQ);
    if (mbedtls_ecp_group_load(&HostGroup, MBEDTLS_ECP_DP_SECP256R1))
        return FALSE;

    if (!GetSystemDirectoryW(Path, MAX_PATH - 40))
        return FALSE;
    StringCchCatW(Path, ARRAYSIZE(Path), L"\\config\\sshd_host_ecdsa_key");

    File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (File != INVALID_HANDLE_VALUE)
    {
        Ok = ReadFile(File, D, sizeof(D), &Done, NULL) && Done == sizeof(D) &&
             !mbedtls_mpi_read_binary(&HostD, D, sizeof(D)) &&
             !mbedtls_ecp_check_privkey(&HostGroup, &HostD);
        CloseHandle(File);
    }
    if (!Ok)
    {
        Log("sshd: creating the host key\n");
        if (mbedtls_ecp_gen_privkey(&HostGroup, &HostD, Random, NULL) ||
            mbedtls_mpi_write_binary(&HostD, D, sizeof(D)))
        {
            return FALSE;
        }
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:P(A;;GA;;;SY)(A;;GA;;;BA)", SDDL_REVISION_1, &sa.lpSecurityDescriptor, NULL))
        {
            return FALSE;
        }
        File = CreateFileW(Path, GENERIC_WRITE, 0, &sa, CREATE_ALWAYS, 0, NULL);
        LocalFree(sa.lpSecurityDescriptor);
        Ok = (File != INVALID_HANDLE_VALUE);
        if (Ok)
        {
            Ok = WriteFile(File, D, sizeof(D), &Done, NULL) && Done == sizeof(D);
            CloseHandle(File);
        }
        /* A read-only system (a LiveCD) gets a key for this boot only */
        if (!Ok)
            Log("sshd: cannot save the host key (%lu), it lasts until reboot\n", GetLastError());
    }
    SecureZeroMemory(D, sizeof(D));

    return !mbedtls_ecp_mul(&HostGroup, &HostQ, &HostD, &HostGroup.G, Random, NULL);
}

/* ----------------------------------------------------------------------- */
/* Service                                                                 */

static DWORD WINAPI
ListenThread(LPVOID Param)
{
    UNREFERENCED_PARAMETER(Param);

    for (;;)
    {
        SOCKET s = accept(ListenSocket, NULL, NULL);
        CONN *c;
        HANDLE Thread;

        if (s == INVALID_SOCKET)
        {
            if (WaitForSingleObject(StopEvent, 0) == WAIT_OBJECT_0)
                break;
            Sleep(100);
            continue;
        }
        c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*c));
        if (!c)
        {
            closesocket(s);
            continue;
        }
        c->Socket = s;
        Thread = CreateThread(NULL, 0, ConnectionThread, c, 0, NULL);
        if (Thread)
        {
            CloseHandle(Thread);
        }
        else
        {
            closesocket(s);
            HeapFree(GetProcessHeap(), 0, c);
        }
    }
    return 0;
}

static BOOL
StartServer(void)
{
    WSADATA wsa;
    struct sockaddr_in Addr;
    HANDLE Thread;

    if (WSAStartup(MAKEWORD(2, 2), &wsa))
        return FALSE;
    if (!LoadOrCreateHostKey())
    {
        Log("sshd: no host key\n");
        return FALSE;
    }

    ListenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ListenSocket == INVALID_SOCKET)
        return FALSE;
    ZeroMemory(&Addr, sizeof(Addr));
    Addr.sin_family = AF_INET;
    Addr.sin_port = htons(SSHD_PORT);
    Addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(ListenSocket, (struct sockaddr *)&Addr, sizeof(Addr)) ||
        listen(ListenSocket, 5))
    {
        Log("sshd: cannot listen on port %d (%d)\n", SSHD_PORT, WSAGetLastError());
        closesocket(ListenSocket);
        return FALSE;
    }

    Thread = CreateThread(NULL, 0, ListenThread, NULL, 0, NULL);
    if (!Thread)
        return FALSE;
    CloseHandle(Thread);
    Log("sshd: listening on port %d\n", SSHD_PORT);
    return TRUE;
}

static SERVICE_STATUS_HANDLE ServiceHandle;
static SERVICE_STATUS ServiceStatus;

static DWORD WINAPI
ServiceHandler(DWORD Control, DWORD EventType, LPVOID EventData, LPVOID Context)
{
    UNREFERENCED_PARAMETER(EventType);
    UNREFERENCED_PARAMETER(EventData);
    UNREFERENCED_PARAMETER(Context);

    switch (Control)
    {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            ServiceStatus.dwCurrentState = SERVICE_STOP_PENDING;
            ServiceStatus.dwControlsAccepted = 0;
            SetServiceStatus(ServiceHandle, &ServiceStatus);
            SetEvent(StopEvent);
            return NO_ERROR;
        case SERVICE_CONTROL_INTERROGATE:
            return NO_ERROR;
        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static VOID WINAPI
ServiceMain(DWORD Argc, LPWSTR *Argv)
{
    UNREFERENCED_PARAMETER(Argc);
    UNREFERENCED_PARAMETER(Argv);

    StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    ServiceHandle = RegisterServiceCtrlHandlerExW(L"sshd", ServiceHandler, NULL);
    if (!ServiceHandle)
        return;

    ServiceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    ServiceStatus.dwCurrentState = SERVICE_START_PENDING;
    ServiceStatus.dwWaitHint = 30000;
    SetServiceStatus(ServiceHandle, &ServiceStatus);

    if (!StartServer())
    {
        ServiceStatus.dwCurrentState = SERVICE_STOPPED;
        ServiceStatus.dwWin32ExitCode = ERROR_SERVICE_SPECIFIC_ERROR;
        ServiceStatus.dwServiceSpecificExitCode = 1;
        SetServiceStatus(ServiceHandle, &ServiceStatus);
        return;
    }

    ServiceStatus.dwCurrentState = SERVICE_RUNNING;
    ServiceStatus.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    ServiceStatus.dwWaitHint = 0;
    SetServiceStatus(ServiceHandle, &ServiceStatus);

    WaitForSingleObject(StopEvent, INFINITE);
    closesocket(ListenSocket);

    ServiceStatus.dwCurrentState = SERVICE_STOPPED;
    ServiceStatus.dwControlsAccepted = 0;
    SetServiceStatus(ServiceHandle, &ServiceStatus);
}

int
wmain(int argc, WCHAR **argv)
{
    static SERVICE_TABLE_ENTRYW ServiceTable[] =
    {
        { L"sshd", ServiceMain },
        { NULL, NULL }
    };

    UNREFERENCED_PARAMETER(argc);
    UNREFERENCED_PARAMETER(argv);

    StartServiceCtrlDispatcherW(ServiceTable);
    return 0;
}
