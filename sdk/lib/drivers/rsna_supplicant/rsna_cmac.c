/*
 * PROJECT:     ReactOS Native WiFi - RSNA supplicant
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     AES-128-CMAC (RFC 4493 / NIST SP 800-38B)
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "rsna_cmac.h"
#include "rsna_aes.h"

static void CmacShiftLeft(const rsna_u8 in[16], rsna_u8 out[16])
{
    rsna_u8 carry = 0;
    int i;

    for (i = 15; i >= 0; i--)
    {
        rsna_u8 b = in[i];
        out[i] = (rsna_u8)((b << 1) | carry);
        carry = (rsna_u8)(b >> 7);
    }
}

static void CmacSubkey(const rsna_u8 in[16], rsna_u8 out[16])
{
    rsna_u8 msb = (rsna_u8)(in[0] & 0x80);

    CmacShiftLeft(in, out);
    if (msb)
        out[15] ^= 0x87;
}

void RsnaAesCmacVector(const rsna_u8 key[16],
                       rsna_size numElem,
                       const rsna_u8 *const *addr, const rsna_size *len,
                       rsna_u8 mac[RSNA_CMAC_LEN])
{
    RSNA_AES_KEY aes;
    rsna_u8 l[16], k1[16], k2[16], x[16], block[16];
    rsna_size total = 0, done = 0, e, i;
    rsna_size elem = 0, off = 0, fill = 0;

    RsnaAesSetEncryptKey(&aes, key, 128);
    for (i = 0; i < 16; i++)
        l[i] = 0;
    RsnaAesEncrypt(&aes, l, l);
    CmacSubkey(l, k1);
    CmacSubkey(k1, k2);

    for (e = 0; e < numElem; e++)
        total += len[e];

    for (i = 0; i < 16; i++)
        x[i] = 0;

    /* Every complete block except the last goes straight through the CBC. */
    while (total - done > 16)
    {
        fill = 0;
        while (fill < 16)
        {
            while (off == len[elem])
            {
                elem++;
                off = 0;
            }
            block[fill++] = addr[elem][off++];
        }
        for (i = 0; i < 16; i++)
            x[i] ^= block[i];
        RsnaAesEncrypt(&aes, x, x);
        done += 16;
    }

    /* The last block: complete (XOR K1) or padded 10* (XOR K2). */
    fill = 0;
    while (done + fill < total)
    {
        while (off == len[elem])
        {
            elem++;
            off = 0;
        }
        block[fill++] = addr[elem][off++];
    }
    if (fill == 16)
    {
        for (i = 0; i < 16; i++)
            x[i] ^= (rsna_u8)(block[i] ^ k1[i]);
    }
    else
    {
        block[fill] = 0x80;
        for (i = fill + 1; i < 16; i++)
            block[i] = 0;
        for (i = 0; i < 16; i++)
            x[i] ^= (rsna_u8)(block[i] ^ k2[i]);
    }
    RsnaAesEncrypt(&aes, x, mac);

    for (i = 0; i < 16; i++)
    {
        ((volatile rsna_u8 *)l)[i] = 0;
        ((volatile rsna_u8 *)k1)[i] = 0;
        ((volatile rsna_u8 *)k2)[i] = 0;
        ((volatile rsna_u8 *)x)[i] = 0;
    }
    for (i = 0; i < sizeof(aes); i++)
        ((volatile rsna_u8 *)&aes)[i] = 0;
}

void RsnaAesCmac(const rsna_u8 key[16],
                 const rsna_u8 *data, rsna_size dataLen,
                 rsna_u8 mac[RSNA_CMAC_LEN])
{
    RsnaAesCmacVector(key, 1, &data, &dataLen, mac);
}
