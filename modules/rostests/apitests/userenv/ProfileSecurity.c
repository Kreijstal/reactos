/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests the access of a new user profile directory
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * As on Windows, only SYSTEM, the Administrators and the user may change a
 * user's profile directory and what is in it: programs like sshd rely on it
 * (%USERPROFILE%\.ssh\authorized_keys).  Also: CreateEnvironmentBlock works
 * for a user whose profile is not loaded.  Needs an administrator to create
 * the test account; skipped otherwise.
 */

#include <apitest.h>
#include <winreg.h>
#include <lm.h>
#include <aclapi.h>
#include <sddl.h>
#include <userenv.h>
#include <strsafe.h>

#define TEST_USER     L"rostest_prof"
#define TEST_PASSWORD L"Pr0file!Test"

/* Whether a principal other than SYSTEM, the Administrators or User may
 * change what the descriptor protects; whether User has full control */
static void
CheckAccess(PCWSTR What, PSECURITY_DESCRIPTOR Sd, PACL Dacl, PSID User)
{
    const ACCESS_MASK Write = FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE |
                              WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;
    ACL_SIZE_INFORMATION Info;
    BOOL UserFull = FALSE;
    DWORD i;

    ok(Dacl != NULL, "%ls: no DACL\n", What);
    if (!Dacl || !GetAclInformation(Dacl, &Info, sizeof(Info), AclSizeInformation))
        return;
    for (i = 0; i < Info.AceCount; i++)
    {
        PACCESS_ALLOWED_ACE Ace;
        PSID Sid;
        LPWSTR String = NULL;

        if (!GetAce(Dacl, i, (PVOID *)&Ace) || Ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
            (Ace->Header.AceFlags & INHERIT_ONLY_ACE))
        {
            continue;
        }
        Sid = (PSID)&Ace->SidStart;
        if (EqualSid(Sid, User) && (Ace->Mask & FILE_ALL_ACCESS) == FILE_ALL_ACCESS)
            UserFull = TRUE;
        if (!(Ace->Mask & Write) || EqualSid(Sid, User) ||
            IsWellKnownSid(Sid, WinLocalSystemSid) || IsWellKnownSid(Sid, WinBuiltinAdministratorsSid))
        {
            continue;
        }
        ConvertSidToStringSidW(Sid, &String);
        ok(FALSE, "%ls: %ls may change it (mask 0x%lx)\n", What, String, Ace->Mask);
        LocalFree(String);
    }
    ok(UserFull, "%ls: the user has no full control\n", What);
}

START_TEST(ProfileSecurity)
{
    USER_INFO_1 Info = { TEST_USER, TEST_PASSWORD, 0, USER_PRIV_USER, NULL, NULL, UF_SCRIPT, NULL };
    BYTE SidBuffer[SECURITY_MAX_SID_SIZE];
    WCHAR Domain[256], ProfileDir[MAX_PATH], FilePath[MAX_PATH];
    DWORD SidSize = sizeof(SidBuffer), DomainSize = ARRAYSIZE(Domain), Length = ARRAYSIZE(ProfileDir);
    SID_NAME_USE Use;
    PROFILEINFOW Profile = { sizeof(Profile), PI_NOUI, TEST_USER };
    HANDLE Token = NULL, File;
    PSECURITY_DESCRIPTOR Sd = NULL;
    SECURITY_DESCRIPTOR_CONTROL Control = 0;
    DWORD Revision;
    PACL Dacl = NULL;
    NET_API_STATUS Status;
    LPWSTR SidString = NULL;

    Status = NetUserAdd(NULL, 1, (LPBYTE)&Info, NULL);
    if (Status == NERR_UserExists)
    {
        NetUserDel(NULL, TEST_USER);
        Status = NetUserAdd(NULL, 1, (LPBYTE)&Info, NULL);
    }
    if (Status != NERR_Success)
    {
        skip("NetUserAdd failed (%lu); not an administrator?\n", Status);
        return;
    }

    if (!LookupAccountNameW(NULL, TEST_USER, SidBuffer, &SidSize, Domain, &DomainSize, &Use) ||
        !LogonUserW(TEST_USER, L".", TEST_PASSWORD, LOGON32_LOGON_INTERACTIVE,
                    LOGON32_PROVIDER_DEFAULT, &Token))
    {
        ok(FALSE, "Cannot log on %ls (%lu)\n", TEST_USER, GetLastError());
        goto Cleanup;
    }

    /* Before the profile is loaded, the user's hive is not there: the block
     * has everything but the user's own variables, it does not fail */
    {
        PVOID Environment = (PVOID)(ULONG_PTR)1;
        PCWSTR p;
        BOOL Found = FALSE;

        ok(CreateEnvironmentBlock(&Environment, Token, FALSE),
           "CreateEnvironmentBlock failed (%lu)\n", GetLastError());
        ok(Environment != NULL && Environment != (PVOID)(ULONG_PTR)1, "No environment block\n");
        if (Environment && Environment != (PVOID)(ULONG_PTR)1)
        {
            for (p = Environment; *p; p += wcslen(p) + 1)
            {
                if (!_wcsnicmp(p, L"USERNAME=" TEST_USER, 9 + wcslen(TEST_USER)))
                    Found = TRUE;
            }
            ok(Found, "No USERNAME=%ls in the block\n", TEST_USER);
            DestroyEnvironmentBlock(Environment);
        }
    }

    /* Loading the profile of a user that has none creates it; not where
     * the profiles directory cannot be written, like on a LiveCD */
    if (!LoadUserProfileW(Token, &Profile))
    {
        DWORD Error = GetLastError();
        WCHAR Probe[MAX_PATH];
        DWORD Length2 = ARRAYSIZE(Probe);

        if (GetProfilesDirectoryW(Probe, &Length2) &&
            SUCCEEDED(StringCchCatW(Probe, ARRAYSIZE(Probe), L"\\rostest_probe")) &&
            !CreateDirectoryW(Probe, NULL))
        {
            skip("The profiles directory cannot be written (%lu)\n", GetLastError());
            goto Cleanup;
        }
        RemoveDirectoryW(Probe);
        ok(FALSE, "LoadUserProfileW failed (%lu)\n", Error);
    }
    ok(GetUserProfileDirectoryW(Token, ProfileDir, &Length),
       "GetUserProfileDirectoryW failed (%lu)\n", GetLastError());

    ok(GetNamedSecurityInfoW(ProfileDir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                             NULL, NULL, &Dacl, NULL, &Sd) == ERROR_SUCCESS,
       "GetNamedSecurityInfoW(%ls) failed\n", ProfileDir);
    if (Sd)
    {
        GetSecurityDescriptorControl(Sd, &Control, &Revision);
        ok(Control & SE_DACL_PROTECTED, "%ls inherits from the profiles directory\n", ProfileDir);
        CheckAccess(ProfileDir, Sd, Dacl, SidBuffer);
        LocalFree(Sd);
        Sd = NULL;
    }

    /* What is created in it inherits that */
    StringCchPrintfW(FilePath, ARRAYSIZE(FilePath), L"%s\\rostest.txt", ProfileDir);
    File = CreateFileW(FilePath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFileW(%ls) failed (%lu)\n", FilePath, GetLastError());
    if (File != INVALID_HANDLE_VALUE)
    {
        CloseHandle(File);
        Dacl = NULL;
        if (GetNamedSecurityInfoW(FilePath, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                  NULL, NULL, &Dacl, NULL, &Sd) == ERROR_SUCCESS)
        {
            CheckAccess(FilePath, Sd, Dacl, SidBuffer);
            LocalFree(Sd);
        }
        DeleteFileW(FilePath);
    }

    UnloadUserProfile(Token, Profile.hProfile);
    if (ConvertSidToStringSidW(SidBuffer, &SidString))
    {
        DeleteProfileW(SidString, NULL, NULL);
        LocalFree(SidString);
    }

Cleanup:
    if (Token)
        CloseHandle(Token);
    NetUserDel(NULL, TEST_USER);
}
