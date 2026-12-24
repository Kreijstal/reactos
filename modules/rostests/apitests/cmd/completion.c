/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the completion of file names in cmd.exe
 * COPYRIGHT:   Copyright 2026 Kreijstal <elektrischrainbow@gmail.com>
 */

#define WIN32_NO_STATUS
#define _INC_WINDOWS
#include <apitest.h>
#include <winbase.h>
#include <wincon.h>
#include <winuser.h>
#include <stdio.h>

#define COMPLETE "\t"

static void
Type(HANDLE Console, const char *Text)
{
    INPUT_RECORD Record = { KEY_EVENT };
    DWORD Written;

    for (; *Text; ++Text)
    {
        Record.Event.KeyEvent.wRepeatCount = 1;
        Record.Event.KeyEvent.wVirtualKeyCode = *Text == '\r' ? VK_RETURN :
                                                *Text == '\t' ? VK_TAB : LOBYTE(VkKeyScanA(*Text));
        Record.Event.KeyEvent.uChar.UnicodeChar = (BYTE)*Text;
        Record.Event.KeyEvent.bKeyDown = TRUE;
        WriteConsoleInputW(Console, &Record, 1, &Written);
        Record.Event.KeyEvent.bKeyDown = FALSE;
        WriteConsoleInputW(Console, &Record, 1, &Written);
    }
}

/*
 * Types a line into cmd.exe and compares its output. cmd.exe completes names only
 * if its output is a console, so the output of the line itself goes to a file.
 */
static void
TestLine(HANDLE Console, HANDLE Screen, const char *Line, const char *Expected)
{
    STARTUPINFOA Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Process;
    char Command[] = "cmd.exe /d /q", Output[2 * MAX_PATH] = "", Answer[2 * MAX_PATH];
    HANDLE File;
    DWORD Read = 0, Wait;
    BOOL Success;

    Startup.dwFlags = STARTF_USESTDHANDLES;
    Startup.hStdInput = Console;
    Startup.hStdOutput = Startup.hStdError = Screen;

    DeleteFileA("..\\zzout.txt");
    FlushConsoleInputBuffer(Console);
    Success = CreateProcessA(NULL, Command, NULL, NULL, TRUE, 0, NULL, NULL, &Startup, &Process);
    ok(Success, "CreateProcess error %lu\n", GetLastError());
    if (!Success)
        return;

    Type(Console, Line);
    Type(Console, ">..\\zzout.txt\rexit\r");
    Wait = WaitForSingleObject(Process.hProcess, 10000);
    ok(Wait == WAIT_OBJECT_0, "cmd.exe did not end\n");
    if (Wait != WAIT_OBJECT_0)
        TerminateProcess(Process.hProcess, 1);
    CloseHandle(Process.hThread);
    CloseHandle(Process.hProcess);

    File = CreateFileA("..\\zzout.txt", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "'%s': no output, error %lu\n", Line, GetLastError());
    if (File != INVALID_HANDLE_VALUE)
    {
        ReadFile(File, Output, sizeof(Output) - 1, &Read, NULL);
        Output[Read] = 0;
        CloseHandle(File);
    }
    sprintf(Answer, "%s\r\n", Expected);
    ok(!strcmp(Output, Answer), "'%s': got '%s', expected '%s'\n", Line, Output, Answer);
    DeleteFileA("..\\zzout.txt");
}

START_TEST(completion)
{
    SECURITY_ATTRIBUTES Inherit = { sizeof(Inherit), NULL, TRUE };
    char OldDir[MAX_PATH], Dir[MAX_PATH], Line[2 * MAX_PATH], Expected[2 * MAX_PATH];
    HANDLE Console, Screen, File;

    Console = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          &Inherit, OPEN_EXISTING, 0, NULL);
    if (Console == INVALID_HANDLE_VALUE)
    {
        skip("No console\n");
        return;
    }
    Screen = CreateFileA("CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         &Inherit, OPEN_EXISTING, 0, NULL);
    ok(Screen != INVALID_HANDLE_VALUE, "CONOUT$ error %lu\n", GetLastError());
    GetCurrentDirectoryA(ARRAYSIZE(OldDir), OldDir);
    GetTempPathA(ARRAYSIZE(Dir) - 16, Dir);
    strcat(Dir, "zzcompl");
    CreateDirectoryA(Dir, NULL);
    ok(SetCurrentDirectoryA(Dir), "SetCurrentDirectory error %lu\n", GetLastError());
    File = CreateFileA("zzfile.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFile error %lu\n", GetLastError());
    CloseHandle(File);

    TestLine(Console, Screen, "echo zzf" COMPLETE, "zzfile.txt");

    sprintf(Line, "echo %s\\zzf" COMPLETE, Dir);
    sprintf(Expected, "%s\\zzfile.txt", Dir);
    TestLine(Console, Screen, Line, Expected);

    /* The drive stays, and the names are those of its current directory */
    sprintf(Line, "echo %c:zzf" COMPLETE, Dir[0]);
    sprintf(Expected, "%c:zzfile.txt", Dir[0]);
    TestLine(Console, Screen, Line, Expected);
    sprintf(Line, "echo %c:" COMPLETE, Dir[0]);
    TestLine(Console, Screen, Line, Expected);
    sprintf(Line, "echo \"%c:zzf" COMPLETE, Dir[0]);
    sprintf(Expected, "\"%c:zzfile.txt\"", Dir[0]);
    TestLine(Console, Screen, Line, Expected);

    DeleteFileA("zzfile.txt");
    SetCurrentDirectoryA(OldDir);
    RemoveDirectoryA(Dir);
    CloseHandle(Screen);
    CloseHandle(Console);
}
