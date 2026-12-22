/*
 * PROJECT:     ReactOS Driver Installation Host
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Installs a device without UI, for the Plug and Play service
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Like DrvInst.exe of Windows: the Plug and Play service runs it in its own
 * (LocalSystem) context to install a new device "server-side", that is with
 * the best driver found in the INF directory and without any user interface.
 * It neither shows nor needs windows, so it also works on systems without
 * the Windows GUI subsystem (Nano Server).
 *
 * Usage: drvinst.exe <device instance ID>
 * The exit code is 0 when the device was installed, or when there is nothing
 * to install it with and it was marked as failed; otherwise it is a Win32
 * error code.
 */

#include <wchar.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <winuser.h>
#include <setupapi.h>
#include <dll/newdevp.h>

int
WINAPI
wWinMain(
    _In_ HINSTANCE hInstance,
    _In_opt_ HINSTANCE hPrevInstance,
    _In_ LPWSTR lpCmdLine,
    _In_ int nShowCmd)
{
    PWSTR DeviceInstance = lpCmdLine;
    PWSTR End;
    DWORD dwError;

    UNREFERENCED_PARAMETER(hInstance);
    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(nShowCmd);

    /* The device instance ID, optionally quoted */
    while (*DeviceInstance == L' ')
        DeviceInstance++;
    if (*DeviceInstance == L'"')
    {
        DeviceInstance++;
        End = wcschr(DeviceInstance, L'"');
        if (End != NULL)
            *End = UNICODE_NULL;
    }
    else
    {
        End = wcschr(DeviceInstance, L' ');
        if (End != NULL)
            *End = UNICODE_NULL;
    }

    if (*DeviceInstance == UNICODE_NULL)
        return ERROR_INVALID_PARAMETER;

    /* Never ask anything: there may be nobody to answer */
    SetupSetNonInteractiveMode(TRUE);

    SetLastError(ERROR_SUCCESS);
    if (DevInstallW(NULL, NULL, DeviceInstance, SW_HIDE))
        return ERROR_SUCCESS;

    dwError = GetLastError();
    return (dwError != ERROR_SUCCESS) ? dwError : ERROR_GEN_FAILURE;
}
