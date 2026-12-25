/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     User APCs are delivered on the way out of an exception trap
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Windows' KiExceptionExit delivers pending user APCs when an exception trap
 * (int3, #UD, ...) returns to user mode, so a thread that was terminated
 * while its exception was being dispatched dies before any of its handlers
 * run.
 *
 * The test debugs a child of itself. The child registers a vectored handler
 * and executes int3 or ud2. When the first-chance exception reaches the
 * debugger, the thread is in kernel mode inside the exception dispatch: the
 * test terminates it there and continues with DBG_EXCEPTION_NOT_HANDLED. The
 * termination is a user APC pending on the trap exit, which then must not
 * reach user mode: the vectored handler records in shared memory that it
 * ran, spins for a while without a system call, and resumes after the faulting
 * instruction. A control run without the termination proves the handler runs.
 */

#include "precomp.h"

#define CHILD_EXIT_CODE   0x55
#define TERMINATE_CODE    0x7777
#define WARMUP_CODE       0xE0000001

typedef struct _TRAP_SHARED
{
    volatile LONG VehRan;
    volatile LONG AfterTrap;
} TRAP_SHARED, *PTRAP_SHARED;

static PTRAP_SHARED ChildShared;

/* The size of the breakpoint and of the undefined instruction */
#if defined(_M_ARM64)
#define BREAKPOINT_SIZE 4
#define UNDEFINED_SIZE 4
#ifdef _MSC_VER
#define RAISE_UNDEFINED() __udf(0)
#else
#define RAISE_UNDEFINED() __asm__ __volatile__("udf #0")
#endif
#else
#define BREAKPOINT_SIZE 1
#define UNDEFINED_SIZE 2
#define RAISE_UNDEFINED() __ud2()
#endif

/* What the handler skips */
static ULONG_PTR ChildSkip;

static
LONG
CALLBACK
ChildVectoredHandler(PEXCEPTION_POINTERS ExceptionInfo)
{
    volatile ULONG Spin;

    /* The warm-up exception: just continue after RaiseException */
    if (ExceptionInfo->ExceptionRecord->ExceptionCode == WARMUP_CODE)
        return EXCEPTION_CONTINUE_EXECUTION;

    ChildShared->VehRan = 1;

    /* Long enough for a pending termination to show up at the next syscall,
       not at this trap exit, if this handler is reached at all. */
    for (Spin = 0; Spin < 200000000; Spin++)
        ;

#if defined(_M_AMD64)
    ExceptionInfo->ContextRecord->Rip = (ULONG_PTR)ExceptionInfo->ExceptionRecord->ExceptionAddress + ChildSkip;
#elif defined(_M_ARM64)
    ExceptionInfo->ContextRecord->Pc = (ULONG_PTR)ExceptionInfo->ExceptionRecord->ExceptionAddress + ChildSkip;
#else
    ExceptionInfo->ContextRecord->Eip = (ULONG_PTR)ExceptionInfo->ExceptionRecord->ExceptionAddress + ChildSkip;
#endif
    return EXCEPTION_CONTINUE_EXECUTION;
}

static
VOID
RunChild(PCSTR Mode, PCSTR SharedHandle)
{
    HANDLE Mapping = (HANDLE)(ULONG_PTR)strtoul(SharedHandle, NULL, 16);

    ChildShared = MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, sizeof(*ChildShared));
    if (!ChildShared)
        ExitProcess(1);
    ChildShared->VehRan = 0;
    AddVectoredExceptionHandler(1, ChildVectoredHandler);

    /* Fault in everything between the trap exit and the handler (ntdll's
       dispatcher, the handler list, this handler, the stack, the shared page
       written above): a page fault on that path delivers the pending
       termination on its own trap exit and would hide a missing delivery on
       the int3 / ud2 one. */
    RaiseException(WARMUP_CODE, 0, 0, NULL);

    if (!strcmp(Mode, "int3"))
    {
        ChildSkip = BREAKPOINT_SIZE;
        __debugbreak();
    }
    else
    {
        ChildSkip = UNDEFINED_SIZE;
        RAISE_UNDEFINED();
    }

    ChildShared->AfterTrap = 1;
    ExitProcess(CHILD_EXIT_CODE);
}

static
VOID
RunDebugger(PCSTR Mode, DWORD ExpectedCode, BOOL Terminate)
{
    CHAR FileName[MAX_PATH], CommandLine[MAX_PATH + 64];
    STARTUPINFOA StartupInfo;
    PROCESS_INFORMATION ProcessInfo;
    SECURITY_ATTRIBUTES Sa = { sizeof(Sa), NULL, TRUE };
    HANDLE Mapping, MainThread = NULL;
    PTRAP_SHARED Shared;
    PIMAGE_NT_HEADERS NtHeaders;
    ULONG_PTR ImageBase = 0, ImageSize;
    DEBUG_EVENT Event;
    DWORD Status, ExitCode = 0;
    BOOL Exited = FALSE, Killed = FALSE;
    ULONG Trapped = 0;

    NtHeaders = (PIMAGE_NT_HEADERS)((PUCHAR)GetModuleHandleA(NULL) +
                                    ((PIMAGE_DOS_HEADER)GetModuleHandleA(NULL))->e_lfanew);
    ImageSize = NtHeaders->OptionalHeader.SizeOfImage;

    Mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, &Sa, PAGE_READWRITE, 0, sizeof(*Shared), NULL);
    ok(Mapping != NULL, "CreateFileMapping failed with %lu\n", GetLastError());
    if (!Mapping)
        return;
    Shared = MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, sizeof(*Shared));
    ok(Shared != NULL, "MapViewOfFile failed with %lu\n", GetLastError());
    if (!Shared)
    {
        CloseHandle(Mapping);
        return;
    }

    GetModuleFileNameA(NULL, FileName, sizeof(FileName));
    StringCbPrintfA(CommandLine, sizeof(CommandLine), "\"%s\" TrapExitApc %s %Ix",
                    FileName, Mode, (ULONG_PTR)Mapping);
    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    if (!CreateProcessA(FileName, CommandLine, NULL, NULL, TRUE, DEBUG_ONLY_THIS_PROCESS,
                        NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        ok(0, "CreateProcess failed with %lu\n", GetLastError());
        UnmapViewOfFile(Shared);
        CloseHandle(Mapping);
        return;
    }

    while (!Exited)
    {
        if (!WaitForDebugEvent(&Event, 30000))
        {
            ok(0, "%s: no debug event for 30 s (child stuck in user mode)\n", Mode);
            if (Killed)
                break;
            TerminateProcess(ProcessInfo.hProcess, 1);
            Killed = TRUE;
            continue;
        }

        Status = DBG_CONTINUE;
        switch (Event.dwDebugEventCode)
        {
            case CREATE_PROCESS_DEBUG_EVENT:
                ImageBase = (ULONG_PTR)Event.u.CreateProcessInfo.lpBaseOfImage;
                MainThread = Event.u.CreateProcessInfo.hThread;
                if (Event.u.CreateProcessInfo.hFile)
                    CloseHandle(Event.u.CreateProcessInfo.hFile);
                break;

            case LOAD_DLL_DEBUG_EVENT:
                if (Event.u.LoadDll.hFile)
                    CloseHandle(Event.u.LoadDll.hFile);
                break;

            case EXCEPTION_DEBUG_EVENT:
            {
                PEXCEPTION_RECORD Record = &Event.u.Exception.ExceptionRecord;
                ULONG_PTR Address = (ULONG_PTR)Record->ExceptionAddress;

                if (Address >= ImageBase && Address < ImageBase + ImageSize &&
                    Record->ExceptionCode == ExpectedCode)
                {
                    /* The child's own trap, first chance: it is in kernel
                       mode, inside the exception dispatch. */
                    Trapped++;
                    ok(Event.u.Exception.dwFirstChance, "%s: second chance\n", Mode);
                    if (Terminate && Trapped == 1)
                    {
                        ok(TerminateThread(MainThread, TERMINATE_CODE),
                           "%s: TerminateThread failed with %lu\n", Mode, GetLastError());
                    }
                    Status = DBG_EXCEPTION_NOT_HANDLED;
                }
                else if (Record->ExceptionCode != EXCEPTION_BREAKPOINT)
                {
                    Status = DBG_EXCEPTION_NOT_HANDLED;
                }
                break;
            }

            case EXIT_PROCESS_DEBUG_EVENT:
                ExitCode = Event.u.ExitProcess.dwExitCode;
                Exited = TRUE;
                break;
        }

        ContinueDebugEvent(Event.dwProcessId, Event.dwThreadId, Status);
    }

    ok(Trapped == 1, "%s: the child trapped %lu times, expected once\n", Mode, Trapped);
    if (Terminate)
    {
        ok(Shared->VehRan == 0,
           "%s: the vectored handler ran: the termination was not delivered on the trap exit\n", Mode);
        ok(Shared->AfterTrap == 0, "%s: the child ran past the trap\n", Mode);
        ok(ExitCode == TERMINATE_CODE, "%s: exit code 0x%lx, expected 0x%x\n",
           Mode, ExitCode, TERMINATE_CODE);
    }
    else
    {
        ok(Shared->VehRan == 1, "%s: the vectored handler did not run\n", Mode);
        ok(Shared->AfterTrap == 1, "%s: the child did not resume after the trap\n", Mode);
        ok(ExitCode == CHILD_EXIT_CODE, "%s: exit code 0x%lx, expected 0x%x\n",
           Mode, ExitCode, CHILD_EXIT_CODE);
    }

    WaitForSingleObject(ProcessInfo.hProcess, 10000);
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
    UnmapViewOfFile(Shared);
    CloseHandle(Mapping);
}

START_TEST(TrapExitApc)
{
    char **argv;
    int argc;

    argc = winetest_get_mainargs(&argv);
    if (argc >= 4)
    {
        RunChild(argv[2], argv[3]);
        return;
    }

    RunDebugger("int3", EXCEPTION_BREAKPOINT, FALSE);
    RunDebugger("ud2", EXCEPTION_ILLEGAL_INSTRUCTION, FALSE);
    RunDebugger("int3", EXCEPTION_BREAKPOINT, TRUE);
    RunDebugger("ud2", EXCEPTION_ILLEGAL_INSTRUCTION, TRUE);
}
