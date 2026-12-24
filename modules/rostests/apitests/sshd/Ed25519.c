/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests the Ed25519 signature check of the SSH server
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <apitest.h>
#include "ed25519.h"

/* RFC 8032, 7.1, tests 1 to 3 */
static const struct
{
    const char *Key;
    const char *Message;
    const char *Signature;
} Vectors[] =
{
    { "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
      "",
      "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
      "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b" },
    { "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
      "72",
      "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
      "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00" },
    { "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
      "af82",
      "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
      "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a" },
};

/* The order of the base point, little endian */
static const BYTE Order[32] =
{
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10
};

static DWORD
FromHex(const char *Hex, BYTE *Out)
{
    DWORD n = 0;
    unsigned int v;

    while (Hex[2 * n] && sscanf(Hex + 2 * n, "%2x", &v) == 1)
        Out[n++] = (BYTE)v;
    return n;
}

START_TEST(Ed25519)
{
    BYTE Key[32], Message[8], Signature[64], Bad[64];
    DWORD Length, i, j;
    unsigned int Carry;

    for (i = 0; i < ARRAYSIZE(Vectors); i++)
    {
        FromHex(Vectors[i].Key, Key);
        Length = FromHex(Vectors[i].Message, Message);
        FromHex(Vectors[i].Signature, Signature);
        ok(Ed25519Verify(Key, Message, Length, Signature), "%lu: good signature refused\n", i);

        /* Another message */
        Message[Length] = 0;
        ok(!Ed25519Verify(Key, Message, Length + 1, Signature), "%lu: other message accepted\n", i);

        /* One bit changed: in R, in S, in the key */
        for (j = 0; j < 64; j += 21)
        {
            memcpy(Bad, Signature, sizeof(Bad));
            Bad[j] ^= 1;
            ok(!Ed25519Verify(Key, Message, Length, Bad), "%lu: changed byte %lu accepted\n", i, j);
        }
        Key[0] ^= 1;
        ok(!Ed25519Verify(Key, Message, Length, Signature), "%lu: other key accepted\n", i);
        Key[0] ^= 1;

        /* S + L satisfies the equation too, but must be refused */
        memcpy(Bad, Signature, sizeof(Bad));
        for (Carry = 0, j = 0; j < 32; j++)
        {
            Carry += Bad[32 + j] + Order[j];
            Bad[32 + j] = (BYTE)Carry;
            Carry >>= 8;
        }
        ok(!Ed25519Verify(Key, Message, Length, Bad), "%lu: S + L accepted\n", i);
    }

    /* Not a point: y is not below the prime */
    memset(Key, 0xff, sizeof(Key));
    ok(!Ed25519Verify(Key, Message, 0, Signature), "invalid key accepted\n");
}
