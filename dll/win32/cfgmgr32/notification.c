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

#ifdef LIBERNT_BLUETOOTH
CONFIGRET RegisterPairingNotification(HANDLE Device, PVOID Context,
                                      PCM_NOTIFY_CALLBACK Callback, PHCMNOTIFICATION Result);
CONFIGRET UnregisterPairingNotification(HCMNOTIFICATION Handle);
#endif

CONFIGRET
WINAPI
CM_Register_Notification(
    _In_ PCM_NOTIFY_FILTER pFilter,
    _In_opt_ PVOID pContext,
    _In_opt_ PCM_NOTIFY_CALLBACK pCallback,
    _Out_ PHCMNOTIFICATION pNotifyContext)
{
    if (!pFilter || !pCallback || !pNotifyContext)
        return CR_INVALID_POINTER;
    *pNotifyContext = NULL;
    if (pFilter->cbSize != sizeof(*pFilter) || pFilter->Reserved ||
        (ULONG)pFilter->FilterType >= CM_NOTIFY_FILTER_TYPE_MAX)
        return CR_INVALID_DATA;
    if (pFilter->FilterType == CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE && pFilter->Flags)
        return CR_INVALID_FLAG;
#ifdef LIBERNT_BLUETOOTH
    if (pFilter->FilterType == CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE)
        return RegisterPairingNotification(pFilter->u.DeviceHandle.hTarget, pContext,
                                           pCallback, pNotifyContext);
#else
    UNREFERENCED_PARAMETER(pContext);
#endif
    return CR_CALL_NOT_IMPLEMENTED;
}

CONFIGRET
WINAPI
CM_Unregister_Notification(
    _In_ HCMNOTIFICATION NotifyContext)
{
    if (!NotifyContext)
        return CR_INVALID_POINTER;
#ifdef LIBERNT_BLUETOOTH
    return UnregisterPairingNotification(NotifyContext);
#else
    return CR_INVALID_DATA;
#endif
}
