/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Application restart and recovery registration, yearly time zone rules
 */
#include <apitest.h>
#include <winreg.h>

#if (DLL_EXPORT_VERSION >= 0x600)

static DWORD WINAPI RecoveryCallback(PVOID Parameter)
{
    return 0;
}

static void test_restart(void)
{
    WCHAR CommandLine[RESTART_MAX_CMD_LINE + 1];
    APPLICATION_RECOVERY_CALLBACK Callback;
    PVOID Parameter;
    DWORD Size, Flags, Ping;
    unsigned i;

    UnregisterApplicationRestart();
    UnregisterApplicationRecoveryCallback();

    Size = ARRAYSIZE(CommandLine);
    ok_hex(GetApplicationRestartSettings(GetCurrentProcess(), CommandLine, &Size, &Flags),
           HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
    ok_hex(GetApplicationRestartSettings(GetCurrentProcess(), CommandLine, NULL, &Flags), E_INVALIDARG);

    ok_hex(RegisterApplicationRestart(L"-restarted", 0x10), E_INVALIDARG);
    for (i = 0; i < RESTART_MAX_CMD_LINE; i++)
        CommandLine[i] = L'x';
    CommandLine[i] = UNICODE_NULL;
    ok_hex(RegisterApplicationRestart(CommandLine, 0), E_INVALIDARG);

    ok_hex(RegisterApplicationRestart(L"-restarted", RESTART_NO_PATCH | RESTART_NO_REBOOT), S_OK);

    /* Size query */
    Size = 0;
    ok_hex(GetApplicationRestartSettings(GetCurrentProcess(), NULL, &Size, NULL), S_OK);
    ok_long(Size, 11);

    Size = 4;
    ok_hex(GetApplicationRestartSettings(GetCurrentProcess(), CommandLine, &Size, NULL),
           HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER));
    ok_long(Size, 11);

    Size = ARRAYSIZE(CommandLine);
    Flags = 0;
    ok_hex(GetApplicationRestartSettings(GetCurrentProcess(), CommandLine, &Size, &Flags), S_OK);
    ok_long(Size, 11);
    ok_long(Flags, RESTART_NO_PATCH | RESTART_NO_REBOOT);
    ok(!wcscmp(CommandLine, L"-restarted"), "Got %ls\n", CommandLine);

    ok_hex(UnregisterApplicationRestart(), S_OK);
    Size = ARRAYSIZE(CommandLine);
    ok_hex(GetApplicationRestartSettings(GetCurrentProcess(), CommandLine, &Size, &Flags),
           HRESULT_FROM_WIN32(ERROR_NOT_FOUND));

    /* Recovery */
    ok_hex(RegisterApplicationRecoveryCallback(NULL, NULL, 0, 0), E_INVALIDARG);
    ok_hex(RegisterApplicationRecoveryCallback(RecoveryCallback, NULL, RECOVERY_MAX_PING_INTERVAL + 1, 0),
           E_INVALIDARG);
    ok_hex(RegisterApplicationRecoveryCallback(RecoveryCallback, (PVOID)0x1234, 0, 0), S_OK);
    ok_hex(GetApplicationRecoveryCallback(GetCurrentProcess(), &Callback, &Parameter, &Ping, &Flags), S_OK);
    ok(Callback == RecoveryCallback, "Wrong callback\n");
    ok(Parameter == (PVOID)0x1234, "Wrong parameter\n");
    ok_long(Ping, RECOVERY_DEFAULT_PING_INTERVAL);
    ok_hex(UnregisterApplicationRecoveryCallback(), S_OK);
    ok_hex(GetApplicationRecoveryCallback(GetCurrentProcess(), &Callback, &Parameter, &Ping, &Flags),
           HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
}

static void test_timezone_for_year(void)
{
    DYNAMIC_TIME_ZONE_INFORMATION Dynamic;
    TIME_ZONE_INFORMATION Current, ForYear;
    SYSTEMTIME Now;

    GetSystemTime(&Now);
    ok(GetTimeZoneInformation(&Current) != TIME_ZONE_ID_INVALID, "GetTimeZoneInformation failed\n");

    /* The current zone, this year: what the system runs with */
    ok(GetTimeZoneInformationForYear(Now.wYear, NULL, &ForYear),
       "GetTimeZoneInformationForYear failed: %lu\n", GetLastError());
    ok_long(ForYear.Bias, Current.Bias);
    ok_long(ForYear.StandardBias, Current.StandardBias);
    ok_long(ForYear.DaylightBias, Current.DaylightBias);
    ok(ForYear.StandardDate.wMonth == Current.StandardDate.wMonth &&
       ForYear.DaylightDate.wMonth == Current.DaylightDate.wMonth, "Transition months differ\n");

    /* A named zone from the database */
    ZeroMemory(&Dynamic, sizeof(Dynamic));
    wcscpy(Dynamic.TimeZoneKeyName, L"W. Europe Standard Time");
    ok(GetTimeZoneInformationForYear(2020, &Dynamic, &ForYear),
       "GetTimeZoneInformationForYear failed: %lu\n", GetLastError());
    ok_long(ForYear.Bias, -60);
    ok_long(ForYear.DaylightBias, -60);
    ok(ForYear.DaylightDate.wMonth == 3 && ForYear.StandardDate.wMonth == 10,
       "Wrong transitions %u/%u\n", ForYear.DaylightDate.wMonth, ForYear.StandardDate.wMonth);

    /* Per-year rules of a zone, clamped to the first and last years */
    {
        static const WCHAR KeyPath[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\ReactOS Test Time";
        struct { LONG Bias, StandardBias, DaylightBias; SYSTEMTIME StandardDate, DaylightDate; } Tzi = { 60, 0, -60 };
        DWORD First = 2020, Last = 2021;
        HKEY Key, DstKey;

        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, KeyPath, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Key, NULL) == ERROR_SUCCESS)
        {
            RegSetValueExW(Key, L"TZI", 0, REG_BINARY, (BYTE *)&Tzi, sizeof(Tzi));
            RegSetValueExW(Key, L"Std", 0, REG_SZ, (BYTE *)L"Test Standard", sizeof(L"Test Standard"));
            RegCreateKeyExW(Key, L"Dynamic DST", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &DstKey, NULL);
            RegSetValueExW(DstKey, L"FirstEntry", 0, REG_DWORD, (BYTE *)&First, sizeof(First));
            RegSetValueExW(DstKey, L"LastEntry", 0, REG_DWORD, (BYTE *)&Last, sizeof(Last));
            Tzi.Bias = 120;
            RegSetValueExW(DstKey, L"2020", 0, REG_BINARY, (BYTE *)&Tzi, sizeof(Tzi));
            Tzi.Bias = 180;
            RegSetValueExW(DstKey, L"2021", 0, REG_BINARY, (BYTE *)&Tzi, sizeof(Tzi));
            RegCloseKey(DstKey);

            ZeroMemory(&Dynamic, sizeof(Dynamic));
            wcscpy(Dynamic.TimeZoneKeyName, L"ReactOS Test Time");
            ok(GetTimeZoneInformationForYear(2020, &Dynamic, &ForYear) && ForYear.Bias == 120,
               "2020: bias %ld\n", ForYear.Bias);
            ok(!wcscmp(ForYear.StandardName, L"Test Standard"), "Name %ls\n", ForYear.StandardName);
            ok(GetTimeZoneInformationForYear(2021, &Dynamic, &ForYear) && ForYear.Bias == 180,
               "2021: bias %ld\n", ForYear.Bias);
            ok(GetTimeZoneInformationForYear(1999, &Dynamic, &ForYear) && ForYear.Bias == 120,
               "1999: bias %ld\n", ForYear.Bias);
            ok(GetTimeZoneInformationForYear(2050, &Dynamic, &ForYear) && ForYear.Bias == 180,
               "2050: bias %ld\n", ForYear.Bias);

            /* Without dynamic daylight time, the zone's own rules */
            Dynamic.DynamicDaylightTimeDisabled = TRUE;
            ok(GetTimeZoneInformationForYear(2020, &Dynamic, &ForYear) && ForYear.Bias == 60,
               "Static: bias %ld\n", ForYear.Bias);

            RegDeleteKeyW(Key, L"Dynamic DST");
            RegCloseKey(Key);
            RegDeleteKeyW(HKEY_LOCAL_MACHINE, KeyPath);
        }
        else
        {
            skip("Cannot create a test time zone\n");
        }
    }

    wcscpy(Dynamic.TimeZoneKeyName, L"No Such Time Zone");
    SetLastError(0xdeadbeef);
    ok(!GetTimeZoneInformationForYear(2020, &Dynamic, &ForYear), "Unknown zone accepted\n");
    ok_long(GetLastError(), ERROR_FILE_NOT_FOUND);
}

#endif /* DLL_EXPORT_VERSION >= 0x600 */

#if (DLL_EXPORT_VERSION >= 0x602)
/* Mitigation policies a process sets on itself: on, never off again */
static void test_mitigation_policies(void)
{
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY Extension = {0};
    PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY Strict = {0};
    ULONGLONG Mask[2];

    ok(GetProcessMitigationPolicy(GetCurrentProcess(), ProcessExtensionPointDisablePolicy, &Extension, sizeof(Extension)),
       "Get failed: %lu\n", GetLastError());
    ok(!Extension.DisableExtensionPoints, "Extension points already disabled\n");

    Extension.DisableExtensionPoints = 1;
    ok(SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &Extension, sizeof(Extension)),
       "Set failed: %lu\n", GetLastError());
    Extension.Flags = 0;
    ok(GetProcessMitigationPolicy(GetCurrentProcess(), ProcessExtensionPointDisablePolicy, &Extension, sizeof(Extension)) &&
       Extension.DisableExtensionPoints, "The policy was not recorded\n");

    Extension.Flags = 0;
    SetLastError(0xdeadbeef);
    ok(!SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &Extension, sizeof(Extension)) &&
       GetLastError() == ERROR_ACCESS_DENIED, "Turning a policy off: %lu\n", GetLastError());

    Strict.RaiseExceptionOnInvalidHandleReference = Strict.HandleExceptionsPermanentlyEnabled = 1;
    ok(SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy, &Strict, sizeof(Strict)),
       "Set failed: %lu\n", GetLastError());

    SetLastError(0xdeadbeef);
    ok(!SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy, &Strict, sizeof(Strict) + 4) &&
       GetLastError() == ERROR_INVALID_PARAMETER, "Bad length: %lu\n", GetLastError());

    /* Recorded, but only DEP is advertised as enforced */
    ok(GetProcessMitigationPolicy(GetCurrentProcess(), ProcessMitigationOptionsMask, Mask, sizeof(Mask[0])),
       "Options mask failed: %lu\n", GetLastError());
}
#endif /* DLL_EXPORT_VERSION >= 0x602 */

START_TEST(restart)
{
#if (DLL_EXPORT_VERSION >= 0x600)
    test_restart();
    test_timezone_for_year();
#else
    skip("Restart, recovery and yearly time zone APIs require NT 6.0 or later\n");
#endif
#if (DLL_EXPORT_VERSION >= 0x602)
    test_mitigation_policies();
#else
    skip("Mitigation policies require NT 6.2 or later\n");
#endif
}
