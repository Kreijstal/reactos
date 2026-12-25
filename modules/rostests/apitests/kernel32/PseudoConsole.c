/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "precomp.h"
#include <winuser.h>
#include <ndk/iofuncs.h>

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#define DISABLE_NEWLINE_AUTO_RETURN 0x0008
#endif

static DWORD
CheckVtOutput(HANDLE Output)
{
    static const WCHAR Begin[] = L"\033[2;5H\033[3";
    static const WCHAR End[] = L"1mX\033[0m\033]0;title\033\\";
    static const WCHAR Last[] = L"\033[3;80HZ\033[0m";
    COORD Position = {4, 1};
    CONSOLE_SCREEN_BUFFER_INFO Info;
    DWORD Mode, Written, OriginalCP;
    WORD Attr;
    WCHAR Ch;

    if (!GetConsoleMode(Output, &Mode) ||
        !SetConsoleMode(Output, ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT |
                                ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN))
        return 10;

    /* A control sequence split between writes must not occupy screen cells. */
    if (!WriteConsoleW(Output, Begin, ARRAYSIZE(Begin) - 1, &Written, NULL) ||
        !WriteConsoleW(Output, End, ARRAYSIZE(End) - 1, &Written, NULL) ||
        !GetConsoleScreenBufferInfo(Output, &Info) ||
        Info.dwCursorPosition.X != 5 || Info.dwCursorPosition.Y != 1)
        return 11;
    if (!ReadConsoleOutputCharacterW(Output, &Ch, 1, Position, &Written) || Written != 1 || Ch != L'X' ||
        !ReadConsoleOutputAttribute(Output, &Attr, 1, Position, &Written) || Written != 1 ||
        (Attr & 7) != FOREGROUND_RED)
        return 12;

    /* Last column wrap is pending until the next printable character.
     * WriteConsoleA reports bytes consumed, but advances by decoded cells. */
    if (!WriteConsoleW(Output, Last, ARRAYSIZE(Last) - 1, &Written, NULL) ||
        !GetConsoleScreenBufferInfo(Output, &Info) ||
        Info.dwCursorPosition.X != 79 || Info.dwCursorPosition.Y != 2)
        return 13;
    OriginalCP = GetConsoleOutputCP();
    if (!SetConsoleOutputCP(CP_UTF8) ||
        !WriteConsoleA(Output, "\xce\xa9", 2, &Written, NULL) || Written != 2 ||
        !GetConsoleScreenBufferInfo(Output, &Info) ||
        Info.dwCursorPosition.X != 1 || Info.dwCursorPosition.Y != 3)
        return 14;
    if (!SetConsoleOutputCP(OriginalCP) || !SetConsoleMode(Output, Mode))
        return 15;
    return 0;
}

/* MSYS2 transfers the helper's standard handles before joining its PTY.
 * Round-trip them through the parent, which is outside this console. */
static BOOL
CheckPtyTransfer(DWORD ParentId, HANDLE Handle)
{
    HANDLE Parent, Remote, Local;
    DWORD Mode, Flags;
    BOOL Success;

    Parent = OpenProcess(PROCESS_DUP_HANDLE, FALSE, ParentId);
    if (!Parent)
        return FALSE;
    Success = DuplicateHandle(GetCurrentProcess(), Handle, Parent, &Remote,
                              0, TRUE, DUPLICATE_SAME_ACCESS);
    if (Success)
        Success = DuplicateHandle(Parent, Remote, GetCurrentProcess(), &Local,
                                  0, FALSE, DUPLICATE_CLOSE_SOURCE | DUPLICATE_SAME_ACCESS);
    CloseHandle(Parent);
    if (!Success)
        return FALSE;
    Success = GetHandleInformation(Local, &Flags) && !(Flags & HANDLE_FLAG_INHERIT) &&
              GetConsoleMode(Local, &Mode);
    return CloseHandle(Local) && Success && GetConsoleMode(Handle, &Mode);
}

static DWORD
PtyChild(DWORD ParentId)
{
    HANDLE Input = GetStdHandle(STD_INPUT_HANDLE), Output = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO Info;
    DWORD Count, Mode, Start, Error, Clients[2];
    WCHAR Line[32];

    if (!GetConsoleMode(Input, &Mode) || !GetConsoleMode(Output, &Mode) ||
        !GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &Mode)) return 1;
    if (!GetConsoleScreenBufferInfo(Output, &Info) ||
        Info.dwSize.X != 80 || Info.dwSize.Y != 25) return 2;
    /* The idle client and this child are the only candidates for a PTY
     * handoff. Including the host makes it hold its own reference open. */
    if (GetConsoleProcessList(Clients, 1) != 2 ||
        GetConsoleProcessList(Clients, ARRAYSIZE(Clients)) != 2 ||
        Clients[0] == Clients[1] ||
        (Clients[0] != GetCurrentProcessId() && Clients[1] != GetCurrentProcessId()))
        return 19;
    if (!CheckPtyTransfer(ParentId, Input)) return 16;
    if (!CheckPtyTransfer(ParentId, Output)) return 17;
    Error = CheckVtOutput(Output);
    if (Error) return Error;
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

#define FLOOD_LINES 3000

/* Writes much faster than anyone can look at the screen */
static DWORD
FloodChild(VOID)
{
    WCHAR Line[16];
    DWORD i, Written;

    for (i = 0; i < FLOOD_LINES; ++i)
    {
        StringCchPrintfW(Line, ARRAYSIZE(Line), L"#%05lu#\r\n", i);
        if (!WriteConsoleW(GetStdHandle(STD_OUTPUT_HANDLE), Line, lstrlenW(Line), &Written, NULL))
            return 1;
    }
    return 0;
}

/* Every line has to come through the pipe once, and in order */
static VOID
CheckFlood(HANDLE Pipe)
{
    char Buffer[4096], Token[8] = "";
    DWORD Start, Available, Count, i, Next = 0, Length = 0, Wrong = 0, Number;

    /* Let the pipe and the host fill up first */
    Sleep(500);
    Start = GetTickCount();
    while (Next < FLOOD_LINES && !Wrong && GetTickCount() - Start < 20000)
    {
        if (!PeekNamedPipe(Pipe, NULL, 0, NULL, &Available, NULL)) break;
        if (!Available) { Sleep(10); continue; }
        if (!ReadFile(Pipe, Buffer, min(Available, sizeof(Buffer)), &Count, NULL)) break;
        for (i = 0; i < Count && !Wrong; ++i)
        {
            /* A token is #, five digits and # */
            if (Length == 0 ? Buffer[i] == '#' : Length < 6 ? Buffer[i] >= '0' && Buffer[i] <= '9'
                                                           : Buffer[i] == '#')
            {
                Token[Length++] = Buffer[i];
            }
            else
            {
                Length = 0;
                if (Buffer[i] == '#') Token[Length++] = '#';
            }
            if (Length < 7) continue;
            Length = 0;
            Number = strtoul(Token + 1, NULL, 10);
            if (Number == Next) ++Next;
            else Wrong = Number + 1;
        }
    }
    ok(!Wrong, "Line %lu came instead of line %lu\n", Wrong - 1, Next);
    ok(Next == FLOOD_LINES, "Only %lu of %u lines came\n", Next, FLOOD_LINES);
}

/* A volume can have several drive letters (the live CD has), so do not compare the paths */
static BOOL
IsSameFile(PCWSTR Path1, PCWSTR Path2)
{
    PCWSTR Paths[2] = { Path1, Path2 };
    BY_HANDLE_FILE_INFORMATION Info[2];
    HANDLE File;
    BOOL Success;
    DWORD i;

    for (i = 0; i < 2; ++i)
    {
        File = CreateFileW(Paths[i], FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
        if (File == INVALID_HANDLE_VALUE) return FALSE;
        Success = GetFileInformationByHandle(File, &Info[i]);
        CloseHandle(File);
        if (!Success) return FALSE;
    }
    return Info[0].dwVolumeSerialNumber == Info[1].dwVolumeSerialNumber &&
           Info[0].nFileIndexHigh == Info[1].nFileIndexHigh &&
           Info[0].nFileIndexLow == Info[1].nFileIndexLow;
}

/* Larger than any screen we test on */
static const COORD LargeSize = {600, 300};

static DWORD
SizeChild(VOID)
{
    HANDLE Out = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO Info;
    COORD Largest = GetLargestConsoleWindowSize(Out);
    WCHAR Text[64];
    DWORD Written;

    if (!GetConsoleScreenBufferInfo(Out, &Info)) return 1;
    StringCchPrintfW(Text, ARRAYSIZE(Text), L"PTY_SIZE_%dx%d_%dx%d\r\n",
                     Info.srWindow.Right - Info.srWindow.Left + 1,
                     Info.srWindow.Bottom - Info.srWindow.Top + 1, Largest.X, Largest.Y);
    return !WriteConsoleW(Out, Text, lstrlenW(Text), &Written, NULL);
}

/* The window of a pseudo console can be larger than the display of the computer */
static VOID
TestLargeSize(HRESULT (WINAPI *CreatePty)(COORD, HANDLE, HANDLE, DWORD, PVOID *),
              VOID (WINAPI *ClosePty)(PVOID))
{
    HANDLE In = NULL, Out = NULL, Writer = NULL, Reader = NULL;
    BYTE Attributes[128];
    STARTUPINFOEXW Startup = {0};
    PROCESS_INFORMATION Process;
    WCHAR Path[MAX_PATH], Command[MAX_PATH + 48];
    SIZE_T Bytes = sizeof(Attributes);
    PVOID Pty = NULL;
    BOOL Success;
    HRESULT hr;

    Success = CreatePipe(&In, &Writer, NULL, 0) && CreatePipe(&Reader, &Out, NULL, 0);
    ok(Success, "CreatePipe error %lu\n", GetLastError());
    if (!Success) return;
    hr = CreatePty(LargeSize, In, Out, 0, &Pty);
    ok_hex(hr, S_OK);
    CloseHandle(In);
    CloseHandle(Out);
    if (SUCCEEDED(hr))
    {
        Startup.StartupInfo.cb = sizeof(Startup);
        Startup.lpAttributeList = (PVOID)Attributes;
        Success = InitializeProcThreadAttributeList(Startup.lpAttributeList, 1, 0, &Bytes) &&
                  UpdateProcThreadAttribute(Startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                            Pty, sizeof(Pty), NULL, NULL);
        ok(Success, "Attribute list error %lu\n", GetLastError());
        GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
        StringCchPrintfW(Command, ARRAYSIZE(Command), L"\"%ls\" PseudoConsole size", Path);
        Success = CreateProcessW(Path, Command, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT,
                                 NULL, NULL, &Startup.StartupInfo, &Process);
        ok(Success, "CreateProcess error %lu\n", GetLastError());
        if (Success)
        {
            Success = WaitForText(Reader, "PTY_SIZE_600x300_600x300");
            ok(Success, "The client does not have the size of the terminal\n");
            CloseHandle(Process.hThread);
            CloseHandle(Process.hProcess);
        }
        ClosePty(Pty);
    }
    CloseHandle(Writer);
    CloseHandle(Reader);
}

typedef struct _OWN_PTY
{
    HANDLE Signal;
    HANDLE Reference;
    HANDLE Process;
} OWN_PTY;

static NTSTATUS
OpenConDrv(HANDLE *Handle, HANDLE Root, PCWSTR Name, ACCESS_MASK Access, ULONG Attributes, ULONG Options)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    UNICODE_STRING String;

    RtlInitUnicodeString(&String, Name);
    InitializeObjectAttributes(&ObjectAttributes, &String, OBJ_CASE_INSENSITIVE | Attributes, Root, NULL);
    return NtOpenFile(Handle, Access, &ObjectAttributes, &IoStatus,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, Options);
}

/* Programs with their own copy of winconpty, like Windows Terminal, start the
 * host themselves */
static HRESULT WINAPI
OwnCreatePty(COORD Size, HANDLE In, HANDLE Out, DWORD Flags, PVOID *Handle)
{
    static OWN_PTY Pty;
    STARTUPINFOW Startup = {0};
    PROCESS_INFORMATION Process;
    WCHAR Path[MAX_PATH], Command[MAX_PATH + 160];
    HANDLE Server = NULL, Signal = NULL;
    NTSTATUS Status;
    BOOL Success;

    ZeroMemory(&Pty, sizeof(Pty));
    Status = OpenConDrv(&Server, NULL, L"\\Device\\ConDrv\\Server", GENERIC_ALL, OBJ_INHERIT, 0);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status)) return HRESULT_FROM_NT(Status);
    Status = OpenConDrv(&Pty.Reference, Server, L"\\Reference", GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
                        0, FILE_SYNCHRONOUS_IO_NONALERT);
    ok_hex(Status, STATUS_SUCCESS);

    CreatePipe(&Signal, &Pty.Signal, NULL, 0);
    SetHandleInformation(Signal, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    SetHandleInformation(In, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    SetHandleInformation(Out, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    Startup.cb = sizeof(Startup);
    Startup.dwFlags = STARTF_USESTDHANDLES;
    Startup.hStdInput = In;
    Startup.hStdOutput = Startup.hStdError = Out;
    GetSystemDirectoryW(Path, ARRAYSIZE(Path));
    StringCchCatW(Path, ARRAYSIZE(Path), L"\\conhost.exe");
    StringCchPrintfW(Command, ARRAYSIZE(Command),
                     L"\"%ls\" --headless --width %d --height %d --signal 0x%lx --server 0x%lx", Path,
                     Size.X, Size.Y, HandleToUlong(Signal), HandleToUlong(Server));
    Success = CreateProcessW(Path, Command, NULL, NULL, TRUE, 0, NULL, NULL, &Startup, &Process);
    ok(Success, "Cannot start the host, error %lu\n", GetLastError());
    CloseHandle(Signal);
    CloseHandle(Server);
    if (!Success)
    {
        CloseHandle(Pty.Reference);
        CloseHandle(Pty.Signal);
        return E_FAIL;
    }
    CloseHandle(Process.hThread);
    Pty.Process = Process.hProcess;
    *Handle = &Pty;
    return S_OK;
}

static BOOL CALLBACK
CountConsoles(HWND hWnd, LPARAM Param)
{
    WCHAR Class[64];

    if (IsWindowVisible(hWnd) && GetClassNameW(hWnd, Class, ARRAYSIZE(Class)) &&
        !lstrcmpiW(Class, L"ConsoleWindowClass"))
        ++*(int *)Param;
    return TRUE;
}

static int ConsolesBefore;

static VOID WINAPI
OwnClosePty(PVOID Handle)
{
    OWN_PTY *Pty = Handle;
    int Consoles = 0;

    EnumWindows(CountConsoles, (LPARAM)&Consoles);
    ok_int(Consoles, ConsolesBefore);
    CloseHandle(Pty->Reference);
    CloseHandle(Pty->Signal);
    ok_hex(WaitForSingleObject(Pty->Process, 10000), WAIT_OBJECT_0);
    CloseHandle(Pty->Process);
}

static HANDLE CloseEvent;
static BOOL StayInHandler;

static BOOL WINAPI
StayHandler(DWORD Event)
{
    if (Event != CTRL_CLOSE_EVENT) return FALSE;
    SetEvent(CloseEvent);
    if (StayInHandler) Sleep(60000);
    /* "I have dealt with it" does not keep a program alive */
    return TRUE;
}

/* A program that does not want to end */
static DWORD
StayChild(BOOL Hang)
{
    DWORD Written;

    StayInHandler = Hang;
    CloseEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"PseudoConsoleClose");
    if (!CloseEvent || !SetConsoleCtrlHandler(StayHandler, TRUE)) return 1;
    if (!WriteConsoleW(GetStdHandle(STD_OUTPUT_HANDLE), L"PTY_STAY\r\n", 10, &Written, NULL)) return 2;
    Sleep(60000);
    return 3;
}

/* When a terminal is closed or crashes, its programs must not go on */
static VOID
TestStay(BOOL KillHost, BOOL Hang)
{
    HANDLE In = NULL, Out = NULL, Writer = NULL, Reader = NULL;
    COORD Size = {80, 25};
    BYTE Attributes[128];
    STARTUPINFOEXW Startup = {0};
    PROCESS_INFORMATION Process[2];
    WCHAR Path[MAX_PATH], Command[MAX_PATH + 48];
    SIZE_T Bytes = sizeof(Attributes);
    PVOID Handle = NULL;
    OWN_PTY *Pty;
    DWORD Wait, Start, Time;
    BOOL Success;
    HRESULT hr;
    UINT i, Count = 0;

    CloseEvent = CreateEventW(NULL, TRUE, FALSE, L"PseudoConsoleClose");
    ok(CloseEvent != NULL, "CreateEvent error %lu\n", GetLastError());
    Success = CreatePipe(&In, &Writer, NULL, 0) && CreatePipe(&Reader, &Out, NULL, 0);
    ok(Success, "CreatePipe error %lu\n", GetLastError());
    if (!Success) return;
    hr = OwnCreatePty(Size, In, Out, 0, &Handle);
    ok_hex(hr, S_OK);
    CloseHandle(In);
    CloseHandle(Out);
    if (FAILED(hr)) goto Done;
    Pty = Handle;

    Startup.StartupInfo.cb = sizeof(Startup);
    Startup.lpAttributeList = (PVOID)Attributes;
    Success = InitializeProcThreadAttributeList(Startup.lpAttributeList, 1, 0, &Bytes) &&
              UpdateProcThreadAttribute(Startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                        Pty, sizeof(Pty), NULL, NULL);
    ok(Success, "Attribute list error %lu\n", GetLastError());
    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    StringCchPrintfW(Command, ARRAYSIZE(Command), L"\"%ls\" PseudoConsole %ls", Path, Hang ? L"hang" : L"stay");
    /* A handler that hangs costs the time of a hung application each time */
    for (i = 0; i < (Hang ? 1u : 2u); ++i)
    {
        Success = CreateProcessW(Path, Command, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT,
                                 NULL, NULL, &Startup.StartupInfo, &Process[Count]);
        ok(Success, "CreateProcess error %lu\n", GetLastError());
        if (!Success) continue;
        CloseHandle(Process[Count++].hThread);
        Success = WaitForText(Reader, "PTY_STAY");
        ok(Success, "Client %u did not start\n", i);
    }

    Start = GetTickCount();
    if (KillHost) TerminateProcess(Pty->Process, 1);
    CloseHandle(Pty->Reference);
    CloseHandle(Pty->Signal);
    ok_hex(WaitForSingleObject(Pty->Process, 10000), WAIT_OBJECT_0);
    CloseHandle(Pty->Process);
    for (i = 0; i < Count; ++i)
    {
        Wait = WaitForSingleObject(Process[i].hProcess, 15000);
        ok(Wait == WAIT_OBJECT_0, "Client %u goes on without a terminal\n", i);
        if (Wait != WAIT_OBJECT_0) TerminateProcess(Process[i].hProcess, 9);
        CloseHandle(Process[i].hProcess);
    }
    Time = GetTickCount() - Start;
    trace("The clients ended after %lu ms\n", Time);
    if (Hang)
        ok(Time >= 3000, "The handler only had %lu ms\n", Time);
    ok(WaitForSingleObject(CloseEvent, 0) == WAIT_OBJECT_0, "The clients were not told\n");

Done:
    CloseHandle(Writer);
    CloseHandle(Reader);
    CloseHandle(CloseEvent);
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
        if (!strcmp(Argv[2], "child"))
            ExitProcess(Argv[3] ? PtyChild(strtoul(Argv[3], NULL, 10)) : 18);
        if (!strcmp(Argv[2], "flood"))
            ExitProcess(FloodChild());
        if (!strcmp(Argv[2], "size"))
            ExitProcess(SizeChild());
        if (!strcmp(Argv[2], "stay") || !strcmp(Argv[2], "hang"))
            ExitProcess(StayChild(Argv[2][0] == 'h'));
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
    TestLargeSize(CreatePty, ClosePty);
    EnumWindows(CountConsoles, (LPARAM)&ConsolesBefore);
    TestLargeSize(OwnCreatePty, OwnClosePty);
    TestStay(FALSE, FALSE);
    TestStay(TRUE, FALSE);
    TestStay(FALSE, TRUE);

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

    /* Lines which scroll off at once must not get lost */
    StringCchPrintfW(Command, ARRAYSIZE(Command), L"\"%ls\" PseudoConsole flood", Path);
    Success = CreateProcessW(Path, Command, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT,
                             NULL, NULL, &Startup.StartupInfo, &Process);
    ok(Success, "Cannot start the flooding client, error %lu\n", GetLastError());
    if (Success)
    {
        CloseHandle(Process.hThread);
        CheckFlood(Reader);
        Wait = WaitForSingleObject(Process.hProcess, 5000);
        ok_hex(Wait, WAIT_OBJECT_0);
        GetExitCodeProcess(Process.hProcess, &ExitCode);
        ok_int(ExitCode, 0);
        if (Wait == WAIT_TIMEOUT) TerminateProcess(Process.hProcess, 9);
        CloseHandle(Process.hProcess);
    }

    StringCchPrintfW(Command, ARRAYSIZE(Command), L"\"%ls\" PseudoConsole child %lu", Path, GetCurrentProcessId());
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
        ok(Length != 0, "Cannot query suspended client name, error %lu\n", GetLastError());
        if (Length)
            ok(IsSameFile(Path, ChildPath), "Suspended client is %ls, expected %ls\n", ChildPath, Path);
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
