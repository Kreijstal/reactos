/* Declared here until the fork's winbase.h exposes this kernel32 export. */
#pragma once
#include <windef.h>
#include <winbase.h>
WINBASEAPI HANDLE WINAPI ReOpenFile(HANDLE, DWORD, DWORD, DWORD);
#include <winreg.h>
#include <cfgmgr32.h>

DWORD CALLBACK BtAuthNotification(HCMNOTIFICATION, PVOID, CM_NOTIFY_ACTION,
                                  PCM_NOTIFY_EVENT_DATA, DWORD);

/* Notification callbacks are optional on older systems. Fail registration
 * explicitly when the host cannot deliver device events. */
static inline CONFIGRET
BtRegisterNotification(PCM_NOTIFY_FILTER filter, PVOID context,
                       PCM_NOTIFY_CALLBACK callback, PHCMNOTIFICATION result)
{
    typedef CONFIGRET (WINAPI *REGISTER)(PCM_NOTIFY_FILTER, PVOID,
                                        PCM_NOTIFY_CALLBACK, PHCMNOTIFICATION);
    HMODULE dll;
    REGISTER reg;
    CONFIGRET status;

    /* Only the classic authentication listener uses this adapter. */
    if (context || !callback || !result)
        return CR_INVALID_DATA;
    dll = LoadLibraryW(L"cfgmgr32.dll");
    reg = dll ? (REGISTER)GetProcAddress(dll, "CM_Register_Notification") : NULL;
    status = reg ? reg(filter, (PVOID)callback, BtAuthNotification, result)
                 : CR_CALL_NOT_IMPLEMENTED;
    /* Hold the module while the asynchronous notification is active. */
    if (dll && status != CR_SUCCESS)
        FreeLibrary(dll);
    return status;
}

static inline CONFIGRET
BtUnregisterNotification(HCMNOTIFICATION notify)
{
    typedef CONFIGRET (WINAPI *UNREGISTER)(HCMNOTIFICATION);
    HMODULE dll = GetModuleHandleW(L"cfgmgr32.dll");
    UNREGISTER unreg = dll ? (UNREGISTER)GetProcAddress(dll, "CM_Unregister_Notification") : NULL;
    CONFIGRET status = unreg ? unreg(notify) : CR_CALL_NOT_IMPLEMENTED;
    if (status == CR_SUCCESS)
        FreeLibrary(dll); /* Release the reference acquired at registration. */
    return status;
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
