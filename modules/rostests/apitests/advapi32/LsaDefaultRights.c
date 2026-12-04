/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The default user rights of the built-in administrators
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Windows gives the Administrators alias its privileges in the policy
 * database, so an administrator's logon token has them (all but a few
 * disabled), whether or not the system went through the setup.
 */

#include "precomp.h"
#include <ntsecapi.h>

static
BOOL
HasRight(
    _In_ PLSA_UNICODE_STRING Rights,
    _In_ ULONG Count,
    _In_ PCWSTR Name)
{
    ULONG i;

    for (i = 0; i < Count; i++)
    {
        if (Rights[i].Length == wcslen(Name) * sizeof(WCHAR) &&
            _wcsnicmp(Rights[i].Buffer, Name, wcslen(Name)) == 0)
        {
            return TRUE;
        }
    }
    return FALSE;
}

static
VOID
TestPolicy(VOID)
{
    static const PCWSTR AdminRights[] =
    {
        L"SeShutdownPrivilege",
        L"SeRemoteShutdownPrivilege",
        L"SeBackupPrivilege",
        L"SeRestorePrivilege",
        L"SeDebugPrivilege",
        L"SeTakeOwnershipPrivilege",
        L"SeLoadDriverPrivilege",
        L"SeSystemtimePrivilege",
        L"SeChangeNotifyPrivilege",
        L"SeImpersonatePrivilege",
        L"SeCreateGlobalPrivilege",
        L"SeInteractiveLogonRight",
        L"SeNetworkLogonRight",
    };
    SID_IDENTIFIER_AUTHORITY NtAuthority = {SECURITY_NT_AUTHORITY};
    LSA_OBJECT_ATTRIBUTES ObjectAttributes = { sizeof(ObjectAttributes) };
    LSA_HANDLE PolicyHandle;
    PLSA_UNICODE_STRING Rights;
    ULONG Count, i;
    PSID AdminsSid;
    NTSTATUS Status;

    Status = LsaOpenPolicy(NULL, &ObjectAttributes, POLICY_LOOKUP_NAMES, &PolicyHandle);
    ok(Status == STATUS_SUCCESS, "LsaOpenPolicy returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;

    ok(AllocateAndInitializeSid(&NtAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &AdminsSid),
       "AllocateAndInitializeSid failed\n");

    Status = LsaEnumerateAccountRights(PolicyHandle, AdminsSid, &Rights, &Count);
    ok(Status == STATUS_SUCCESS, "LsaEnumerateAccountRights returned 0x%08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        for (i = 0; i < ARRAYSIZE(AdminRights); i++)
            ok(HasRight(Rights, Count, AdminRights[i]), "Administrators lack %S\n", AdminRights[i]);
        LsaFreeMemory(Rights);
    }

    FreeSid(AdminsSid);
    LsaClose(PolicyHandle);
}

static
VOID
TestToken(VOID)
{
    SID_IDENTIFIER_AUTHORITY NtAuthority = {SECURITY_NT_AUTHORITY};
    PTOKEN_PRIVILEGES Privileges;
    HANDLE hToken;
    PSID AdminsSid;
    BOOL IsAdmin = FALSE;
    LUID ShutdownLuid;
    DWORD Size = 0, i;
    BOOL Found = FALSE;

    ok(AllocateAndInitializeSid(&NtAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &AdminsSid),
       "AllocateAndInitializeSid failed\n");
    CheckTokenMembership(NULL, AdminsSid, &IsAdmin);
    FreeSid(AdminsSid);
    if (!IsAdmin)
    {
        skip("Not running as an administrator\n");
        return;
    }

    ok(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken),
       "OpenProcessToken failed with error %lu\n", GetLastError());
    GetTokenInformation(hToken, TokenPrivileges, NULL, 0, &Size);
    Privileges = HeapAlloc(GetProcessHeap(), 0, Size);
    ok(GetTokenInformation(hToken, TokenPrivileges, Privileges, Size, &Size),
       "GetTokenInformation failed with error %lu\n", GetLastError());
    ok(LookupPrivilegeValueW(NULL, L"SeShutdownPrivilege", &ShutdownLuid), "LookupPrivilegeValueW failed\n");

    for (i = 0; i < Privileges->PrivilegeCount; i++)
    {
        if (Privileges->Privileges[i].Luid.LowPart == ShutdownLuid.LowPart &&
            Privileges->Privileges[i].Luid.HighPart == ShutdownLuid.HighPart)
        {
            Found = TRUE;
            /* Present but not enabled by default */
            ok(!(Privileges->Privileges[i].Attributes & SE_PRIVILEGE_ENABLED_BY_DEFAULT),
               "SeShutdownPrivilege attributes 0x%lx\n", Privileges->Privileges[i].Attributes);
        }
    }
    ok(Found, "The administrator's token lacks SeShutdownPrivilege\n");

    HeapFree(GetProcessHeap(), 0, Privileges);
    CloseHandle(hToken);
}

START_TEST(LsaDefaultRights)
{
    TestPolicy();
    TestToken();
}
