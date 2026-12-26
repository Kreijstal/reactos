/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Get and set the context of a thread that has not run yet
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * A sandbox broker reads the context of the main thread of the process it
 * starts suspended, changes some registers and writes it back. What it reads
 * must be what the thread starts with: written back unchanged, the thread
 * runs as if nothing happened. With another start routine or another program
 * counter, it starts there.
 */

#include "precomp.h"

static DWORD WINAPI Start(PVOID Parameter)
{
    return (DWORD)(ULONG_PTR)Parameter;
}

static DWORD WINAPI OtherStart(PVOID Parameter)
{
    return (DWORD)(ULONG_PTR)Parameter + 100;
}

static VOID WINAPI Elsewhere(ULONG_PTR Value)
{
    ExitThread((DWORD)Value + 1000);
}

/* A new thread with a changed context: its exit code */
static DWORD RunChanged(ULONG Flags, BOOL OtherCounter)
{
    CONTEXT Context;
    HANDLE Thread;
    DWORD ExitCode = 0;

    Thread = CreateThread(NULL, 0, Start, (PVOID)7, CREATE_SUSPENDED, NULL);
    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (!Thread)
        return 0;

    ZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = CONTEXT_FULL;
    ok(GetThreadContext(Thread, &Context), "GetThreadContext failed: %lu\n", GetLastError());

#ifdef _M_AMD64
    if (OtherCounter)
    {
        Context.Rip = (ULONG_PTR)Elsewhere;
        Context.Rsp = ((Context.Rsp - 0x100) & ~(ULONG_PTR)0xF) - 8;
        Context.Rcx = 7;
    }
    else
    {
        Context.Rcx = (ULONG_PTR)OtherStart;
    }
#elif defined(_M_IX86)
    if (OtherCounter)
    {
        Context.Eip = (ULONG_PTR)Elsewhere;
        Context.Esp = (Context.Esp - 0x100) & ~0xF;
        ((ULONG *)Context.Esp)[0] = 0;
        ((ULONG *)Context.Esp)[1] = 7;
    }
    else
    {
        Context.Eax = (ULONG_PTR)OtherStart;
    }
#endif

    Context.ContextFlags = Flags;
    ok(SetThreadContext(Thread, &Context), "SetThreadContext failed: %lu\n", GetLastError());
    ResumeThread(Thread);
    ok(WaitForSingleObject(Thread, 10000) == WAIT_OBJECT_0, "The thread did not finish\n");
    GetExitCodeThread(Thread, &ExitCode);
    CloseHandle(Thread);
    return ExitCode;
}

START_TEST(NewThreadContext)
{
    ULONG i;

    for (i = 0; i < 20; i++)
    {
        CONTEXT Context;
        HANDLE Thread;
        DWORD ExitCode = 0;
#ifdef _M_AMD64
        MEMORY_BASIC_INFORMATION Memory;
#endif

        Thread = CreateThread(NULL, 0, Start, (PVOID)(ULONG_PTR)(i + 7), CREATE_SUSPENDED, NULL);
        ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
        if (!Thread)
            continue;

        ZeroMemory(&Context, sizeof(Context));
        Context.ContextFlags = CONTEXT_FULL;
        ok(GetThreadContext(Thread, &Context), "GetThreadContext failed: %lu\n", GetLastError());

#ifdef _M_AMD64
        /* The stack pointer is in the stack, not past its top */
        ok(VirtualQuery((PVOID)Context.Rsp, &Memory, sizeof(Memory)) == sizeof(Memory),
           "VirtualQuery failed: %lu\n", GetLastError());
        ok(Memory.State == MEM_COMMIT, "Rsp %p is not in committed stack (state 0x%lx)\n",
           (PVOID)Context.Rsp, Memory.State);
        ok(Context.Rdx == i + 7, "Rdx %p, expected the start parameter\n", (PVOID)Context.Rdx);
#elif defined(_M_IX86)
        ok(Context.Eax == (ULONG_PTR)Start, "Eax 0x%lx, expected the start routine %p\n",
           Context.Eax, Start);
        ok(Context.Ebx == i + 7, "Ebx 0x%lx, expected the start parameter\n", Context.Ebx);
#endif

        /* Written back unchanged, the thread runs as it would have */
        ok(SetThreadContext(Thread, &Context), "SetThreadContext failed: %lu\n", GetLastError());
        ResumeThread(Thread);
        ok(WaitForSingleObject(Thread, 10000) == WAIT_OBJECT_0, "The thread did not finish\n");
        GetExitCodeThread(Thread, &ExitCode);
        ok(ExitCode == i + 7, "Exit code %lu, expected %lu\n", ExitCode, i + 7);
        CloseHandle(Thread);
    }

#if defined(_M_AMD64) || defined(_M_IX86)
    ok_int(RunChanged(CONTEXT_FULL, FALSE), 107);
    ok_int(RunChanged(CONTEXT_INTEGER, FALSE), 107);
    ok_int(RunChanged(CONTEXT_FULL, TRUE), 1007);
#ifdef _M_IX86
    /* The argument is on the stack */
    ok_int(RunChanged(CONTEXT_CONTROL, TRUE), 1007);
#endif
#endif
}
