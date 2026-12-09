/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Get and set the context of a thread that has not run yet
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * A sandbox broker reads the context of the main thread of the process it
 * starts suspended, changes some registers and writes it back. What it reads
 * must be what the thread starts with: written back unchanged, the thread
 * runs as if nothing happened.
 */

#include "precomp.h"

static DWORD WINAPI Start(PVOID Parameter)
{
    return (DWORD)(ULONG_PTR)Parameter;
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
#endif

        /* Written back unchanged, the thread runs as it would have */
        ok(SetThreadContext(Thread, &Context), "SetThreadContext failed: %lu\n", GetLastError());
        ResumeThread(Thread);
        ok(WaitForSingleObject(Thread, 10000) == WAIT_OBJECT_0, "The thread did not finish\n");
        GetExitCodeThread(Thread, &ExitCode);
        ok(ExitCode == i + 7, "Exit code %lu, expected %lu\n", ExitCode, i + 7);
        CloseHandle(Thread);
    }
}
