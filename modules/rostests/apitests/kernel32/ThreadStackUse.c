/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     LGPL-2.0-or-later (https://spdx.org/licenses/LGPL-2.0-or-later)
 * PURPOSE:     Test that nothing of a waiting thread is below its stack pointer
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#ifdef _M_IX86
#define STACK_POINTER(Context) ((Context).Esp)
#elif defined(_M_AMD64)
#define STACK_POINTER(Context) ((Context).Rsp)
#endif

#ifdef STACK_POINTER

typedef struct
{
    BOOL Alertable;
    HANDLE Event;
    LONG ApcCount;
    DWORD WaitResult;
    DWORD Exception;
    ULONG Sum;
} THREAD_DATA;

static VOID NTAPI CountApc(ULONG_PTR Parameter)
{
    THREAD_DATA *Data = (THREAD_DATA *)Parameter;
    volatile UCHAR Buffer[1024];

    /* Use stack, and make system calls */
    FillMemory((PVOID)Buffer, sizeof(Buffer), 0x55);
    Sleep(1);
    if (Buffer[1023] == 0x55)
        Data->ApcCount++;
}

/* Lets the stack grow page by page, with a system call on every level */
static ULONG UseStack(ULONG Depth)
{
    volatile UCHAR Buffer[2048];

    Buffer[0] = (UCHAR)Depth;
    Sleep(0);
    if (Depth)
        return UseStack(Depth - 1) + (Buffer[0] == (UCHAR)Depth);
    return 0;
}

static DWORD WINAPI WaitThread(LPVOID Parameter)
{
    THREAD_DATA *Data = Parameter;

    do
        Data->WaitResult = WaitForSingleObjectEx(Data->Event, 20000, Data->Alertable);
    while (Data->WaitResult == WAIT_IO_COMPLETION);

    _SEH2_TRY
    {
        RaiseException(0xE0001234, 0, 0, NULL);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Data->Exception = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    Data->Sum = UseStack(200);
    return 0x1234;
}

static void TestWaitingThread(BOOL Alertable)
{
    THREAD_DATA Data = { Alertable };
    CONTEXT Context;
    UCHAR Garbage[2048], Check[2048];
    SIZE_T Done;
    HANDLE Thread;
    DWORD ExitCode = 0;
    int i;

    Data.Event = CreateEventW(NULL, TRUE, FALSE, NULL);
    Thread = CreateThread(NULL, 0, WaitThread, &Data, 0, NULL);
    ok(Thread != NULL, "CreateThread failed, error %lu\n", GetLastError());
    if (!Thread)
    {
        CloseHandle(Data.Event);
        return;
    }
    Sleep(300);

    FillMemory(Garbage, sizeof(Garbage), 0xCC);
    for (i = 0; i < 5; i++)
    {
        ok_long(SuspendThread(Thread), 0);
        Context.ContextFlags = CONTEXT_CONTROL;
        ok(GetThreadContext(Thread, &Context), "GetThreadContext failed, error %lu\n", GetLastError());
        ok(WriteProcessMemory(GetCurrentProcess(),
                              (PUCHAR)STACK_POINTER(Context) - sizeof(Garbage),
                              Garbage,
                              sizeof(Garbage),
                              &Done),
           "WriteProcessMemory failed, error %lu\n", GetLastError());
        if (Alertable)
            ok(QueueUserAPC(CountApc, Thread, (ULONG_PTR)&Data), "QueueUserAPC failed\n");
        ok_long(ResumeThread(Thread), 1);
        Sleep(100);

        /* A thread that waits does not use what is below its stack pointer */
        if (!Alertable)
        {
            ok(ReadProcessMemory(GetCurrentProcess(),
                                 (PUCHAR)STACK_POINTER(Context) - sizeof(Check),
                                 Check,
                                 sizeof(Check),
                                 &Done),
               "ReadProcessMemory failed, error %lu\n", GetLastError());
            ok(!memcmp(Check, Garbage, sizeof(Check)), "The thread used the memory\n");
        }
    }

    SetEvent(Data.Event);
    ok_long(WaitForSingleObject(Thread, 20000), WAIT_OBJECT_0);
    ok(GetExitCodeThread(Thread, &ExitCode), "GetExitCodeThread failed, error %lu\n", GetLastError());
    ok_hex(ExitCode, 0x1234);
    ok_long(Data.WaitResult, WAIT_OBJECT_0);
    ok_long(Data.ApcCount, Alertable ? 5 : 0);
    ok_hex(Data.Exception, 0xE0001234);
    ok_long(Data.Sum, 200);

    CloseHandle(Thread);
    CloseHandle(Data.Event);
}

#endif

START_TEST(ThreadStackUse)
{
#ifdef STACK_POINTER
    TestWaitingThread(FALSE);
    TestWaitingThread(TRUE);
#else
    skip("Not for this architecture\n");
#endif
}
