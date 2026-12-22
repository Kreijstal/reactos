/*
 * PROJECT:     ReactOS Credential Security Support Provider
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The credentials a CredSSP client delegated to the server
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#pragma once

/* QueryContextAttributes on an accepted CredSSP context: the TSPasswordCreds
 * the client sent (MS-CSSP 2.2.1.2.1), for the server to log the user on.
 * Windows keeps them inside the LSA; the ReactOS CredSSP package runs in the
 * server's process and hands them over with this attribute. The buffer is
 * one block, freed with FreeContextBuffer (after wiping the password). */
#define SECPKG_ATTR_REACTOS_CREDSSP_CREDENTIALS 0x80000501

typedef struct _CSSP_CREDENTIALS
{
    PWSTR User;
    PWSTR Domain;
    PWSTR Password;
    ULONG UserLength;       /* in characters, without the terminator */
    ULONG DomainLength;
    ULONG PasswordLength;
} CSSP_CREDENTIALS, *PCSSP_CREDENTIALS;
