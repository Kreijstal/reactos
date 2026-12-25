/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for the NtSetContextThread API
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#if defined(_M_IX86) || defined(_M_AMD64)

static
VOID
NTAPI
NeverCalled(VOID)
{
    ok(FALSE, "NeverCalled was called\n");
}

static
DWORD
WINAPI
ReturnThread(PVOID Parameter)
{
    return PtrToUlong(Parameter);
}

/*
 * A debugger may put anything in the debug registers of a context. The bits
 * the processor does not define must not reach the registers: on amd64, bits
 * 32-63 of DR6 and DR7 raise a #GP when they are loaded.
 */
static
void
Test_DebugRegisters(void)
{
    CONTEXT Context;
    HANDLE Thread;
    NTSTATUS Status;
    DWORD ExitCode, Wait;

    Thread = CreateThread(NULL, 0, ReturnThread, UlongToPtr(0x1234), CREATE_SUSPENDED, NULL);
    ok(Thread != NULL, "CreateThread failed with %lu\n", GetLastError());
    if (!Thread)
        return;

    RtlZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    Status = NtGetContextThread(Thread, &Context);
    ok_hex(Status, STATUS_SUCCESS);

    /* Arm an execute breakpoint that never triggers, with junk in the upper bits */
    Context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    Context.Dr0 = (ULONG_PTR)NeverCalled;
    Context.Dr6 = (ULONG_PTR)~0;
    Context.Dr7 = (ULONG_PTR)~0 & ~(ULONG_PTR)0xFFFFFFFE;
    Status = NtSetContextThread(Thread, &Context);
    ok_hex(Status, STATUS_SUCCESS);

    RtlZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    Status = NtGetContextThread(Thread, &Context);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Context.Dr0 == (ULONG_PTR)NeverCalled, "Dr0 is %p\n", (PVOID)Context.Dr0);
    ok((ULONG)Context.Dr7 & 1, "Dr7 is %p\n", (PVOID)Context.Dr7);
#ifdef _M_AMD64
    ok((Context.Dr6 >> 32) == 0, "Dr6 is %p\n", (PVOID)Context.Dr6);
    ok((Context.Dr7 >> 32) == 0, "Dr7 is %p\n", (PVOID)Context.Dr7);
#endif

    /* The thread returns to user mode with the debug registers loaded */
    ResumeThread(Thread);
    Wait = WaitForSingleObject(Thread, 10000);
    ok_long(Wait, WAIT_OBJECT_0);
    ok(GetExitCodeThread(Thread, &ExitCode), "GetExitCodeThread failed with %lu\n", GetLastError());
    ok_long(ExitCode, 0x1234);
    CloseHandle(Thread);
}

#endif /* _M_IX86 || _M_AMD64 */

START_TEST(NtSetContextThread)
{
#if defined(_M_IX86) || defined(_M_AMD64)
    Test_DebugRegisters();
#else
    skip("DR6 and DR7 are x86 registers\n");
#endif
}
