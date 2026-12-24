/*
 * PROJECT:     ReactOS SSH Server
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Ed25519 signature verification (RFC 8032)
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * mbedTLS 2 has no Ed25519; this uses its big numbers and its SHA-512.  Only
 * public values go through here, so it need not run in constant time: do not
 * use it to sign.
 */

#include <stdarg.h>
#include <windef.h>
#include <winbase.h>
#include <string.h>

#include <mbedtls/bignum.h>
#include <mbedtls/sha512.h>

#include "ed25519.h"

/* A point (X/Z, Y/Z) of the curve -x^2 + y^2 = 1 + d x^2 y^2, with T = XY/Z */
typedef struct _ED_POINT
{
    mbedtls_mpi X, Y, Z, T;
} ED_POINT;

typedef struct _ED_CURVE
{
    mbedtls_mpi P;      /* 2^255 - 19 */
    mbedtls_mpi L;      /* order of the base point */
    mbedtls_mpi D;
    mbedtls_mpi SqrtM1; /* a square root of -1 */
    ED_POINT Base;
    mbedtls_mpi t[8];   /* for EdAdd */
    int Error;          /* the first mbedTLS error; all later results are void */
} ED_CURVE;

#define TRY(c, x) do { if (!(c)->Error) (c)->Error = (x); } while (0)

static void
FMul(ED_CURVE *c, mbedtls_mpi *r, const mbedtls_mpi *a, const mbedtls_mpi *b)
{
    TRY(c, mbedtls_mpi_mul_mpi(r, a, b));
    TRY(c, mbedtls_mpi_mod_mpi(r, r, &c->P));
}

static void
FAdd(ED_CURVE *c, mbedtls_mpi *r, const mbedtls_mpi *a, const mbedtls_mpi *b)
{
    TRY(c, mbedtls_mpi_add_mpi(r, a, b));
    TRY(c, mbedtls_mpi_mod_mpi(r, r, &c->P));
}

static void
FSub(ED_CURVE *c, mbedtls_mpi *r, const mbedtls_mpi *a, const mbedtls_mpi *b)
{
    TRY(c, mbedtls_mpi_sub_mpi(r, a, b));
    TRY(c, mbedtls_mpi_mod_mpi(r, r, &c->P));
}

static void
PointInit(ED_POINT *p)
{
    mbedtls_mpi_init(&p->X);
    mbedtls_mpi_init(&p->Y);
    mbedtls_mpi_init(&p->Z);
    mbedtls_mpi_init(&p->T);
}

static void
PointFree(ED_POINT *p)
{
    mbedtls_mpi_free(&p->X);
    mbedtls_mpi_free(&p->Y);
    mbedtls_mpi_free(&p->Z);
    mbedtls_mpi_free(&p->T);
}

/* r = a + b.  The formula is complete: a and b can be the same or neutral
 * (RFC 8032, 5.1.4) */
static void
EdAdd(ED_CURVE *c, ED_POINT *r, const ED_POINT *a, const ED_POINT *b)
{
    mbedtls_mpi *A = &c->t[0], *B = &c->t[1], *C = &c->t[2], *D = &c->t[3];
    mbedtls_mpi *E = &c->t[4], *F = &c->t[5], *G = &c->t[6], *H = &c->t[7];

    FSub(c, E, &a->Y, &a->X);
    FSub(c, F, &b->Y, &b->X);
    FMul(c, A, E, F);
    FAdd(c, E, &a->Y, &a->X);
    FAdd(c, F, &b->Y, &b->X);
    FMul(c, B, E, F);
    FMul(c, C, &a->T, &b->T);
    FMul(c, C, C, &c->D);
    FAdd(c, C, C, C);
    FMul(c, D, &a->Z, &b->Z);
    FAdd(c, D, D, D);
    FSub(c, E, B, A);
    FSub(c, F, D, C);
    FAdd(c, G, D, C);
    FAdd(c, H, B, A);
    FMul(c, &r->X, E, F);
    FMul(c, &r->Y, G, H);
    FMul(c, &r->T, E, H);
    FMul(c, &r->Z, F, G);
}

static void
ReadLittleEndian(ED_CURVE *c, mbedtls_mpi *r, const BYTE *p, DWORD n)
{
    BYTE Tmp[64];
    DWORD i;

    for (i = 0; i < n; i++)
        Tmp[i] = p[n - 1 - i];
    TRY(c, mbedtls_mpi_read_binary(r, Tmp, n));
}

/* Decodes a point (RFC 8032, 5.1.3); FALSE if it is not one */
static BOOL
PointDecode(ED_CURVE *c, ED_POINT *r, const BYTE In[32])
{
    mbedtls_mpi u, v, x, e, t;
    BYTE Y[32];
    int Sign = In[31] >> 7;
    BOOL Ok = FALSE;

    mbedtls_mpi_init(&u); mbedtls_mpi_init(&v); mbedtls_mpi_init(&x);
    mbedtls_mpi_init(&e); mbedtls_mpi_init(&t);

    memcpy(Y, In, 32);
    Y[31] &= 0x7f;
    ReadLittleEndian(c, &r->Y, Y, 32);
    if (c->Error || mbedtls_mpi_cmp_mpi(&r->Y, &c->P) >= 0)
        goto Done;

    /* x^2 = u / v = (y^2 - 1) / (d y^2 + 1) */
    TRY(c, mbedtls_mpi_lset(&r->Z, 1));
    FMul(c, &t, &r->Y, &r->Y);
    FSub(c, &u, &t, &r->Z);
    FMul(c, &v, &t, &c->D);
    FAdd(c, &v, &v, &r->Z);

    /* The candidate is (u / v)^((p + 3) / 8); v is never 0 */
    TRY(c, mbedtls_mpi_inv_mod(&t, &v, &c->P));
    FMul(c, &u, &u, &t);
    TRY(c, mbedtls_mpi_add_int(&e, &c->P, 3));
    TRY(c, mbedtls_mpi_shift_r(&e, 3));
    TRY(c, mbedtls_mpi_exp_mod(&x, &u, &e, &c->P, NULL));
    FMul(c, &t, &x, &x);
    if (c->Error)
        goto Done;
    if (mbedtls_mpi_cmp_mpi(&t, &u) != 0)
    {
        FMul(c, &x, &x, &c->SqrtM1);
        FMul(c, &t, &x, &x);
        if (c->Error || mbedtls_mpi_cmp_mpi(&t, &u) != 0)
            goto Done;
    }
    if (mbedtls_mpi_cmp_int(&x, 0) == 0 && Sign)
        goto Done;
    if (mbedtls_mpi_get_bit(&x, 0) != Sign)
        TRY(c, mbedtls_mpi_sub_mpi(&x, &c->P, &x));

    TRY(c, mbedtls_mpi_copy(&r->X, &x));
    FMul(c, &r->T, &r->X, &r->Y);
    Ok = !c->Error;

Done:
    mbedtls_mpi_free(&u); mbedtls_mpi_free(&v); mbedtls_mpi_free(&x);
    mbedtls_mpi_free(&e); mbedtls_mpi_free(&t);
    return Ok;
}

static void
PointEncode(ED_CURVE *c, const ED_POINT *p, BYTE Out[32])
{
    mbedtls_mpi Inverse, x, y;
    BYTE Tmp[32];
    DWORD i;

    ZeroMemory(Tmp, sizeof(Tmp));
    mbedtls_mpi_init(&Inverse); mbedtls_mpi_init(&x); mbedtls_mpi_init(&y);
    TRY(c, mbedtls_mpi_inv_mod(&Inverse, &p->Z, &c->P));
    FMul(c, &x, &p->X, &Inverse);
    FMul(c, &y, &p->Y, &Inverse);
    TRY(c, mbedtls_mpi_write_binary(&y, Tmp, sizeof(Tmp)));
    for (i = 0; i < 32; i++)
        Out[i] = Tmp[31 - i];
    if (!c->Error && mbedtls_mpi_get_bit(&x, 0))
        Out[31] |= 0x80;
    mbedtls_mpi_free(&Inverse); mbedtls_mpi_free(&x); mbedtls_mpi_free(&y);
}

static void
CurveInit(ED_CURVE *c)
{
    DWORD i;

    ZeroMemory(c, sizeof(*c));
    mbedtls_mpi_init(&c->P); mbedtls_mpi_init(&c->L);
    mbedtls_mpi_init(&c->D); mbedtls_mpi_init(&c->SqrtM1);
    PointInit(&c->Base);
    for (i = 0; i < ARRAYSIZE(c->t); i++)
        mbedtls_mpi_init(&c->t[i]);

    TRY(c, mbedtls_mpi_read_string(&c->P, 16,
           "7FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFED"));
    TRY(c, mbedtls_mpi_read_string(&c->L, 16,
           "1000000000000000000000000000000014DEF9DEA2F79CD65812631A5CF5D3ED"));
    TRY(c, mbedtls_mpi_read_string(&c->D, 16,
           "52036CEE2B6FFE738CC740797779E89800700A4D4141D8AB75EB4DCA135978A3"));
    TRY(c, mbedtls_mpi_read_string(&c->SqrtM1, 16,
           "2B8324804FC1DF0B2B4D00993DFBD7A72F431806AD2FE478C4EE1B274A0EA0B0"));
    TRY(c, mbedtls_mpi_read_string(&c->Base.X, 16,
           "216936D3CD6E53FEC0A4E231FDD6DC5C692CC7609525A7B2C9562D608F25D51A"));
    TRY(c, mbedtls_mpi_read_string(&c->Base.Y, 16,
           "6666666666666666666666666666666666666666666666666666666666666658"));
    TRY(c, mbedtls_mpi_lset(&c->Base.Z, 1));
    FMul(c, &c->Base.T, &c->Base.X, &c->Base.Y);
}

static void
CurveFree(ED_CURVE *c)
{
    DWORD i;

    mbedtls_mpi_free(&c->P); mbedtls_mpi_free(&c->L);
    mbedtls_mpi_free(&c->D); mbedtls_mpi_free(&c->SqrtM1);
    PointFree(&c->Base);
    for (i = 0; i < ARRAYSIZE(c->t); i++)
        mbedtls_mpi_free(&c->t[i]);
}

BOOL
Ed25519Verify(const BYTE PublicKey[32], const BYTE *Message, DWORD MessageLength,
              const BYTE Signature[64])
{
    ED_CURVE c;
    ED_POINT A, Sum, R;
    mbedtls_mpi S, k;
    mbedtls_sha512_context Sha;
    BYTE Hash[64], Encoded[32];
    BOOL Ok = FALSE;
    int i;

    CurveInit(&c);
    PointInit(&A); PointInit(&Sum); PointInit(&R);
    mbedtls_mpi_init(&S); mbedtls_mpi_init(&k);
    mbedtls_sha512_init(&Sha);

    /* S must be less than L, or a signature could be altered */
    ReadLittleEndian(&c, &S, Signature + 32, 32);
    if (c.Error || mbedtls_mpi_cmp_mpi(&S, &c.L) >= 0 || !PointDecode(&c, &A, PublicKey))
        goto Done;

    /* k = SHA-512(R || A || M) mod L */
    TRY(&c, mbedtls_sha512_starts_ret(&Sha, 0));
    TRY(&c, mbedtls_sha512_update_ret(&Sha, Signature, 32));
    TRY(&c, mbedtls_sha512_update_ret(&Sha, PublicKey, 32));
    TRY(&c, mbedtls_sha512_update_ret(&Sha, Message, MessageLength));
    TRY(&c, mbedtls_sha512_finish_ret(&Sha, Hash));
    if (c.Error)
        goto Done;
    ReadLittleEndian(&c, &k, Hash, 64);
    TRY(&c, mbedtls_mpi_mod_mpi(&k, &k, &c.L));

    /* A = -A */
    TRY(&c, mbedtls_mpi_sub_mpi(&A.X, &c.P, &A.X));
    TRY(&c, mbedtls_mpi_sub_mpi(&A.T, &c.P, &A.T));

    /* R = S B - k A, both at once from the top bit down */
    EdAdd(&c, &Sum, &c.Base, &A);
    TRY(&c, mbedtls_mpi_lset(&R.X, 0));
    TRY(&c, mbedtls_mpi_lset(&R.Y, 1));
    TRY(&c, mbedtls_mpi_lset(&R.Z, 1));
    TRY(&c, mbedtls_mpi_lset(&R.T, 0));
    for (i = 252; i >= 0 && !c.Error; i--)
    {
        int s = mbedtls_mpi_get_bit(&S, i), h = mbedtls_mpi_get_bit(&k, i);

        EdAdd(&c, &R, &R, &R);
        if (s || h)
            EdAdd(&c, &R, &R, s && h ? &Sum : s ? &c.Base : &A);
    }

    PointEncode(&c, &R, Encoded);
    Ok = !c.Error && memcmp(Encoded, Signature, 32) == 0;

Done:
    mbedtls_sha512_free(&Sha);
    mbedtls_mpi_free(&S); mbedtls_mpi_free(&k);
    PointFree(&A); PointFree(&Sum); PointFree(&R);
    CurveFree(&c);
    return Ok;
}
