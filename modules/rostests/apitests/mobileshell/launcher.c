/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Smoke test of the mobile shell launcher, bar and app tiles
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <apitest.h>
#include <winuser.h>
#include <strsafe.h>

#define MS_LAUNCHER_CLASS   L"ReactOSMobileShellLauncher"
#define MS_BAR_CLASS        L"ReactOSMobileShellBar"
#define MS_START_TIMEOUT    15000

/* The programs of the launcher tiles, then the button that goes back to Explorer */
static PCWSTR ExpectedButtons[] =
{
    L"devmgmt.exe",
    L"phonetest.exe",
    L"messages.exe",
    L"clock.exe",
    L"settings.exe",
    L"webbrowser.exe",
    L"cmd.exe",
    L"explorer.exe",
};

typedef struct _BUTTON_LIST
{
    ULONG Count;
    BOOL Found[sizeof(ExpectedButtons) / sizeof(ExpectedButtons[0])];
} BUTTON_LIST;

static
BOOL
CALLBACK
CollectButton(
    _In_ HWND Window,
    _In_ LPARAM Param)
{
    BUTTON_LIST *List = (BUTTON_LIST *)Param;
    WCHAR Class[32], Text[MAX_PATH];
    ULONG i;

    if (!GetClassNameW(Window, Class, ARRAYSIZE(Class)) || _wcsicmp(Class, L"Button"))
        return TRUE;

    List->Count++;
    GetWindowTextW(Window, Text, ARRAYSIZE(Text));
    for (i = 0; i < ARRAYSIZE(ExpectedButtons); i++)
    {
        if (!_wcsicmp(Text, ExpectedButtons[i]))
            List->Found[i] = TRUE;
    }

    return TRUE;
}

/* The launcher of process Pid, or of any process when Pid is 0 */
static
HWND
FindShellWindow(
    _In_ PCWSTR Class,
    _In_ DWORD Pid)
{
    HWND Window = NULL;
    DWORD Owner;

    while ((Window = FindWindowExW(NULL, Window, Class, NULL)) != NULL)
    {
        GetWindowThreadProcessId(Window, &Owner);
        if (!Pid || Owner == Pid)
            return Window;
    }

    return NULL;
}

static
BOOL
StartShell(
    _In_ PCWSTR Path,
    _Out_ PROCESS_INFORMATION *Process)
{
    WCHAR CommandLine[MAX_PATH + 2];
    STARTUPINFOW Startup;

    StringCchPrintfW(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\"", Path);
    ZeroMemory(&Startup, sizeof(Startup));
    Startup.cb = sizeof(Startup);
    return CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &Startup, Process);
}

static
VOID
CheckShellWindows(
    _In_ DWORD Pid)
{
    HWND Launcher, Bar;
    RECT LauncherRect, BarRect, Work;
    BUTTON_LIST Buttons;
    INT ScreenWidth = GetSystemMetrics(SM_CXSCREEN);
    INT ScreenHeight = GetSystemMetrics(SM_CYSCREEN);
    ULONG i;

    Launcher = FindShellWindow(MS_LAUNCHER_CLASS, Pid);
    Bar = FindShellWindow(MS_BAR_CLASS, Pid);
    ok(Launcher != NULL, "No launcher window\n");
    ok(Bar != NULL, "No bar window\n");
    if (!Launcher || !Bar)
        return;

    ok(IsWindowVisible(Launcher), "The launcher is hidden\n");
    ok(IsWindowVisible(Bar), "The bar is hidden\n");
    ok((GetWindowLongPtrW(Bar, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0, "The bar is not topmost\n");

    /* The bar spans the bottom of the screen, the launcher fills the work area above it */
    ok(GetWindowRect(Bar, &BarRect), "GetWindowRect failed with %lu\n", GetLastError());
    ok(BarRect.left == 0 && BarRect.right == ScreenWidth && BarRect.bottom == ScreenHeight,
       "Bar at (%ld,%ld)-(%ld,%ld) on a %dx%d screen\n",
       BarRect.left, BarRect.top, BarRect.right, BarRect.bottom, ScreenWidth, ScreenHeight);
    ok(SystemParametersInfoW(SPI_GETWORKAREA, 0, &Work, 0), "SPI_GETWORKAREA failed\n");
    ok(Work.left == 0 && Work.top == 0 && Work.right == ScreenWidth && Work.bottom == BarRect.top,
       "Work area (%ld,%ld)-(%ld,%ld), bar top %ld\n",
       Work.left, Work.top, Work.right, Work.bottom, BarRect.top);
    ok(GetWindowRect(Launcher, &LauncherRect), "GetWindowRect failed with %lu\n", GetLastError());
    ok(EqualRect(&LauncherRect, &Work),
       "Launcher at (%ld,%ld)-(%ld,%ld)\n",
       LauncherRect.left, LauncherRect.top, LauncherRect.right, LauncherRect.bottom);

    ZeroMemory(&Buttons, sizeof(Buttons));
    EnumChildWindows(Launcher, CollectButton, (LPARAM)&Buttons);
    ok(Buttons.Count == ARRAYSIZE(ExpectedButtons), "%lu buttons\n", Buttons.Count);
    for (i = 0; i < ARRAYSIZE(ExpectedButtons); i++)
        ok(Buttons.Found[i], "No button for %s\n", wine_dbgstr_w(ExpectedButtons[i]));

    /* The shell stays up for as long as the session does */
    SendMessageW(Launcher, WM_CLOSE, 0, 0);
    ok(IsWindow(Launcher), "WM_CLOSE closed the launcher\n");
}

START_TEST(launcher)
{
    WCHAR Path[MAX_PATH];
    PROCESS_INFORMATION Shell, Second;
    RECT SavedWork;
    HWND Running;
    DWORD Wait, ExitCode = MAXDWORD;
    BOOL Started;

    GetSystemDirectoryW(Path, ARRAYSIZE(Path));
    StringCchCatW(Path, ARRAYSIZE(Path), L"\\mobileshell.exe");
    ok(GetFileAttributesW(Path) != INVALID_FILE_ATTRIBUTES, "%s is missing\n", wine_dbgstr_w(Path));

    ok(SystemParametersInfoW(SPI_GETWORKAREA, 0, &SavedWork, 0), "SPI_GETWORKAREA failed\n");

    /* With the mobile shell as the session shell, check that one and that a
       second instance leaves at once; otherwise start one and check it */
    Running = FindShellWindow(MS_LAUNCHER_CLASS, 0);
    if (Running)
    {
        trace("The mobile shell is the session shell\n");
        CheckShellWindows(0);
    }
    else
    {
        Started = StartShell(Path, &Shell);
        ok(Started, "CreateProcess failed with %lu\n", GetLastError());
        if (!Started)
            return;

        for (Wait = 0; Wait < MS_START_TIMEOUT && !FindShellWindow(MS_LAUNCHER_CLASS, Shell.dwProcessId); Wait += 100)
            Sleep(100);

        ok(WaitForSingleObject(Shell.hProcess, 0) == WAIT_TIMEOUT, "The shell exited\n");
        CheckShellWindows(Shell.dwProcessId);
    }

    /* One shell per session */
    Started = StartShell(Path, &Second);
    ok(Started, "CreateProcess failed with %lu\n", GetLastError());
    if (Started)
    {
        ok(WaitForSingleObject(Second.hProcess, MS_START_TIMEOUT) == WAIT_OBJECT_0, "The second shell kept running\n");
        ok(GetExitCodeProcess(Second.hProcess, &ExitCode) && ExitCode == 0, "Second shell exit code %lu\n", ExitCode);
        if (WaitForSingleObject(Second.hProcess, 0) != WAIT_OBJECT_0)
            TerminateProcess(Second.hProcess, 1);
        CloseHandle(Second.hThread);
        CloseHandle(Second.hProcess);
    }

    if (!Running)
    {
        TerminateProcess(Shell.hProcess, 0);
        WaitForSingleObject(Shell.hProcess, MS_START_TIMEOUT);
        CloseHandle(Shell.hThread);
        CloseHandle(Shell.hProcess);

        /* Give the desktop back the work area it had */
        SystemParametersInfoW(SPI_SETWORKAREA, 0, &SavedWork, SPIF_SENDCHANGE);
    }
}
