/*
 * PROJECT:     ReactOS Native WiFi - WPA3-Personal
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Simultaneous Authentication of Equals (SAE) protocol engine
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <stdarg.h>
#include <windef.h>
#include <symcrypt.h>
#include <symcrypt_low_level.h>

#include "rsna_sae.h"
#include "rsna_sha256.h"

/* Element ID Extension values used by SAE (IEEE 802.11-2020 Table 9-92) */
#define SAE_EID_EXTENSION               255
#define SAE_EID_EXT_PASSWORD_ID         33
#define SAE_EID_EXT_REJECTED_GROUPS     92
#define SAE_EID_EXT_TOKEN_CONTAINER     93

static void SaeWipe(void *p, rsna_size n)
{
    volatile rsna_u8 *v = (volatile rsna_u8 *)p;
    while (n--)
        *v++ = 0;
}

static void SaeCopy(void *dst, const void *src, rsna_size n)
{
    rsna_u8 *d = (rsna_u8 *)dst;
    const rsna_u8 *s = (const rsna_u8 *)src;
    while (n--)
        *d++ = *s++;
}

static int SaeEqual(const rsna_u8 *a, const rsna_u8 *b, rsna_size n)
{
    rsna_u8 diff = 0;
    rsna_size i;
    for (i = 0; i < n; i++)
        diff |= (rsna_u8)(a[i] ^ b[i]);
    return diff == 0;
}

static rsna_u16 SaeLe16(const rsna_u8 *p)
{
    return (rsna_u16)(p[0] | (p[1] << 8));
}

static void SaePutLe16(rsna_u8 *p, rsna_u16 v)
{
    p[0] = (rsna_u8)(v & 0xff);
    p[1] = (rsna_u8)(v >> 8);
}

RSNA_SAE_RESULT RsnaSaeDerivePt(const rsna_u8 *ssid, rsna_size ssidLen,
                                const rsna_u8 *password, rsna_size passwordLen,
                                const rsna_u8 *passwordId, rsna_size passwordIdLen,
                                rsna_u8 pt[RSNA_SAE_PT_LEN])
{
    if (ssid == RSNA_NULL || password == RSNA_NULL || pt == RSNA_NULL ||
        ssidLen == 0 || ssidLen > 32 || passwordLen == 0)
        return RSNA_SAE_ERR_PARAM;

    if (SymCrypt802_11SaeCustomCreatePT(ssid, ssidLen, password, passwordLen,
                                        passwordIdLen ? passwordId : NULL,
                                        passwordIdLen, pt) != SYMCRYPT_NO_ERROR)
        return RSNA_SAE_ERR_CRYPTO;
    return RSNA_SAE_OK;
}

RSNA_SAE_RESULT RsnaSaeInit(RSNA_SAE_CTX *ctx,
                            const rsna_u8 ownMac[6], const rsna_u8 peerMac[6],
                            const rsna_u8 *password, rsna_size passwordLen,
                            const rsna_u8 *pt,
                            const rsna_u8 *rand, const rsna_u8 *mask)
{
    PSYMCRYPT_802_11_SAE_CUSTOM_STATE state;
    rsna_u8 randBuf[32], maskBuf[32];
    SYMCRYPT_ERROR err;

    if (ctx == RSNA_NULL || ownMac == RSNA_NULL || peerMac == RSNA_NULL)
        return RSNA_SAE_ERR_PARAM;
    if (pt == RSNA_NULL && (password == RSNA_NULL || passwordLen == 0 ||
                            passwordLen > RSNA_SAE_PASSWORD_MAX))
        return RSNA_SAE_ERR_PARAM;

    SaeWipe(ctx, sizeof(*ctx));

    state = (PSYMCRYPT_802_11_SAE_CUSTOM_STATE)
                SymCryptCallbackAlloc(sizeof(SYMCRYPT_802_11_SAE_CUSTOM_STATE));
    if (state == NULL)
        return RSNA_SAE_ERR_CRYPTO;

    /* An all-zero buffer asks SymCrypt for a random value. */
    SaeWipe(randBuf, sizeof(randBuf));
    SaeWipe(maskBuf, sizeof(maskBuf));
    if (rand != RSNA_NULL)
        SaeCopy(randBuf, rand, sizeof(randBuf));
    if (mask != RSNA_NULL)
        SaeCopy(maskBuf, mask, sizeof(maskBuf));

    /* SymCrypt orders the two addresses itself (max || min). */
    if (pt != RSNA_NULL)
        err = SymCrypt802_11SaeCustomInitH2E(state, pt, ownMac, peerMac,
                                             randBuf, maskBuf);
    else
        err = SymCrypt802_11SaeCustomInit(state, ownMac, peerMac,
                                          password, passwordLen, NULL,
                                          randBuf, maskBuf);
    SaeWipe(randBuf, sizeof(randBuf));
    SaeWipe(maskBuf, sizeof(maskBuf));
    if (err != SYMCRYPT_NO_ERROR)
    {
        SymCryptCallbackFree(state);
        return RSNA_SAE_ERR_CRYPTO;
    }

    if (SymCrypt802_11SaeCustomCommitCreate(state, ctx->ownScalar,
                                            ctx->ownElement) != SYMCRYPT_NO_ERROR)
    {
        SymCrypt802_11SaeCustomDestroy(state);
        SymCryptCallbackFree(state);
        return RSNA_SAE_ERR_CRYPTO;
    }

    ctx->symState = state;
    ctx->h2e = (pt != RSNA_NULL);
    SaeCopy(ctx->ownMac, ownMac, 6);
    SaeCopy(ctx->peerMac, peerMac, 6);
    ctx->state = RSNA_SAE_NOTHING;
    return RSNA_SAE_OK;
}

void RsnaSaeClear(RSNA_SAE_CTX *ctx)
{
    if (ctx == RSNA_NULL)
        return;
    if (ctx->symState != RSNA_NULL)
    {
        SymCrypt802_11SaeCustomDestroy((PSYMCRYPT_802_11_SAE_CUSTOM_STATE)ctx->symState);
        SymCryptCallbackFree(ctx->symState);
    }
    SaeWipe(ctx, sizeof(*ctx));
}

RSNA_SAE_STATE RsnaSaeGetState(const RSNA_SAE_CTX *ctx)
{
    return (ctx == RSNA_NULL) ? RSNA_SAE_FAILED : ctx->state;
}

RSNA_SAE_RESULT RsnaSaeGetPmk(const RSNA_SAE_CTX *ctx,
                              rsna_u8 pmk[RSNA_SAE_PMK_LEN],
                              rsna_u8 pmkid[RSNA_SAE_PMKID_LEN])
{
    if (ctx == RSNA_NULL || ctx->state != RSNA_SAE_ACCEPTED)
        return RSNA_SAE_ERR_PARAM;
    if (pmk != RSNA_NULL)
        SaeCopy(pmk, ctx->pmk, RSNA_SAE_PMK_LEN);
    if (pmkid != RSNA_NULL)
        SaeCopy(pmkid, ctx->pmkid, RSNA_SAE_PMKID_LEN);
    return RSNA_SAE_OK;
}

/* Authentication frame header: algorithm, transaction sequence, status. */
static rsna_size SaePutHeader(rsna_u8 *out, rsna_u16 seq, rsna_u16 status)
{
    SaePutLe16(out, RSNA_SAE_AUTH_ALG);
    SaePutLe16(out + 2, seq);
    SaePutLe16(out + 4, status);
    return 6;
}

RSNA_SAE_RESULT RsnaSaeBuildCommit(RSNA_SAE_CTX *ctx,
                                   rsna_u8 *out, rsna_size *outLen)
{
    rsna_size need, pos;

    if (ctx == RSNA_NULL || out == RSNA_NULL || outLen == RSNA_NULL ||
        ctx->symState == RSNA_NULL || ctx->state == RSNA_SAE_FAILED)
        return RSNA_SAE_ERR_PARAM;

    need = 6 + 2 + RSNA_SAE_SCALAR_LEN + RSNA_SAE_ELEMENT_LEN;
    if (ctx->tokenLen != 0)
        need += ctx->h2e ? 3 + ctx->tokenLen : ctx->tokenLen;
    if (*outLen < need)
        return RSNA_SAE_ERR_PARAM;

    /* IEEE 802.11-2020 Table 9-41: Finite Cyclic Group,
     * [Anti-Clogging Token], Scalar, Element, then (H2E) the token in an
     * Anti-Clogging Token Container element. */
    pos = SaePutHeader(out, RSNA_SAE_SEQ_COMMIT,
                       ctx->h2e ? RSNA_SAE_STATUS_HASH_TO_ELEMENT
                                : RSNA_SAE_STATUS_SUCCESS);
    SaePutLe16(out + pos, RSNA_SAE_GROUP);
    pos += 2;
    if (ctx->tokenLen != 0 && !ctx->h2e)
    {
        SaeCopy(out + pos, ctx->token, ctx->tokenLen);
        pos += ctx->tokenLen;
    }
    SaeCopy(out + pos, ctx->ownScalar, RSNA_SAE_SCALAR_LEN);
    pos += RSNA_SAE_SCALAR_LEN;
    SaeCopy(out + pos, ctx->ownElement, RSNA_SAE_ELEMENT_LEN);
    pos += RSNA_SAE_ELEMENT_LEN;
    if (ctx->tokenLen != 0 && ctx->h2e)
    {
        out[pos++] = SAE_EID_EXTENSION;
        out[pos++] = (rsna_u8)(1 + ctx->tokenLen);
        out[pos++] = SAE_EID_EXT_TOKEN_CONTAINER;
        SaeCopy(out + pos, ctx->token, ctx->tokenLen);
        pos += ctx->tokenLen;
    }

    *outLen = pos;
    if (ctx->state == RSNA_SAE_NOTHING)
        ctx->state = RSNA_SAE_COMMITTED;
    return RSNA_SAE_OK;
}

/* CN(KCK, send-confirm, scalar1, element1, scalar2, element2) */
static void SaeConfirmValue(const rsna_u8 kck[RSNA_SAE_KCK_LEN],
                            rsna_u16 sendConfirm,
                            const rsna_u8 *scalar1, const rsna_u8 *element1,
                            const rsna_u8 *scalar2, const rsna_u8 *element2,
                            rsna_u8 confirm[RSNA_SHA256_DIGEST_LEN])
{
    rsna_u8 sc[2];
    const rsna_u8 *addr[5];
    rsna_size len[5];

    SaePutLe16(sc, sendConfirm);
    addr[0] = sc;       len[0] = 2;
    addr[1] = scalar1;  len[1] = RSNA_SAE_SCALAR_LEN;
    addr[2] = element1; len[2] = RSNA_SAE_ELEMENT_LEN;
    addr[3] = scalar2;  len[3] = RSNA_SAE_SCALAR_LEN;
    addr[4] = element2; len[4] = RSNA_SAE_ELEMENT_LEN;
    RsnaHmacSha256Vector(kck, RSNA_SAE_KCK_LEN, 5, addr, len, confirm);
}

RSNA_SAE_RESULT RsnaSaeBuildConfirm(RSNA_SAE_CTX *ctx,
                                    rsna_u8 *out, rsna_size *outLen)
{
    rsna_size pos;

    if (ctx == RSNA_NULL || out == RSNA_NULL || outLen == RSNA_NULL ||
        (ctx->state != RSNA_SAE_CONFIRMED && ctx->state != RSNA_SAE_ACCEPTED))
        return RSNA_SAE_ERR_PARAM;
    if (*outLen < 6 + 2 + RSNA_SHA256_DIGEST_LEN)
        return RSNA_SAE_ERR_PARAM;

    if (ctx->sendConfirm < 0xffff)
        ctx->sendConfirm++;

    pos = SaePutHeader(out, RSNA_SAE_SEQ_CONFIRM, RSNA_SAE_STATUS_SUCCESS);
    SaePutLe16(out + pos, ctx->sendConfirm);
    pos += 2;
    SaeConfirmValue(ctx->kck, ctx->sendConfirm,
                    ctx->ownScalar, ctx->ownElement,
                    ctx->peerScalar, ctx->peerElement, out + pos);
    pos += RSNA_SHA256_DIGEST_LEN;
    *outLen = pos;
    return RSNA_SAE_OK;
}

/*
 * The peer's commit has been parsed into peerScalar/peerElement: compute the
 * shared secret and run the key schedule of 12.4.5.4:
 *   keyseed      = H(salt, k)          salt = 0^32 (no rejected groups)
 *   KCK || PMK   = KDF-512(keyseed, "SAE KCK and PMK", scalar-sum)
 *   PMKID        = L(scalar-sum, 0, 128)
 */
static RSNA_SAE_RESULT SaeDeriveKeys(RSNA_SAE_CTX *ctx)
{
    rsna_u8 k[32], sum[32], keyseed[RSNA_SHA256_DIGEST_LEN], salt[32];
    rsna_u8 keys[RSNA_SAE_KCK_LEN + RSNA_SAE_PMK_LEN];

    /* A reflected commit (our own values sent back) must be discarded. */
    if (SaeEqual(ctx->peerScalar, ctx->ownScalar, RSNA_SAE_SCALAR_LEN) &&
        SaeEqual(ctx->peerElement, ctx->ownElement, RSNA_SAE_ELEMENT_LEN))
        return RSNA_SAE_IGNORED;

    if (SymCrypt802_11SaeCustomCommitProcess(
            (PCSYMCRYPT_802_11_SAE_CUSTOM_STATE)ctx->symState,
            ctx->peerScalar, ctx->peerElement, k, sum) != SYMCRYPT_NO_ERROR)
        return RSNA_SAE_ERR_CRYPTO;

    SaeWipe(salt, sizeof(salt));
    RsnaHmacSha256(salt, sizeof(salt), k, sizeof(k), keyseed);
    RsnaKdfSha256(keyseed, sizeof(keyseed), "SAE KCK and PMK",
                  sum, sizeof(sum), keys, sizeof(keys) * 8);
    SaeCopy(ctx->kck, keys, RSNA_SAE_KCK_LEN);
    SaeCopy(ctx->pmk, keys + RSNA_SAE_KCK_LEN, RSNA_SAE_PMK_LEN);
    SaeCopy(ctx->pmkid, sum, RSNA_SAE_PMKID_LEN);

    SaeWipe(k, sizeof(k));
    SaeWipe(keyseed, sizeof(keyseed));
    SaeWipe(keys, sizeof(keys));
    return RSNA_SAE_OK;
}

/* Parse the fields after the status of a Commit. */
static RSNA_SAE_RESULT SaeParseCommit(RSNA_SAE_CTX *ctx,
                                      const rsna_u8 *p, rsna_size len)
{
    rsna_size fixed = 2 + RSNA_SAE_SCALAR_LEN + RSNA_SAE_ELEMENT_LEN;
    const rsna_u8 *q;

    if (len < fixed || SaeLe16(p) != RSNA_SAE_GROUP)
        return RSNA_SAE_IGNORED;

    /* A station receives no anti-clogging token inside a commit, and the
     * trailing elements an AP may add (rejected groups, password
     * identifier) do not change our derivation; what matters is that the
     * fixed fields sit where H&P (no leading token) puts them. */
    q = p + 2;
    SaeCopy(ctx->peerScalar, q, RSNA_SAE_SCALAR_LEN);
    SaeCopy(ctx->peerElement, q + RSNA_SAE_SCALAR_LEN, RSNA_SAE_ELEMENT_LEN);
    return RSNA_SAE_OK;
}

/* Store the token from an anti-clogging request (status 76). */
static RSNA_SAE_RESULT SaeTakeToken(RSNA_SAE_CTX *ctx,
                                    const rsna_u8 *p, rsna_size len)
{
    const rsna_u8 *tok;
    rsna_size tokLen;

    if (len < 2 || SaeLe16(p) != RSNA_SAE_GROUP)
        return RSNA_SAE_IGNORED;
    p += 2;
    len -= 2;

    if (ctx->h2e)
    {
        /* Anti-Clogging Token Container element */
        if (len < 3 || p[0] != SAE_EID_EXTENSION ||
            p[2] != SAE_EID_EXT_TOKEN_CONTAINER || p[1] < 1 ||
            (rsna_size)p[1] + 2 > len)
            return RSNA_SAE_IGNORED;
        tok = p + 3;
        tokLen = (rsna_size)p[1] - 1;
    }
    else
    {
        tok = p;
        tokLen = len;
    }
    if (tokLen == 0 || tokLen > RSNA_SAE_MAX_TOKEN)
        return RSNA_SAE_IGNORED;

    SaeCopy(ctx->token, tok, tokLen);
    ctx->tokenLen = tokLen;
    return RSNA_SAE_OK;
}

RSNA_SAE_RESULT RsnaSaeRxFrame(RSNA_SAE_CTX *ctx,
                               const rsna_u8 *body, rsna_size bodyLen,
                               rsna_u8 *out, rsna_size *outLen)
{
    rsna_u16 alg, seq, status;
    rsna_size cap;
    RSNA_SAE_RESULT r;

    if (ctx == RSNA_NULL || body == RSNA_NULL || outLen == RSNA_NULL)
        return RSNA_SAE_ERR_PARAM;
    cap = *outLen;
    *outLen = 0;
    if (ctx->state == RSNA_SAE_FAILED || ctx->symState == RSNA_NULL)
        return RSNA_SAE_ERR_PARAM;
    if (bodyLen < 6)
        return RSNA_SAE_IGNORED;

    alg = SaeLe16(body);
    seq = SaeLe16(body + 2);
    status = SaeLe16(body + 4);
    if (alg != RSNA_SAE_AUTH_ALG)
        return RSNA_SAE_IGNORED;

    if (seq == RSNA_SAE_SEQ_COMMIT)
    {
        if (status == RSNA_SAE_STATUS_ANTI_CLOGGING_REQUIRED)
        {
            /* Only meaningful before the peer has committed. */
            if (ctx->state != RSNA_SAE_COMMITTED && ctx->state != RSNA_SAE_NOTHING)
                return RSNA_SAE_IGNORED;
            r = SaeTakeToken(ctx, body + 6, bodyLen - 6);
            if (r != RSNA_SAE_OK)
                return r;
            *outLen = cap;
            return RsnaSaeBuildCommit(ctx, out, outLen);
        }

        if (status != (ctx->h2e ? RSNA_SAE_STATUS_HASH_TO_ELEMENT
                                : RSNA_SAE_STATUS_SUCCESS))
        {
            /* A refusal (unsupported group, unknown password identifier,
             * or the other PWE method) ends the attempt; anything else is
             * noise the state machine discards. */
            if (status == RSNA_SAE_STATUS_UNSUPPORTED_GROUP ||
                status == RSNA_SAE_STATUS_UNKNOWN_PASSWORD_ID ||
                status == RSNA_SAE_STATUS_UNSPECIFIED ||
                status == RSNA_SAE_STATUS_SUCCESS ||
                status == RSNA_SAE_STATUS_HASH_TO_ELEMENT)
            {
                ctx->lastStatus = status;
                ctx->state = RSNA_SAE_FAILED;
                return RSNA_SAE_ERR_REJECTED;
            }
            return RSNA_SAE_IGNORED;
        }

        if (ctx->state == RSNA_SAE_CONFIRMED || ctx->state == RSNA_SAE_ACCEPTED)
        {
            /* A retransmitted commit after we confirmed: if it is the same
             * commit, our confirm got lost, so send it again (12.4.8.6.5). */
            if (bodyLen >= 6 + 2 + RSNA_SAE_SCALAR_LEN + RSNA_SAE_ELEMENT_LEN &&
                SaeEqual(body + 8, ctx->peerScalar, RSNA_SAE_SCALAR_LEN) &&
                SaeEqual(body + 8 + RSNA_SAE_SCALAR_LEN, ctx->peerElement,
                         RSNA_SAE_ELEMENT_LEN))
            {
                *outLen = cap;
                return RsnaSaeBuildConfirm(ctx, out, outLen);
            }
            return RSNA_SAE_IGNORED;
        }

        r = SaeParseCommit(ctx, body + 6, bodyLen - 6);
        if (r != RSNA_SAE_OK)
            return r;
        r = SaeDeriveKeys(ctx);
        if (r == RSNA_SAE_ERR_CRYPTO)
        {
            ctx->state = RSNA_SAE_FAILED;
            return r;
        }
        if (r != RSNA_SAE_OK)
            return r;

        ctx->state = RSNA_SAE_CONFIRMED;
        *outLen = cap;
        return RsnaSaeBuildConfirm(ctx, out, outLen);
    }

    if (seq == RSNA_SAE_SEQ_CONFIRM)
    {
        rsna_u8 expect[RSNA_SHA256_DIGEST_LEN];
        rsna_u16 peerSc;

        if (status != RSNA_SAE_STATUS_SUCCESS)
        {
            ctx->lastStatus = status;
            ctx->state = RSNA_SAE_FAILED;
            return RSNA_SAE_ERR_REJECTED;
        }
        if (ctx->state != RSNA_SAE_CONFIRMED)
            return RSNA_SAE_IGNORED;
        if (bodyLen < 6 + 2 + RSNA_SHA256_DIGEST_LEN)
            return RSNA_SAE_IGNORED;

        peerSc = SaeLe16(body + 6);
        SaeConfirmValue(ctx->kck, peerSc,
                        ctx->peerScalar, ctx->peerElement,
                        ctx->ownScalar, ctx->ownElement, expect);
        if (!SaeEqual(expect, body + 8, RSNA_SHA256_DIGEST_LEN))
        {
            /* Discarded; the peer (or an attacker) may still send the
             * right one before our retransmission limit. */
            SaeWipe(expect, sizeof(expect));
            return RSNA_SAE_ERR_CONFIRM;
        }
        SaeWipe(expect, sizeof(expect));
        /* The KCK stays until RsnaSaeClear: a retransmitted peer commit
         * must still be answered with our confirm. */
        ctx->state = RSNA_SAE_ACCEPTED;
        return RSNA_SAE_OK;
    }

    return RSNA_SAE_IGNORED;
}
