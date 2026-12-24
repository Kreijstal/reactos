/*
 * PROJECT:     ReactOS SSH Server
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Ed25519 signature verification
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#pragma once

/* Whether Signature is the signature of Message by the owner of PublicKey */
BOOL
Ed25519Verify(const BYTE PublicKey[32], const BYTE *Message, DWORD MessageLength,
              const BYTE Signature[64]);
