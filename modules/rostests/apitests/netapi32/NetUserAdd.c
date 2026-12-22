/*
 * PROJECT:     ReactOS netapi32.dll API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for NetUserAdd
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <lmaccess.h>
#include <lmapibuf.h>
#include <lmerr.h>

static void
CheckUser(PWSTR Name)
{
    PUSER_INFO_1 Info = NULL;
    NET_API_STATUS Status;

    Status = NetUserGetInfo(NULL, Name, 1, (LPBYTE *)&Info);
    ok(Status == NERR_Success, "NetUserGetInfo(%ls) returned %lu\n", Name, Status);
    if (Status != NERR_Success)
        return;
    ok(_wcsicmp(Info->usri1_name, Name) == 0, "Name is %ls\n", Info->usri1_name);
    NetApiBufferFree(Info);
}

START_TEST(NetUserAdd)
{
    WCHAR szName1[] = L"rostest_netuseradd1";
    WCHAR szName4[] = L"rostest_netuseradd4";
    WCHAR szPassword[] = L"Ros!Test#4712";
    USER_INFO_1 UserInfo1;
    USER_INFO_4 UserInfo4;
    DWORD ParmErr;
    LPBYTE pBuffer = NULL;
    NET_API_STATUS Status;

    /* Leftovers of an interrupted run */
    NetUserDel(NULL, szName1);
    NetUserDel(NULL, szName4);

    ZeroMemory(&UserInfo1, sizeof(UserInfo1));
    UserInfo1.usri1_name = szName1;
    UserInfo1.usri1_password = szPassword;
    UserInfo1.usri1_priv = USER_PRIV_USER;
    UserInfo1.usri1_flags = UF_SCRIPT | UF_DONT_EXPIRE_PASSWD;

    Status = NetUserAdd(NULL, 5, (LPBYTE)&UserInfo1, NULL);
    ok(Status == ERROR_INVALID_LEVEL, "NetUserAdd(level 5) returned %lu\n", Status);

    Status = NetUserAdd(NULL, 1, (LPBYTE)&UserInfo1, &ParmErr);
    if (Status == ERROR_ACCESS_DENIED)
    {
        skip("Adding a user needs administrator rights\n");
        return;
    }
    ok(Status == NERR_Success, "NetUserAdd(level 1) returned %lu\n", Status);
    CheckUser(szName1);

    /* Adding it again fails */
    Status = NetUserAdd(NULL, 1, (LPBYTE)&UserInfo1, &ParmErr);
    ok(Status == NERR_UserExists, "NetUserAdd(existing user) returned %lu\n", Status);

    /* What "net user <name> /add" does: level 4, no password */
    ZeroMemory(&UserInfo4, sizeof(UserInfo4));
    UserInfo4.usri4_name = szName4;
    UserInfo4.usri4_password = NULL;
    UserInfo4.usri4_flags = UF_SCRIPT | UF_NORMAL_ACCOUNT;
    UserInfo4.usri4_acct_expires = TIMEQ_FOREVER;
    UserInfo4.usri4_primary_group_id = DOMAIN_GROUP_RID_USERS;
    Status = NetUserAdd(NULL, 4, (LPBYTE)&UserInfo4, &ParmErr);
    ok(Status == NERR_Success, "NetUserAdd(level 4) returned %lu (parm %lu)\n", Status, ParmErr);
    CheckUser(szName4);

    /* And "net user <name> <password> /add" */
    Status = NetUserDel(NULL, szName4);
    ok(Status == NERR_Success, "NetUserDel(%ls) returned %lu\n", szName4, Status);
    UserInfo4.usri4_password = szPassword;
    Status = NetUserAdd(NULL, 4, (LPBYTE)&UserInfo4, &ParmErr);
    ok(Status == NERR_Success, "NetUserAdd(level 4, password) returned %lu (parm %lu)\n", Status, ParmErr);
    CheckUser(szName4);

    Status = NetUserDel(NULL, szName4);
    ok(Status == NERR_Success, "NetUserDel(%ls) returned %lu\n", szName4, Status);
    Status = NetUserDel(NULL, szName1);
    ok(Status == NERR_Success, "NetUserDel(%ls) returned %lu\n", szName1, Status);

    /* Both are gone */
    Status = NetUserDel(NULL, szName1);
    ok(Status == NERR_UserNotFound, "NetUserDel(deleted user) returned %lu\n", Status);
    Status = NetUserGetInfo(NULL, szName4, 0, &pBuffer);
    ok(Status == NERR_UserNotFound, "NetUserGetInfo(deleted user) returned %lu\n", Status);
    if (Status == NERR_Success)
        NetApiBufferFree(pBuffer);
}
