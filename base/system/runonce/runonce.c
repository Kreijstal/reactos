/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS runonce.exe
 * FILE:            base/system/runonce/runonce.c
 * PROGRAMMER:      Dmitry Chapyshev (dmitry@reactos.org)
 */

#include "runonce.h"

static
DWORD
WINAPI
StartApplication(LPVOID lpDlg)
{
    HWND hList = GetDlgItem((HWND)lpDlg, IDC_COMP_LIST);
    INT Index, Count = SendMessage(hList, LB_GETCOUNT, 0, 0);
    PROCESS_INFORMATION pi;
    STARTUPINFOW si;
    TCHAR szData[MAX_PATH];

    for (Index = 0; Index < Count; Index++)
    {
        SendMessage(hList, LB_GETTEXT, Index, (LPARAM)szData);

        ZeroMemory(&si, sizeof(si));
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_SHOW;

        if (!CreateProcess(NULL, szData, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
            continue;

        WaitForSingleObjectEx(pi.hProcess, INFINITE, TRUE);

        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }

    RegDeleteKey(HKEY_LOCAL_MACHINE,
                 _T("SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnce\\Setup"));

    PostMessage((HWND)lpDlg, WM_CLOSE, 0, 0);

    return 0;
}

static
VOID
InitDialog(HWND hDlg)
{
    TCHAR szAppPath[MAX_PATH], szData[MAX_PATH];
    DWORD dwIndex, dwSize, dwType, dwData, dwThreadId;
    HKEY hKey;

    if (RegOpenKeyEx(HKEY_LOCAL_MACHINE,
                     _T("SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnce\\Setup"),
                     0,
                     KEY_QUERY_VALUE,
                     &hKey) == ERROR_SUCCESS)
    {
        for (dwIndex = 0; ; dwIndex++)
        {
            dwSize = sizeof(szAppPath);
            dwData = sizeof(szData) / sizeof(TCHAR);

            if (RegEnumValue(hKey,
                             dwIndex,
                             szAppPath,
                             &dwSize,
                             NULL,
                             &dwType,
                             (LPBYTE)szData,
                             &dwData) == ERROR_SUCCESS)
            {
                if (dwType != REG_SZ) continue;

                SendMessage(GetDlgItem(hDlg, IDC_COMP_LIST), LB_ADDSTRING, 0, (LPARAM)szData);
            }
        }

        RegCloseKey(hKey);
    }

    CloseHandle(CreateThread(NULL,
                             0,
                             StartApplication,
                             (LPVOID)hDlg,
                             0,
                             &dwThreadId));
}

static
INT_PTR
CALLBACK
RunOnceDlgProc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    switch (Msg)
    {
        case WM_INITDIALOG:
            InitDialog(hDlg);
            break;

        case WM_CLOSE:
            EndDialog(hDlg, 0);
            break;
    }

    return 0;
}

/*
 * runonce.exe /AlternateShellStartup
 *
 * With Explorer as the shell, Explorer runs the RunOnceEx, RunOnce and Run
 * keys after logon.  A system whose shell is something else (Server Core's
 * command prompt) has its shell start "runonce.exe /AlternateShellStartup"
 * to have them run all the same, in the order Explorer uses:
 *   HKLM\...\RunOnceEx  synchronous, through iernonce.dll
 *   HKLM\...\RunOnce    synchronous, each value deleted before it runs
 *   HKLM\...\Run        asynchronous
 *   HKCU\...\Run        asynchronous
 *   HKCU\...\RunOnce    asynchronous, each value deleted before it runs
 * In Safe Mode only the values whose name starts with '*' run, and
 * RunOnceEx not at all.
 */
static
BOOL
RunCommand(LPTSTR lpCommand, BOOL bWait)
{
    PROCESS_INFORMATION pi;
    STARTUPINFO si;

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);

    if (!CreateProcess(NULL, lpCommand, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        return FALSE;

    if (bWait)
        WaitForSingleObject(pi.hProcess, INFINITE);

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return TRUE;
}

static
VOID
ProcessRunKey(HKEY hRoot, LPCTSTR lpKeyName, BOOL bDelete, BOOL bWait)
{
    TCHAR szKey[MAX_PATH], szName[MAX_PATH], szData[MAX_PATH * 4], szExpanded[MAX_PATH * 4];
    DWORD dwIndex, dwType, cchName, cbData, cValues;
    BOOL bSafeMode = (GetSystemMetrics(SM_CLEANBOOT) != 0);
    HKEY hKey;

    StringCchPrintf(szKey, ARRAYSIZE(szKey),
                    _T("SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\%s"), lpKeyName);
    if (RegOpenKeyEx(hRoot, szKey, 0,
                     bDelete ? (KEY_QUERY_VALUE | KEY_SET_VALUE) : KEY_QUERY_VALUE,
                     &hKey) != ERROR_SUCCESS)
    {
        return;
    }

    if (RegQueryInfoKey(hKey, NULL, NULL, NULL, NULL, NULL, NULL, &cValues,
                        NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
    {
        cValues = 0;
    }

    /* In value order; a deleted value moves the next one down to dwIndex */
    for (dwIndex = 0; cValues > 0; cValues--)
    {
        cchName = ARRAYSIZE(szName);
        cbData = sizeof(szData) - sizeof(TCHAR);
        if (RegEnumValue(hKey, dwIndex, szName, &cchName, NULL, &dwType,
                         (LPBYTE)szData, &cbData) != ERROR_SUCCESS)
        {
            dwIndex++;
            continue;
        }
        szData[cbData / sizeof(TCHAR)] = 0;

        if (bSafeMode && szName[0] != _T('*'))
        {
            dwIndex++;
            continue;
        }

        if (!bDelete || RegDeleteValue(hKey, szName) != ERROR_SUCCESS)
            dwIndex++;

        if (dwType == REG_EXPAND_SZ)
        {
            if (!ExpandEnvironmentStrings(szData, szExpanded, ARRAYSIZE(szExpanded)))
                continue;
            StringCchCopy(szData, ARRAYSIZE(szData), szExpanded);
        }
        else if (dwType != REG_SZ)
        {
            continue;
        }

        RunCommand(szData, bWait);
    }

    RegCloseKey(hKey);
}

static
VOID
ProcessRunOnceEx(VOID)
{
    TCHAR szCommand[] = _T("rundll32.exe iernonce.dll,RunOnceExProcess");
    DWORD cSubKeys = 0;
    HKEY hKey;

    if (GetSystemMetrics(SM_CLEANBOOT) != 0)
        return;

    if (RegOpenKeyEx(HKEY_LOCAL_MACHINE,
                     _T("SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnceEx"),
                     0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
    {
        return;
    }

    if (RegQueryInfoKey(hKey, NULL, NULL, NULL, &cSubKeys, NULL, NULL, NULL,
                        NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
    {
        cSubKeys = 0;
    }
    RegCloseKey(hKey);

    if (cSubKeys != 0)
        RunCommand(szCommand, TRUE);
}

static
VOID
AlternateShellStartup(VOID)
{
    ProcessRunOnceEx();
    ProcessRunKey(HKEY_LOCAL_MACHINE, _T("RunOnce"), TRUE, TRUE);
    ProcessRunKey(HKEY_LOCAL_MACHINE, _T("Run"), FALSE, FALSE);
    ProcessRunKey(HKEY_CURRENT_USER, _T("Run"), FALSE, FALSE);
    ProcessRunKey(HKEY_CURRENT_USER, _T("RunOnce"), TRUE, FALSE);
}

static
BOOL
HasSwitch(LPCTSTR lpCmdLine, LPCTSTR lpSwitch)
{
    SIZE_T cchSwitch = _tcslen(lpSwitch);

    while (*lpCmdLine)
    {
        if ((*lpCmdLine == _T('/') || *lpCmdLine == _T('-')) &&
            _tcsnicmp(lpCmdLine + 1, lpSwitch, cchSwitch) == 0 &&
            (lpCmdLine[cchSwitch + 1] == 0 || _istspace(lpCmdLine[cchSwitch + 1])))
        {
            return TRUE;
        }
        lpCmdLine++;
    }
    return FALSE;
}

INT
WINAPI
_tWinMain(HINSTANCE hInst, HINSTANCE hPrevInst, LPTSTR lpCmdLine, INT nCmdShow)
{
    LPCTSTR lpCmd = GetCommandLine();
    TCHAR szAppPath[MAX_PATH], szData[MAX_PATH];
    DWORD dwIndex, dwSize, dwType, dwData;
    PROCESS_INFORMATION pi;
    STARTUPINFOW si;
    BOOL bRunApps = FALSE;
    HKEY hKey;

    if (HasSwitch(lpCmdLine, _T("AlternateShellStartup")))
    {
        AlternateShellStartup();
        return 0;
    }

    while (*lpCmd)
    {
        while (*lpCmd && *lpCmd != _T('/') && *lpCmd != _T('-')) lpCmd++;
        if (!*lpCmd) break;
        if (*++lpCmd == _T('r')) bRunApps = TRUE;
        lpCmd++;
    }

    if (bRunApps)
    {
        if (RegOpenKeyEx(HKEY_LOCAL_MACHINE,
                         _T("SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnce"),
                         0,
                         KEY_QUERY_VALUE,
                         &hKey) == ERROR_SUCCESS)
        {
            for (dwIndex = 0; ; dwIndex++)
            {
                dwSize = sizeof(szAppPath);
                dwData = sizeof(szData) / sizeof(TCHAR);

                if (RegEnumValue(hKey,
                                 dwIndex,
                                 szAppPath,
                                 &dwSize,
                                 NULL,
                                 &dwType,
                                 (LPBYTE)szData,
                                 &dwData) == ERROR_SUCCESS)
                {
                    RegDeleteValue(hKey, szAppPath);

                    if (dwType != REG_SZ) continue;

                    ZeroMemory(&si, sizeof(si));
                    si.cb = sizeof(si);
                    si.dwFlags = STARTF_USESHOWWINDOW;
                    si.wShowWindow = SW_SHOW;

                    if (!CreateProcess(NULL, szData, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
                        continue;

                    WaitForSingleObjectEx(pi.hProcess, INFINITE, TRUE);

                    CloseHandle(pi.hProcess);
                    CloseHandle(pi.hThread);
                }
            }

            RegCloseKey(hKey);
        }

        return 1;
    }

    DialogBox(hInst, MAKEINTRESOURCE(IDD_RUNONCE_DLG), NULL, RunOnceDlgProc);

    return 0;
}
