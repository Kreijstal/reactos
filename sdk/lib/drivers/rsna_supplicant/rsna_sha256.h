/*
 * PROJECT:     ReactOS Native WiFi - RSNA supplicant
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     SHA-256, HMAC-SHA-256 and the IEEE 802.11 KDF-SHA-256
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#ifndef _RSNA_SHA256_H_
#define _RSNA_SHA256_H_

#include "rsna_types.h"

#define RSNA_SHA256_DIGEST_LEN  32
#define RSNA_SHA256_BLOCK_LEN   64

typedef struct _RSNA_SHA256_CTX
{
    rsna_u32 state[8];
    rsna_u64 bitLen;
    rsna_u8  buf[RSNA_SHA256_BLOCK_LEN];
    rsna_size bufLen;
} RSNA_SHA256_CTX;

void RsnaSha256Init(RSNA_SHA256_CTX *ctx);
void RsnaSha256Update(RSNA_SHA256_CTX *ctx, const rsna_u8 *data, rsna_size len);
void RsnaSha256Final(RSNA_SHA256_CTX *ctx, rsna_u8 digest[RSNA_SHA256_DIGEST_LEN]);
void RsnaSha256(const rsna_u8 *data, rsna_size len,
                rsna_u8 digest[RSNA_SHA256_DIGEST_LEN]);

/* HMAC-SHA-256 over the concatenation of numElem buffers. */
void RsnaHmacSha256Vector(const rsna_u8 *key, rsna_size keyLen,
                          rsna_size numElem,
                          const rsna_u8 *const *addr, const rsna_size *len,
                          rsna_u8 mac[RSNA_SHA256_DIGEST_LEN]);
void RsnaHmacSha256(const rsna_u8 *key, rsna_size keyLen,
                    const rsna_u8 *data, rsna_size dataLen,
                    rsna_u8 mac[RSNA_SHA256_DIGEST_LEN]);

/*
 * IEEE 802.11-2020 12.7.1.6.2 KDF-Hash-Length with SHA-256:
 *   result = HMAC(K, i || label || context || Length), i and Length as
 *   16-bit little-endian values, i counting from 1; truncated to 'bits'.
 * 'bits' must be a multiple of 8.
 */
void RsnaKdfSha256(const rsna_u8 *key, rsna_size keyLen,
                   const char *label,
                   const rsna_u8 *context, rsna_size contextLen,
                   rsna_u8 *out, rsna_size bits);

#endif /* _RSNA_SHA256_H_ */
