/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests S4U (Service-for-User) logons through MSV1_0
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * An S4U logon gives a token for an account without its password.  Only a
 * caller with SeTcbPrivilege may act as that user; for others, as on Windows,
 * the token is an identification token: it tells who the user is and what
 * groups they are in, nothing more.  Needs an administrator to create the
 * test account; skipped otherwise.
 */

#define WIN32_NO_STATUS
#include <apitest.h>
#include <ntsecapi.h>
#include <ntstatus.h>
#include <lm.h>

#define TEST_USER L"rostest_s4u"

static BOOL
HasPrivilege(LPCWSTR Name)
{
    HANDLE Token;
    LUID Luid;
    BYTE Buffer[4096];
    PTOKEN_PRIVILEGES Privileges = (PTOKEN_PRIVILEGES)Buffer;
    DWORD Size, i;
    BOOL Found = FALSE;

    if (!LookupPrivilegeValueW(NULL, Name, &Luid) ||
        !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token))
    {
        return FALSE;
    }
    if (GetTokenInformation(Token, TokenPrivileges, Privileges, sizeof(Buffer), &Size))
    {
        for (i = 0; i < Privileges->PrivilegeCount; i++)
        {
            if (Privileges->Privileges[i].Luid.LowPart == Luid.LowPart &&
                Privileges->Privileges[i].Luid.HighPart == Luid.HighPart)
            {
                Found = TRUE;
            }
        }
    }
    CloseHandle(Token);
    return Found;
}

/* An S4U network logon of the test account through Lsa; returns the token */
static NTSTATUS
S4U(HANDLE Lsa, ULONG Package, PHANDLE Token)
{
    PCWSTR User = TEST_USER;
    WCHAR Domain[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD DomainLength = ARRAYSIZE(Domain);
    BYTE Buffer[sizeof(MSV1_0_S4U_LOGON) + 64 * sizeof(WCHAR) + sizeof(Domain)];
    PMSV1_0_S4U_LOGON Logon = (PMSV1_0_S4U_LOGON)Buffer;
    LSA_STRING Origin = { 7, 8, "rostest" };
    TOKEN_SOURCE Source = { "rostest" };
    PVOID Profile = NULL;
    ULONG ProfileLength;
    LUID LogonId;
    QUOTA_LIMITS Quotas;
    NTSTATUS Status, SubStatus;

    *Token = NULL;
    ZeroMemory(Buffer, sizeof(Buffer));
    Logon->MessageType = MsV1_0S4ULogon;
    Logon->UserPrincipalName.Buffer = (PWSTR)(Logon + 1);
    Logon->UserPrincipalName.Length = Logon->UserPrincipalName.MaximumLength =
        (USHORT)(wcslen(User) * sizeof(WCHAR));
    CopyMemory(Logon->UserPrincipalName.Buffer, User, Logon->UserPrincipalName.Length);
    /* A local account: its domain is the computer, as OpenSSH for Windows
     * passes it; Windows does not take an S4U logon without it */
    GetComputerNameW(Domain, &DomainLength);
    Logon->DomainName.Buffer = (PWSTR)((PBYTE)Logon->UserPrincipalName.Buffer + Logon->UserPrincipalName.Length);
    Logon->DomainName.Length = Logon->DomainName.MaximumLength = (USHORT)(DomainLength * sizeof(WCHAR));
    CopyMemory(Logon->DomainName.Buffer, Domain, Logon->DomainName.Length);
    AllocateLocallyUniqueId(&Source.SourceIdentifier);

    Status = LsaLogonUser(Lsa, &Origin, Network, Package, Logon,
                          sizeof(*Logon) + Logon->UserPrincipalName.Length + Logon->DomainName.Length,
                          NULL, &Source,
                          &Profile, &ProfileLength, &LogonId, Token, &Quotas, &SubStatus);
    if (Profile)
        LsaFreeReturnBuffer(Profile);
    return Status;
}

static BYTE UserSid[SECURITY_MAX_SID_SIZE];

static void
CheckToken(HANDLE Token, SECURITY_IMPERSONATION_LEVEL Expected, LPCSTR How)
{
    SECURITY_IMPERSONATION_LEVEL Level = (SECURITY_IMPERSONATION_LEVEL)-1;
    TOKEN_TYPE Type = 0;
    BYTE Buffer[SECURITY_MAX_SID_SIZE + sizeof(TOKEN_USER)];
    DWORD Size;

    ok(GetTokenInformation(Token, TokenType, &Type, sizeof(Type), &Size), "%s: no type\n", How);
    ok(Type == TokenImpersonation, "%s: type %d\n", How, Type);
    ok(GetTokenInformation(Token, TokenImpersonationLevel, &Level, sizeof(Level), &Size),
       "%s: no level\n", How);
    ok(Level == Expected, "%s: level %d, expected %d\n", How, Level, Expected);

    /* It is the token of the test account */
    ok(GetTokenInformation(Token, TokenUser, Buffer, sizeof(Buffer), &Size) &&
       EqualSid(((PTOKEN_USER)Buffer)->User.Sid, (PSID)UserSid),
       "%s: not the token of %ls\n", How, TEST_USER);

    /* An identification token cannot be used to act as the user */
    if (Expected == SecurityIdentification)
    {
        HANDLE Primary = NULL;
        BOOL Ok = DuplicateTokenEx(Token, MAXIMUM_ALLOWED, NULL, SecurityImpersonation,
                                   TokenPrimary, &Primary);
        ok(!Ok, "%s: an identification token became a primary token\n", How);
        if (Primary)
            CloseHandle(Primary);
    }
}

START_TEST(S4ULogon)
{
    LSA_STRING PackageName = { sizeof(MSV1_0_PACKAGE_NAME) - 1, sizeof(MSV1_0_PACKAGE_NAME), MSV1_0_PACKAGE_NAME };
    LSA_STRING Name = { 7, 8, "rostest" };
    LSA_OPERATIONAL_MODE Mode;
    HANDLE Lsa, Token;
    ULONG Package;
    NTSTATUS Status;
    BOOL Tcb = HasPrivilege(L"SeTcbPrivilege");
    USER_INFO_1 Info = { TEST_USER, L"S4u!Test.Pass1", 0, USER_PRIV_USER, NULL, NULL, UF_SCRIPT, NULL };
    WCHAR DomainName[256];
    DWORD SidSize = sizeof(UserSid), DomainSize = ARRAYSIZE(DomainName);
    SID_NAME_USE Use;

    NetUserDel(NULL, TEST_USER);
    if (NetUserAdd(NULL, 1, (LPBYTE)&Info, NULL) != NERR_Success)
    {
        skip("Cannot create %ls; not an administrator?\n", TEST_USER);
        return;
    }
    if (!LookupAccountNameW(NULL, TEST_USER, UserSid, &SidSize, DomainName, &DomainSize, &Use))
    {
        ok(FALSE, "LookupAccountNameW failed (%lu)\n", GetLastError());
        NetUserDel(NULL, TEST_USER);
        return;
    }

    /* An untrusted connection gets an identification token, even for a
     * caller that holds SeTcbPrivilege */
    Status = LsaConnectUntrusted(&Lsa);
    ok(Status == STATUS_SUCCESS, "LsaConnectUntrusted returned 0x%lx\n", Status);
    if (Status != STATUS_SUCCESS)
    {
        NetUserDel(NULL, TEST_USER);
        return;
    }
    Status = LsaLookupAuthenticationPackage(Lsa, &PackageName, &Package);
    ok(Status == STATUS_SUCCESS, "LsaLookupAuthenticationPackage returned 0x%lx\n", Status);
    Status = S4U(Lsa, Package, &Token);
    ok(Status == STATUS_SUCCESS, "S4U logon returned 0x%lx\n", Status);
    if (Status == STATUS_SUCCESS)
    {
        CheckToken(Token, SecurityIdentification, "untrusted");
        CloseHandle(Token);
    }
    LsaDeregisterLogonProcess(Lsa);

    /* A registered logon process is trusted only with SeTcbPrivilege */
    Status = LsaRegisterLogonProcess(&Name, &Lsa, &Mode);
    if (Status != STATUS_SUCCESS)
    {
        ok(!Tcb, "LsaRegisterLogonProcess returned 0x%lx\n", Status);
        NetUserDel(NULL, TEST_USER);
        return;
    }
    Status = LsaLookupAuthenticationPackage(Lsa, &PackageName, &Package);
    ok(Status == STATUS_SUCCESS, "LsaLookupAuthenticationPackage returned 0x%lx\n", Status);
    Status = S4U(Lsa, Package, &Token);
    ok(Status == STATUS_SUCCESS, "S4U logon returned 0x%lx\n", Status);
    if (Status == STATUS_SUCCESS)
    {
        CheckToken(Token, Tcb ? SecurityImpersonation : SecurityIdentification,
                   Tcb ? "registered, with SeTcbPrivilege" : "registered, without SeTcbPrivilege");
        CloseHandle(Token);
    }
    LsaDeregisterLogonProcess(Lsa);
    NetUserDel(NULL, TEST_USER);
}
