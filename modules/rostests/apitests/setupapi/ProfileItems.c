/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests for the ProfileItems INF directive
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#define COBJMACROS
#include <apitest.h>
#include <windows.h>
#include <stdio.h>
#include <setupapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <strsafe.h>

static WCHAR TestDir[MAX_PATH];
static WCHAR InfPath[MAX_PATH];
static WCHAR Desktop[MAX_PATH];

static BOOL
WriteInf(PCSTR Text)
{
    HANDLE hFile;
    DWORD Written;
    BOOL Ret;

    hFile = CreateFileW(InfPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return FALSE;
    Ret = WriteFile(hFile, Text, (DWORD)strlen(Text), &Written, NULL);
    CloseHandle(hFile);
    return Ret;
}

static BOOL
InstallSection(PCSTR Text, PCWSTR Section)
{
    HINF hInf;
    BOOL Ret;

    if (!WriteInf(Text))
        return FALSE;
    hInf = SetupOpenInfFileW(InfPath, NULL, INF_STYLE_WIN4, NULL);
    if (hInf == INVALID_HANDLE_VALUE)
        return FALSE;
    Ret = SetupInstallFromInfSectionW(NULL, hInf, Section, SPINST_PROFILEITEMS,
                                      NULL, NULL, 0, NULL, NULL, NULL, NULL);
    SetupCloseInfFile(hInf);
    return Ret;
}

static BOOL
ReadLink(PCWSTR LinkPath, PWSTR Target, PWSTR WorkDir, PWSTR Args, WORD *HotKey)
{
    IShellLinkW *psl;
    IPersistFile *ppf;
    HRESULT hr;

    hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IShellLinkW, (PVOID*)&psl);
    if (FAILED(hr))
        return FALSE;
    hr = IShellLinkW_QueryInterface(psl, &IID_IPersistFile, (PVOID*)&ppf);
    if (SUCCEEDED(hr))
    {
        hr = IPersistFile_Load(ppf, LinkPath, STGM_READ);
        IPersistFile_Release(ppf);
    }
    if (SUCCEEDED(hr))
        hr = IShellLinkW_GetPath(psl, Target, MAX_PATH, NULL, SLGP_RAWPATH);
    if (SUCCEEDED(hr))
        hr = IShellLinkW_GetWorkingDirectory(psl, WorkDir, MAX_PATH);
    if (SUCCEEDED(hr))
        hr = IShellLinkW_GetArguments(psl, Args, MAX_PATH);
    if (SUCCEEDED(hr))
        hr = IShellLinkW_GetHotkey(psl, HotKey);
    IShellLinkW_Release(psl);
    return SUCCEEDED(hr);
}

/* CmdLine, WorkingDir and IconPath take a DIRID; DIRID 01 is the directory
 * the INF was opened from, so an INF can point a shortcut at a program that
 * sits next to it (an application that runs in place from its medium). */
static void
Test_SourceDirAndHotKey(void)
{
    WCHAR LinkPath[MAX_PATH], Target[MAX_PATH], WorkDir[MAX_PATH], Args[MAX_PATH];
    WCHAR Expected[MAX_PATH];
    WORD HotKey = 0;
    BOOL Ret;

    static const char Inf[] =
        "[Version]\n"
        "Signature=\"$Windows NT$\"\n"
        "[DefaultInstall]\n"
        "ProfileItems=Item\n"
        "[Item]\n"
        "Name=ProfItemTest,0x8,0x10\n"
        "CmdLine=1,bin,app.exe\n"
        "WorkingDir=1,bin\n"
        "HotKey=0x0641\n"
        "InfoTip=\"Profile item test\"\n";

    Ret = InstallSection(Inf, L"DefaultInstall");
    ok(Ret, "SetupInstallFromInfSectionW failed (%lu)\n", GetLastError());

    StringCchPrintfW(LinkPath, _countof(LinkPath), L"%s\\ProfItemTest.lnk", Desktop);
    ok(GetFileAttributesW(LinkPath) != INVALID_FILE_ATTRIBUTES, "link %S not created\n", LinkPath);
    if (!ReadLink(LinkPath, Target, WorkDir, Args, &HotKey))
    {
        skip("Cannot read %S\n", LinkPath);
        DeleteFileW(LinkPath);
        return;
    }

    StringCchPrintfW(Expected, _countof(Expected), L"%s\\bin\\app.exe", TestDir);
    ok(!lstrcmpiW(Target, Expected), "target is %S, expected %S\n", Target, Expected);
    StringCchPrintfW(Expected, _countof(Expected), L"%s\\bin", TestDir);
    PathRemoveBackslashW(WorkDir);
    ok(!lstrcmpiW(WorkDir, Expected), "working dir is %S, expected %S\n", WorkDir, Expected);
    ok(HotKey == 0x0641, "hotkey is 0x%04x\n", HotKey);
    DeleteFileW(LinkPath);
}

/* A SubDir that does not exist yet is created */
static void
Test_SubDir(void)
{
    WCHAR Path[MAX_PATH];
    BOOL Ret;

    static const char Inf[] =
        "[Version]\n"
        "Signature=\"$Windows NT$\"\n"
        "[DefaultInstall]\n"
        "ProfileItems=Item\n"
        "[Item]\n"
        "Name=ProfItemSub,0x8,0x10\n"
        "CmdLine=11,,notepad.exe\n"
        "SubDir=ProfItemDir\n";

    Ret = InstallSection(Inf, L"DefaultInstall");
    ok(Ret, "SetupInstallFromInfSectionW failed (%lu)\n", GetLastError());
    StringCchPrintfW(Path, _countof(Path), L"%s\\ProfItemDir\\ProfItemSub.lnk", Desktop);
    ok(GetFileAttributesW(Path) != INVALID_FILE_ATTRIBUTES, "link %S not created\n", Path);
    DeleteFileW(Path);
    StringCchPrintfW(Path, _countof(Path), L"%s\\ProfItemDir", Desktop);
    RemoveDirectoryW(Path);
}

/* FLG_PROFITEM_DELETE removes the item instead of creating it */
static void
Test_Delete(void)
{
    WCHAR Path[MAX_PATH];
    BOOL Ret;

    static const char Inf[] =
        "[Version]\n"
        "Signature=\"$Windows NT$\"\n"
        "[DefaultInstall]\n"
        "ProfileItems=Item\n"
        "[Remove]\n"
        "ProfileItems=RemoveItem\n"
        "[Item]\n"
        "Name=ProfItemDel,0x8,0x10\n"
        "CmdLine=11,,notepad.exe\n"
        "[RemoveItem]\n"
        "Name=ProfItemDel,0xa,0x10\n";

    StringCchPrintfW(Path, _countof(Path), L"%s\\ProfItemDel.lnk", Desktop);
    Ret = InstallSection(Inf, L"DefaultInstall");
    ok(Ret, "SetupInstallFromInfSectionW failed (%lu)\n", GetLastError());
    ok(GetFileAttributesW(Path) != INVALID_FILE_ATTRIBUTES, "link %S not created\n", Path);

    Ret = InstallSection(Inf, L"Remove");
    ok(Ret, "SetupInstallFromInfSectionW(Remove) failed (%lu)\n", GetLastError());
    ok(GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES, "link %S not deleted\n", Path);
    DeleteFileW(Path);
}

/* FLG_PROFITEM_GROUP makes Name a program group: a folder, no CmdLine */
static void
Test_Group(void)
{
    WCHAR Path[MAX_PATH];
    BOOL Ret;

    static const char Inf[] =
        "[Version]\n"
        "Signature=\"$Windows NT$\"\n"
        "[DefaultInstall]\n"
        "ProfileItems=Group\n"
        "[Remove]\n"
        "ProfileItems=RemoveGroup\n"
        "[Group]\n"
        "Name=ProfItemGroup,0xc,0x10\n"
        "[RemoveGroup]\n"
        "Name=ProfItemGroup,0xe,0x10\n";

    StringCchPrintfW(Path, _countof(Path), L"%s\\ProfItemGroup", Desktop);
    Ret = InstallSection(Inf, L"DefaultInstall");
    ok(Ret, "SetupInstallFromInfSectionW failed (%lu)\n", GetLastError());
    ok(GetFileAttributesW(Path) & FILE_ATTRIBUTE_DIRECTORY &&
       GetFileAttributesW(Path) != INVALID_FILE_ATTRIBUTES, "group %S not created\n", Path);

    Ret = InstallSection(Inf, L"Remove");
    ok(Ret, "SetupInstallFromInfSectionW(Remove) failed (%lu)\n", GetLastError());
    ok(GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES, "group %S not deleted\n", Path);
    RemoveDirectoryW(Path);
}

START_TEST(ProfileItems)
{
    WCHAR Temp[MAX_PATH], Probe[MAX_PATH];
    HANDLE hFile;

    CoInitialize(NULL);

    GetTempPathW(_countof(Temp), Temp);
    StringCchPrintfW(TestDir, _countof(TestDir), L"%sprofitems", Temp);
    CreateDirectoryW(TestDir, NULL);
    StringCchPrintfW(InfPath, _countof(InfPath), L"%s\\test.inf", TestDir);

    if (!SHGetSpecialFolderPathW(NULL, Desktop, CSIDL_DESKTOPDIRECTORY, TRUE))
    {
        skip("No desktop directory\n");
        goto cleanup;
    }
    StringCchPrintfW(Probe, _countof(Probe), L"%s\\profitems.tmp", Desktop);
    hFile = CreateFileW(Probe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                        FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
    {
        skip("The desktop %S is not writable\n", Desktop);
        goto cleanup;
    }
    CloseHandle(hFile);

    Test_SourceDirAndHotKey();
    Test_SubDir();
    Test_Delete();
    Test_Group();

cleanup:
    DeleteFileW(InfPath);
    RemoveDirectoryW(TestDir);
    CoUninitialize();
}
