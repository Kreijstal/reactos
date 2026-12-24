/*
 * PROJECT:     ReactOS SSH Server
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     RSA signature verification
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#pragma once

/* Whether Signature is an RSASSA-PKCS1-v1_5 signature of Message, with SHA-512
 * or else SHA-256, by the owner of the key; all numbers are big endian */
BOOL
RsaVerify(const BYTE *Modulus, DWORD ModulusLength, const BYTE *Exponent, DWORD ExponentLength,
          BOOL Sha512, const BYTE *Message, DWORD MessageLength,
          const BYTE *Signature, DWORD SignatureLength);
