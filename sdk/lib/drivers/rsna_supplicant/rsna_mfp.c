/*
 * PROJECT:     ReactOS Native WiFi - RSNA supplicant
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Management frame protection: CCMP-128 (IEEE 802.11-2020
 *              12.5.3, RFC 3610 with M = 8, L = 2) and BIP-CMAC-128 (12.5.4)
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "rsna_mfp.h"
#include "rsna_aes.h"
#include "rsna_cmac.h"

static void MfpCopy(rsna_u8 *d, const rsna_u8 *s, rsna_size n)
{
    while (n--)
        *d++ = *s++;
}

static void MfpWipe(void *p, rsna_size n)
{
    volatile rsna_u8 *v = (volatile rsna_u8 *)p;
    while (n--)
        *v++ = 0;
}

/* AAD and nonce of a CCMP-protected management frame (12.5.3.3.3/4). */
static void CcmpAadNonce(const rsna_u8 *hdr, const rsna_u8 pn[6],
                         rsna_u8 aad[22], rsna_u8 nonce[13])
{
    /* FC with Retry, Power Management and More Data masked, Protected set. */
    aad[0] = hdr[0];
    aad[1] = (rsna_u8)((hdr[1] & ~(0x08 | 0x10 | 0x20)) | 0x40);
    MfpCopy(aad + 2, hdr + 4, 18);          /* A1, A2, A3 */
    aad[20] = (rsna_u8)(hdr[22] & 0x0f);    /* fragment number only */
    aad[21] = 0;

    nonce[0] = 0x10;                        /* Management, priority 0 */
    MfpCopy(nonce + 1, hdr + 10, 6);        /* A2 */
    MfpCopy(nonce + 7, pn, 6);
}

/* CCM with M = 8 and L = 2 over 'len' bytes; encrypt != 0 to encrypt. */
static void CcmCrypt(const RSNA_AES_KEY *aes, const rsna_u8 nonce[13],
                     const rsna_u8 aad[22],
                     const rsna_u8 *in, rsna_u8 *out, rsna_size len,
                     int encrypt, rsna_u8 mic[8])
{
    rsna_u8 x[16], a[16], s[16], blk[16];
    rsna_size i, j, n;
    const rsna_u8 *plain = encrypt ? in : out;

    /* Counter mode: A_i = flags(L - 1) || nonce || i */
    a[0] = 0x01;
    MfpCopy(a + 1, nonce, 13);
    for (i = 0, n = 1; i < len; i += 16, n++)
    {
        a[14] = (rsna_u8)(n >> 8);
        a[15] = (rsna_u8)n;
        RsnaAesEncrypt(aes, a, s);
        for (j = 0; j < 16 && i + j < len; j++)
            out[i + j] = (rsna_u8)(in[i + j] ^ s[j]);
    }

    /* CBC-MAC: B0, the AAD (length-prefixed, padded), the plaintext. */
    x[0] = 0x59;                            /* Adata, M = 8, L = 2 */
    MfpCopy(x + 1, nonce, 13);
    x[14] = (rsna_u8)(len >> 8);
    x[15] = (rsna_u8)len;
    RsnaAesEncrypt(aes, x, x);

    for (j = 0; j < 16; j++)
        blk[j] = 0;
    blk[0] = 0;
    blk[1] = 22;
    MfpCopy(blk + 2, aad, 14);
    for (j = 0; j < 16; j++)
        x[j] ^= blk[j];
    RsnaAesEncrypt(aes, x, x);
    for (j = 0; j < 16; j++)
        blk[j] = 0;
    MfpCopy(blk, aad + 14, 8);
    for (j = 0; j < 16; j++)
        x[j] ^= blk[j];
    RsnaAesEncrypt(aes, x, x);

    for (i = 0; i < len; i += 16)
    {
        for (j = 0; j < 16; j++)
            x[j] ^= (i + j < len) ? plain[i + j] : 0;
        RsnaAesEncrypt(aes, x, x);
    }

    a[14] = 0;
    a[15] = 0;
    RsnaAesEncrypt(aes, a, s);
    for (j = 0; j < 8; j++)
        mic[j] = (rsna_u8)(x[j] ^ s[j]);

    MfpWipe(x, sizeof(x));
    MfpWipe(s, sizeof(s));
    MfpWipe(blk, sizeof(blk));
}

int RsnaCcmpDecryptMgmt(const rsna_u8 tk[16],
                        const rsna_u8 *frame, rsna_size frameLen,
                        rsna_u8 *plain, rsna_size *plainLen,
                        rsna_u8 pn[RSNA_PN_LEN])
{
    RSNA_AES_KEY aes;
    rsna_u8 aad[22], nonce[13], mic[8], diff = 0;
    const rsna_u8 *ccmp;
    rsna_size dataLen, i;

    if (frameLen < RSNA_MGMT_HDR_LEN + RSNA_CCMP_HDR_LEN + RSNA_CCMP_MIC_LEN ||
        (frame[0] & 0x0c) != 0x00 || !(frame[1] & 0x40))
        return -1;
    ccmp = frame + RSNA_MGMT_HDR_LEN;
    if (!(ccmp[3] & 0x20))                  /* Ext IV */
        return -1;

    pn[0] = ccmp[7]; pn[1] = ccmp[6]; pn[2] = ccmp[5];
    pn[3] = ccmp[4]; pn[4] = ccmp[1]; pn[5] = ccmp[0];

    dataLen = frameLen - RSNA_MGMT_HDR_LEN - RSNA_CCMP_HDR_LEN - RSNA_CCMP_MIC_LEN;
    CcmpAadNonce(frame, pn, aad, nonce);
    RsnaAesSetEncryptKey(&aes, tk, 128);
    CcmCrypt(&aes, nonce, aad, ccmp + RSNA_CCMP_HDR_LEN, plain, dataLen, 0, mic);
    for (i = 0; i < 8; i++)
        diff |= (rsna_u8)(mic[i] ^ frame[frameLen - 8 + i]);
    MfpWipe(&aes, sizeof(aes));
    if (diff != 0)
    {
        MfpWipe(plain, dataLen);
        return -1;
    }
    *plainLen = dataLen;
    return 0;
}

int RsnaCcmpEncryptMgmt(const rsna_u8 tk[16],
                        const rsna_u8 *frame, rsna_size frameLen,
                        const rsna_u8 pn[RSNA_PN_LEN], int keyId,
                        rsna_u8 *out)
{
    RSNA_AES_KEY aes;
    rsna_u8 aad[22], nonce[13];
    rsna_u8 *ccmp;
    rsna_size dataLen;

    if (frameLen < RSNA_MGMT_HDR_LEN || (frame[0] & 0x0c) != 0x00)
        return -1;
    dataLen = frameLen - RSNA_MGMT_HDR_LEN;

    MfpCopy(out, frame, RSNA_MGMT_HDR_LEN);
    out[1] |= 0x40;
    ccmp = out + RSNA_MGMT_HDR_LEN;
    ccmp[0] = pn[5]; ccmp[1] = pn[4]; ccmp[2] = 0;
    ccmp[3] = (rsna_u8)(0x20 | ((keyId & 3) << 6));
    ccmp[4] = pn[3]; ccmp[5] = pn[2]; ccmp[6] = pn[1]; ccmp[7] = pn[0];

    CcmpAadNonce(out, pn, aad, nonce);
    RsnaAesSetEncryptKey(&aes, tk, 128);
    CcmCrypt(&aes, nonce, aad, frame + RSNA_MGMT_HDR_LEN,
             ccmp + RSNA_CCMP_HDR_LEN, dataLen, 1,
             ccmp + RSNA_CCMP_HDR_LEN + dataLen);
    MfpWipe(&aes, sizeof(aes));
    return 0;
}

/* BIP MIC: AES-CMAC(IGTK, FC(masked) || A1 || A2 || A3 || body), with the
 * MMIE's MIC field taken as zero, truncated to 64 bits. */
static void BipMic(const rsna_u8 igtk[16], const rsna_u8 *frame,
                   rsna_size frameLen, rsna_u8 mic[8])
{
    rsna_u8 aad[20], zero[8] = { 0 }, full[16];
    const rsna_u8 *addr[3];
    rsna_size len[3];
    int i;

    aad[0] = frame[0];
    aad[1] = (rsna_u8)(frame[1] & ~(0x08 | 0x10 | 0x20));
    MfpCopy(aad + 2, frame + 4, 18);

    addr[0] = aad;                          len[0] = sizeof(aad);
    addr[1] = frame + RSNA_MGMT_HDR_LEN;    len[1] = frameLen - RSNA_MGMT_HDR_LEN - 8;
    addr[2] = zero;                         len[2] = 8;
    RsnaAesCmacVector(igtk, 3, addr, len, full);
    for (i = 0; i < 8; i++)
        mic[i] = full[i];
    MfpWipe(full, sizeof(full));
}

int RsnaBipVerify(const rsna_u8 igtk[16],
                  const rsna_u8 *frame, rsna_size frameLen,
                  rsna_u16 *keyId, rsna_u8 ipn[RSNA_PN_LEN])
{
    const rsna_u8 *mmie;
    rsna_u8 mic[8], diff = 0;
    int i;

    if (frameLen < RSNA_MGMT_HDR_LEN + RSNA_MMIE_LEN)
        return -1;
    mmie = frame + frameLen - RSNA_MMIE_LEN;
    if (mmie[0] != 76 || mmie[1] != 16)
        return -1;

    BipMic(igtk, frame, frameLen, mic);
    for (i = 0; i < 8; i++)
        diff |= (rsna_u8)(mic[i] ^ mmie[10 + i]);
    if (diff != 0)
        return -1;

    *keyId = (rsna_u16)(mmie[2] | (mmie[3] << 8));
    for (i = 0; i < 6; i++)
        ipn[i] = mmie[4 + 5 - i];
    return 0;
}

int RsnaBipProtect(const rsna_u8 igtk[16], rsna_u16 keyId,
                   const rsna_u8 ipn[RSNA_PN_LEN],
                   const rsna_u8 *frame, rsna_size frameLen,
                   rsna_u8 *out)
{
    rsna_u8 *mmie;
    int i;

    if (frameLen < RSNA_MGMT_HDR_LEN)
        return -1;
    MfpCopy(out, frame, frameLen);
    mmie = out + frameLen;
    mmie[0] = 76;
    mmie[1] = 16;
    mmie[2] = (rsna_u8)(keyId & 0xff);
    mmie[3] = (rsna_u8)(keyId >> 8);
    for (i = 0; i < 6; i++)
        mmie[4 + i] = ipn[5 - i];
    for (i = 0; i < 8; i++)
        mmie[10 + i] = 0;
    BipMic(igtk, out, frameLen + RSNA_MMIE_LEN, mmie + 10);
    return 0;
}
