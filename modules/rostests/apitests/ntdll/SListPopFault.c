/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for an interlocked pop of an entry that was just freed
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#ifdef _M_AMD64

/*
 * RtlInterlockedPopEntrySList reads the header and then the Next pointer of the
 * first entry. If another thread pops this entry and frees its memory in
 * between, the read faults, and the kernel restarts the operation.
 *
 * ntdll exports the address of this read. Start a thread right there, with an
 * outdated header in its registers.
 */

static volatile LONG Faults;
static PVOID FaultLabel;

static
LONG
WINAPI
FaultHandler(
    _In_ PEXCEPTION_POINTERS Pointers)
{
    if (Pointers->ContextRecord->Rip != (DWORD64)FaultLabel)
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

    Thread = CreateThread(NULL, 0, DummyThread, NULL, CREATE_SUSPENDED, NULL);
    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (Thread == NULL)
        return;

    Context.ContextFlags = CONTEXT_FULL;
    ok(GetThreadContext(Thread, &Context), "GetThreadContext failed: %lu\n", GetLastError());
    Context.Rip = (DWORD64)FaultLabel;
    Context.R8 = (DWORD64)ListHead;
    Context.R9 = (DWORD64)OldEntry;
    Context.Rax = OldHeader->Alignment;
    Context.Rdx = OldHeader->Region;

    /* Return to the start of RtlExitUserThread, with the stack of a call there */
    Context.Rsp = (Context.Rsp - 0x100) & ~(DWORD64)0xF;
    *(PVOID *)Context.Rsp = (PVOID)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlExitUserThread");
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

    if (!IsProcessorFeaturePresent(PF_COMPARE_EXCHANGE128))
    {
        skip("No cmpxchg16b\n");
        return;
    }

    FaultLabel = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "ExpInterlockedPopEntrySListFault");
    ok(FaultLabel != NULL, "No ExpInterlockedPopEntrySListFault\n");
    if (FaultLabel == NULL)
        return;

    /* The registers below are those of this instruction */
    if (memcmp(FaultLabel, "\x49\x8B\x09", 3) != 0)
    {
        skip("Another instruction than mov rcx, [r9]\n");
        return;
    }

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
    skip("This test is only for amd64\n");
}

#endif
