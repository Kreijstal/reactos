/*
 * PROJECT:     ReactOS SSH Server
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     RSA signature verification (RFC 8017, 8.2.2)
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * This builds the only encoded message that is right and compares all of it,
 * so there is no padding to parse and to be fooled by.
 */

#include <stdarg.h>
#include <windef.h>
#include <winbase.h>
#include <string.h>

#include <mbedtls/bignum.h>
#include <mbedtls/sha256.h>
#include <mbedtls/sha512.h>

#include "rsaverify.h"

#define MIN_MODULUS_BITS 2048
#define MAX_MODULUS_BITS (MBEDTLS_MPI_MAX_SIZE * 8)

/* DER of the DigestInfo in front of the hash */
static const BYTE Sha256Prefix[] =
{
    0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
    0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20
};
static const BYTE Sha512Prefix[] =
{
    0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
    0x65, 0x03, 0x04, 0x02, 0x03, 0x05, 0x00, 0x04, 0x40
};

BOOL
RsaVerify(const BYTE *Modulus, DWORD ModulusLength, const BYTE *Exponent, DWORD ExponentLength,
          BOOL Sha512, const BYTE *Message, DWORD MessageLength,
          const BYTE *Signature, DWORD SignatureLength)
{
    const BYTE *Prefix = Sha512 ? Sha512Prefix : Sha256Prefix;
    const DWORD PrefixLength = sizeof(Sha256Prefix), HashLength = Sha512 ? 64 : 32;
    BYTE Expected[MBEDTLS_MPI_MAX_SIZE], Actual[MBEDTLS_MPI_MAX_SIZE], *Tail;
    mbedtls_mpi N, E, X;
    DWORD Length;
    size_t Bits;
    BOOL Ok = FALSE;

    /* One more byte: a leading zero */
    if (ModulusLength > MBEDTLS_MPI_MAX_SIZE + 1 || ExponentLength > 5 ||
        SignatureLength > MBEDTLS_MPI_MAX_SIZE)
    {
        return FALSE;
    }

    mbedtls_mpi_init(&N); mbedtls_mpi_init(&E); mbedtls_mpi_init(&X);
    if (mbedtls_mpi_read_binary(&N, Modulus, ModulusLength) ||
        mbedtls_mpi_read_binary(&E, Exponent, ExponentLength) ||
        mbedtls_mpi_read_binary(&X, Signature, SignatureLength))
    {
        goto Done;
    }
    Bits = mbedtls_mpi_bitlen(&N);
    if (Bits < MIN_MODULUS_BITS || Bits > MAX_MODULUS_BITS || !mbedtls_mpi_get_bit(&N, 0) ||
        mbedtls_mpi_cmp_int(&E, 3) < 0 || !mbedtls_mpi_get_bit(&E, 0) ||
        mbedtls_mpi_cmp_mpi(&X, &N) >= 0)
    {
        goto Done;
    }
    Length = (DWORD)mbedtls_mpi_size(&N);

    /* 00 01 FF ... FF 00 DigestInfo */
    Tail = Expected + Length - HashLength;
    if (Sha512 ? mbedtls_sha512_ret(Message, MessageLength, Tail, 0)
               : mbedtls_sha256_ret(Message, MessageLength, Tail, 0))
    {
        goto Done;
    }
    Tail -= PrefixLength;
    memcpy(Tail, Prefix, PrefixLength);
    *--Tail = 0;
    memset(Expected, 0xff, Tail - Expected);
    Expected[0] = 0;
    Expected[1] = 1;

    Ok = !mbedtls_mpi_exp_mod(&X, &X, &E, &N, NULL) &&
         !mbedtls_mpi_write_binary(&X, Actual, Length) &&
         memcmp(Actual, Expected, Length) == 0;

Done:
    mbedtls_mpi_free(&N); mbedtls_mpi_free(&E); mbedtls_mpi_free(&X);
    return Ok;
}
