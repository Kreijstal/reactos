/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the user stack guard page when the next page cannot be committed
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

/*
 * A thread runs on a stack whose guard page is the lowest page of its
 * reservation, with free address space below it down to the deallocation
 * stack. Touching the guard page cannot move the guard page down: the memory
 * manager must raise STATUS_STACK_OVERFLOW (not crash), and set the stack limit
 * to the guarantee region below the faulting page, as Windows 8.1 does.
 */

#define STACK_PAGES     64
#define FREE_PAGES      16
#define GUARANTEE_PAGES 8

typedef struct _GUARD_TEST
{
    PUCHAR GuardPage;
    PVOID DeallocationStack;
    LONG Hits;
    NTSTATUS Code;
    PVOID StackLimitAfterFault;
    LONG HitsAfterSecondTouch;
} GUARD_TEST, *PGUARD_TEST;

static PGUARD_TEST CurrentTest;

static
LONG
NTAPI
GuardVectoredHandler(
    _In_ PEXCEPTION_POINTERS ExceptionInfo)
{
    PEXCEPTION_RECORD Record = ExceptionInfo->ExceptionRecord;

    if (!CurrentTest ||
        Record->NumberParameters < 2 ||
        (PUCHAR)Record->ExceptionInformation[1] < CurrentTest->GuardPage ||
        (PUCHAR)Record->ExceptionInformation[1] >= CurrentTest->GuardPage + PAGE_SIZE)
    {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    CurrentTest->Code = Record->ExceptionCode;
    InterlockedIncrement(&CurrentTest->Hits);
    return EXCEPTION_CONTINUE_EXECUTION;
}

static
VOID
NTAPI
GuardThread(
    _In_ PVOID Parameter)
{
    PGUARD_TEST Test = Parameter;
    PTEB Teb = NtCurrentTeb();

    Teb->GuaranteedStackBytes = GUARANTEE_PAGES * PAGE_SIZE;

    /* The first touch hits the guard page, the stack cannot grow */
    *(volatile UCHAR *)(Test->GuardPage + 16) = 1;
    Test->StackLimitAfterFault = Teb->NtTib.StackLimit;

    /* The guard is gone: the second touch does not fault */
    *(volatile UCHAR *)(Test->GuardPage + 32) = 2;
    Test->HitsAfterSecondTouch = Test->Hits;

    NtTerminateThread(NtCurrentThread(), STATUS_SUCCESS);
}

static
NTSTATUS
CreateThreadOnStack(
    _In_ PVOID StackBase,
    _In_ PVOID StackLimit,
    _In_ PVOID AllocatedStackBase,
    _In_ PVOID Parameter,
    _Out_ PHANDLE ThreadHandle)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    INITIAL_TEB InitialTeb;
    CLIENT_ID ClientId;
    CONTEXT Context;

    RtlZeroMemory(&InitialTeb, sizeof(InitialTeb));
    InitialTeb.StackBase = StackBase;
    InitialTeb.StackLimit = StackLimit;
    InitialTeb.AllocatedStackBase = AllocatedStackBase;

    RtlZeroMemory(&Context, sizeof(Context));
    RtlCaptureContext(&Context);
    Context.ContextFlags = CONTEXT_FULL;
#if defined(_M_AMD64)
    /* As after a call: RSP + 8 is 16-byte aligned, home space above it */
    Context.Rsp = (ULONG_PTR)StackBase - 0x28;
    Context.Rip = (ULONG_PTR)GuardThread;
    Context.Rcx = (ULONG_PTR)Parameter;
#elif defined(_M_IX86)
    Context.Esp = (ULONG_PTR)StackBase - 16;
    ((PULONG_PTR)Context.Esp)[0] = 0; /* Return address */
    ((PULONG_PTR)Context.Esp)[1] = (ULONG_PTR)Parameter;
    Context.Eip = (ULONG_PTR)GuardThread;
#else
    return STATUS_NOT_SUPPORTED;
#endif

    InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, NULL);
    return NtCreateThread(ThreadHandle,
                          THREAD_ALL_ACCESS,
                          &ObjectAttributes,
                          NtCurrentProcess(),
                          &ClientId,
                          &Context,
                          &InitialTeb,
                          FALSE);
}

static
VOID
TestGuardPageCannotMove(VOID)
{
    PVOID Base = NULL, Handler;
    PUCHAR Low, Stack;
    SIZE_T Size;
    NTSTATUS Status;
    HANDLE Thread;
    GUARD_TEST Test;
    MEMORY_BASIC_INFORMATION Info;
    ULONG OldProtect;

    /* Find a free range, release it and reserve only its upper part */
    Size = (FREE_PAGES + STACK_PAGES) * PAGE_SIZE;
    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, MEM_RESERVE, PAGE_NOACCESS);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    Low = Base;
    Size = 0;
    Status = NtFreeVirtualMemory(NtCurrentProcess(), &Base, &Size, MEM_RELEASE);
    ok_ntstatus(Status, STATUS_SUCCESS);

    Base = Low + FREE_PAGES * PAGE_SIZE;
    Size = STACK_PAGES * PAGE_SIZE;
    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(Status) || Base != Low + FREE_PAGES * PAGE_SIZE)
    {
        skip("Could not reserve the stack at %p: 0x%lx\n", Low + FREE_PAGES * PAGE_SIZE, Status);
        return;
    }
    Stack = Base;

    /* The guard page is the lowest page of the reservation */
    Base = Stack;
    Size = PAGE_SIZE;
    Status = NtProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, PAGE_READWRITE | PAGE_GUARD, &OldProtect);
    ok_ntstatus(Status, STATUS_SUCCESS);

    RtlZeroMemory(&Test, sizeof(Test));
    Test.GuardPage = Stack;
    Test.DeallocationStack = Low;
    CurrentTest = &Test;
    Handler = RtlAddVectoredExceptionHandler(TRUE, GuardVectoredHandler);
    ok(Handler != NULL, "RtlAddVectoredExceptionHandler failed\n");

    Status = CreateThreadOnStack(Stack + STACK_PAGES * PAGE_SIZE,
                                 Stack + PAGE_SIZE,
                                 Low,
                                 &Test,
                                 &Thread);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Status = NtWaitForSingleObject(Thread, FALSE, NULL);
        ok_ntstatus(Status, STATUS_SUCCESS);
        NtClose(Thread);

        ok_long(Test.Hits, 1);
        ok_hex(Test.Code, STATUS_STACK_OVERFLOW);
        ok_long(Test.HitsAfterSecondTouch, 1);
        ok_ptr(Test.StackLimitAfterFault, Stack - GUARANTEE_PAGES * PAGE_SIZE);

        /* The guard bit is gone, nothing was committed below the guard page */
        Status = NtQueryVirtualMemory(NtCurrentProcess(), Stack, MemoryBasicInformation, &Info, sizeof(Info), NULL);
        ok_ntstatus(Status, STATUS_SUCCESS);
        ok_hex(Info.State, MEM_COMMIT);
        ok_hex(Info.Protect, PAGE_READWRITE);
        Status = NtQueryVirtualMemory(NtCurrentProcess(), Stack - PAGE_SIZE, MemoryBasicInformation, &Info, sizeof(Info), NULL);
        ok_ntstatus(Status, STATUS_SUCCESS);
        ok_hex(Info.State, MEM_FREE);
    }

    if (Handler)
        RtlRemoveVectoredExceptionHandler(Handler);
    CurrentTest = NULL;

    Base = Stack;
    Size = 0;
    Status = NtFreeVirtualMemory(NtCurrentProcess(), &Base, &Size, MEM_RELEASE);
    ok_ntstatus(Status, STATUS_SUCCESS);
}

START_TEST(UserStackGuardPage)
{
    TestGuardPageCannotMove();
}
