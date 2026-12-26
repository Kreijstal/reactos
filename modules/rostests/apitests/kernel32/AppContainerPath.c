/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for GetAppContainerNamedObjectPath
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */
#include "precomp.h"

typedef BOOL (WINAPI *FN_GetAppContainerNamedObjectPath)(HANDLE, PSID, ULONG, LPWSTR, PULONG);

#define PACKAGE_PATH L"AppContainerNamedObjects\\S-1-15-2-1-20-300-4000-50000-600000-4294967295"

START_TEST(AppContainerPath)
{
    FN_GetAppContainerNamedObjectPath pGetAppContainerNamedObjectPath;
    SID_IDENTIFIER_AUTHORITY PackageAuthority = {{0, 0, 0, 0, 0, 15}};
    SID_IDENTIFIER_AUTHORITY NtAuthority = {SECURITY_NT_AUTHORITY};
    PSID Package = NULL, System = NULL;
    WCHAR Path[256];
    HANDLE Token;
    ULONG Length;
    BOOL Ret;

    pGetAppContainerNamedObjectPath = (FN_GetAppContainerNamedObjectPath)
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetAppContainerNamedObjectPath");
    if (!pGetAppContainerNamedObjectPath)
    {
        /* Windows 8 has it */
        ok(GetNTVersion() < _WIN32_WINNT_WIN8, "GetAppContainerNamedObjectPath is missing\n");
        skip("No GetAppContainerNamedObjectPath\n");
        return;
    }

    ok(AllocateAndInitializeSid(&PackageAuthority, 8, 2, 1, 20, 300, 4000, 50000, 600000,
                                4294967295U, &Package), "Error %lu\n", GetLastError());
    ok(AllocateAndInitializeSid(&NtAuthority, 1, SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0, 0, 0, 0,
                                &System), "Error %lu\n", GetLastError());
    if (!Package || !System)
        goto Done;

    /* The path of a package */
    memset(Path, 0x55, sizeof(Path));
    Length = 0;
    Ret = pGetAppContainerNamedObjectPath(NULL, Package, _countof(Path), Path, &Length);
    ok(Ret, "Error %lu\n", GetLastError());
    ok(Length == _countof(PACKAGE_PATH), "Length %lu\n", Length);
    if (Ret)
    {
        Path[_countof(Path) - 1] = UNICODE_NULL;
        ok(!wcscmp(Path, PACKAGE_PATH), "Path %S\n", Path);
        ok(Path[_countof(PACKAGE_PATH)] == 0x5555, "Wrote behind the path\n");
    }

    /* Exactly enough, and one character less */
    Length = 0;
    Ret = pGetAppContainerNamedObjectPath(NULL, Package, _countof(PACKAGE_PATH), Path, &Length);
    ok(Ret, "Error %lu\n", GetLastError());
    ok(Length == _countof(PACKAGE_PATH), "Length %lu\n", Length);

    Length = 0;
    SetLastError(0xdeadbeef);
    Ret = pGetAppContainerNamedObjectPath(NULL, Package, _countof(PACKAGE_PATH) - 1, Path, &Length);
    ok(!Ret, "Succeeded\n");
    ok(GetLastError() == ERROR_INSUFFICIENT_BUFFER, "Error %lu\n", GetLastError());
    ok(Length == _countof(PACKAGE_PATH), "Length %lu\n", Length);

    /* Ask for the length only */
    Length = 0;
    SetLastError(0xdeadbeef);
    Ret = pGetAppContainerNamedObjectPath(NULL, Package, 0, NULL, &Length);
    ok(!Ret, "Succeeded\n");
    ok(GetLastError() == ERROR_INSUFFICIENT_BUFFER, "Error %lu\n", GetLastError());
    ok(Length == _countof(PACKAGE_PATH), "Length %lu\n", Length);

    /* This is not a package */
    Ret = pGetAppContainerNamedObjectPath(NULL, System, _countof(Path), Path, &Length);
    ok(!Ret, "Succeeded: %S\n", Path);
    trace("Other SID: error %lu\n", GetLastError());

    /* And we do not run in a container */
    Ret = pGetAppContainerNamedObjectPath(NULL, NULL, _countof(Path), Path, &Length);
    ok(!Ret, "Succeeded: %S\n", Path);
    trace("Own token: error %lu\n", GetLastError());

    ok(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token), "Error %lu\n", GetLastError());
    Ret = pGetAppContainerNamedObjectPath(Token, NULL, _countof(Path), Path, &Length);
    ok(!Ret, "Succeeded: %S\n", Path);
    trace("Process token: error %lu\n", GetLastError());
    CloseHandle(Token);

Done:
    if (Package) FreeSid(Package);
    if (System) FreeSid(System);
}
