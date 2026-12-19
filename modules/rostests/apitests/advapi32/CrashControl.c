/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Default crash control settings
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

/*
 * Windows restarts after a bugcheck by default (AutoReboot = 1, "Automatically
 * restart" in the system properties). A machine left on the blue screen keeps
 * every processor spinning with nothing managing its temperature.
 */
START_TEST(CrashControl)
{
    HKEY hKey;
    DWORD Value = 0xDEADBEEF, Type = REG_NONE, Size = sizeof(Value);
    LONG Error;

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                          L"SYSTEM\\CurrentControlSet\\Control\\CrashControl",
                          0, KEY_QUERY_VALUE, &hKey);
    ok(Error == ERROR_SUCCESS, "RegOpenKeyExW failed: %ld\n", Error);
    if (Error != ERROR_SUCCESS)
        return;

    Error = RegQueryValueExW(hKey, L"AutoReboot", NULL, &Type, (LPBYTE)&Value, &Size);
    ok(Error == ERROR_SUCCESS, "RegQueryValueExW(AutoReboot) failed: %ld\n", Error);
    ok(Type == REG_DWORD, "AutoReboot type %lu\n", Type);
    ok(Value == 1, "AutoReboot = %lu, expected 1\n", Value);

    RegCloseKey(hKey);
}
