/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Vista+ token information classes used by sandboxes
 */
#include <apitest.h>

static DWORD GetIntegrity(HANDLE Token)
{
    union { TOKEN_MANDATORY_LABEL Label; BYTE Bytes[64]; } Buffer;
    DWORD Length = 0;

    if (!GetTokenInformation(Token, TokenIntegrityLevel, &Buffer, sizeof(Buffer), &Length))
        return 0xFFFFFFFF;
    ok(Buffer.Label.Label.Attributes == (SE_GROUP_INTEGRITY | SE_GROUP_INTEGRITY_ENABLED),
       "Wrong label attributes 0x%lx\n", Buffer.Label.Label.Attributes);
    ok(*GetSidSubAuthorityCount(Buffer.Label.Label.Sid) == 1, "Label SID is not S-1-16-x\n");
    return *GetSidSubAuthority(Buffer.Label.Label.Sid, 0);
}

static BOOL SetIntegrity(HANDLE Token, DWORD Rid)
{
    SID_IDENTIFIER_AUTHORITY Authority = {SECURITY_MANDATORY_LABEL_AUTHORITY};
    TOKEN_MANDATORY_LABEL Label;
    PSID Sid;
    BOOL Ret;

    if (!AllocateAndInitializeSid(&Authority, 1, Rid, 0, 0, 0, 0, 0, 0, 0, &Sid))
        return FALSE;
    Label.Label.Sid = Sid;
    Label.Label.Attributes = SE_GROUP_INTEGRITY;
    Ret = SetTokenInformation(Token, TokenIntegrityLevel, &Label,
                              sizeof(Label) + GetLengthSid(Sid));
    FreeSid(Sid);
    return Ret;
}

static BOOL HasTcb(HANDLE Token)
{
    PRIVILEGE_SET Privileges;
    BOOL Result = FALSE;

    Privileges.PrivilegeCount = 1;
    Privileges.Control = PRIVILEGE_SET_ALL_NECESSARY;
    Privileges.Privilege[0].Attributes = 0;
    if (!LookupPrivilegeValueW(NULL, L"SeTcbPrivilege", &Privileges.Privilege[0].Luid))
        return FALSE;

    /* PrivilegeCheck wants an impersonation token */
    {
        HANDLE Impersonation;
        if (!DuplicateToken(Token, SecurityIdentification, &Impersonation))
            return FALSE;
        PrivilegeCheck(Impersonation, &Privileges, &Result);
        CloseHandle(Impersonation);
    }

    /* A held but disabled privilege still counts: SeSinglePrivilegeCheck
       looks at enabled ones only, so only an enabled one makes raising work */
    return Result;
}

START_TEST(tokeninfo)
{
    union { TOKEN_GROUPS Groups; TOKEN_APPCONTAINER_INFORMATION AppContainer; BYTE Bytes[256]; } Buffer;
    TOKEN_ELEVATION_TYPE ElevationType;
    TOKEN_MANDATORY_POLICY Policy;
    HANDLE Token, Copy;
    DWORD Length, Value, Integrity;
    BOOL Ret;

    ok(OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &Token), "OpenProcessToken failed\n");

    /* Size queries fail with ERROR_INSUFFICIENT_BUFFER and give the size */
    Length = 0;
    SetLastError(0xdeadbeef);
    Ret = GetTokenInformation(Token, TokenIntegrityLevel, NULL, 0, &Length);
    ok(!Ret && GetLastError() == ERROR_INSUFFICIENT_BUFFER, "Size query: %d, %lu\n", Ret, GetLastError());
    ok(Length == sizeof(TOKEN_MANDATORY_LABEL) + GetSidLengthRequired(1), "Wrong size %lu\n", Length);

    Length = 0;
    SetLastError(0xdeadbeef);
    Ret = GetTokenInformation(Token, TokenIsAppContainer, NULL, 0, &Length);
    ok(!Ret && GetLastError() == ERROR_INSUFFICIENT_BUFFER, "Size query: %d, %lu\n", Ret, GetLastError());
    ok(Length == sizeof(DWORD), "Wrong size %lu\n", Length);

    Integrity = GetIntegrity(Token);
    ok(Integrity == SECURITY_MANDATORY_MEDIUM_RID || Integrity == SECURITY_MANDATORY_HIGH_RID ||
       Integrity == SECURITY_MANDATORY_SYSTEM_RID, "Unexpected integrity 0x%lx\n", Integrity);

    ok(GetTokenInformation(Token, TokenElevationType, &ElevationType, sizeof(ElevationType), &Length),
       "TokenElevationType failed: %lu\n", GetLastError());
    ok(GetTokenInformation(Token, TokenMandatoryPolicy, &Policy, sizeof(Policy), &Length),
       "TokenMandatoryPolicy failed: %lu\n", GetLastError());
    ok(!(Policy.Policy & ~TOKEN_MANDATORY_POLICY_VALID_MASK), "Bad policy 0x%lx\n", Policy.Policy);

    Value = 0xdeadbeef;
    ok(GetTokenInformation(Token, TokenIsAppContainer, &Value, sizeof(Value), &Length) && Value == 0,
       "TokenIsAppContainer: %lu, %lu\n", Value, GetLastError());
    Value = 0xdeadbeef;
    ok(GetTokenInformation(Token, TokenHasRestrictions, &Value, sizeof(Value), &Length) && Value == 0,
       "TokenHasRestrictions: %lu, %lu\n", Value, GetLastError());

    Buffer.AppContainer.TokenAppContainer = (PSID)1;
    ok(GetTokenInformation(Token, TokenAppContainerSid, &Buffer, sizeof(Buffer), &Length) &&
       Buffer.AppContainer.TokenAppContainer == NULL, "TokenAppContainerSid failed: %lu\n", GetLastError());

    Buffer.Groups.GroupCount = 0xdeadbeef;
    ok(GetTokenInformation(Token, TokenCapabilities, &Buffer, sizeof(Buffer), &Length) &&
       Buffer.Groups.GroupCount == 0, "TokenCapabilities failed: %lu\n", GetLastError());

    /* An interactive logon has a logon SID, S-1-5-5-x-y */
    if (GetTokenInformation(Token, TokenLogonSid, &Buffer, sizeof(Buffer), &Length))
    {
        ok(Buffer.Groups.GroupCount == 1, "Wrong logon SID count %lu\n", Buffer.Groups.GroupCount);
        ok((Buffer.Groups.Groups[0].Attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID,
           "Not a logon SID: 0x%lx\n", Buffer.Groups.Groups[0].Attributes);
        ok(*GetSidSubAuthorityCount(Buffer.Groups.Groups[0].Sid) == 3 &&
           *GetSidSubAuthority(Buffer.Groups.Groups[0].Sid, 0) == SECURITY_LOGON_IDS_RID,
           "Logon SID is not S-1-5-5-x-y\n");
    }
    else
    {
        ok(GetLastError() == ERROR_NOT_FOUND, "TokenLogonSid failed: %lu\n", GetLastError());
    }

    /* Lowering the level of a copy is allowed and does not touch the original */
    ok(DuplicateTokenEx(Token, TOKEN_ALL_ACCESS, NULL, SecurityImpersonation, TokenPrimary, &Copy),
       "DuplicateTokenEx failed: %lu\n", GetLastError());
    ok(GetIntegrity(Copy) == Integrity, "Copy lost the integrity level\n");
    ok(SetIntegrity(Copy, SECURITY_MANDATORY_LOW_RID), "Lowering failed: %lu\n", GetLastError());
    ok(GetIntegrity(Copy) == SECURITY_MANDATORY_LOW_RID, "Level was not lowered\n");
    ok(GetIntegrity(Token) == Integrity, "Original token changed\n");

    /* Raising it again takes SeTcbPrivilege */
    if (!HasTcb(Token))
    {
        SetLastError(0xdeadbeef);
        ok(!SetIntegrity(Copy, Integrity) && GetLastError() == ERROR_PRIVILEGE_NOT_HELD,
           "Raising: %lu\n", GetLastError());
    }
    else
    {
        skip("The test runs with SeTcbPrivilege\n");
    }
    CloseHandle(Copy);

    CloseHandle(Token);
}
