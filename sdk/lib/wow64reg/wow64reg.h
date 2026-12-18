/*
 * PROJECT:     ReactOS WoW64 registry redirector
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Map a registry key name to the 32-bit or 64-bit registry view
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Rewrites the name a registry key is opened or created by to the registry
 * view selected by Access (KEY_WOW64_32KEY / KEY_WOW64_64KEY) or, without a
 * flag, by the caller's bitness (Wow64Process).
 *
 * When the key is redirected, *Redirected receives an absolute name (no root
 * directory) built in Name, which the caller frees with
 * Wow64RegFreeRedirection, and the function returns TRUE. Otherwise it
 * returns FALSE and the caller uses its own attributes unchanged.
 */
BOOLEAN
NTAPI
Wow64RegRedirectKey(
    _In_ POBJECT_ATTRIBUTES ObjectAttributes,
    _In_ ACCESS_MASK Access,
    _In_ BOOLEAN Wow64Process,
    _Out_ POBJECT_ATTRIBUTES Redirected,
    _Out_ PUNICODE_STRING Name);

VOID
NTAPI
Wow64RegFreeRedirection(
    _Inout_ PUNICODE_STRING Name);

#ifdef __cplusplus
}
#endif
