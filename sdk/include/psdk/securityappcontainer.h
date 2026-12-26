/*
 * PROJECT:     ReactOS PSDK
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Application container functions
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#ifndef _SECURITYAPPCONTAINER_H_
#define _SECURITYAPPCONTAINER_H_

#ifdef __cplusplus
extern "C" {
#endif

BOOL
WINAPI
GetAppContainerNamedObjectPath(
    _In_opt_ HANDLE Token,
    _In_opt_ PSID AppContainerSid,
    _In_ ULONG ObjectPathLength,
    _Out_writes_opt_(ObjectPathLength) LPWSTR ObjectPath,
    _Out_ PULONG ReturnLength);

#ifdef __cplusplus
}
#endif

#endif /* _SECURITYAPPCONTAINER_H_ */
