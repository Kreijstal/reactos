/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     What a child process of the same kind has when it is created
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <ndk/psfuncs.h>

typedef BOOL (WINAPI *PFN_INITIALIZE)(PVOID, DWORD, DWORD, PSIZE_T);
typedef BOOL (WINAPI *PFN_UPDATE)(PVOID, DWORD, DWORD_PTR, PVOID, SIZE_T, PVOID, PSIZE_T);
typedef VOID (WINAPI *PFN_DELETE)(PVOID);

BOOL WINAPI GetNumaProcessorNode(UCHAR Processor, PUCHAR NodeNumber);

/* STARTUPINFOEXW is not there for NT 5.2 */
typedef struct
{
    STARTUPINFOW StartupInfo;
    PVOID AttributeList;
} STARTUP_INFO_EX;

#define EXTENDED_STARTUP 0x00080000 /* EXTENDED_STARTUPINFO_PRESENT */
#define HANDLE_LIST 0x00020002 /* PROC_THREAD_ATTRIBUTE_HANDLE_LIST */

/* Result: 1 = the first handle is there, 2 = the second one, 4 = debugger seen */
static VOID ChildMain(int argc, char **argv)
{
    DWORD Result = 0, Flags;

    /* Tell that we run, and wait for the end */
    if (argc > 4)
    {
        SetEvent(UlongToHandle(strtoul(argv[2], NULL, 16)));
        WaitForSingleObject(UlongToHandle(strtoul(argv[3], NULL, 16)), 20000);
        ExitProcess(0);
    }

    if (GetHandleInformation(UlongToHandle(strtoul(argv[2], NULL, 16)), &Flags))
        Result |= 1;
    if (argc > 3 && GetHandleInformation(UlongToHandle(strtoul(argv[3], NULL, 16)), &Flags))
        Result |= 2;
    if (IsDebuggerPresent())
        Result |= 4;
    ExitProcess(Result);
}

static BOOL StartChildEx(DWORD CreationFlags, PCWSTR More, HANDLE First, HANDLE Second, STARTUPINFOW *StartupInfo, PROCESS_INFORMATION *Info)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 100];
    BOOL Success;

    GetModuleFileNameW(NULL, Path, _countof(Path));
    StringCchPrintfW(CommandLine, _countof(CommandLine), L"\"%s\" ChildProcess %lx %lx%s",
                     Path, HandleToUlong(First), HandleToUlong(Second), More);
    Success = CreateProcessW(Path, CommandLine, NULL, NULL, TRUE, CreationFlags, NULL, NULL, StartupInfo, Info);
    ok(Success, "CreateProcessW failed, error %lu\n", GetLastError());
    return Success;
}

static BOOL StartChild(DWORD CreationFlags, HANDLE First, HANDLE Second, STARTUPINFOW *StartupInfo, PROCESS_INFORMATION *Info)
{
    return StartChildEx(CreationFlags, L"", First, Second, StartupInfo, Info);
}

static VOID TestSuspended(VOID)
{
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION Info;
    PROCESS_BASIC_INFORMATION Basic;
    THREAD_BASIC_INFORMATION Thread;
    PPEB Own = NtCurrentPeb();
    NTSTATUS Status;
    PEB Peb;
    TEB Teb;

    if (!StartChild(CREATE_SUSPENDED, NULL, NULL, &StartupInfo, &Info))
        return;

    Status = NtQueryInformationProcess(Info.hProcess, ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
    ok(Status == STATUS_SUCCESS, "Status 0x%lx\n", Status);
    memset(&Peb, 0xCC, sizeof(Peb));
    ok(ReadProcessMemory(Info.hProcess, Basic.PebBaseAddress, &Peb, sizeof(Peb), NULL),
       "Can't read the PEB, error %lu\n", GetLastError());
    ok(Peb.ImageBaseAddress == Own->ImageBaseAddress, "Image at %p, expected %p\n", Peb.ImageBaseAddress, Own->ImageBaseAddress);
    ok(Peb.OSMajorVersion == Own->OSMajorVersion, "Major version %lu\n", Peb.OSMajorVersion);
    ok(Peb.OSBuildNumber == Own->OSBuildNumber, "Build %u\n", Peb.OSBuildNumber);
    ok(Peb.NumberOfProcessors == Own->NumberOfProcessors, "%lu processors\n", Peb.NumberOfProcessors);
    ok(Peb.HeapSegmentReserve == Own->HeapSegmentReserve, "HeapSegmentReserve %Iu\n", Peb.HeapSegmentReserve);
    ok(Peb.SessionId == Own->SessionId, "Session %lu\n", Peb.SessionId);
    ok(Peb.Ldr == NULL, "Ldr %p\n", Peb.Ldr);

    Status = NtQueryInformationThread(Info.hThread, ThreadBasicInformation, &Thread, sizeof(Thread), NULL);
    ok(Status == STATUS_SUCCESS, "Status 0x%lx\n", Status);
    memset(&Teb, 0xCC, sizeof(Teb));
    ok(ReadProcessMemory(Info.hProcess, Thread.TebBaseAddress, &Teb, sizeof(Teb), NULL),
       "Can't read the TEB, error %lu\n", GetLastError());
    ok(Teb.ProcessEnvironmentBlock == Basic.PebBaseAddress, "PEB %p, expected %p\n",
       Teb.ProcessEnvironmentBlock, Basic.PebBaseAddress);
    ok(HandleToUlong(Teb.ClientId.UniqueProcess) == Info.dwProcessId, "Process %lx, expected %lx\n",
       HandleToUlong(Teb.ClientId.UniqueProcess), Info.dwProcessId);
    ok(HandleToUlong(Teb.ClientId.UniqueThread) == Info.dwThreadId, "Thread %lx, expected %lx\n",
       HandleToUlong(Teb.ClientId.UniqueThread), Info.dwThreadId);

    ok(GetProcessVersion(Info.dwProcessId) == GetProcessVersion(0), "Version 0x%lx, expected 0x%lx\n",
       GetProcessVersion(Info.dwProcessId), GetProcessVersion(0));

    TerminateProcess(Info.hProcess, 0);
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
}

static VOID TestHandleList(VOID)
{
    HMODULE Kernel32 = GetModuleHandleW(L"kernel32.dll");
    PFN_INITIALIZE pInitialize = (PFN_INITIALIZE)GetProcAddress(Kernel32, "InitializeProcThreadAttributeList");
    PFN_UPDATE pUpdate = (PFN_UPDATE)GetProcAddress(Kernel32, "UpdateProcThreadAttribute");
    PFN_DELETE pDelete = (PFN_DELETE)GetProcAddress(Kernel32, "DeleteProcThreadAttributeList");
    SECURITY_ATTRIBUTES Inherit = { sizeof(Inherit), NULL, TRUE };
    STARTUP_INFO_EX StartupInfo;
    PROCESS_INFORMATION Info;
    PVOID ArbitraryUserPointer;
    HANDLE Listed, Other;
    DWORD ExitCode;
    SIZE_T Size = 0;

    if (!pInitialize || !pUpdate || !pDelete)
    {
        skip("No process attributes\n");
        return;
    }

    Listed = CreateEventW(&Inherit, FALSE, FALSE, NULL);
    Other = CreateEventW(&Inherit, FALSE, FALSE, NULL);

    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.StartupInfo.cb = sizeof(StartupInfo);
    pInitialize(NULL, 1, 0, &Size);
    StartupInfo.AttributeList = HeapAlloc(GetProcessHeap(), 0, Size);
    ok(pInitialize(StartupInfo.AttributeList, 1, 0, &Size), "Error %lu\n", GetLastError());
    ok(pUpdate(StartupInfo.AttributeList, 0, HANDLE_LIST, &Listed, sizeof(Listed), NULL, NULL), "Error %lu\n", GetLastError());

    ArbitraryUserPointer = NtCurrentTeb()->NtTib.ArbitraryUserPointer;
    if (StartChild(EXTENDED_STARTUP, Listed, Other, &StartupInfo.StartupInfo, &Info))
    {
        ok(WaitForSingleObject(Info.hProcess, 30000) == WAIT_OBJECT_0, "The child did not end\n");
        ExitCode = 0xDEAD;
        GetExitCodeProcess(Info.hProcess, &ExitCode);
        ok(ExitCode == 1, "The child has the handles 0x%lx, expected only the listed one\n", ExitCode);
        CloseHandle(Info.hThread);
        CloseHandle(Info.hProcess);
    }
    ok(NtCurrentTeb()->NtTib.ArbitraryUserPointer == ArbitraryUserPointer, "ArbitraryUserPointer was changed to %p\n",
       NtCurrentTeb()->NtTib.ArbitraryUserPointer);

    pDelete(StartupInfo.AttributeList);
    HeapFree(GetProcessHeap(), 0, StartupInfo.AttributeList);
    CloseHandle(Listed);
    CloseHandle(Other);
}

static VOID TestDebugged(VOID)
{
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION Info;
    DEBUG_EVENT Event;
    DWORD ExitCode = 0xDEAD, Status, Breakpoints = 0;

    if (!StartChild(DEBUG_ONLY_THIS_PROCESS, NULL, NULL, &StartupInfo, &Info))
        return;

    while (WaitForDebugEvent(&Event, 30000))
    {
        Status = DBG_CONTINUE;
        if (Event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT)
            ExitCode = Event.u.ExitProcess.dwExitCode;
        else if (Event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT)
        {
            if (Event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT)
                Breakpoints++;
            else
                Status = DBG_EXCEPTION_NOT_HANDLED;
        }
        ContinueDebugEvent(Event.dwProcessId, Event.dwThreadId, Status);
        if (Event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT)
            break;
    }
    ok(ExitCode == 4, "Exit code 0x%lx, the child did not see the debugger\n", ExitCode);
    ok(Breakpoints == 1, "%lu breakpoints at the start\n", Breakpoints);
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
}

/* A debugger that comes later is told about the DLLs which are there */
static VOID TestAttach(VOID)
{
    SECURITY_ATTRIBUTES Inherit = { sizeof(Inherit), NULL, TRUE };
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION Info;
    HANDLE Running = CreateEventW(&Inherit, FALSE, FALSE, NULL);
    HANDLE End = CreateEventW(&Inherit, FALSE, FALSE, NULL);
    PVOID FirstDll = NULL, Kernel32 = GetModuleHandleW(L"kernel32.dll");
    DWORD Dlls = 0, Breakpoints = 0;
    BOOL Kernel32Seen = FALSE, Ended = FALSE;
    DEBUG_EVENT Event;

    if (!StartChildEx(0, L" wait", Running, End, &StartupInfo, &Info))
        return;
    ok(WaitForSingleObject(Running, 20000) == WAIT_OBJECT_0, "The child does not run\n");
    ok(DebugActiveProcess(Info.dwProcessId), "DebugActiveProcess failed, error %lu\n", GetLastError());

    while (!Ended && WaitForDebugEvent(&Event, 15000))
    {
        if (Event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT)
        {
            if (Dlls++ == 0)
                FirstDll = Event.u.LoadDll.lpBaseOfDll;
            if (Event.u.LoadDll.lpBaseOfDll == Kernel32)
                Kernel32Seen = TRUE;
            CloseHandle(Event.u.LoadDll.hFile);
        }
        else if (Event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT)
        {
            Breakpoints++;
            SetEvent(End);
        }
        else if (Event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT)
        {
            Ended = TRUE;
        }
        ContinueDebugEvent(Event.dwProcessId, Event.dwThreadId, DBG_CONTINUE);
    }
    ok(Ended, "The child did not end\n");
    ok(Breakpoints == 1, "%lu breakpoints\n", Breakpoints);
    ok(FirstDll == GetModuleHandleW(L"ntdll.dll"), "%lu DLLs, the first one at %p\n", Dlls, FirstDll);
    ok(Kernel32Seen, "kernel32.dll was not reported\n");

    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
    CloseHandle(Running);
    CloseHandle(End);
}

START_TEST(ChildProcess)
{
    char **argv;
    int argc = winetest_get_mainargs(&argv);
    UCHAR Node = 0xFF;

    if (argc > 2)
        ChildMain(argc, argv);

    TestSuspended();
    TestHandleList();
    TestDebugged();
    TestAttach();

    ok(GetNumaProcessorNode(0, &Node), "GetNumaProcessorNode failed, error %lu\n", GetLastError());
    ok(Node == 0, "Node %u\n", Node);
}
