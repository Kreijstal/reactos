/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "precomp.h"

static DWORD
PtyChild(VOID)
{
    HANDLE Input = GetStdHandle(STD_INPUT_HANDLE), Output = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO Info;
    DWORD Count, Mode, Start;
    WCHAR Line[32];

    if (!GetConsoleMode(Input, &Mode) || !GetConsoleMode(Output, &Mode) ||
        !GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &Mode)) return 1;
    if (!GetConsoleScreenBufferInfo(Output, &Info) ||
        Info.dwSize.X != 80 || Info.dwSize.Y != 25) return 2;
    if (!WriteConsoleW(Output, L"PTY_READY\r\n", 11, &Count, NULL)) return 3;
    if (!ReadConsoleW(Input, Line, ARRAYSIZE(Line), &Count, NULL) ||
        Count < 6 || wcsncmp(Line, L"hello", 5)) return 4;
    Start = GetTickCount();
    do
    {
        if (!GetConsoleScreenBufferInfo(Output, &Info)) return 5;
        if (Info.dwSize.X == 90 && Info.dwSize.Y == 30) break;
        Sleep(20);
    } while (GetTickCount() - Start < 5000);
    if (Info.dwSize.X != 90 || Info.dwSize.Y != 30) return 6;
    if (!WriteConsoleW(Output, L"PTY_DONE_\x03a9\r\n", 12, &Count, NULL)) return 7;
    return 0;
}

static BOOL
WaitForText(HANDLE Pipe, const char *Text)
{
    char Buffer[8192];
    DWORD Start = GetTickCount(), Size = 0, Available, Count;
    do
    {
        if (!PeekNamedPipe(Pipe, NULL, 0, NULL, &Available, NULL)) break;
        if (!Available) { Sleep(20); continue; }
        if (!ReadFile(Pipe, Buffer + Size, min(Available, sizeof(Buffer) - 1 - Size), &Count, NULL) ||
            !Count) break;
        Size += Count;
        Buffer[Size] = 0;
        if (strstr(Buffer, Text)) return TRUE;
        if (Size == sizeof(Buffer) - 1)
        {
            memmove(Buffer, Buffer + Size - 32, 32);
            Size = 32;
        }
    } while (GetTickCount() - Start < 5000);
    return FALSE;
}

START_TEST(PseudoConsole)
{
    HMODULE Kernel = GetModuleHandleW(L"kernel32.dll");
    HRESULT (WINAPI *CreatePty)(COORD, HANDLE, HANDLE, DWORD, PVOID *);
    HRESULT (WINAPI *ResizePty)(PVOID, COORD);
    VOID (WINAPI *ClosePty)(PVOID);
    DWORD (WINAPI *GetImagePath)(HANDLE, HMODULE, LPWSTR, DWORD);
    char **Argv;
    HANDLE In = NULL, Out = NULL, Writer = NULL, Reader = NULL;
    PVOID Pty = NULL;
    COORD Invalid = {0, 25}, Size = {80, 25}, NewSize = {90, 30};
    STARTUPINFOEXW Startup = {0};
    PROCESS_INFORMATION Process, Idle = {0};
    WCHAR Path[MAX_PATH], Command[MAX_PATH + 48], ChildPath[MAX_PATH];
    SIZE_T Bytes = 0;
    DWORD Written, ExitCode, Wait;
    BOOL Success;
    HRESULT hr;

    if (winetest_get_mainargs(&Argv) >= 3)
    {
        if (!strcmp(Argv[2], "child")) ExitProcess(PtyChild());
        if (!strcmp(Argv[2], "idle"))
        {
            if (!WriteConsoleW(GetStdHandle(STD_OUTPUT_HANDLE), L"PTY_IDLE\r\n", 10, &Written, NULL))
                ExitProcess(4);
            Sleep(30000);
            ExitProcess(8);
        }
    }

    CreatePty = (void *)GetProcAddress(Kernel, "CreatePseudoConsole");
    ResizePty = (void *)GetProcAddress(Kernel, "ResizePseudoConsole");
    ClosePty = (void *)GetProcAddress(Kernel, "ClosePseudoConsole");
    if (!CreatePty || !ResizePty || !ClosePty)
    {
        win_skip("ConPTY is unavailable\n");
        return;
    }
    Success = CreatePipe(&In, &Writer, NULL, 0) && CreatePipe(&Reader, &Out, NULL, 0);
    ok(Success, "CreatePipe error %lu\n", GetLastError());
    if (!Success) goto Done;
    hr = CreatePty(Invalid, In, Out, 0, &Pty);
    ok_hex(hr, E_INVALIDARG);
    hr = CreatePty(Size, NULL, NULL, 0, &Pty);
    ok_hex(hr, E_INVALIDARG);
    hr = CreatePty(Size, In, Out, 0, &Pty);
    ok_hex(hr, S_OK);
    if (FAILED(hr)) goto Done;
    CloseHandle(In);
    CloseHandle(Out);
    In = Out = NULL;
    hr = ResizePty(NULL, Size);
    ok_hex(hr, E_INVALIDARG);

    Startup.StartupInfo.cb = sizeof(Startup);
    InitializeProcThreadAttributeList(NULL, 1, 0, &Bytes);
    Startup.lpAttributeList = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Bytes);
    if (!Startup.lpAttributeList) goto Done;
    Success = InitializeProcThreadAttributeList(Startup.lpAttributeList, 1, 0, &Bytes);
    ok(Success, "InitializeProcThreadAttributeList error %lu\n", GetLastError());
    if (!Success) goto Done;
    Success = UpdateProcThreadAttribute(Startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                        Pty, sizeof(Pty), NULL, NULL);
    ok(Success, "UpdateProcThreadAttribute error %lu\n", GetLastError());
    if (!Success) goto Done;
    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    Startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;

    /* Keep a client attached while the interactive client runs and exits. */
    StringCchPrintfW(Command, ARRAYSIZE(Command), L"\"%ls\" PseudoConsole idle", Path);
    Success = CreateProcessW(Path, Command, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT,
                             NULL, NULL, &Startup.StartupInfo, &Idle);
    ok(Success, "Cannot start the idle client, error %lu\n", GetLastError());
    if (!Success) goto Done;
    CloseHandle(Idle.hThread);
    Success = WaitForText(Reader, "PTY_IDLE");
    ok(Success, "The idle client did not attach\n");

    StringCchPrintfW(Command, ARRAYSIZE(Command), L"\"%ls\" PseudoConsole child", Path);
    Success = CreateProcessW(Path, Command, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED,
                             NULL, NULL, &Startup.StartupInfo, &Process);
    ok(Success, "CreateProcess error %lu\n", GetLastError());
    if (!Success) goto Done;
    /* Terminal queries the executable name before the loader necessarily
     * has a module list. Keep the primary thread suspended to force this. */
    GetImagePath = (void *)GetProcAddress(Kernel, "K32GetModuleFileNameExW");
    ok(!!GetImagePath, "Missing K32GetModuleFileNameExW\n");
    if (GetImagePath)
    {
        DWORD Length = GetImagePath(Process.hProcess, NULL, ChildPath, ARRAYSIZE(ChildPath));
        ok(Length && !lstrcmpiW(Path, ChildPath), "Cannot query suspended client name, error %lu\n",
           GetLastError());
        Length = GetImagePath(Process.hProcess, NULL, ChildPath, 4);
        ok(Length == 4 && ChildPath[3] == 0, "Incorrect truncated process name, length %lu\n", Length);
    }
    ResumeThread(Process.hThread);
    CloseHandle(Process.hThread);
    Success = WaitForText(Reader, "PTY_READY");
    ok(Success, "Did not receive the child's console output\n");
    hr = ResizePty(Pty, NewSize);
    ok_hex(hr, S_OK);
    Success = WriteFile(Writer, "hello\r", 6, &Written, NULL);
    ok(Success && Written == 6, "Pipe write failed\n");
    Wait = WaitForSingleObject(Process.hProcess, 5000);
    ok_hex(Wait, WAIT_OBJECT_0);
    GetExitCodeProcess(Process.hProcess, &ExitCode);
    ok_int(ExitCode, 0);
    if (Wait == WAIT_TIMEOUT) TerminateProcess(Process.hProcess, 9);
    CloseHandle(Process.hProcess);

    /* Close immediately after exit. The final output should still be
     * readable and the idle client should get a close event. */
    ClosePty(Pty);
    Pty = NULL;
    Success = WaitForText(Reader, "PTY_DONE_\xce\xa9");
    ok(Success, "No UTF-8 reply from the resized console after close\n");
Done:
    if (Startup.lpAttributeList)
    {
        DeleteProcThreadAttributeList(Startup.lpAttributeList);
        HeapFree(GetProcessHeap(), 0, Startup.lpAttributeList);
    }
    if (Pty) ClosePty(Pty);
    if (Idle.hProcess)
    {
        Wait = WaitForSingleObject(Idle.hProcess, 5000);
        ok_hex(Wait, WAIT_OBJECT_0);
        if (Wait == WAIT_TIMEOUT) TerminateProcess(Idle.hProcess, 9);
        CloseHandle(Idle.hProcess);
    }
    if (In) CloseHandle(In);
    if (Out) CloseHandle(Out);
    if (Reader) CloseHandle(Reader);
    if (Writer) CloseHandle(Writer);
}
