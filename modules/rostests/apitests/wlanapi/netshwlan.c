/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the "netsh wlan" context (wlancfg.dll)
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * WinPE and unattended setups bring up Wi-Fi with
 *     netsh wlan add profile filename=<xml>
 * and let auto-configuration connect.  Without a wireless interface the
 * commands have to say so; with one, a profile added from a file has to
 * show up in the profile list, its key never printed, and go again with
 * "delete profile".
 */

#include <apitest.h>
#include <wlanapi.h>
#include <stdio.h>

#define PROFILE_NAME "rostest-netsh"
#define PROFILE_KEY  "rostest-netsh-passphrase"

static const char ProfileXml[] =
    "<?xml version=\"1.0\"?>\r\n"
    "<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">\r\n"
    "<name>" PROFILE_NAME "</name>\r\n"
    "<SSIDConfig><SSID><name>rostest-netsh-ssid</name></SSID></SSIDConfig>\r\n"
    "<connectionType>ESS</connectionType>\r\n"
    "<connectionMode>manual</connectionMode>\r\n"
    "<MSM><security>\r\n"
    "<authEncryption><authentication>WPA2PSK</authentication>"
    "<encryption>AES</encryption><useOneX>false</useOneX></authEncryption>\r\n"
    "<sharedKey><keyType>passPhrase</keyType><protected>false</protected>"
    "<keyMaterial>" PROFILE_KEY "</keyMaterial></sharedKey>\r\n"
    "</security></MSM>\r\n"
    "</WLANProfile>\r\n";

/* Runs netsh with Args; its output in Output, its exit code returned. */
static DWORD
RunNetsh(PCWSTR Args, char *Output, DWORD Size)
{
    SECURITY_ATTRIBUTES Sa = { sizeof(Sa), NULL, TRUE };
    STARTUPINFOW Si = { sizeof(Si) };
    PROCESS_INFORMATION Pi;
    HANDLE Read, Write;
    WCHAR CmdLine[MAX_PATH * 2];
    DWORD Got, Total = 0, Code = MAXDWORD;

    Output[0] = 0;
    if (!CreatePipe(&Read, &Write, &Sa, 0))
        return MAXDWORD;
    SetHandleInformation(Read, HANDLE_FLAG_INHERIT, 0);

    Si.dwFlags = STARTF_USESTDHANDLES;
    Si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    Si.hStdOutput = Write;
    Si.hStdError = Write;
    _snwprintf(CmdLine, ARRAYSIZE(CmdLine), L"netsh.exe %s", Args);
    CmdLine[ARRAYSIZE(CmdLine) - 1] = UNICODE_NULL;

    if (!CreateProcessW(NULL, CmdLine, NULL, NULL, TRUE, 0, NULL, NULL, &Si, &Pi))
    {
        CloseHandle(Read);
        CloseHandle(Write);
        return MAXDWORD;
    }
    CloseHandle(Write);

    while (Total + 1 < Size &&
           ReadFile(Read, Output + Total, Size - Total - 1, &Got, NULL) && Got != 0)
    {
        Total += Got;
    }
    Output[Total] = 0;
    CloseHandle(Read);

    WaitForSingleObject(Pi.hProcess, 60000);
    GetExitCodeProcess(Pi.hProcess, &Code);
    CloseHandle(Pi.hProcess);
    CloseHandle(Pi.hThread);
    return Code;
}

static DWORD
CountInterfaces(VOID)
{
    PWLAN_INTERFACE_INFO_LIST List = NULL;
    HANDLE Client;
    DWORD Version, Count = 0;

    if (WlanOpenHandle(2, NULL, &Version, &Client) != ERROR_SUCCESS)
        return 0;
    if (WlanEnumInterfaces(Client, NULL, &List) == ERROR_SUCCESS)
    {
        Count = List->dwNumberOfItems;
        WlanFreeMemory(List);
    }
    WlanCloseHandle(Client, NULL);
    return Count;
}

static BOOL
WriteProfileFile(PCWSTR Path)
{
    HANDLE File;
    DWORD Written;
    BOOL Ok;

    File = CreateFileW(Path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (File == INVALID_HANDLE_VALUE)
        return FALSE;
    Ok = WriteFile(File, ProfileXml, sizeof(ProfileXml) - 1, &Written, NULL) &&
         Written == sizeof(ProfileXml) - 1;
    CloseHandle(File);
    return Ok;
}

START_TEST(netshwlan)
{
    static char Out[16384];
    WCHAR TempDir[MAX_PATH], Path[MAX_PATH], Args[MAX_PATH * 2];
    DWORD Code, Interfaces;

    /* The context is there. */
    Code = RunNetsh(L"wlan show interfaces", Out, sizeof(Out));
    ok(Code != MAXDWORD, "netsh did not run\n");
    ok(strstr(Out, "was not found") == NULL, "no wlan context: %s\n", Out);

    Interfaces = CountInterfaces();
    trace("%lu wireless interface(s)\n", Interfaces);

    if (Interfaces == 0)
    {
        ok(strstr(Out, "There is no wireless interface on the system.") != NULL,
           "show interfaces: %s\n", Out);
        ok(Code != 0, "show interfaces returned %lu\n", Code);
    }
    else
    {
        ok(Code == 0, "show interfaces returned %lu: %s\n", Code, Out);
        ok(strstr(Out, Interfaces == 1 ? "There is 1 interface on the system:" :
                                         "interfaces on the system:") != NULL,
           "show interfaces: %s\n", Out);
        ok(strstr(Out, "    State                  : ") != NULL,
           "show interfaces: %s\n", Out);
    }

    /* A file that is not there. */
    GetTempPathW(ARRAYSIZE(TempDir), TempDir);
    _snwprintf(Path, ARRAYSIZE(Path), L"%snetshwlan-missing.xml", TempDir);
    DeleteFileW(Path);
    _snwprintf(Args, ARRAYSIZE(Args), L"wlan add profile filename=\"%s\"", Path);
    Code = RunNetsh(Args, Out, sizeof(Out));
    ok(Code != 0 && Code != MAXDWORD, "add profile of a missing file returned %lu\n", Code);
    ok(strstr(Out, "could not be read") != NULL, "add profile, missing file: %s\n", Out);

    /* A profile from a file. */
    _snwprintf(Path, ARRAYSIZE(Path), L"%snetshwlan profile.xml", TempDir);
    if (!WriteProfileFile(Path))
    {
        skip("Cannot write %ls\n", Path);
        return;
    }
    _snwprintf(Args, ARRAYSIZE(Args), L"wlan add profile filename=\"%s\" user=all", Path);
    Code = RunNetsh(Args, Out, sizeof(Out));
    ok(strstr(Out, PROFILE_KEY) == NULL, "add profile printed the key\n");

    if (Interfaces == 0)
    {
        ok(Code != 0, "add profile returned %lu\n", Code);
        ok(strstr(Out, "There is no wireless interface on the system.") != NULL,
           "add profile: %s\n", Out);
        Code = RunNetsh(L"wlan show profiles", Out, sizeof(Out));
        ok(Code != 0, "show profiles returned %lu\n", Code);
        ok(strstr(Out, "There is no wireless interface on the system.") != NULL,
           "show profiles: %s\n", Out);
        DeleteFileW(Path);
        return;
    }

    ok(Code == 0, "add profile returned %lu: %s\n", Code, Out);
    ok(strstr(Out, "Profile " PROFILE_NAME " is added on interface ") != NULL ||
       strstr(Out, "Profile " PROFILE_NAME " is updated on interface ") != NULL,
       "add profile: %s\n", Out);

    /* Adding it again updates it. */
    Code = RunNetsh(Args, Out, sizeof(Out));
    ok(Code == 0, "add profile again returned %lu: %s\n", Code, Out);
    ok(strstr(Out, "Profile " PROFILE_NAME " is updated on interface ") != NULL,
       "add profile again: %s\n", Out);
    DeleteFileW(Path);

    Code = RunNetsh(L"wlan show profiles", Out, sizeof(Out));
    ok(Code == 0, "show profiles returned %lu\n", Code);
    ok(strstr(Out, "All User Profile     : " PROFILE_NAME) != NULL,
       "show profiles: %s\n", Out);

    Code = RunNetsh(L"wlan show profiles name=" PROFILE_NAME, Out, sizeof(Out));
    ok(Code == 0, "show profiles name= returned %lu\n", Code);
    ok(strstr(Out, "\"rostest-netsh-ssid\"") != NULL, "show profile: %s\n", Out);
    ok(strstr(Out, "Connect manually") != NULL, "show profile: %s\n", Out);
    ok(strstr(Out, "Security key           : Present") != NULL, "show profile: %s\n", Out);
    ok(strstr(Out, PROFILE_KEY) == NULL, "show profile printed the key\n");

    Code = RunNetsh(L"wlan delete profile name=" PROFILE_NAME, Out, sizeof(Out));
    ok(Code == 0, "delete profile returned %lu: %s\n", Code, Out);
    ok(strstr(Out, "Profile \"" PROFILE_NAME "\" is deleted from interface ") != NULL,
       "delete profile: %s\n", Out);

    Code = RunNetsh(L"wlan delete profile name=" PROFILE_NAME, Out, sizeof(Out));
    ok(Code != 0, "deleting it again returned %lu\n", Code);
    ok(strstr(Out, "Profile \"" PROFILE_NAME "\" is not found on any interface.") != NULL,
       "delete profile again: %s\n", Out);
}
