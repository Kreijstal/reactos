/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     LGPL-2.0-or-later (https://spdx.org/licenses/LGPL-2.0-or-later)
 * PURPOSE:     Test that the user mode stack of a thread is freed when the thread ends
 * COPYRIGHT:   Copyright 2026 Kreijstal (rainb@tfwno.gf)
 */

#include "precomp.h"

typedef enum
{
    EndByReturn,
    EndByExitThread,
    EndByTerminateThread
} THREAD_END;

typedef struct
{
    THREAD_END End;
    HANDLE Ready;
    PVOID StackAllocation;
} THREAD_DATA;

static DWORD WINAPI StackThread(LPVOID Parameter)
{
    THREAD_DATA *Data = Parameter;
    MEMORY_BASIC_INFORMATION Info;

    if (VirtualQuery(&Info, &Info, sizeof(Info)))
        Data->StackAllocation = Info.AllocationBase;
    SetEvent(Data->Ready);

    if (Data->End == EndByTerminateThread)
        Sleep(INFINITE);
    if (Data->End == EndByExitThread)
        ExitThread(1);
    return 1;
}

static void TestStackIsFreed(THREAD_END End, BOOL ExpectFreed)
{
    THREAD_DATA Data = { End, NULL, NULL };
    MEMORY_BASIC_INFORMATION Info;
    HANDLE Thread;

    Data.Ready = CreateEventW(NULL, FALSE, FALSE, NULL);
    Thread = CreateThread(NULL, 0, StackThread, &Data, 0, NULL);
    ok(Thread != NULL, "End %d: CreateThread failed, error %lu\n", End, GetLastError());
    if (!Thread)
    {
        CloseHandle(Data.Ready);
        return;
    }

    ok_long(WaitForSingleObject(Data.Ready, 10000), WAIT_OBJECT_0);
    if (End == EndByTerminateThread)
        ok(TerminateThread(Thread, 1), "TerminateThread failed, error %lu\n", GetLastError());
    ok_long(WaitForSingleObject(Thread, 10000), WAIT_OBJECT_0);

    ok(Data.StackAllocation != NULL, "End %d: no stack\n", End);
    ok(VirtualQuery(Data.StackAllocation, &Info, sizeof(Info)) != 0,
       "End %d: VirtualQuery failed, error %lu\n", End, GetLastError());
    ok(Info.State == (ExpectFreed ? MEM_FREE : MEM_RESERVE),
       "End %d: the stack at %p has the state 0x%lx\n", End, Data.StackAllocation, Info.State);

    CloseHandle(Thread);
    CloseHandle(Data.Ready);
}

static DWORD WINAPI EmptyThread(LPVOID Parameter)
{
    return 0;
}

static SIZE_T GetPrivateMemory(void)
{
    MEMORY_BASIC_INFORMATION Info;
    PCHAR Address = NULL;
    SIZE_T Size = 0;

    while (VirtualQuery(Address, &Info, sizeof(Info)))
    {
        if (Info.State != MEM_FREE && Info.Type == MEM_PRIVATE)
            Size += Info.RegionSize;
        Address = (PCHAR)Info.BaseAddress + Info.RegionSize;
    }
    return Size;
}

static void TestManyThreads(void)
{
    SIZE_T Before, After;
    HANDLE Thread;
    int i;

    Before = GetPrivateMemory();
    for (i = 0; i < 500; i++)
    {
        Thread = CreateThread(NULL, 0, EmptyThread, NULL, 0, NULL);
        if (!Thread)
            break;
        WaitForSingleObject(Thread, INFINITE);
        CloseHandle(Thread);
    }
    ok(i == 500, "CreateThread %d failed, error %lu\n", i, GetLastError());
    After = GetPrivateMemory();

    /* Some of it may stay allocated in caches, but not a stack for every thread */
    ok(After < Before + 16 * 1024 * 1024,
       "%d ended threads left %Iu KB behind\n", i, (After - Before) / 1024);
}

static SIZE_T GetCommittedMemory(void)
{
    MEMORY_BASIC_INFORMATION Info;
    PCHAR Address = NULL;
    SIZE_T Size = 0;

    while (VirtualQuery(Address, &Info, sizeof(Info)))
    {
        if (Info.State == MEM_COMMIT && Info.Type == MEM_PRIVATE)
            Size += Info.RegionSize;
        Address = (PCHAR)Info.BaseAddress + Info.RegionSize;
    }
    return Size;
}

/* The small blocks of a thread are freed too. A WoW64 process sees those of the
 * 64-bit side as well. */
static void TestThreadBlocks(void)
{
    SIZE_T Before = 0, After;
    HANDLE Thread;
    int i;

    for (i = 0; i < 2500; i++)
    {
        /* The first threads fill the caches */
        if (i == 500)
            Before = GetCommittedMemory();
        Thread = CreateThread(NULL, 0, EmptyThread, NULL, 0, NULL);
        if (!Thread)
            break;
        WaitForSingleObject(Thread, INFINITE);
        CloseHandle(Thread);
    }
    ok(i == 2500, "CreateThread %d failed, error %lu\n", i, GetLastError());
    After = GetCommittedMemory();
    ok(After < Before + 512 * 1024, "2000 ended threads left %Iu KB behind\n", (After - Before) / 1024);
}

static LONG EndDuringAttach;

/* Ends a thread before the loader is done with it. The thread owns the loader
 * lock here, which nobody could get again without the release. */
static VOID NTAPI AttachCallback(PVOID Module, DWORD Reason, PVOID Reserved)
{
    PRTL_CRITICAL_SECTION LoaderLock;

    if (Reason != DLL_THREAD_ATTACH || !EndDuringAttach)
        return;

    LoaderLock = NtCurrentTeb()->ProcessEnvironmentBlock->LoaderLock;
    while (LoaderLock->OwningThread == NtCurrentTeb()->ClientId.UniqueThread)
        RtlLeaveCriticalSection(LoaderLock);
    ExitThread(5);
}

#ifdef _MSC_VER
#pragma section(".CRT$XLB", long, read)
__declspec(allocate(".CRT$XLB"))
#else
__attribute__((section(".CRT$XLB"), used))
#endif
PIMAGE_TLS_CALLBACK ThreadStackFreeTlsCallback = AttachCallback;

static void TestEndDuringAttach(void)
{
    SIZE_T Before = 0, After;
    HANDLE Thread;
    DWORD ExitCode = 0;
    int i;

    EndDuringAttach = TRUE;
    for (i = 0; i < 2500; i++)
    {
        if (i == 500)
            Before = GetCommittedMemory();
        Thread = CreateThread(NULL, 0, EmptyThread, NULL, 0, NULL);
        if (!Thread)
            break;
        if (WaitForSingleObject(Thread, 10000) != WAIT_OBJECT_0)
        {
            CloseHandle(Thread);
            break;
        }
        GetExitCodeThread(Thread, &ExitCode);
        CloseHandle(Thread);
        if (ExitCode != 5)
            break;
    }
    EndDuringAttach = FALSE;
    ok(i == 2500, "Thread %d did not end in the callback, exit code %lu, error %lu\n",
       i, ExitCode, GetLastError());
    After = GetCommittedMemory();
    ok(After < Before + 512 * 1024, "2000 threads left %Iu KB behind\n", (After - Before) / 1024);
}

static PVOID FirstFiber, FirstStack, SecondStack;

static PVOID GetStackAllocation(void)
{
    MEMORY_BASIC_INFORMATION Info;

    return VirtualQuery(&Info, &Info, sizeof(Info)) ? Info.AllocationBase : NULL;
}

static VOID WINAPI SecondFiberRoutine(LPVOID Parameter)
{
    SecondStack = GetStackAllocation();
    ExitThread(1);
}

static DWORD WINAPI FiberThread(LPVOID Parameter)
{
    PVOID Fiber;

    FirstStack = GetStackAllocation();
    FirstFiber = ConvertThreadToFiber(NULL);
    Fiber = CreateFiber(0, SecondFiberRoutine, NULL);
    if (FirstFiber && Fiber)
        SwitchToFiber(Fiber);
    return 0;
}

/* A thread that ends in another fiber loses the stack of that one, not its first stack */
static void TestFiber(void)
{
    MEMORY_BASIC_INFORMATION Info;
    HANDLE Thread;

    Thread = CreateThread(NULL, 0, FiberThread, NULL, 0, NULL);
    ok(Thread != NULL, "CreateThread failed, error %lu\n", GetLastError());
    if (!Thread)
        return;
    ok_long(WaitForSingleObject(Thread, 10000), WAIT_OBJECT_0);
    CloseHandle(Thread);

    ok(FirstStack != NULL && SecondStack != NULL && FirstStack != SecondStack,
       "Wrong stacks: %p, %p\n", FirstStack, SecondStack);
    if (!FirstStack || !SecondStack)
        return;

    ok(VirtualQuery(SecondStack, &Info, sizeof(Info)) != 0, "VirtualQuery failed\n");
    ok(Info.State == MEM_FREE, "The stack of the last fiber has the state 0x%lx\n", Info.State);
    ok(VirtualQuery(FirstStack, &Info, sizeof(Info)) != 0, "VirtualQuery failed\n");
    ok(Info.State != MEM_FREE, "The stack of the first fiber is gone\n");

    if (Info.State != MEM_FREE)
    {
        DeleteFiber(FirstFiber);
        ok(VirtualQuery(FirstStack, &Info, sizeof(Info)) != 0, "VirtualQuery failed\n");
        ok(Info.State == MEM_FREE, "The stack of the deleted fiber has the state 0x%lx\n", Info.State);
    }
}

#ifdef _WIN64
static VOID WINAPI EmptyFiber(LPVOID Parameter)
{
}

/* A stack that can not be committed does not stay reserved */
static void TestFailedCommit(void)
{
    static const struct { SIZE_T Commit, Reserve; } Sizes[] =
    {
        { 0xE0000000, 0xF0000000 },
        { (SIZE_T)1 << 36, (SIZE_T)1 << 37 },
    };
    NTSTATUS (NTAPI *pRtlCreateUserStack)(SIZE_T, SIZE_T, ULONG, SIZE_T, SIZE_T, PINITIAL_TEB);
    INITIAL_TEB InitialTeb;
    SIZE_T Before, After;
    LPVOID Fiber;
    NTSTATUS Status;
    int i;

    for (i = 0; i < _countof(Sizes); i++)
    {
        Before = GetPrivateMemory();
        Fiber = CreateFiberEx(Sizes[i].Commit, Sizes[i].Reserve, 0, EmptyFiber, NULL);
        /* A big computer can commit the smaller one */
        ok(Fiber == NULL || i == 0, "There is a fiber with a committed stack of 64 GB\n");
        if (Fiber)
            DeleteFiber(Fiber);
        else
            ok_long(GetLastError(), ERROR_COMMITMENT_LIMIT);
        After = GetPrivateMemory();
        ok(After < Before + 16 * 1024 * 1024, "Size %d: CreateFiberEx left %Iu MB behind\n",
           i, (After - Before) >> 20);
    }

    pRtlCreateUserStack = (PVOID)GetProcAddress(GetModuleHandleW(L"ntdll"), "RtlCreateUserStack");
    if (!pRtlCreateUserStack)
    {
        skip("No RtlCreateUserStack\n");
        return;
    }
    Before = GetPrivateMemory();
    Status = pRtlCreateUserStack(Sizes[1].Commit, Sizes[1].Reserve, 0, 0x1000, 0x10000, &InitialTeb);
    ok(!NT_SUCCESS(Status), "There is a committed stack of 64 GB\n");
    After = GetPrivateMemory();
    ok(After < Before + 16 * 1024 * 1024, "RtlCreateUserStack left %Iu MB behind\n", (After - Before) >> 20);
}
#endif

START_TEST(ThreadStackFree)
{
    TestStackIsFreed(EndByReturn, TRUE);
    TestStackIsFreed(EndByExitThread, TRUE);
    /* Up to Windows Server 2003 this leaked the stack */
    TestStackIsFreed(EndByTerminateThread, GetNTVersion() >= _WIN32_WINNT_VISTA);
    TestFiber();
    TestManyThreads();
    TestThreadBlocks();
#ifdef _WIN64
    TestFailedCommit();
#endif
    TestEndDuringAttach();
}
