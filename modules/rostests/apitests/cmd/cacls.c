/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test changing permissions with cacls.exe
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#define WIN32_NO_STATUS
#define _INC_WINDOWS
#include <apitest.h>
#include <winbase.h>
#include <winreg.h>
#include <sddl.h>
#include <stdio.h>

#define MASK_READ   (FILE_GENERIC_READ | FILE_EXECUTE)
#define MASK_CHANGE (FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_EXECUTE | DELETE)
#define INHERIT     (CONTAINER_INHERIT_ACE | OBJECT_INHERIT_ACE)

typedef struct
{
    ULONG Sid;
    BYTE Type;
    BYTE Flags;
    DWORD Mask;
} EXPECTED_ACE;

static PSID Sids[2];            /* Everyone, Administrators */
static CHAR Names[2][300];

static BOOL
FindDirectory(CHAR *Directory)
{
    CHAR Root[] = "C:\\";
    DWORD Flags;

    /* The file system must store permissions */
    for (Root[0] = 'C'; Root[0] <= 'Z'; Root[0]++)
    {
        if (GetDriveTypeA(Root) != DRIVE_FIXED ||
            !GetVolumeInformationA(Root, NULL, 0, NULL, NULL, &Flags, NULL, 0) ||
            !(Flags & FILE_PERSISTENT_ACLS))
        {
            continue;
        }
        sprintf(Directory, "%szzcacls", Root);
        if (CreateDirectoryA(Directory, NULL) || GetLastError() == ERROR_ALREADY_EXISTS)
            return TRUE;
    }
    return FALSE;
}

/* Returns the exit code of cacls.exe. Its input answers the question if it is sure. */
static DWORD
RunCacls(const char *Arguments, const char *Answer)
{
    SECURITY_ATTRIBUTES Inherit = { sizeof(Inherit), NULL, TRUE };
    STARTUPINFOA Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Process;
    CHAR Command[1024];
    HANDLE Read, Write, Null;
    DWORD Code = MAXDWORD, Written;
    BOOL Success;

    CreatePipe(&Read, &Write, &Inherit, 0);
    SetHandleInformation(Write, HANDLE_FLAG_INHERIT, 0);
    WriteFile(Write, Answer, (DWORD)strlen(Answer), &Written, NULL);
    CloseHandle(Write);
    Null = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &Inherit, OPEN_EXISTING, 0, NULL);

    Startup.dwFlags = STARTF_USESTDHANDLES;
    Startup.hStdInput = Read;
    Startup.hStdOutput = Startup.hStdError = Null;
    sprintf(Command, "cacls.exe %s", Arguments);
    Success = CreateProcessA(NULL, Command, NULL, NULL, TRUE, 0, NULL, NULL, &Startup, &Process);
    ok(Success, "%s: CreateProcess error %lu\n", Command, GetLastError());
    if (Success)
    {
        if (WaitForSingleObject(Process.hProcess, 20000) != WAIT_OBJECT_0)
        {
            ok(FALSE, "%s: it did not end\n", Command);
            TerminateProcess(Process.hProcess, MAXDWORD);
            WaitForSingleObject(Process.hProcess, 5000);
        }
        GetExitCodeProcess(Process.hProcess, &Code);
        CloseHandle(Process.hThread);
        CloseHandle(Process.hProcess);
    }
    CloseHandle(Read);
    CloseHandle(Null);
    return Code;
}

static void
CheckDacl_(int Line, const char *Path, const EXPECTED_ACE *Expected, ULONG Count)
{
    BYTE Buffer[4096];
    PACCESS_ALLOWED_ACE Ace;
    BOOL Present, Defaulted;
    PACL Dacl = NULL;
    DWORD Size;
    ULONG i;

    if (!GetFileSecurityA(Path, DACL_SECURITY_INFORMATION, Buffer, sizeof(Buffer), &Size) ||
        !GetSecurityDescriptorDacl(Buffer, &Present, &Dacl, &Defaulted) || !Present || !Dacl)
    {
        ok_(__FILE__, Line)(FALSE, "%s: no list, error %lu\n", Path, GetLastError());
        return;
    }
    ok_(__FILE__, Line)(Dacl->AceCount == Count, "%s: %u entries, expected %lu\n", Path, Dacl->AceCount, Count);
    for (i = 0; i < min(Dacl->AceCount, Count); i++)
    {
        GetAce(Dacl, i, (PVOID*)&Ace);
        ok_(__FILE__, Line)(EqualSid((PSID)&Ace->SidStart, Sids[Expected[i].Sid]), "%s: entry %lu is for another user\n", Path, i);
        ok_(__FILE__, Line)(Ace->Header.AceType == Expected[i].Type && Ace->Header.AceFlags == Expected[i].Flags &&
                            Ace->Mask == Expected[i].Mask,
                            "%s: entry %lu is %u, %x, %lx, expected %u, %x, %lx\n", Path, i,
                            Ace->Header.AceType, Ace->Header.AceFlags, Ace->Mask,
                            Expected[i].Type, Expected[i].Flags, Expected[i].Mask);
    }
}
#define CheckDacl(Path, ...) \
    do { static const EXPECTED_ACE e_[] = { __VA_ARGS__ }; CheckDacl_(__LINE__, Path, e_, RTL_NUMBER_OF(e_)); } while (0)

#define ALLOW ACCESS_ALLOWED_ACE_TYPE
#define DENY  ACCESS_DENIED_ACE_TYPE

START_TEST(cacls)
{
    CHAR OldDirectory[MAX_PATH], Directory[MAX_PATH], Name[128], Domain[128], Arguments[1024];
    DWORD NameSize, DomainSize;
    SID_NAME_USE Use;
    HANDLE File;
    ULONG i;

    ConvertStringSidToSidA("S-1-1-0", &Sids[0]);
    ConvertStringSidToSidA("S-1-5-32-544", &Sids[1]);
    for (i = 0; i < RTL_NUMBER_OF(Sids); i++)
    {
        NameSize = sizeof(Name);
        DomainSize = sizeof(Domain);
        if (!LookupAccountSidA(NULL, Sids[i], Name, &NameSize, Domain, &DomainSize, &Use))
        {
            skip("No name of user %lu, error %lu\n", i, GetLastError());
            return;
        }
        sprintf(Names[i], "%s%s%s", Domain, Domain[0] ? "\\" : "", Name);
    }

    if (!FindDirectory(Directory))
    {
        skip("No volume with permissions\n");
        return;
    }
    GetCurrentDirectoryA(sizeof(OldDirectory), OldDirectory);
    ok(SetCurrentDirectoryA(Directory), "SetCurrentDirectory error %lu\n", GetLastError());
    CreateDirectoryA("sub", NULL);
    for (i = 0; i < 2; i++)
    {
        File = CreateFileA(i ? "sub\\a.txt" : "a.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        ok(File != INVALID_HANDLE_VALUE, "CreateFile error %lu\n", GetLastError());
        CloseHandle(File);
    }

    /* A new list */
    sprintf(Arguments, "a.txt /G \"%s:F\"", Names[0]);
    ok_int(RunCacls(Arguments, "Y\r\n"), 0);
    CheckDacl("a.txt", { 0, ALLOW, 0, FILE_ALL_ACCESS });

    /* Not sure */
    sprintf(Arguments, "a.txt /G \"%s:F\"", Names[1]);
    RunCacls(Arguments, "N\r\n");
    CheckDacl("a.txt", { 0, ALLOW, 0, FILE_ALL_ACCESS });

    /* Edit it */
    sprintf(Arguments, "a.txt /E /G \"%s:R\"", Names[1]);
    ok_int(RunCacls(Arguments, ""), 0);
    CheckDacl("a.txt", { 0, ALLOW, 0, FILE_ALL_ACCESS }, { 1, ALLOW, 0, MASK_READ });
    sprintf(Arguments, "a.txt /E /P \"%s:F\"", Names[1]);
    ok_int(RunCacls(Arguments, ""), 0);
    CheckDacl("a.txt", { 0, ALLOW, 0, FILE_ALL_ACCESS }, { 1, ALLOW, 0, FILE_ALL_ACCESS });
    sprintf(Arguments, "a.txt /E /P \"%s:C\"", Names[1]);
    ok_int(RunCacls(Arguments, ""), 0);
    CheckDacl("a.txt", { 0, ALLOW, 0, FILE_ALL_ACCESS }, { 1, ALLOW, 0, MASK_CHANGE });
    sprintf(Arguments, "a.txt /E /R \"%s\"", Names[1]);
    ok_int(RunCacls(Arguments, ""), 0);
    CheckDacl("a.txt", { 0, ALLOW, 0, FILE_ALL_ACCESS });
    sprintf(Arguments, "a.txt /E /D \"%s\"", Names[1]);
    ok_int(RunCacls(Arguments, ""), 0);
    CheckDacl("a.txt", { 1, DENY, 0, FILE_ALL_ACCESS }, { 0, ALLOW, 0, FILE_ALL_ACCESS });

    /* Errors change nothing */
    ok(RunCacls("a.txt /E /G nobody_with_this_name:F", "") != 0, "An unknown user is accepted\n");
    sprintf(Arguments, "a.txt /E /G \"%s:X\"", Names[0]);
    ok(RunCacls(Arguments, "") != 0, "Unknown rights are accepted\n");
    ok(RunCacls("no_file.txt", "") != 0, "A file that does not exist is accepted\n");
    CheckDacl("a.txt", { 1, DENY, 0, FILE_ALL_ACCESS }, { 0, ALLOW, 0, FILE_ALL_ACCESS });

    /* Several users */
    sprintf(Arguments, "a.txt /G \"%s:F\" \"%s:R\"", Names[0], Names[1]);
    ok_int(RunCacls(Arguments, "Y\r\n"), 0);
    CheckDacl("a.txt", { 0, ALLOW, 0, FILE_ALL_ACCESS }, { 1, ALLOW, 0, MASK_READ });

    /* A directory, its files are to get the same rights */
    sprintf(Arguments, "sub /G \"%s:F\"", Names[0]);
    ok_int(RunCacls(Arguments, "Y\r\n"), 0);
    CheckDacl("sub", { 0, ALLOW, INHERIT, FILE_ALL_ACCESS });

    /* All files with this name */
    sprintf(Arguments, "a.txt /T /G \"%s:F\"", Names[1]);
    ok_int(RunCacls(Arguments, "Y\r\n"), 0);
    CheckDacl("a.txt", { 1, ALLOW, 0, FILE_ALL_ACCESS });
    CheckDacl("sub\\a.txt", { 1, ALLOW, 0, FILE_ALL_ACCESS });
    CheckDacl("sub", { 0, ALLOW, INHERIT, FILE_ALL_ACCESS });

    ok_int(RunCacls("a.txt", ""), 0);

    DeleteFileA("sub\\a.txt");
    DeleteFileA("a.txt");
    RemoveDirectoryA("sub");
    SetCurrentDirectoryA(OldDirectory);
    ok(RemoveDirectoryA(Directory), "RemoveDirectory error %lu\n", GetLastError());
    LocalFree(Sids[0]);
    LocalFree(Sids[1]);
}
