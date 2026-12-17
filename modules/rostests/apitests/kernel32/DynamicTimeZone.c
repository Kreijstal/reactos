/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for SetDynamicTimeZoneInformation
 */

#include "precomp.h"

typedef BOOL (WINAPI *PFN_SET_DTZI)(const DYNAMIC_TIME_ZONE_INFORMATION *);
typedef DWORD (WINAPI *PFN_GET_DTZI)(DYNAMIC_TIME_ZONE_INFORMATION *);

static BOOL
EnableTimeZonePrivilege(BOOL Enable)
{
    HANDLE Token;
    TOKEN_PRIVILEGES Privileges;
    BOOL Ok;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &Token))
        return FALSE;
    Privileges.PrivilegeCount = 1;
    Privileges.Privileges[0].Attributes = Enable ? SE_PRIVILEGE_ENABLED : 0;
    Ok = LookupPrivilegeValueW(NULL, L"SeTimeZonePrivilege", &Privileges.Privileges[0].Luid) &&
         AdjustTokenPrivileges(Token, FALSE, &Privileges, 0, NULL, NULL) &&
         GetLastError() == ERROR_SUCCESS;
    CloseHandle(Token);
    return Ok;
}

START_TEST(DynamicTimeZone)
{
    HMODULE Kernel32 = GetModuleHandleW(L"kernel32.dll");
    PFN_SET_DTZI pSet = (PFN_SET_DTZI)GetProcAddress(Kernel32, "SetDynamicTimeZoneInformation");
    PFN_GET_DTZI pGet = (PFN_GET_DTZI)GetProcAddress(Kernel32, "GetDynamicTimeZoneInformation");
    DYNAMIC_TIME_ZONE_INFORMATION Saved, Changed, Read;
    BOOL Ok;

    if (GetNTVersion() < _WIN32_WINNT_VISTA)
    {
        ok(pSet == NULL, "SetDynamicTimeZoneInformation exported before Vista\n");
        return;
    }
    ok(pSet != NULL && pGet != NULL, "Missing exports %p %p\n", pSet, pGet);
    if (!pSet || !pGet)
        return;
    ZeroMemory(&Saved, sizeof(Saved));
    ok(pGet(&Saved) != TIME_ZONE_ID_INVALID, "GetDynamicTimeZoneInformation failed (%lu)\n",
       GetLastError());

    /* Without SeTimeZonePrivilege enabled (Vista and later; administrators and
     * users hold it, disabled) the zone cannot be changed, and nothing changes. */
    ok(EnableTimeZonePrivilege(FALSE), "Cannot disable SeTimeZonePrivilege (%lu)\n", GetLastError());
    Changed = Saved;
    Changed.Bias = Saved.Bias + 60;
    SetLastError(0xdeadbeef);
    ok(!pSet(&Changed), "SetDynamicTimeZoneInformation succeeded without the privilege\n");
    ok(GetLastError() == ERROR_PRIVILEGE_NOT_HELD, "Error %lu\n", GetLastError());
    SetLastError(0xdeadbeef);
    ok(!SetTimeZoneInformation((const TIME_ZONE_INFORMATION *)&Changed),
       "SetTimeZoneInformation succeeded without the privilege\n");
    ok(GetLastError() == ERROR_PRIVILEGE_NOT_HELD, "Error %lu\n", GetLastError());
    ZeroMemory(&Read, sizeof(Read));
    pGet(&Read);
    ok(Read.Bias == Saved.Bias, "Bias %ld, expected %ld\n", Read.Bias, Saved.Bias);

    ok(EnableTimeZonePrivilege(TRUE), "Cannot enable SeTimeZonePrivilege (%lu)\n", GetLastError());

    /* The same zone again succeeds and reads back unchanged. */
    SetLastError(0xdeadbeef);
    Ok = pSet(&Saved);
    ok(Ok, "SetDynamicTimeZoneInformation failed (%lu)\n", GetLastError());
    ZeroMemory(&Read, sizeof(Read));
    pGet(&Read);
    ok(Read.Bias == Saved.Bias, "Bias %ld, expected %ld\n", Read.Bias, Saved.Bias);
    ok(!wcscmp(Read.TimeZoneKeyName, Saved.TimeZoneKeyName), "Key name %S, expected %S\n",
       Read.TimeZoneKeyName, Saved.TimeZoneKeyName);

    /* The key name and the dynamic DST switch are stored with the zone. */
    Changed = Saved;
    Changed.Bias = Saved.Bias + 60;
    Changed.DynamicDaylightTimeDisabled = !Saved.DynamicDaylightTimeDisabled;
    ok(pSet(&Changed), "SetDynamicTimeZoneInformation failed (%lu)\n", GetLastError());
    ZeroMemory(&Read, sizeof(Read));
    pGet(&Read);
    ok(Read.Bias == Changed.Bias, "Bias %ld, expected %ld\n", Read.Bias, Changed.Bias);
    ok(!wcscmp(Read.TimeZoneKeyName, Changed.TimeZoneKeyName), "Key name %S, expected %S\n",
       Read.TimeZoneKeyName, Changed.TimeZoneKeyName);
    ok(Read.DynamicDaylightTimeDisabled == Changed.DynamicDaylightTimeDisabled,
       "DynamicDaylightTimeDisabled %u, expected %u\n",
       Read.DynamicDaylightTimeDisabled, Changed.DynamicDaylightTimeDisabled);

    ok(pSet(&Saved), "Restoring the time zone failed (%lu)\n", GetLastError());
    ZeroMemory(&Read, sizeof(Read));
    pGet(&Read);
    ok(Read.Bias == Saved.Bias &&
       Read.DynamicDaylightTimeDisabled == Saved.DynamicDaylightTimeDisabled,
       "Time zone not restored\n");

    EnableTimeZonePrivilege(FALSE);
}
