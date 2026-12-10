/*
 * PROJECT:     ReactOS Configuration Manager
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Device notification availability
 */

#define _CFGMGR32_
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <cfgmgr32.h>

CONFIGRET
WINAPI
CM_Register_Notification(
    _In_ PCM_NOTIFY_FILTER pFilter,
    _In_opt_ PVOID pContext,
    _In_opt_ PCM_NOTIFY_CALLBACK pCallback,
    _Out_ PHCMNOTIFICATION pNotifyContext)
{
    UNREFERENCED_PARAMETER(pContext);
    if (!pFilter || !pCallback || !pNotifyContext)
        return CR_INVALID_POINTER;
    *pNotifyContext = NULL;
    /* User-mode Configuration Manager callbacks are not implemented yet. */
    return CR_CALL_NOT_IMPLEMENTED;
}

CONFIGRET
WINAPI
CM_Unregister_Notification(
    _In_ HCMNOTIFICATION NotifyContext)
{
    return NotifyContext ? CR_INVALID_DATA : CR_INVALID_POINTER;
}
