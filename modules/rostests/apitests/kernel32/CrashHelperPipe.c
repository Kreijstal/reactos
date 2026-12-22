/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Out-of-process crash reporting the way Firefox does it
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Firefox's child processes report crashes to a helper process (breakpad's
 * CrashGenerationClient/Server):
 *
 *  - at start the child opens the helper's message-mode named pipe, switches
 *    its end to message read mode, sends a registration with
 *    TransactNamedPipe (its pid, tid and where its EXCEPTION_POINTERS will
 *    be) and gets back the dump-request / dump-generated events and the
 *    server-alive mutex, which the helper duplicated into it, then
 *    acknowledges with WriteFile;
 *  - it installs a top-level filter (SetUnhandledExceptionFilter);
 *  - MOZ_CRASH executes int3, then writes to NULL;
 *  - the filter stores the exception pointers, signals the dump request,
 *    waits for the helper to read them (ReadProcessMemory) and returns
 *    EXCEPTION_EXECUTE_HANDLER: the process exits with the exception code.
 *
 * The parent plays the helper.  A child that never reaches its filter ends
 * in the hard-error box instead (and is terminated here).
 *
 * Rust panics and abort() end in __fastfail (int 0x29) instead.  Windows
 * never dispatches a fast fail to the process' own handlers: neither a
 * vectored handler nor the top-level filter runs, and the process ends at
 * once with STATUS_STACK_BUFFER_OVERRUN (Firefox reports those through a WER
 * runtime exception module instead).
 */

#include "precomp.h"

#define CRASH_TAG_REGISTER  0x52474552  /* 'REGR' */
#define CRASH_TAG_REPLY     0x594c5052  /* 'RPLY' */
#define CRASH_TAG_ACK       0x4b434b41  /* 'AKCK' */

/* Child exit codes for a failed registration (the parent reports them) */
#define CHILD_FAIL_OPEN         0x17540001
#define CHILD_FAIL_MODE         0x17540002
#define CHILD_FAIL_TRANSACT     0x17540003
#define CHILD_FAIL_REPLY        0x17540004
#define CHILD_FAIL_ACK          0x17540005
#define CHILD_FAIL_NO_CRASH     0x17540006
#define CHILD_FAST_FAIL_FILTER  0x17540010
#define CHILD_FAST_FAIL_VEH     0x17540011
#define CHILD_FAST_FAIL_RETURN  0x17540012

typedef struct _CRASH_REGISTER
{
    ULONG Tag;
    ULONG ProcessId;
    ULONG ThreadId;
    ULONG Reserved;
    ULONG64 ExceptionPointers;      /* child address of an EXCEPTION_POINTERS * */
} CRASH_REGISTER;

typedef struct _CRASH_REPLY
{
    ULONG Tag;
    ULONG Reserved;
    ULONG64 DumpRequest;            /* handles in the child */
    ULONG64 DumpGenerated;
    ULONG64 ServerAlive;
} CRASH_REPLY;

typedef struct _CRASH_ACK
{
    ULONG Tag;
    ULONG Reserved;
} CRASH_ACK;

/* Child state, read by the parent through ReadProcessMemory */
static EXCEPTION_POINTERS *volatile g_ExceptionPointers;
static HANDLE g_DumpRequest, g_DumpGenerated, g_ServerAlive;

static
LONG
WINAPI
CrashFilter(
    _In_ PEXCEPTION_POINTERS ExceptionInfo)
{
    HANDLE Wait[2];

    g_ExceptionPointers = ExceptionInfo;
    SetEvent(g_DumpRequest);

    /* As breakpad: until the dump is written or the server is gone */
    Wait[0] = g_DumpGenerated;
    Wait[1] = g_ServerAlive;
    WaitForMultipleObjects(2, Wait, FALSE, 60000);
    return EXCEPTION_EXECUTE_HANDLER;
}

static
DECLSPEC_NOINLINE
VOID
MozCrash(VOID)
{
    /* MOZ_REALLY_CRASH on Windows */
    __debugbreak();
    *(volatile int *)NULL = 1754;
    TerminateProcess(GetCurrentProcess(), 3);
}

static
VOID
RunChild(
    _In_ PCSTR PipeName)
{
    CRASH_REGISTER Register;
    CRASH_REPLY Reply;
    CRASH_ACK Ack;
    HANDLE Pipe;
    DWORD Mode, Bytes;

    for (;;)
    {
        Pipe = CreateFileA(PipeName, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                           NULL);
        if (Pipe != INVALID_HANDLE_VALUE)
            break;
        if (GetLastError() != ERROR_PIPE_BUSY || !WaitNamedPipeA(PipeName, 2000))
            ExitProcess(CHILD_FAIL_OPEN);
    }

    Mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(Pipe, &Mode, NULL, NULL))
        ExitProcess(CHILD_FAIL_MODE);

    ZeroMemory(&Register, sizeof(Register));
    Register.Tag = CRASH_TAG_REGISTER;
    Register.ProcessId = GetCurrentProcessId();
    Register.ThreadId = GetCurrentThreadId();
    Register.ExceptionPointers = (ULONG_PTR)&g_ExceptionPointers;

    ZeroMemory(&Reply, sizeof(Reply));
    if (!TransactNamedPipe(Pipe, &Register, sizeof(Register), &Reply, sizeof(Reply),
                           &Bytes, NULL))
    {
        ExitProcess(CHILD_FAIL_TRANSACT);
    }
    if (Bytes != sizeof(Reply) || Reply.Tag != CRASH_TAG_REPLY)
        ExitProcess(CHILD_FAIL_REPLY);

    g_DumpRequest = (HANDLE)(ULONG_PTR)Reply.DumpRequest;
    g_DumpGenerated = (HANDLE)(ULONG_PTR)Reply.DumpGenerated;
    g_ServerAlive = (HANDLE)(ULONG_PTR)Reply.ServerAlive;

    ZeroMemory(&Ack, sizeof(Ack));
    Ack.Tag = CRASH_TAG_ACK;
    if (!WriteFile(Pipe, &Ack, sizeof(Ack), &Bytes, NULL) || Bytes != sizeof(Ack))
        ExitProcess(CHILD_FAIL_ACK);
    CloseHandle(Pipe);

    SetUnhandledExceptionFilter(CrashFilter);
    MozCrash();
    ExitProcess(CHILD_FAIL_NO_CRASH);
}

static
LONG
WINAPI
FastFailFilter(
    _In_ PEXCEPTION_POINTERS ExceptionInfo)
{
    ExitProcess(CHILD_FAST_FAIL_FILTER);
}

static
LONG
NTAPI
FastFailVectoredHandler(
    _In_ PEXCEPTION_POINTERS ExceptionInfo)
{
    ExitProcess(CHILD_FAST_FAIL_VEH);
}

static
VOID
RunFastFailChild(VOID)
{
    AddVectoredExceptionHandler(TRUE, FastFailVectoredHandler);
    SetUnhandledExceptionFilter(FastFailFilter);
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    ExitProcess(CHILD_FAST_FAIL_RETURN);
}

static
VOID
Test_FastFail(VOID)
{
    CHAR FileName[MAX_PATH], CommandLine[MAX_PATH + 64];
    STARTUPINFOA StartupInfo;
    PROCESS_INFORMATION ProcessInfo;
    DWORD WaitResult, ChildExit = 0;

    GetModuleFileNameA(NULL, FileName, sizeof(FileName));
    StringCbPrintfA(CommandLine, sizeof(CommandLine), "\"%s\" CrashHelperPipe fastfail", FileName);
    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    if (!CreateProcessA(FileName, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL,
                        &StartupInfo, &ProcessInfo))
    {
        ok(0, "CreateProcess failed with %lu\n", GetLastError());
        return;
    }
    CloseHandle(ProcessInfo.hThread);

    WaitResult = WaitForSingleObject(ProcessInfo.hProcess, 30000);
    ok(WaitResult == WAIT_OBJECT_0, "the fast-failing child did not exit (hard-error box?)\n");
    if (WaitResult != WAIT_OBJECT_0)
    {
        TerminateProcess(ProcessInfo.hProcess, 1);
        WaitForSingleObject(ProcessInfo.hProcess, 10000);
    }
    else
    {
        GetExitCodeProcess(ProcessInfo.hProcess, &ChildExit);
        ok(ChildExit == STATUS_STACK_BUFFER_OVERRUN,
           "the fast-failing child exited with 0x%08lx, expected 0x%08lx "
           "(0x%08lx: its filter ran, 0x%08lx: its vectored handler ran)\n",
           ChildExit, STATUS_STACK_BUFFER_OVERRUN, CHILD_FAST_FAIL_FILTER, CHILD_FAST_FAIL_VEH);
    }
    CloseHandle(ProcessInfo.hProcess);
}

/* Overlapped I/O on the server end, as breakpad's CrashGenerationServer */
static
BOOL
PipeIo(
    _In_ HANDLE Pipe,
    _In_ BOOL Write,
    _Inout_updates_bytes_(Size) PVOID Buffer,
    _In_ DWORD Size,
    _Out_ DWORD *Bytes)
{
    OVERLAPPED Overlapped;
    BOOL Success;

    ZeroMemory(&Overlapped, sizeof(Overlapped));
    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    *Bytes = 0;
    if (Write)
        Success = WriteFile(Pipe, Buffer, Size, NULL, &Overlapped);
    else
        Success = ReadFile(Pipe, Buffer, Size, NULL, &Overlapped);
    if (!Success && GetLastError() == ERROR_IO_PENDING &&
        WaitForSingleObject(Overlapped.hEvent, 30000) != WAIT_OBJECT_0)
    {
        CancelIo(Pipe);
    }
    Success = GetOverlappedResult(Pipe, &Overlapped, Bytes, TRUE);
    CloseHandle(Overlapped.hEvent);
    return Success;
}

static
VOID
RunHelper(VOID)
{
    CHAR PipeName[64], FileName[MAX_PATH], CommandLine[MAX_PATH + 128];
    STARTUPINFOA StartupInfo;
    PROCESS_INFORMATION ProcessInfo;
    OVERLAPPED Overlapped;
    CRASH_REGISTER Register;
    CRASH_REPLY Reply;
    CRASH_ACK Ack;
    HANDLE Pipe, ChildProcess = NULL;
    HANDLE DumpRequest, DumpGenerated, ServerAlive;
    HANDLE Remote[3] = { NULL, NULL, NULL };
    HANDLE Wait[2];
    DWORD Bytes, WaitResult, ConnectError, ExitCode = 0;
    ULONG_PTR PointersAddress = 0;
    EXCEPTION_POINTERS Pointers;
    EXCEPTION_RECORD Record;
    SIZE_T Read;
    BOOL Connected, Success, Requested = FALSE;

    StringCbPrintfA(PipeName, sizeof(PipeName), "\\\\.\\pipe\\kernel32_apitest_crash_%lu",
                    GetCurrentProcessId());
    Pipe = CreateNamedPipeA(PipeName, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                            1, 4096, 4096, 0, NULL);
    ok(Pipe != INVALID_HANDLE_VALUE, "CreateNamedPipe failed with %lu\n", GetLastError());
    if (Pipe == INVALID_HANDLE_VALUE)
        return;

    DumpRequest = CreateEventW(NULL, FALSE, FALSE, NULL);
    DumpGenerated = CreateEventW(NULL, FALSE, FALSE, NULL);
    ServerAlive = CreateMutexW(NULL, TRUE, NULL);

    /* Listen before the child exists, as the helper does */
    ZeroMemory(&Overlapped, sizeof(Overlapped));
    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Connected = ConnectNamedPipe(Pipe, &Overlapped);
    ConnectError = GetLastError();
    ok(!Connected && (ConnectError == ERROR_IO_PENDING || ConnectError == ERROR_PIPE_CONNECTED),
       "ConnectNamedPipe returned %d, error %lu\n", Connected, ConnectError);

    GetModuleFileNameA(NULL, FileName, sizeof(FileName));
    StringCbPrintfA(CommandLine, sizeof(CommandLine), "\"%s\" CrashHelperPipe %s",
                    FileName, PipeName);
    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    Success = CreateProcessA(FileName, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL,
                             &StartupInfo, &ProcessInfo);
    ok(Success, "CreateProcess failed with %lu\n", GetLastError());
    if (!Success)
        goto Cleanup;
    CloseHandle(ProcessInfo.hThread);
    ChildProcess = ProcessInfo.hProcess;

    /* The client connects */
    if (ConnectError != ERROR_PIPE_CONNECTED)
    {
        Wait[0] = Overlapped.hEvent;
        Wait[1] = ChildProcess;
        WaitResult = WaitForMultipleObjects(2, Wait, FALSE, 30000);
        ok(WaitResult == WAIT_OBJECT_0, "the child did not connect (wait %lu)\n", WaitResult);
        if (WaitResult != WAIT_OBJECT_0)
            goto Child;
    }

    /* Registration */
    ZeroMemory(&Register, sizeof(Register));
    Success = PipeIo(Pipe, FALSE, &Register, sizeof(Register), &Bytes);
    ok(Success && Bytes == sizeof(Register) && Register.Tag == CRASH_TAG_REGISTER,
       "registration read: %d, %lu bytes, error %lu\n", Success, Bytes, GetLastError());
    if (!Success || Bytes != sizeof(Register))
        goto Child;
    ok(Register.ProcessId == ProcessInfo.dwProcessId, "registration from pid %lu, child is %lu\n",
       Register.ProcessId, ProcessInfo.dwProcessId);
    PointersAddress = (ULONG_PTR)Register.ExceptionPointers;

    Success = DuplicateHandle(GetCurrentProcess(), DumpRequest, ChildProcess, &Remote[0],
                              EVENT_MODIFY_STATE, FALSE, 0) &&
              DuplicateHandle(GetCurrentProcess(), DumpGenerated, ChildProcess, &Remote[1],
                              SYNCHRONIZE, FALSE, 0) &&
              DuplicateHandle(GetCurrentProcess(), ServerAlive, ChildProcess, &Remote[2],
                              SYNCHRONIZE, FALSE, 0);
    ok(Success, "DuplicateHandle into the child failed with %lu\n", GetLastError());
    if (!Success)
        goto Child;

    ZeroMemory(&Reply, sizeof(Reply));
    Reply.Tag = CRASH_TAG_REPLY;
    Reply.DumpRequest = (ULONG_PTR)Remote[0];
    Reply.DumpGenerated = (ULONG_PTR)Remote[1];
    Reply.ServerAlive = (ULONG_PTR)Remote[2];
    Success = PipeIo(Pipe, TRUE, &Reply, sizeof(Reply), &Bytes);
    ok(Success && Bytes == sizeof(Reply), "reply write: %d, %lu bytes, error %lu\n",
       Success, Bytes, GetLastError());

    ZeroMemory(&Ack, sizeof(Ack));
    Success = PipeIo(Pipe, FALSE, &Ack, sizeof(Ack), &Bytes);
    ok(Success && Bytes == sizeof(Ack) && Ack.Tag == CRASH_TAG_ACK,
       "ack read: %d, %lu bytes, tag 0x%lx, error %lu\n", Success, Bytes, Ack.Tag, GetLastError());

    /* The crash: the child's filter asks for a dump */
    Wait[0] = DumpRequest;
    Wait[1] = ChildProcess;
    WaitResult = WaitForMultipleObjects(2, Wait, FALSE, 60000);
    Requested = (WaitResult == WAIT_OBJECT_0);
    ok(Requested, "the child's filter never asked for a dump (wait %lu)\n", WaitResult);
    if (Requested)
    {
        EXCEPTION_POINTERS *RemotePointers = NULL;

        Success = ReadProcessMemory(ChildProcess, (PVOID)PointersAddress, &RemotePointers,
                                    sizeof(RemotePointers), &Read) &&
                  ReadProcessMemory(ChildProcess, RemotePointers, &Pointers,
                                    sizeof(Pointers), &Read) &&
                  ReadProcessMemory(ChildProcess, Pointers.ExceptionRecord, &Record,
                                    sizeof(Record), &Read);
        ok(Success, "reading the child's exception failed with %lu\n", GetLastError());
        if (Success)
        {
            /* int3 without a kernel debugger; the NULL write after it with one */
            ok(Record.ExceptionCode == STATUS_BREAKPOINT ||
               Record.ExceptionCode == STATUS_ACCESS_VIOLATION,
               "the filter got exception 0x%08lx\n", Record.ExceptionCode);
            ExitCode = Record.ExceptionCode;
        }
        SetEvent(DumpGenerated);
    }

Child:
    WaitResult = WaitForSingleObject(ChildProcess, 30000);
    ok(WaitResult == WAIT_OBJECT_0, "the child did not exit (hard-error box?)\n");
    if (WaitResult != WAIT_OBJECT_0)
    {
        TerminateProcess(ChildProcess, 1);
        WaitForSingleObject(ChildProcess, 10000);
    }
    else
    {
        DWORD ChildExit = 0;

        GetExitCodeProcess(ChildProcess, &ChildExit);
        if (Requested)
            ok(ChildExit == ExitCode, "the child exited with 0x%08lx, expected 0x%08lx\n",
               ChildExit, ExitCode);
        else
            ok(0, "the child exited with 0x%08lx before asking for a dump\n", ChildExit);
    }

Cleanup:
    if (ChildProcess)
        CloseHandle(ChildProcess);
    CloseHandle(Overlapped.hEvent);
    ReleaseMutex(ServerAlive);
    CloseHandle(ServerAlive);
    CloseHandle(DumpGenerated);
    CloseHandle(DumpRequest);
    CloseHandle(Pipe);
}

START_TEST(CrashHelperPipe)
{
    char **argv;
    int argc;

    argc = winetest_get_mainargs(&argv);
    if (argc >= 3)
    {
        if (!strcmp(argv[2], "fastfail"))
            RunFastFailChild();
        else
            RunChild(argv[2]);
        return;
    }
    RunHelper();
    Test_FastFail();
}
