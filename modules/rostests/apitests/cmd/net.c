/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for net.exe user /add
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <lm.h>
#include <strsafe.h>

#define TEST_PASSWORD L"Rn3t!Pa55w0rd"

/* Run "net.exe <Args>" with its output discarded, return the exit code */
static DWORD
RunNet(PCWSTR Args)
{
    WCHAR CmdLine[MAX_PATH];
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE hNul;
    DWORD Code = 0xDEAD;

    hNul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       &sa, OPEN_EXISTING, 0, NULL);
    ok(hNul != INVALID_HANDLE_VALUE, "Cannot open NUL: %lu\n", GetLastError());

    StringCchPrintfW(CmdLine, ARRAYSIZE(CmdLine), L"net.exe %s", Args);
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = hNul;
    si.hStdError = hNul;

    if (!CreateProcessW(NULL, CmdLine, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
    {
        ok(0, "CreateProcess(%S) failed: %lu\n", CmdLine, GetLastError());
        CloseHandle(hNul);
        return Code;
    }
    ok(WaitForSingleObject(pi.hProcess, 60 * 1000) == WAIT_OBJECT_0, "net %S timed out\n", Args);
    GetExitCodeProcess(pi.hProcess, &Code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(hNul);
    return Code;
}

/* Is the user directly a member of the local group? -1 if it cannot be read */
static INT
IsDirectMember(PCWSTR UserName, PCWSTR GroupName)
{
    PLOCALGROUP_USERS_INFO_0 pInfo = NULL;
    DWORD Read = 0, Total = 0, i;
    NET_API_STATUS Status;
    INT Found = 0;

    Status = NetUserGetLocalGroups(NULL, UserName, 0, 0, (LPBYTE*)&pInfo,
                                   MAX_PREFERRED_LENGTH, &Read, &Total);
    ok(Status == NERR_Success, "NetUserGetLocalGroups(%S) failed: %lu\n", UserName, Status);
    if (Status != NERR_Success)
        return -1;

    for (i = 0; i < Read; i++)
    {
        if (_wcsicmp(pInfo[i].lgrui0_name, GroupName) == 0)
            Found = 1;
    }
    NetApiBufferFree(pInfo);
    return Found;
}

START_TEST(net_user)
{
    static const WCHAR NetUser[] = L"rosnetusr1";
    static const WCHAR ApiUser[] = L"rosnetusr2";
    BYTE SidBuffer[SECURITY_MAX_SID_SIZE];
    WCHAR UsersName[GNLEN + 1], DomainName[DNLEN + 1], Args[MAX_PATH];
    DWORD cbSid = sizeof(SidBuffer), cchName = ARRAYSIZE(UsersName), cchDomain = ARRAYSIZE(DomainName);
    SID_NAME_USE Use;
    USER_INFO_1 ui1;
    NET_API_STATUS Status;
    DWORD Code;

    /* The Users alias name is localized */
    ok(CreateWellKnownSid(WinBuiltinUsersSid, NULL, SidBuffer, &cbSid), "CreateWellKnownSid failed: %lu\n", GetLastError());
    if (!LookupAccountSidW(NULL, SidBuffer, UsersName, &cchName, DomainName, &cchDomain, &Use))
    {
        skip("Cannot look up the Users alias: %lu\n", GetLastError());
        return;
    }

    NetUserDel(NULL, NetUser);
    NetUserDel(NULL, ApiUser);

    /* NetUserAdd alone does not put the account in Users (samcli/samsrv add no alias) */
    ZeroMemory(&ui1, sizeof(ui1));
    ui1.usri1_name = (LPWSTR)ApiUser;
    ui1.usri1_password = (LPWSTR)TEST_PASSWORD;
    ui1.usri1_priv = USER_PRIV_USER;
    ui1.usri1_flags = UF_SCRIPT | UF_NORMAL_ACCOUNT;
    Status = NetUserAdd(NULL, 1, (LPBYTE)&ui1, NULL);
    if (Status == ERROR_ACCESS_DENIED)
    {
        skip("Not an administrator\n");
        return;
    }
    ok(Status == NERR_Success, "NetUserAdd failed: %lu\n", Status);
    if (Status == NERR_Success)
    {
        ok(IsDirectMember(ApiUser, UsersName) == 0, "NetUserAdd put %S in %S\n", ApiUser, UsersName);
        ok(NetUserDel(NULL, ApiUser) == NERR_Success, "NetUserDel(%S) failed\n", ApiUser);
    }

    /* net user /add does: it adds the new account to Users itself */
    StringCchPrintfW(Args, ARRAYSIZE(Args), L"user %s %s /add", NetUser, TEST_PASSWORD);
    Code = RunNet(Args);
    ok(Code == 0, "net user /add exit code %lu\n", Code);
    if (Code != 0)
        return;

    ok(IsDirectMember(NetUser, UsersName) == 1, "net user /add did not put %S in %S\n", NetUser, UsersName);

    StringCchPrintfW(Args, ARRAYSIZE(Args), L"user %s /delete", NetUser);
    Code = RunNet(Args);
    ok(Code == 0, "net user /delete exit code %lu\n", Code);
}
