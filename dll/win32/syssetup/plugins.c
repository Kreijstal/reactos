/*
 * PROJECT:     ReactOS system libraries
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     LiveCD plugins: setupapi INF folders installed at startup
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * A plugin is a folder \Plugins\<name>\ holding one or more INF files and
 * the files they install, see dll/win32/syssetup/plugins.md. Plugins are
 * taken from the boot medium (staged there at build time) and from the root
 * of every other CD-ROM or removable medium, and installed like the shell
 * "Install" verb does: the DefaultInstall section through setupapi, or
 * through advpack for an Advanced INF.
 */

#include "precomp.h"

#include <wincon.h>
#include <shellapi.h>
#include <shlobj.h>
#include <strsafe.h>
#include <advpub.h>

#define NDEBUG
#include <debug.h>

/* Plugins see the writable LiveCD RAM disk root under this DIRID */
#define DIRID_LIVE_RAMDISK  DIRID_USER

#define MAX_LIVE_PLUGINS    256

#ifndef ALINF_QUIET
#define ALINF_QUIET         0x00000004
#endif

typedef struct _LIVE_PLUGIN
{
    WCHAR Name[MAX_PATH];
    WCHAR Folder[MAX_PATH];
} LIVE_PLUGIN, *PLIVE_PLUGIN;

static BOOL LiveRamDiskPresent = FALSE;

typedef HRESULT (WINAPI *PFN_LAUNCHINFSECTIONEXW)(HWND, HINSTANCE, LPWSTR, INT);

static const WCHAR UserShellFolders[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders";

/* Moves a shell folder of the read-only boot medium, with what it holds,
 * to the RAM disk, so that the ProfileItems of a plugin can add to it. */
static VOID
MoveShellFolderToRamDisk(
    IN HKEY hRootKey,
    IN PCWSTR ValueName,
    IN INT Csidl,
    IN PCWSTR RamDiskPath)
{
    WCHAR Source[MAX_PATH + 3], Target[MAX_PATH + 1];
    SHFILEOPSTRUCTW FileOp;
    HKEY hKey;
    DWORD Size;

    if (!SHGetSpecialFolderPathW(NULL, Source, Csidl, FALSE) ||
        !_wcsnicmp(Source, L"R:\\", 3))
    {
        return;
    }
    if (SHCreateDirectoryExW(NULL, RamDiskPath, NULL) != ERROR_SUCCESS)
    {
        DPRINT1("Cannot create %S (Error %lu)\n", RamDiskPath, GetLastError());
        return;
    }

    /* Double-NUL terminated lists */
    ZeroMemory(Target, sizeof(Target));
    StringCchCopyW(Target, MAX_PATH, RamDiskPath);
    Size = (DWORD)wcslen(Source);
    if (Size + 3 > MAX_PATH)
        return;
    Source[Size] = L'\\';
    Source[Size + 1] = L'*';
    Source[Size + 2] = UNICODE_NULL;
    Source[Size + 3] = UNICODE_NULL;
    ZeroMemory(&FileOp, sizeof(FileOp));
    FileOp.wFunc = FO_COPY;
    FileOp.pFrom = Source;
    FileOp.pTo = Target;
    FileOp.fFlags = FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOCONFIRMMKDIR | FOF_NOERRORUI;
    SHFileOperationW(&FileOp);

    if (RegOpenKeyExW(hRootKey, UserShellFolders, 0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS)
    {
        RegSetValueExW(hKey, ValueName, 0, REG_EXPAND_SZ, (const BYTE*)RamDiskPath,
                       ((DWORD)wcslen(RamDiskPath) + 1) * sizeof(WCHAR));
        RegCloseKey(hKey);
    }
}

/* The Start menu and the desktops a plugin puts its shortcuts in */
static VOID
PrepareShellFolders(VOID)
{
    MoveShellFolderToRamDisk(HKEY_LOCAL_MACHINE, L"Common Programs", CSIDL_COMMON_PROGRAMS,
                             L"R:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs");
    MoveShellFolderToRamDisk(HKEY_LOCAL_MACHINE, L"Common Desktop", CSIDL_COMMON_DESKTOPDIRECTORY,
                             L"R:\\Users\\Public\\Desktop");
    MoveShellFolderToRamDisk(HKEY_CURRENT_USER, L"Programs", CSIDL_PROGRAMS,
                             L"R:\\Users\\Default\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs");
}

static BOOL
IsAdvancedInf(
    IN HINF hInf)
{
    INFCONTEXT Context;

    return SetupFindFirstLineW(hInf, L"Version", L"AdvancedINF", &Context);
}

static BOOL
InstallAdvancedInf(
    IN PCWSTR InfPath,
    IN PCWSTR Section)
{
    PFN_LAUNCHINFSECTIONEXW pLaunchINFSectionExW;
    WCHAR CommandLine[2 * MAX_PATH];
    HMODULE hAdvpack;
    HRESULT hr = E_FAIL;

    if (FAILED(StringCchPrintfW(CommandLine, ARRAYSIZE(CommandLine),
                                L"\"%s\",%s,,%u", InfPath, Section, ALINF_QUIET)))
    {
        return FALSE;
    }

    hAdvpack = LoadLibraryW(L"advpack.dll");
    if (!hAdvpack)
        return FALSE;
    pLaunchINFSectionExW = (PFN_LAUNCHINFSECTIONEXW)GetProcAddress(hAdvpack, "LaunchINFSectionExW");
    if (pLaunchINFSectionExW)
        hr = pLaunchINFSectionExW(NULL, NULL, CommandLine, SW_HIDE);
    FreeLibrary(hAdvpack);
    return hr == S_OK;
}

static BOOL
InstallPluginInf(
    IN PCWSTR InfPath,
    IN PCWSTR Folder)
{
    WCHAR Section[MAX_PATH], ServicesSection[MAX_PATH];
    INFCONTEXT Context;
    HINF hInf;
    PVOID QueueContext;
    UINT ErrorLine;
    BOOL Ret;

    hInf = SetupOpenInfFileW(InfPath, NULL, INF_STYLE_WIN4, &ErrorLine);
    if (hInf == INVALID_HANDLE_VALUE)
    {
        DPRINT1("Plugin INF %S cannot be opened (line %u, Error %lu)\n",
                InfPath, ErrorLine, GetLastError());
        return FALSE;
    }

    /* DefaultInstall[.NT[amd64]], as the shell "Install" verb runs it */
    if (!SetupDiGetActualSectionToInstallW(hInf, L"DefaultInstall", Section,
                                           ARRAYSIZE(Section), NULL, NULL) ||
        !SetupFindFirstLineW(hInf, Section, NULL, &Context))
    {
        DPRINT1("Plugin INF %S has no DefaultInstall section\n", InfPath);
        SetupCloseInfFile(hInf);
        return FALSE;
    }

    if (IsAdvancedInf(hInf))
    {
        SetupCloseInfFile(hInf);
        return InstallAdvancedInf(InfPath, Section);
    }

    if (LiveRamDiskPresent)
        SetupSetDirectoryIdW(hInf, DIRID_LIVE_RAMDISK, L"R:\\");

    /* No user interface: nobody is logged on to answer it yet */
    QueueContext = SetupInitDefaultQueueCallbackEx(NULL, INVALID_HANDLE_VALUE, 0, 0, NULL);
    if (!QueueContext)
    {
        SetupCloseInfFile(hInf);
        return FALSE;
    }
    Ret = SetupInstallFromInfSectionW(NULL, hInf, Section, SPINST_ALL, NULL,
                                      Folder, SP_COPY_NEWER,
                                      SetupDefaultQueueCallbackW, QueueContext,
                                      NULL, NULL);
    SetupTermDefaultQueueCallback(QueueContext);
    if (!Ret)
        DPRINT1("Plugin INF %S failed to install (Error %lu)\n", InfPath, GetLastError());

    if (Ret &&
        SUCCEEDED(StringCchPrintfW(ServicesSection, ARRAYSIZE(ServicesSection),
                                   L"%s.Services", Section)) &&
        SetupFindFirstLineW(hInf, ServicesSection, NULL, &Context) &&
        !SetupInstallServicesFromInfSectionW(hInf, ServicesSection, 0))
    {
        DPRINT1("Plugin INF %S failed to install its services (Error %lu)\n",
                InfPath, GetLastError());
        Ret = FALSE;
    }

    SetupCloseInfFile(hInf);
    return Ret;
}

static VOID
InstallPlugin(
    IN PLIVE_PLUGIN Plugin)
{
    WIN32_FIND_DATAW FindData;
    WCHAR Pattern[MAX_PATH], InfPath[MAX_PATH];
    HANDLE hFind;
    ULONG Count = 0, Failed = 0;

    if (FAILED(StringCchPrintfW(Pattern, ARRAYSIZE(Pattern), L"%s\\*.inf", Plugin->Folder)))
        return;
    hFind = FindFirstFileW(Pattern, &FindData);
    if (hFind == INVALID_HANDLE_VALUE)
    {
        DPRINT1("Plugin %S has no INF file\n", Plugin->Folder);
        return;
    }
    do
    {
        if (FindData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        if (FAILED(StringCchPrintfW(InfPath, ARRAYSIZE(InfPath), L"%s\\%s",
                                    Plugin->Folder, FindData.cFileName)))
        {
            continue;
        }
        Count++;
        if (!InstallPluginInf(InfPath, Plugin->Folder))
            Failed++;
    } while (FindNextFileW(hFind, &FindData));
    FindClose(hFind);

    DPRINT1("LiveCD plugin %S: %lu INF(s) installed, %lu failed\n",
            Plugin->Folder, Count - Failed, Failed);
}

/* Adds the plugins of <Root>Plugins\ to the list. A plugin of the same name
 * found on a later medium replaces the earlier one, so that a plugin on a
 * second medium updates the one built into the image. */
static VOID
CollectPlugins(
    IN PCWSTR Root,
    IN OUT PLIVE_PLUGIN Plugins,
    IN OUT PULONG Count)
{
    WIN32_FIND_DATAW FindData;
    WCHAR Pattern[MAX_PATH];
    HANDLE hFind;
    ULONG i;

    if (FAILED(StringCchPrintfW(Pattern, ARRAYSIZE(Pattern), L"%sPlugins\\*", Root)))
        return;
    hFind = FindFirstFileW(Pattern, &FindData);
    if (hFind == INVALID_HANDLE_VALUE)
        return;
    do
    {
        if (!(FindData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            !wcscmp(FindData.cFileName, L".") || !wcscmp(FindData.cFileName, L".."))
        {
            continue;
        }

        for (i = 0; i < *Count; i++)
        {
            if (!_wcsicmp(Plugins[i].Name, FindData.cFileName))
                break;
        }
        if (i == *Count)
        {
            if (*Count == MAX_LIVE_PLUGINS)
            {
                DPRINT1("Too many LiveCD plugins, %S%S is ignored\n", Root, FindData.cFileName);
                continue;
            }
            ++*Count;
        }
        StringCchCopyW(Plugins[i].Name, ARRAYSIZE(Plugins[i].Name), FindData.cFileName);
        StringCchPrintfW(Plugins[i].Folder, ARRAYSIZE(Plugins[i].Folder),
                         L"%sPlugins\\%s", Root, FindData.cFileName);
    } while (FindNextFileW(hFind, &FindData));
    FindClose(hFind);
}

/**
 * Installs the LiveCD plugins: from \Plugins of the boot medium first, then
 * from \Plugins of every other CD-ROM and removable medium. Without any
 * Plugins folder, nothing changes.
 **/
VOID
InstallLiveCDPlugins(VOID)
{
    PLIVE_PLUGIN Plugins;
    WCHAR SystemRoot[MAX_PATH], Root[] = L"A:\\";
    ULONG Count = 0, i;
    UINT DriveType, OldErrorMode;

    Plugins = HeapAlloc(GetProcessHeap(), 0, MAX_LIVE_PLUGINS * sizeof(*Plugins));
    if (!Plugins)
        return;

    /* Do not ask for a disk in an empty drive */
    OldErrorMode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);

    /* The plugins built into the image are on the boot medium */
    GetWindowsDirectoryW(SystemRoot, ARRAYSIZE(SystemRoot));
    SystemRoot[3] = UNICODE_NULL;
    CollectPlugins(SystemRoot, Plugins, &Count);

    for (Root[0] = L'A'; Root[0] <= L'Z'; Root[0]++)
    {
        if (!_wcsicmp(Root, SystemRoot))
            continue;
        DriveType = GetDriveTypeW(Root);
        if (DriveType == DRIVE_CDROM || DriveType == DRIVE_REMOVABLE)
            CollectPlugins(Root, Plugins, &Count);
    }

    if (Count)
    {
        /* Writable space for what a plugin installs, see CreateLiveTempRamDisk */
        DriveType = GetDriveTypeW(L"R:\\");
        if (DriveType != DRIVE_UNKNOWN && DriveType != DRIVE_NO_ROOT_DIR)
        {
            LiveRamDiskPresent = TRUE;
            PrepareShellFolders();
        }

        for (i = 0; i < Count; i++)
            InstallPlugin(&Plugins[i]);
    }

    SetErrorMode(OldErrorMode);
    HeapFree(GetProcessHeap(), 0, Plugins);
}

/* EOF */
