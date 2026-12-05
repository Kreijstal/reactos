/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests the password check of LogonUserW
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * UF_PASSWD_NOTREQD lets an account have a blank password; it does not
 * make a wrong password good.  An account without a password takes only the
 * blank one (and Windows takes even that only at the console, as
 * LimitBlankPasswordUse says).  Needs an administrator to create the test accounts; skipped
 * otherwise.
 */

#include "precomp.h"
#include <lm.h>

#define TEST_USER L"rostest_logon"

static BOOL
TryLogon(PCWSTR Password)
{
    HANDLE Token;

    if (!LogonUserW(TEST_USER, L".", (LPWSTR)Password, LOGON32_LOGON_INTERACTIVE,
                    LOGON32_PROVIDER_DEFAULT, &Token))
    {
        return FALSE;
    }
    CloseHandle(Token);
    return TRUE;
}

static BOOL
AddUser(PWSTR Password, DWORD Flags)
{
    USER_INFO_1 Info = { TEST_USER, Password, 0, USER_PRIV_USER, NULL, NULL, UF_SCRIPT | Flags, NULL };
    NET_API_STATUS Status;

    NetUserDel(NULL, TEST_USER);
    Status = NetUserAdd(NULL, 1, (LPBYTE)&Info, NULL);
    if (Status != NERR_Success)
        skip("NetUserAdd failed (%lu); not an administrator?\n", Status);
    return Status == NERR_Success;
}

START_TEST(LogonUser)
{
    /* An account with a password */
    if (!AddUser(L"R1ght!Pass", 0))
        return;
    ok(TryLogon(L"R1ght!Pass"), "The right password failed (%lu)\n", GetLastError());
    ok(!TryLogon(L"Wr0ng!Pass"), "A wrong password worked\n");
    ok(GetLastError() == ERROR_LOGON_FAILURE, "Error %lu\n", GetLastError());
    ok(!TryLogon(L""), "A blank password worked\n");

    /* The same with UF_PASSWD_NOTREQD: still only the right password */
    if (!AddUser(L"R1ght!Pass", UF_PASSWD_NOTREQD))
        return;
    ok(TryLogon(L"R1ght!Pass"), "The right password failed (%lu)\n", GetLastError());
    ok(!TryLogon(L"Wr0ng!Pass"), "A wrong password worked with UF_PASSWD_NOTREQD\n");
    ok(!TryLogon(L""), "A blank password worked with UF_PASSWD_NOTREQD\n");

    /* An account without a password: only the blank password, and that one
     * only at the console where LimitBlankPasswordUse is on (the default) */
    if (!AddUser(L"", UF_PASSWD_NOTREQD))
        return;
    if (!TryLogon(L""))
    {
        DWORD Error = GetLastError();
        ok(Error == ERROR_ACCOUNT_RESTRICTION, "The blank password failed (%lu)\n", Error);
    }
    ok(!TryLogon(L"Any!Pass1"), "A password worked for an account without one\n");
    ok(GetLastError() == ERROR_LOGON_FAILURE, "Error %lu\n", GetLastError());

    NetUserDel(NULL, TEST_USER);
}
