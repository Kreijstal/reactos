/* Declared here until the fork's winbase.h exposes this kernel32 export. */
#pragma once
#include <windef.h>
#include <winbase.h>
WINBASEAPI HANDLE WINAPI ReOpenFile(HANDLE, DWORD, DWORD, DWORD);
#include <winreg.h>
#include <cfgmgr32.h>

/* Notification callbacks are optional on older systems. Fail registration
 * explicitly when the host cannot deliver device events. */
static inline CONFIGRET
BtRegisterNotification(PCM_NOTIFY_FILTER filter, PVOID context,
                       PCM_NOTIFY_CALLBACK callback, PHCMNOTIFICATION result)
{
    typedef CONFIGRET (WINAPI *REGISTER)(PCM_NOTIFY_FILTER, PVOID,
                                        PCM_NOTIFY_CALLBACK, PHCMNOTIFICATION);
    HMODULE dll = GetModuleHandleW(L"cfgmgr32.dll");
    REGISTER reg = dll ? (REGISTER)GetProcAddress(dll, "CM_Register_Notification") : NULL;
    if (!reg)
        return CR_CALL_NOT_IMPLEMENTED;
    return reg(filter, context, callback, result);
}

static inline CONFIGRET
BtUnregisterNotification(HCMNOTIFICATION notify)
{
    typedef CONFIGRET (WINAPI *UNREGISTER)(HCMNOTIFICATION);
    HMODULE dll = GetModuleHandleW(L"cfgmgr32.dll");
    UNREGISTER unreg = dll ? (UNREGISTER)GetProcAddress(dll, "CM_Unregister_Notification") : NULL;
    return unreg ? unreg(notify) : CR_CALL_NOT_IMPLEMENTED;
}

static inline DWORD
BtMapConfigError(CONFIGRET status, DWORD fallback)
{
    typedef DWORD (WINAPI *MAP_ERROR)(CONFIGRET, DWORD);
    HMODULE dll = GetModuleHandleW(L"cfgmgr32.dll");
    MAP_ERROR map = dll ? (MAP_ERROR)GetProcAddress(dll, "CM_MapCrToWin32Err") : NULL;
    if (status == CR_CALL_NOT_IMPLEMENTED)
        return ERROR_CALL_NOT_IMPLEMENTED;
    return map ? map(status, fallback) : fallback;
}

#define CM_Register_Notification BtRegisterNotification
#define CM_Unregister_Notification BtUnregisterNotification
#define CM_MapCrToWin32Err BtMapConfigError
