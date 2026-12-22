/*
 * PROJECT:     ReactOS system libraries
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Windows answer file (unattend.xml) specialize and oobeSystem passes
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#include <lmcons.h>
#include <lmaccess.h>
#include <lmapibuf.h>
#include <lmerr.h>
#include <sddl.h>
#include <strsafe.h>

#include <unattxml.h>
#include <tzlib.h>

#define NDEBUG
#include <debug.h>

/* Settings of the specialize and oobeSystem passes; valid if AnswerFileUsed */
static UNATTEND_SETUP_SETTINGS XmlSettings;
static BOOL AnswerFileUsed = FALSE;

static VOID
CopyTruncated(
    _Out_writes_z_(cch) PWSTR Buffer,
    _In_ SIZE_T cch,
    _In_opt_ PCWSTR Value)
{
    if (Value)
        StringCchCopyNW(Buffer, cch, Value, cch - 1);
}

/* Convert an NT path of the form \??\X:\... back to a Win32 path */
static PCWSTR
NtPathToWin32(
    _In_ PCWSTR NtPath)
{
    if (wcsncmp(NtPath, L"\\??\\", 4) == 0)
        return NtPath + 4;
    return NULL;
}

/*
 * Windows caches the answer file it uses to %WINDIR%\Panther, where the
 * later configuration passes find it first.
 */
static VOID
CacheAnswerFile(
    _In_ PCWSTR NtPath,
    _In_ PCWSTR CachedNtPath)
{
    WCHAR Directory[MAX_PATH];
    PCWSTR Source = NtPathToWin32(NtPath);
    PCWSTR Destination = NtPathToWin32(CachedNtPath);

    if (_wcsicmp(NtPath, CachedNtPath) == 0)
        return;
    if (!Source || !Destination)
    {
        DPRINT1("Cannot cache answer file '%S'\n", NtPath);
        return;
    }

    GetWindowsDirectoryW(Directory, ARRAYSIZE(Directory));
    StringCchCatW(Directory, ARRAYSIZE(Directory), L"\\Panther");
    CreateDirectoryW(Directory, NULL);
    if (!CopyFileW(Source, Destination, FALSE))
        DPRINT1("Cannot cache answer file '%S' (Error %lu)\n", Source, GetLastError());
}

static BOOL
MergePass(
    _In_ UNATTEND_PASS Pass,
    _In_ PUNATTEND_SEARCH_PATHS Paths,
    _In_opt_ PCWSTR CachedNtPath)
{
    WCHAR AnswerFile[MAX_PATH];
    PCWSTR Architecture = UnattendGetNativeArchitecture();
    PXML_NODE Root;

    if (!UnattendFindAnswerFile(Pass, Architecture, Paths, AnswerFile, ARRAYSIZE(AnswerFile)))
        return FALSE;
    if (!NT_SUCCESS(UnattendLoadAnswerFile(AnswerFile, &Root)))
        return FALSE;

    /* The windowsPE user data provides the default registered owner */
    if (!AnswerFileUsed)
        UnattendMergeSetupSettings(Root, Architecture, UnattendPassWindowsPE, &XmlSettings);
    UnattendMergeSetupSettings(Root, Architecture, Pass, &XmlSettings);
    XmlFreeDocument(Root);

    LogItem(NULL, L"Using answer file");
    LogItem(NULL, AnswerFile);
    if (CachedNtPath)
        CacheAnswerFile(AnswerFile, CachedNtPath);
    AnswerFileUsed = TRUE;
    return TRUE;
}

/**
 * @brief
 * Look for an answer file with specialize or oobeSystem settings and use
 * them for an unattended setup, as Windows Setup does after the windowsPE
 * pass. Called when unattend.inf does not enable an unattended setup.
 **/
VOID
ProcessUnattendXml(
    _Inout_ PSETUPDATA pSetupData)
{
    UNATTEND_SEARCH_PATHS Paths;
    WCHAR WindowsDirectory[MAX_PATH], SystemDrive[8], SourceRoot[8], Cached[MAX_PATH];
    WCHAR Buffer[MAX_PATH];

    /* All the paths of the implicit search are NT paths */
    GetWindowsDirectoryW(Buffer, ARRAYSIZE(Buffer));
    StringCchPrintfW(WindowsDirectory, ARRAYSIZE(WindowsDirectory), L"\\??\\%s", Buffer);
    StringCchPrintfW(SystemDrive, ARRAYSIZE(SystemDrive), L"\\??\\%.2s\\", Buffer);
    StringCchPrintfW(Cached, ARRAYSIZE(Cached), L"%s\\Panther\\unattend.xml", WindowsDirectory);
    Paths.WindowsDirectory = WindowsDirectory;
    Paths.SystemDrive = SystemDrive;
    Paths.SetupSourceRoot = NULL;
    if (pSetupData->SourcePath[0] && pSetupData->SourcePath[1] == L':')
    {
        StringCchPrintfW(SourceRoot, ARRAYSIZE(SourceRoot), L"\\??\\%.2s\\", pSetupData->SourcePath);
        Paths.SetupSourceRoot = SourceRoot;
    }

    RtlZeroMemory(&XmlSettings, sizeof(XmlSettings));
    AnswerFileUsed = FALSE;

    /* Each pass searches for its answer file; they run in this order */
    MergePass(UnattendPassSpecialize, &Paths, Cached);
    MergePass(UnattendPassOobeSystem, &Paths, Cached);
    if (!AnswerFileUsed)
        return;

    pSetupData->UnattendSetup = TRUE;

    CopyTruncated(pSetupData->OwnerName, ARRAYSIZE(pSetupData->OwnerName),
                  XmlSettings.RegisteredOwner);
    CopyTruncated(pSetupData->OwnerOrganization, ARRAYSIZE(pSetupData->OwnerOrganization),
                  XmlSettings.RegisteredOrganization);

    /* Without a computer name, or with "*", Setup generates a random one */
    if (XmlSettings.ComputerName && *XmlSettings.ComputerName)
        CopyTruncated(pSetupData->ComputerName, ARRAYSIZE(pSetupData->ComputerName),
                      XmlSettings.ComputerName);
    else
        StringCchCopyW(pSetupData->ComputerName, ARRAYSIZE(pSetupData->ComputerName), L"*");

    CopyTruncated(pSetupData->AdminPassword, ARRAYSIZE(pSetupData->AdminPassword),
                  XmlSettings.AdministratorPassword);

    if (XmlSettings.TimeZone)
    {
        ULONG Index;
        BOOLEAN DstOff;

        if (NT_SUCCESS(UnattendTimeZoneNameToIndex(XmlSettings.TimeZone, &Index, &DstOff)))
        {
            pSetupData->TimeZoneIndex = Index;
            if (DstOff)
                pSetupData->DisableAutoDaylightTimeSet = TRUE;
        }
        else
        {
            DPRINT1("Unknown time zone '%S', ignored\n", XmlSettings.TimeZone);
        }
    }
    if (XmlSettings.DisableAutoDaylightTimeSetSpecified)
        pSetupData->DisableAutoDaylightTimeSet = XmlSettings.DisableAutoDaylightTimeSet;

    if (XmlSettings.ColorDepth || XmlSettings.HorizontalResolution ||
        XmlSettings.VerticalResolution || XmlSettings.RefreshRate)
    {
        ApplyUnattendDisplaySettings(XmlSettings.ColorDepth,
                                     XmlSettings.HorizontalResolution,
                                     XmlSettings.VerticalResolution,
                                     XmlSettings.RefreshRate);
    }
}

static VOID
RunCommands(
    _In_ PUNATTEND_COMMAND Commands,
    _In_ ULONG Count)
{
    WCHAR CommandLine[MAX_PATH * 4];
    ULONG i;
    HRESULT hr;

    for (i = 0; i < Count; i++)
    {
        if (!ExpandEnvironmentStringsW(Commands[i].CommandLine, CommandLine, ARRAYSIZE(CommandLine)))
            continue;
        LogItem(L"RunSynchronous", CommandLine);
        hr = RunCommandAndWait(CommandLine);
        if (FAILED(hr))
            DPRINT1("Command '%S' failed (0x%08lx)\n", CommandLine, hr);
    }
}

/* Name of a well-known local group, which is localized */
static BOOL
GetWellKnownGroupName(
    _In_ PCWSTR StringSid,
    _Out_writes_z_(cchName) PWSTR Name,
    _In_ DWORD cchName)
{
    WCHAR Domain[DNLEN + 1];
    DWORD cchDomain = ARRAYSIZE(Domain);
    SID_NAME_USE Use;
    PSID Sid;
    BOOL Success;

    if (!ConvertStringSidToSidW(StringSid, &Sid))
        return FALSE;
    Success = LookupAccountSidW(NULL, Sid, Name, &cchName, Domain, &cchDomain, &Use);
    LocalFree(Sid);
    return Success;
}

static VOID
AddToLocalGroup(
    _In_ PCWSTR UserName,
    _In_ PCWSTR GroupName)
{
    LOCALGROUP_MEMBERS_INFO_3 Member;
    NET_API_STATUS Status;

    Member.lgrmi3_domainandname = (PWSTR)UserName;
    Status = NetLocalGroupAddMembers(NULL, GroupName, 3, (LPBYTE)&Member, 1);
    if (Status != NERR_Success && Status != ERROR_MEMBER_IN_ALIAS)
        DPRINT1("Cannot add '%S' to group '%S' (%lu)\n", UserName, GroupName, Status);
}

static VOID
CreateLocalAccount(
    _In_ PUNATTEND_ACCOUNT Account)
{
    USER_INFO_1 UserInfo = { 0 };
    NET_API_STATUS Status;
    WCHAR Group[GNLEN + 1];
    PCWSTR p;

    UserInfo.usri1_name = Account->Name;
    UserInfo.usri1_password = Account->Password ? Account->Password : L"";
    UserInfo.usri1_priv = USER_PRIV_USER;
    UserInfo.usri1_comment = Account->Description;
    UserInfo.usri1_flags = UF_SCRIPT | UF_NORMAL_ACCOUNT | UF_DONT_EXPIRE_PASSWD;

    Status = NetUserAdd(NULL, 1, (LPBYTE)&UserInfo, NULL);
    if (Status == NERR_UserExists)
    {
        USER_INFO_1003 PasswordInfo;

        PasswordInfo.usri1003_password = UserInfo.usri1_password;
        Status = NetUserSetInfo(NULL, Account->Name, 1003, (LPBYTE)&PasswordInfo, NULL);
    }
    if (Status != NERR_Success)
    {
        DPRINT1("Cannot create account '%S' (%lu)\n", Account->Name, Status);
        return;
    }
    LogItem(L"LocalAccount", Account->Name);

    if (Account->DisplayName && *Account->DisplayName)
    {
        USER_INFO_1011 FullName;

        FullName.usri1011_full_name = Account->DisplayName;
        NetUserSetInfo(NULL, Account->Name, 1011, (LPBYTE)&FullName, NULL);
    }

    /* Without a group, the account is a standard user */
    if (!Account->Group || !*Account->Group)
    {
        if (GetWellKnownGroupName(L"S-1-5-32-545", Group, ARRAYSIZE(Group)))
            AddToLocalGroup(Account->Name, Group);
        return;
    }

    /* Group is a semicolon-separated list of local groups */
    for (p = Account->Group; *p;)
    {
        PCWSTR End = wcschr(p, L';');
        SIZE_T Length = End ? (SIZE_T)(End - p) : wcslen(p);

        if (Length && Length < ARRAYSIZE(Group))
        {
            RtlCopyMemory(Group, p, Length * sizeof(WCHAR));
            Group[Length] = UNICODE_NULL;
            AddToLocalGroup(Account->Name, Group);
        }
        p += Length;
        if (*p == L';')
            p++;
    }
}

static VOID
SetWinlogonString(
    _In_ HKEY hKey,
    _In_ PCWSTR Name,
    _In_ PCWSTR Value)
{
    RegSetValueExW(hKey, Name, 0, REG_SZ, (const BYTE*)Value,
                   (DWORD)(wcslen(Value) + 1) * sizeof(WCHAR));
}

/* The new computer name takes effect at the next boot: read the pending one */
static BOOL
GetPendingComputerName(
    _Out_writes_(*pcchName) PWSTR Name,
    _Inout_ PDWORD pcchName)
{
    DWORD cbName = *pcchName * sizeof(WCHAR);

    if (RegGetValueW(HKEY_LOCAL_MACHINE,
                     L"SYSTEM\\CurrentControlSet\\Control\\ComputerName\\ComputerName",
                     L"ComputerName", RRF_RT_REG_SZ, NULL, Name, &cbName) == ERROR_SUCCESS)
    {
        return TRUE;
    }
    return GetComputerNameW(Name, pcchName);
}

static VOID
ApplyAutoLogon(VOID)
{
    WCHAR ComputerName[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD cchComputerName = ARRAYSIZE(ComputerName);
    HKEY hKey;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon",
                      0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
    {
        return;
    }

    SetWinlogonString(hKey, L"AutoAdminLogon", XmlSettings.AutoLogonEnabled ? L"1" : L"0");
    if (XmlSettings.AutoLogonEnabled)
    {
        if (XmlSettings.AutoLogonUsername)
            SetWinlogonString(hKey, L"DefaultUserName", XmlSettings.AutoLogonUsername);

        /* Local accounts log on to the computer itself */
        if (XmlSettings.AutoLogonDomain && *XmlSettings.AutoLogonDomain)
            SetWinlogonString(hKey, L"DefaultDomainName", XmlSettings.AutoLogonDomain);
        else if (GetPendingComputerName(ComputerName, &cchComputerName))
            SetWinlogonString(hKey, L"DefaultDomainName", ComputerName);

        SetWinlogonString(hKey, L"DefaultPassword",
                          XmlSettings.AutoLogonPassword ? XmlSettings.AutoLogonPassword : L"");

        if (XmlSettings.LogonCountSpecified)
        {
            DWORD Count = XmlSettings.LogonCount;
            RegSetValueExW(hKey, L"AutoLogonCount", 0, REG_DWORD, (const BYTE*)&Count, sizeof(Count));
        }
    }
    else
    {
        RegDeleteValueW(hKey, L"DefaultPassword");
    }

    RegCloseKey(hKey);
}

/*
 * FirstLogonCommands run in their order, each one waiting for the previous
 * one, when a user logs on for the first time and before the desktop shows.
 * The machine RunOnceEx key does exactly that: its sections and entries
 * run synchronously, sorted by name, then they are deleted.
 */
static VOID
RegisterFirstLogonCommands(VOID)
{
    WCHAR Name[16];
    HKEY hKey;
    ULONG i;

    if (XmlSettings.FirstLogonCommandCount == 0)
        return;

    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE,
                        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnceEx\\FirstLogonCommands",
                        0, NULL, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE,
                        NULL, &hKey, NULL) != ERROR_SUCCESS)
    {
        DPRINT1("Cannot create the RunOnceEx section\n");
        return;
    }

    for (i = 0; i < XmlSettings.FirstLogonCommandCount; i++)
    {
        PCWSTR CommandLine = XmlSettings.FirstLogonCommands[i].CommandLine;

        /* The commands are already sorted; the names keep that order */
        StringCchPrintfW(Name, ARRAYSIZE(Name), L"%03lu", i + 1);
        RegSetValueExW(hKey, Name, 0, REG_SZ, (const BYTE*)CommandLine,
                       (DWORD)(wcslen(CommandLine) + 1) * sizeof(WCHAR));
    }

    RegCloseKey(hKey);
}

/**
 * @brief
 * Apply the answer file settings that take effect at the end of setup:
 * the specialize RunSynchronous commands, then the oobeSystem local
 * accounts, auto-logon and first logon commands.
 **/
VOID
FinishUnattendXml(VOID)
{
    ULONG i;

    if (!AnswerFileUsed)
        return;

    RunCommands(XmlSettings.RunSynchronous, XmlSettings.RunSynchronousCount);

    for (i = 0; i < XmlSettings.AccountCount; i++)
        CreateLocalAccount(&XmlSettings.Accounts[i]);

    if (XmlSettings.AutoLogonSpecified)
        ApplyAutoLogon();

    RegisterFirstLogonCommands();

    UnattendFreeSetupSettings(&XmlSettings);
    AnswerFileUsed = FALSE;
}

/*
 * LiveCD
 *
 * The LiveCD boots straight to a desktop: there is no setup that would run
 * the specialize and oobeSystem passes. It honours an answer file found on
 * the boot media (or on any other medium of the implicit search) for the
 * settings that make sense on a live system, and applies them right away,
 * since the live system never reboots into them.
 */

/* The computer name takes effect at the next boot; the live system has none */
static VOID
LiveApplyComputerName(
    _In_ PCWSTR ComputerName)
{
    WCHAR Name[MAX_COMPUTERNAME_LENGTH + 1];
    HKEY hKey;

    /* "*" asks for a random name: the LiveCD keeps its own */
    if (!*ComputerName || wcscmp(ComputerName, L"*") == 0)
        return;

    CopyTruncated(Name, ARRAYSIZE(Name), ComputerName);
    if (!WriteComputerSettings(Name, NULL))
    {
        DPRINT1("Cannot set the computer name '%S' (Error %lu)\n", Name, GetLastError());
        return;
    }

    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE,
                        L"SYSTEM\\CurrentControlSet\\Control\\ComputerName\\ActiveComputerName",
                        0, NULL, REG_OPTION_VOLATILE, KEY_SET_VALUE,
                        NULL, &hKey, NULL) == ERROR_SUCCESS)
    {
        RegSetValueExW(hKey, L"ComputerName", 0, REG_SZ, (const BYTE*)Name,
                       (DWORD)(wcslen(Name) + 1) * sizeof(WCHAR));
        RegCloseKey(hKey);
    }
    LogItem(L"ComputerName", Name);
}

static VOID
LiveApplyTimeZone(
    _In_ PCWSTR TimeZone)
{
    TIME_ZONE_INFORMATION TimeZoneInformation;
    REG_TZI_FORMAT Tzi;
    WCHAR KeyName[MAX_PATH], StandardName[32], DaylightName[32];
    ULONG Index, cbStandardName = sizeof(StandardName), cbDaylightName = sizeof(DaylightName);
    PWSTR Suffix;
    BOOLEAN DstOff;
    BOOL Ok;
    LONG Error;
    HKEY hKey;

    /* This also validates the name, which is a registry key name */
    if (!NT_SUCCESS(UnattendTimeZoneNameToIndex(TimeZone, &Index, &DstOff)))
    {
        DPRINT1("Unknown time zone '%S', ignored\n", TimeZone);
        return;
    }

    StringCchPrintfW(KeyName, ARRAYSIZE(KeyName),
                     L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\%s", TimeZone);
    if (DstOff)
    {
        Suffix = KeyName + wcslen(KeyName) - (ARRAYSIZE(L"_dstoff") - 1);
        *Suffix = UNICODE_NULL;
    }

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, KeyName, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return;
    StandardName[0] = DaylightName[0] = UNICODE_NULL;
    Error = QueryTimeZoneData(hKey, NULL, &Tzi, NULL, NULL,
                              StandardName, &cbStandardName,
                              DaylightName, &cbDaylightName);
    RegCloseKey(hKey);
    if (Error != ERROR_SUCCESS)
        return;

    ZeroMemory(&TimeZoneInformation, sizeof(TimeZoneInformation));
    StringCchCopyW(TimeZoneInformation.StandardName, ARRAYSIZE(TimeZoneInformation.StandardName), StandardName);
    StringCchCopyW(TimeZoneInformation.DaylightName, ARRAYSIZE(TimeZoneInformation.DaylightName), DaylightName);
    TimeZoneInformation.Bias = Tzi.Bias;
    TimeZoneInformation.StandardBias = Tzi.StandardBias;
    TimeZoneInformation.DaylightBias = Tzi.DaylightBias;
    TimeZoneInformation.StandardDate = Tzi.StandardDate;
    TimeZoneInformation.DaylightDate = Tzi.DaylightDate;

    if (!pSetupEnablePrivilege(SE_TIME_ZONE_NAME, TRUE))
        DPRINT1("pSetupEnablePrivilege(SE_TIME_ZONE_NAME) failed (Error %lu)\n", GetLastError());
    Ok = SetTimeZoneInformation(&TimeZoneInformation);
    if (!Ok)
        DPRINT1("Cannot set the time zone '%S' (Error %lu)\n", TimeZone, GetLastError());
    pSetupEnablePrivilege(SE_TIME_ZONE_NAME, FALSE);
    if (!Ok)
        return;
    SetAutoDaylight(!DstOff &&
                    !(XmlSettings.DisableAutoDaylightTimeSetSpecified &&
                      XmlSettings.DisableAutoDaylightTimeSet));
    LogItem(L"TimeZone", TimeZone);
}

static VOID
LiveApplyRegisteredOwner(VOID)
{
    HKEY hKey;

    if (!XmlSettings.RegisteredOwner && !XmlSettings.RegisteredOrganization)
        return;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                      0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
    {
        return;
    }
    if (XmlSettings.RegisteredOwner)
        SetWinlogonString(hKey, L"RegisteredOwner", XmlSettings.RegisteredOwner);
    if (XmlSettings.RegisteredOrganization)
        SetWinlogonString(hKey, L"RegisteredOrganization", XmlSettings.RegisteredOrganization);
    RegCloseKey(hKey);
}

/*
 * LogonCommands run asynchronously when a user logs on for the first time.
 * Every LiveCD boot is the first logon of a new system, which is what the
 * machine Run key gives: explorer starts its entries without waiting, after
 * the RunOnceEx ones (the FirstLogonCommands).
 */
static VOID
LiveRegisterLogonCommands(VOID)
{
    WCHAR Name[32];
    HKEY hKey;
    ULONG i;

    if (XmlSettings.LogonCommandCount == 0)
        return;

    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE,
                        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run",
                        0, NULL, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE,
                        NULL, &hKey, NULL) != ERROR_SUCCESS)
    {
        DPRINT1("Cannot open the Run key\n");
        return;
    }

    for (i = 0; i < XmlSettings.LogonCommandCount; i++)
    {
        PCWSTR CommandLine = XmlSettings.LogonCommands[i].CommandLine;

        StringCchPrintfW(Name, ARRAYSIZE(Name), L"LogonCommands%03lu", i + 1);
        RegSetValueExW(hKey, Name, 0, REG_SZ, (const BYTE*)CommandLine,
                       (DWORD)(wcslen(CommandLine) + 1) * sizeof(WCHAR));
    }

    RegCloseKey(hKey);
}

/**
 * @brief
 * Apply the specialize and oobeSystem settings of an answer file to the
 * running LiveCD, before its shell starts: computer name, time zone,
 * registered owner, display, RunSynchronous commands, local accounts,
 * FirstLogonCommands and LogonCommands. Without an answer file, nothing
 * changes.
 *
 * AutoLogon and the administrator password do not apply: the LiveCD shell
 * runs as LocalSystem without a logon.
 **/
VOID
ProcessLiveCDUnattendXml(VOID)
{
    UNATTEND_SEARCH_PATHS Paths;
    WCHAR WindowsDirectory[MAX_PATH], SystemDrive[8];
    WCHAR Buffer[MAX_PATH];
    ULONG i;

    /* The LiveCD runs from its boot medium, which is also the setup source */
    GetWindowsDirectoryW(Buffer, ARRAYSIZE(Buffer));
    StringCchPrintfW(WindowsDirectory, ARRAYSIZE(WindowsDirectory), L"\\??\\%s", Buffer);
    StringCchPrintfW(SystemDrive, ARRAYSIZE(SystemDrive), L"\\??\\%.2s\\", Buffer);
    Paths.WindowsDirectory = WindowsDirectory;
    Paths.SystemDrive = SystemDrive;
    Paths.SetupSourceRoot = SystemDrive;

    RtlZeroMemory(&XmlSettings, sizeof(XmlSettings));
    AnswerFileUsed = FALSE;

    /* The boot medium is read-only: there is no Panther cache to write */
    MergePass(UnattendPassSpecialize, &Paths, NULL);
    MergePass(UnattendPassOobeSystem, &Paths, NULL);
    if (!AnswerFileUsed)
        return;

    /* specialize */
    if (XmlSettings.ComputerName)
        LiveApplyComputerName(XmlSettings.ComputerName);
    if (XmlSettings.TimeZone)
        LiveApplyTimeZone(XmlSettings.TimeZone);
    LiveApplyRegisteredOwner();
    if (XmlSettings.ColorDepth || XmlSettings.HorizontalResolution ||
        XmlSettings.VerticalResolution || XmlSettings.RefreshRate)
    {
        ApplyUnattendDisplaySettings(XmlSettings.ColorDepth,
                                     XmlSettings.HorizontalResolution,
                                     XmlSettings.VerticalResolution,
                                     XmlSettings.RefreshRate);
    }
    RunCommands(XmlSettings.RunSynchronous, XmlSettings.RunSynchronousCount);

    /* oobeSystem */
    for (i = 0; i < XmlSettings.AccountCount; i++)
        CreateLocalAccount(&XmlSettings.Accounts[i]);
    if (XmlSettings.AutoLogonSpecified || XmlSettings.AdministratorPassword)
        DPRINT1("AutoLogon and AdministratorPassword do not apply to the LiveCD\n");

    RegisterFirstLogonCommands();
    LiveRegisterLogonCommands();

    UnattendFreeSetupSettings(&XmlSettings);
    AnswerFileUsed = FALSE;
}

/* EOF */
