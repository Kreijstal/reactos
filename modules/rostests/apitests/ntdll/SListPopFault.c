/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for an interlocked pop of an entry that was just freed
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#if defined(_M_AMD64) || defined(_M_IX86)

/*
 * RtlInterlockedPopEntrySList reads the header and then the Next pointer of the
 * first entry. If another thread pops this entry and frees its memory in
 * between, the read faults, and the kernel restarts the operation.
 *
 * ntdll exports the address of this read. Send a thread right there, with an
 * outdated header in its registers.
 */

static volatile LONG Faults;
static volatile LONG ThreadRuns;
static PVOID FaultLabel;

#ifdef _M_AMD64
#define ProgramCounter(Context) ((Context)->Rip)
#else
#define ProgramCounter(Context) ((Context)->Eip)
#endif

static
LONG
WINAPI
FaultHandler(
    _In_ PEXCEPTION_POINTERS Pointers)
{
    if (ProgramCounter(Pointers->ContextRecord) != (ULONG_PTR)FaultLabel)
        return EXCEPTION_CONTINUE_SEARCH;
    InterlockedIncrement(&Faults);
    ExitThread(Pointers->ExceptionRecord->ExceptionCode);
    return EXCEPTION_CONTINUE_SEARCH;
}

static
DWORD
WINAPI
DummyThread(
    _In_ PVOID Parameter)
{
    /* Only code of this function runs when the thread is suspended */
    for (;;)
        ThreadRuns = 1;
    return 0;
}

/* Runs a pop that has read OldHeader, whose first entry is OldEntry */
static
VOID
RunPop(
    _In_ PSLIST_HEADER ListHead,
    _In_ const SLIST_HEADER *OldHeader,
    _In_ PVOID OldEntry)
{
    DECLSPEC_ALIGN(16) CONTEXT Context;
    HANDLE Thread;
    DWORD Wait;
#ifdef _M_IX86
    ULONG *Stack;
#endif

    ThreadRuns = 0;
    Thread = CreateThread(NULL, 0, DummyThread, NULL, 0, NULL);
    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (Thread == NULL)
        return;
    for (Wait = 0; !ThreadRuns && Wait < 10000; Wait += 10)
        Sleep(10);
    ok(ThreadRuns, "The thread does not run\n");
    SuspendThread(Thread);

    Context.ContextFlags = CONTEXT_FULL;
    ok(GetThreadContext(Thread, &Context), "GetThreadContext failed: %lu\n", GetLastError());
#ifdef _M_AMD64
    Context.Rip = (DWORD64)FaultLabel;
    Context.R8 = (DWORD64)ListHead;
    Context.R9 = (DWORD64)OldEntry;
    Context.Rax = OldHeader->Alignment;
    Context.Rdx = OldHeader->Region;

    /* Return to the start of RtlExitUserThread, with the stack of a call there */
    Context.Rsp = (Context.Rsp - 0x100) & ~(DWORD64)0xF;
    *(PVOID *)Context.Rsp = (PVOID)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlExitUserThread");
#else
    Context.Eip = (ULONG)FaultLabel;
    Context.Eax = (ULONG)OldEntry;
    Context.Edx = (ULONG)(OldHeader->Alignment >> 32);
    Context.Ecx = Context.Edx - 1;
    Context.Ebp = (ULONG)ListHead;

    /* The saved ebp and ebx, the return address and the argument */
    Stack = (ULONG *)((Context.Esp - 0x100) & ~0xF);
    Stack[0] = 0;
    Stack[1] = 0;
    Stack[2] = (ULONG)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlExitUserThread");
    Stack[3] = (ULONG)ListHead;
    Stack[4] = 0;
    Stack[5] = 0;
    Context.Esp = (ULONG)Stack;
#endif
    ok(SetThreadContext(Thread, &Context), "SetThreadContext failed: %lu\n", GetLastError());

    ResumeThread(Thread);
    Wait = WaitForSingleObject(Thread, 10000);
    ok(Wait == WAIT_OBJECT_0, "The thread did not end: %lu\n", Wait);
    if (Wait != WAIT_OBJECT_0)
        TerminateThread(Thread, 0);
    CloseHandle(Thread);
}

START_TEST(SListPopFault)
{
    DECLSPEC_ALIGN(16) SLIST_HEADER ListHead, OldHeader;
    DECLSPEC_ALIGN(16) SLIST_ENTRY Entries[2];
    PSLIST_ENTRY Freed;
    PVOID Handler;

#ifdef _M_AMD64
    if (!IsProcessorFeaturePresent(PF_COMPARE_EXCHANGE128))
    {
        skip("No cmpxchg16b\n");
        return;
    }
#endif

    FaultLabel = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "ExpInterlockedPopEntrySListFault");
    ok(FaultLabel != NULL, "No ExpInterlockedPopEntrySListFault\n");
    if (FaultLabel == NULL)
        return;

    /* The registers below are those of this instruction */
#ifdef _M_AMD64
    if (memcmp(FaultLabel, "\x49\x8B\x09", 3) != 0)
    {
        skip("Another instruction than mov rcx, [r9]\n");
        return;
    }
#else
    if (memcmp(FaultLabel, "\x8B\x18\xF0\x0F\xC7\x4D\x00", 7) != 0)
    {
        skip("Other instructions than mov ebx, [eax] and lock cmpxchg8b [ebp]\n");
        return;
    }
#endif

    Handler = AddVectoredExceptionHandler(TRUE, FaultHandler);
    ok(Handler != NULL, "AddVectoredExceptionHandler failed\n");

    /* The first entry is popped and freed after the header was read */
    RtlInitializeSListHead(&ListHead);
    RtlInterlockedPushEntrySList(&ListHead, &Entries[0]);
    RtlInterlockedPushEntrySList(&ListHead, &Entries[1]);
    Freed = VirtualAlloc(NULL, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    ok(Freed != NULL, "VirtualAlloc failed\n");
    if (Freed == NULL)
        return;
    RtlInterlockedPushEntrySList(&ListHead, Freed);
    OldHeader = ListHead;
    ok(RtlInterlockedPopEntrySList(&ListHead) == Freed, "Wrong entry\n");
    VirtualFree(Freed, 0, MEM_RELEASE);

    RunPop(&ListHead, &OldHeader, Freed);
    ok(Faults == 0, "The fault was reported to the program\n");
    ok(RtlQueryDepthSList(&ListHead) == 1, "Depth %u\n", RtlQueryDepthSList(&ListHead));
    ok(RtlFirstEntrySList(&ListHead) == &Entries[0], "First entry %p\n", RtlFirstEntrySList(&ListHead));

    /* The same with a list that is empty by now */
    RtlInitializeSListHead(&ListHead);
    Faults = 0;
    RunPop(&ListHead, &OldHeader, Freed);
    ok(Faults == 0, "The fault was reported to the program\n");
    ok(RtlQueryDepthSList(&ListHead) == 0, "Depth %u\n", RtlQueryDepthSList(&ListHead));

    /* If the header is still the same, the entry is bad, and the program must know */
    Faults = 0;
    RunPop(&OldHeader, &OldHeader, Freed);
    ok(Faults == 1, "%ld faults\n", Faults);

    RemoveVectoredExceptionHandler(Handler);
}

#else

START_TEST(SListPopFault)
{
    skip("This test is only for x86 and amd64\n");
}

#endif
