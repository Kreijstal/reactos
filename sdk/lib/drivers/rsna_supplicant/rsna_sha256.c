/*
 * PROJECT:     ReactOS Native WiFi - RSNA supplicant
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     SHA-256 (FIPS 180-4), HMAC-SHA-256 (RFC 2104) and the
 *              IEEE 802.11 KDF-SHA-256
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "rsna_sha256.h"

static const rsna_u32 K256[64] =
{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void Sha256Block(RSNA_SHA256_CTX *ctx, const rsna_u8 *p)
{
    rsna_u32 w[64], a, b, c, d, e, f, g, h, t1, t2;
    int i;

    for (i = 0; i < 16; i++)
    {
        w[i] = ((rsna_u32)p[4 * i] << 24) | ((rsna_u32)p[4 * i + 1] << 16) |
               ((rsna_u32)p[4 * i + 2] << 8) | (rsna_u32)p[4 * i + 3];
    }
    for (i = 16; i < 64; i++)
    {
        rsna_u32 s0 = ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        rsna_u32 s1 = ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    a = ctx->state[0]; b = ctx->state[1]; c = ctx->state[2]; d = ctx->state[3];
    e = ctx->state[4]; f = ctx->state[5]; g = ctx->state[6]; h = ctx->state[7];

    for (i = 0; i < 64; i++)
    {
        t1 = h + (ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25)) +
             ((e & f) ^ (~e & g)) + K256[i] + w[i];
        t2 = (ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22)) +
             ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

void RsnaSha256Init(RSNA_SHA256_CTX *ctx)
{
    ctx->state[0] = 0x6a09e667; ctx->state[1] = 0xbb67ae85;
    ctx->state[2] = 0x3c6ef372; ctx->state[3] = 0xa54ff53a;
    ctx->state[4] = 0x510e527f; ctx->state[5] = 0x9b05688c;
    ctx->state[6] = 0x1f83d9ab; ctx->state[7] = 0x5be0cd19;
    ctx->bitLen = 0;
    ctx->bufLen = 0;
}

void RsnaSha256Update(RSNA_SHA256_CTX *ctx, const rsna_u8 *data, rsna_size len)
{
    rsna_size i;

    for (i = 0; i < len; i++)
    {
        ctx->buf[ctx->bufLen++] = data[i];
        if (ctx->bufLen == RSNA_SHA256_BLOCK_LEN)
        {
            Sha256Block(ctx, ctx->buf);
            ctx->bitLen += 512;
            ctx->bufLen = 0;
        }
    }
}

void RsnaSha256Final(RSNA_SHA256_CTX *ctx, rsna_u8 digest[RSNA_SHA256_DIGEST_LEN])
{
    rsna_u64 bits = ctx->bitLen + (rsna_u64)ctx->bufLen * 8;
    rsna_size i;

    ctx->buf[ctx->bufLen++] = 0x80;
    if (ctx->bufLen > 56)
    {
        while (ctx->bufLen < RSNA_SHA256_BLOCK_LEN)
            ctx->buf[ctx->bufLen++] = 0;
        Sha256Block(ctx, ctx->buf);
        ctx->bufLen = 0;
    }
    while (ctx->bufLen < 56)
        ctx->buf[ctx->bufLen++] = 0;
    for (i = 0; i < 8; i++)
        ctx->buf[56 + i] = (rsna_u8)(bits >> (56 - 8 * i));
    Sha256Block(ctx, ctx->buf);

    for (i = 0; i < 8; i++)
    {
        digest[4 * i]     = (rsna_u8)(ctx->state[i] >> 24);
        digest[4 * i + 1] = (rsna_u8)(ctx->state[i] >> 16);
        digest[4 * i + 2] = (rsna_u8)(ctx->state[i] >> 8);
        digest[4 * i + 3] = (rsna_u8)ctx->state[i];
    }

    for (i = 0; i < sizeof(*ctx); i++)
        ((volatile rsna_u8 *)ctx)[i] = 0;
}

void RsnaSha256(const rsna_u8 *data, rsna_size len,
                rsna_u8 digest[RSNA_SHA256_DIGEST_LEN])
{
    RSNA_SHA256_CTX ctx;
    RsnaSha256Init(&ctx);
    RsnaSha256Update(&ctx, data, len);
    RsnaSha256Final(&ctx, digest);
}

void RsnaHmacSha256Vector(const rsna_u8 *key, rsna_size keyLen,
                          rsna_size numElem,
                          const rsna_u8 *const *addr, const rsna_size *len,
                          rsna_u8 mac[RSNA_SHA256_DIGEST_LEN])
{
    rsna_u8 k[RSNA_SHA256_BLOCK_LEN];
    rsna_u8 pad[RSNA_SHA256_BLOCK_LEN];
    rsna_u8 inner[RSNA_SHA256_DIGEST_LEN];
    RSNA_SHA256_CTX ctx;
    rsna_size i;

    for (i = 0; i < sizeof(k); i++)
        k[i] = 0;
    if (keyLen > RSNA_SHA256_BLOCK_LEN)
        RsnaSha256(key, keyLen, k);
    else
        for (i = 0; i < keyLen; i++)
            k[i] = key[i];

    for (i = 0; i < sizeof(pad); i++)
        pad[i] = (rsna_u8)(k[i] ^ 0x36);
    RsnaSha256Init(&ctx);
    RsnaSha256Update(&ctx, pad, sizeof(pad));
    for (i = 0; i < numElem; i++)
        RsnaSha256Update(&ctx, addr[i], len[i]);
    RsnaSha256Final(&ctx, inner);

    for (i = 0; i < sizeof(pad); i++)
        pad[i] = (rsna_u8)(k[i] ^ 0x5c);
    RsnaSha256Init(&ctx);
    RsnaSha256Update(&ctx, pad, sizeof(pad));
    RsnaSha256Update(&ctx, inner, sizeof(inner));
    RsnaSha256Final(&ctx, mac);

    for (i = 0; i < sizeof(k); i++)
    {
        ((volatile rsna_u8 *)k)[i] = 0;
        ((volatile rsna_u8 *)pad)[i] = 0;
    }
    for (i = 0; i < sizeof(inner); i++)
        ((volatile rsna_u8 *)inner)[i] = 0;
}

void RsnaHmacSha256(const rsna_u8 *key, rsna_size keyLen,
                    const rsna_u8 *data, rsna_size dataLen,
                    rsna_u8 mac[RSNA_SHA256_DIGEST_LEN])
{
    RsnaHmacSha256Vector(key, keyLen, 1, &data, &dataLen, mac);
}

void RsnaKdfSha256(const rsna_u8 *key, rsna_size keyLen,
                   const char *label,
                   const rsna_u8 *context, rsna_size contextLen,
                   rsna_u8 *out, rsna_size bits)
{
    rsna_u8 counter[2], length[2], hash[RSNA_SHA256_DIGEST_LEN];
    const rsna_u8 *addr[4];
    rsna_size len[4];
    rsna_size labelLen = 0, pos = 0, outLen = bits / 8, i;
    rsna_u16 n = 1;

    while (label[labelLen] != '\0')
        labelLen++;

    length[0] = (rsna_u8)(bits & 0xff);
    length[1] = (rsna_u8)((bits >> 8) & 0xff);

    addr[0] = counter;                    len[0] = sizeof(counter);
    addr[1] = (const rsna_u8 *)label;     len[1] = labelLen;
    addr[2] = context;                    len[2] = contextLen;
    addr[3] = length;                     len[3] = sizeof(length);

    while (pos < outLen)
    {
        rsna_size take = outLen - pos;

        counter[0] = (rsna_u8)(n & 0xff);
        counter[1] = (rsna_u8)(n >> 8);
        RsnaHmacSha256Vector(key, keyLen, 4, addr, len, hash);
        if (take > RSNA_SHA256_DIGEST_LEN)
            take = RSNA_SHA256_DIGEST_LEN;
        for (i = 0; i < take; i++)
            out[pos + i] = hash[i];
        pos += take;
        n++;
    }

    for (i = 0; i < sizeof(hash); i++)
        ((volatile rsna_u8 *)hash)[i] = 0;
}
