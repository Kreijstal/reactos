/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests that UnloadUserProfile unloads the hive of the last user
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * When the last LoadUserProfileW of a user is matched by its UnloadUserProfile
 * the user's hive is unloaded from HKEY_USERS, and the next LoadUserProfileW
 * loads it afresh: a volatile key made in the first session is gone.  Needs
 * the rights to add a local user; skipped otherwise.
 */

#include <apitest.h>
#include <winreg.h>
#include <sddl.h>
#include <userenv.h>
#include <lm.h>
#include <strsafe.h>

#undef SE_RESTORE_NAME
#undef SE_BACKUP_NAME
#define SE_RESTORE_NAME     L"SeRestorePrivilege"
#define SE_BACKUP_NAME      L"SeBackupPrivilege"

static WCHAR TestUser[] = L"rostest_unlprof";
static WCHAR TestPassword[] = L"Rt-unl0ad!7w";

static BOOL
EnablePrivilege(LPCWSTR lpszPrivilegeName, BOOL bEnablePrivilege)
{
    BOOL Success;
    HANDLE hToken;
    TOKEN_PRIVILEGES tp;

    Success = OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &hToken);
    if (!Success)
        return Success;

    Success = LookupPrivilegeValueW(NULL, lpszPrivilegeName, &tp.Privileges[0].Luid);
    if (Success)
    {
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Attributes = (bEnablePrivilege ? SE_PRIVILEGE_ENABLED : 0);
        Success = AdjustTokenPrivileges(hToken, FALSE, &tp, 0, NULL, NULL);
    }

    CloseHandle(hToken);
    return Success;
}

/* The string SID of the user of hToken, LocalFree it; NULL on failure. */
static LPWSTR
GetTokenUserSidString(HANDLE hToken)
{
    BYTE Buffer[256];
    PTOKEN_USER User = (PTOKEN_USER)Buffer;
    DWORD Length;
    LPWSTR SidString = NULL;

    if (!GetTokenInformation(hToken, TokenUser, Buffer, sizeof(Buffer), &Length))
        return NULL;
    if (!ConvertSidToStringSidW(User->User.Sid, &SidString))
        return NULL;
    return SidString;
}

static BOOL
HiveLoaded(LPCWSTR SidString)
{
    HKEY hKey;

    if (RegOpenKeyExW(HKEY_USERS, SidString, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return FALSE;
    RegCloseKey(hKey);
    return TRUE;
}

static BOOL
LoadProfile(HANDLE hToken, LPPROFILEINFOW ProfileInfo, int Session)
{
    BOOL Success;

    ZeroMemory(ProfileInfo, sizeof(*ProfileInfo));
    ProfileInfo->dwSize = sizeof(*ProfileInfo);
    ProfileInfo->dwFlags = PI_NOUI;
    ProfileInfo->lpUserName = TestUser;
    Success = LoadUserProfileW(hToken, ProfileInfo);
    ok(Success, "Session %d: LoadUserProfileW failed with error %lu\n", Session, GetLastError());
    ok(!Success || ProfileInfo->hProfile != NULL, "Session %d: no hProfile\n", Session);
    return Success;
}

/* What a logon does with the user's hive: CreateEnvironmentBlock reads
 * its environment, the user's programs make volatile keys */
static VOID
UseProfile(HANDLE hToken, LPPROFILEINFOW ProfileInfo, int Session)
{
    LPVOID Environment = NULL;
    HKEY hKey;
    LONG Error;

    ok(CreateEnvironmentBlock(&Environment, hToken, FALSE),
       "Session %d: CreateEnvironmentBlock failed with error %lu\n", Session, GetLastError());
    if (Environment != NULL)
        DestroyEnvironmentBlock(Environment);

    /* A volatile key lives only as long as the loaded hive */
    Error = RegOpenKeyExW(ProfileInfo->hProfile, L"rostest_volatile", 0, KEY_QUERY_VALUE, &hKey);
    if (Session == 1)
    {
        ok(Error == ERROR_FILE_NOT_FOUND, "Session 1: volatile key already there (%ld)\n", Error);
    }
    else
    {
        ok(Error == ERROR_FILE_NOT_FOUND,
           "Session %d: the volatile key of the previous session is still there (%ld): the hive was not reloaded\n",
           Session, Error);
    }
    if (Error == ERROR_SUCCESS)
        RegCloseKey(hKey);

    Error = RegCreateKeyExW(ProfileInfo->hProfile, L"rostest_volatile", 0, NULL, REG_OPTION_VOLATILE,
                            KEY_WRITE, NULL, &hKey, NULL);
    ok(Error == ERROR_SUCCESS, "Session %d: RegCreateKeyExW returned %ld\n", Session, Error);
    if (Error == ERROR_SUCCESS)
        RegCloseKey(hKey);
}

START_TEST(UnloadUserProfile)
{
    USER_INFO_1 UserInfo;
    NET_API_STATUS Status;
    HANDLE hToken = NULL;
    PROFILEINFOW ProfileInfo[2];
    LPWSTR SidString = NULL;
    BOOL Success;
    int Session;

    ZeroMemory(&UserInfo, sizeof(UserInfo));
    UserInfo.usri1_name = TestUser;
    UserInfo.usri1_password = TestPassword;
    UserInfo.usri1_priv = USER_PRIV_USER;
    UserInfo.usri1_flags = UF_SCRIPT | UF_DONT_EXPIRE_PASSWD;
    Status = NetUserAdd(NULL, 1, (LPBYTE)&UserInfo, NULL);
    if (Status == NERR_UserExists)
    {
        /* Left over by an earlier run: start from scratch. */
        Status = NetUserDel(NULL, TestUser);
        ok(Status == NERR_Success, "NetUserDel(%ls) failed with %lu\n", TestUser, Status);
        Status = NetUserAdd(NULL, 1, (LPBYTE)&UserInfo, NULL);
    }
    if (Status != NERR_Success)
    {
        skip("NetUserAdd failed with %lu\n", Status);
        return;
    }

    Success = LogonUserW(TestUser, L".", TestPassword, LOGON32_LOGON_INTERACTIVE,
                         LOGON32_PROVIDER_DEFAULT, &hToken);
    ok(Success, "LogonUserW failed with error %lu\n", GetLastError());
    if (!Success)
        goto DeleteUser;

    SidString = GetTokenUserSidString(hToken);
    ok(SidString != NULL, "No SID for the token, error %lu\n", GetLastError());
    if (SidString == NULL)
        goto CloseToken;

    EnablePrivilege(SE_RESTORE_NAME, TRUE);
    EnablePrivilege(SE_BACKUP_NAME, TRUE);

    ok(!HiveLoaded(SidString), "The hive of the new user %ls is loaded\n", SidString);

    /* Three logons in a row, each one alone */
    for (Session = 1; Session <= 3; Session++)
    {
        if (!LoadProfile(hToken, &ProfileInfo[0], Session))
            break;
        ok(HiveLoaded(SidString), "Session %d: the hive is not loaded\n", Session);
        UseProfile(hToken, &ProfileInfo[0], Session);

        Success = UnloadUserProfile(hToken, ProfileInfo[0].hProfile);
        ok(Success, "Session %d: UnloadUserProfile failed with error %lu\n", Session, GetLastError());
        ok(!HiveLoaded(SidString), "Session %d: the hive is still loaded after the last UnloadUserProfile\n", Session);
    }

    /* Two overlapping logons: the hive stays until the second one ends */
    if (LoadProfile(hToken, &ProfileInfo[0], 4) && LoadProfile(hToken, &ProfileInfo[1], 5))
    {
        Success = UnloadUserProfile(hToken, ProfileInfo[0].hProfile);
        ok(Success, "UnloadUserProfile(4) failed with error %lu\n", GetLastError());
        ok(HiveLoaded(SidString), "The hive was unloaded while another session uses it\n");
        Success = UnloadUserProfile(hToken, ProfileInfo[1].hProfile);
        ok(Success, "UnloadUserProfile(5) failed with error %lu\n", GetLastError());
        ok(!HiveLoaded(SidString), "The hive is still loaded after both sessions ended\n");
    }

    EnablePrivilege(SE_BACKUP_NAME, FALSE);
    EnablePrivilege(SE_RESTORE_NAME, FALSE);

    Success = DeleteProfileW(SidString, NULL, NULL);
    ok(Success, "DeleteProfileW(%ls) failed with error %lu\n", SidString, GetLastError());
    LocalFree(SidString);

CloseToken:
    CloseHandle(hToken);

DeleteUser:
    Status = NetUserDel(NULL, TestUser);
    ok(Status == NERR_Success, "NetUserDel failed with %lu\n", Status);
}
