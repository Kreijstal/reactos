/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the registers a debugger sets while a thread is stopped at a breakpoint
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#if defined(_M_AMD64) || defined(_M_IX86)

/* int3, 3 * nop, int3 */
static const BYTE Code[] = { 0xCC, 0x90, 0x90, 0x90, 0xCC };

static void Child(void)
{
    PVOID Memory = VirtualAlloc(NULL, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);

    if (!Memory)
        ExitProcess(1);
    CopyMemory(Memory, Code, sizeof(Code));
    ((void (*)(void))Memory)();
}

static const struct
{
    PCSTR Name;
    ULONG Offset;
} Registers[] =
{
#define REG(x) { #x, FIELD_OFFSET(CONTEXT, x) }
#ifdef _M_AMD64
    REG(Rax), REG(Rbx), REG(Rcx), REG(Rdx), REG(Rsi), REG(Rdi), REG(Rbp),
    REG(R8), REG(R9), REG(R10), REG(R11), REG(R12), REG(R13), REG(R14), REG(R15),
    REG(Xmm0), REG(Xmm1), REG(Xmm2), REG(Xmm3), REG(Xmm4), REG(Xmm5), REG(Xmm6), REG(Xmm7),
    REG(Xmm8), REG(Xmm9), REG(Xmm10), REG(Xmm11), REG(Xmm12), REG(Xmm13), REG(Xmm14), REG(Xmm15),
#else
    REG(Eax), REG(Ebx), REG(Ecx), REG(Edx), REG(Esi), REG(Edi), REG(Ebp),
#endif
#undef REG
};

static PULONG_PTR Register(PCONTEXT Context, int i)
{
    return (PULONG_PTR)((PBYTE)Context + Registers[i].Offset);
}

static void Test_Registers(void)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 50];
    STARTUPINFOW Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Info;
    DEBUG_EVENT Event;
    CONTEXT Context;
    BYTE Buffer[sizeof(Code)];
    PBYTE Address, First = NULL;
    BOOL Ret, Done = FALSE;
    DWORD Status;
    int i;

    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    _snwprintf(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" DebugSetContext child", Path);
    Ret = CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, DEBUG_ONLY_THIS_PROCESS,
                         NULL, NULL, &Startup, &Info);
    ok(Ret, "CreateProcess failed: %lu\n", GetLastError());
    if (!Ret)
        return;

    while (!Done)
    {
        if (!WaitForDebugEvent(&Event, 10000))
        {
            ok(0, "No event: %lu\n", GetLastError());
            break;
        }

        Status = DBG_CONTINUE;
        switch (Event.dwDebugEventCode)
        {
            case CREATE_PROCESS_DEBUG_EVENT:
                CloseHandle(Event.u.CreateProcessInfo.hFile);
                break;

            case LOAD_DLL_DEBUG_EVENT:
                CloseHandle(Event.u.LoadDll.hFile);
                break;

            case EXIT_PROCESS_DEBUG_EVENT:
                ok(0, "The process ended\n");
                Done = TRUE;
                break;

            case EXCEPTION_DEBUG_EVENT:
                Address = Event.u.Exception.ExceptionRecord.ExceptionAddress;
                if (Event.u.Exception.ExceptionRecord.ExceptionCode != EXCEPTION_BREAKPOINT)
                {
                    ok(0, "Exception 0x%lx at %p\n",
                       Event.u.Exception.ExceptionRecord.ExceptionCode, Address);
                    Done = TRUE;
                    break;
                }

                ZeroMemory(&Context, sizeof(Context));
                Context.ContextFlags = CONTEXT_FULL;
                if (!First)
                {
                    /* Not ours: the one of the loader */
                    if (!ReadProcessMemory(Info.hProcess, Address, Buffer, sizeof(Buffer), NULL) ||
                        memcmp(Buffer, Code, sizeof(Code)))
                    {
                        break;
                    }

                    First = Address;
                    ok(GetThreadContext(Info.hThread, &Context), "Error %lu\n", GetLastError());
                    for (i = 0; i < ARRAYSIZE(Registers); i++)
                        *Register(&Context, i) = 0x1000 + i;
                    ok(SetThreadContext(Info.hThread, &Context), "Error %lu\n", GetLastError());
                }
                else
                {
                    /* The thread ran with the new registers */
                    ok(Address == First + 4, "Breakpoint at %p, expected %p\n", Address, First + 4);
                    ok(GetThreadContext(Info.hThread, &Context), "Error %lu\n", GetLastError());
                    for (i = 0; i < ARRAYSIZE(Registers); i++)
                    {
                        ok(*Register(&Context, i) == 0x1000 + i, "%s is %p, expected %x\n",
                           Registers[i].Name, (PVOID)*Register(&Context, i), 0x1000 + i);
                    }
                    Done = TRUE;
                }
                break;
        }

        if (Done)
            TerminateProcess(Info.hProcess, 0);
        ContinueDebugEvent(Event.dwProcessId, Event.dwThreadId, Status);
    }

    TerminateProcess(Info.hProcess, 0);
    DebugActiveProcessStop(Info.dwProcessId);
    WaitForSingleObject(Info.hProcess, 5000);
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
}

#endif

START_TEST(DebugSetContext)
{
#if defined(_M_AMD64) || defined(_M_IX86)
    if (wcsstr(GetCommandLineW(), L" child"))
    {
        Child();
        return;
    }

    Test_Registers();
#else
    skip("Not implemented for this processor\n");
#endif
}
