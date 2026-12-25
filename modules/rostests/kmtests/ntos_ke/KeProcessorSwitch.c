/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a system thread has the same address space and the same identity on every processor
 * COPYRIGHT:   Copyright 2026 Kreijstal (rainb@tfwno.gf)
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

#define TEST_SECONDS        10
#define THREADS_PER_CPU     3
#define MAX_THREADS         32

static volatile LONG WrongThread;
static volatile LONG Switches;
static ULONGLONG EndTime;

/* Every processor writes to one page and must find what the others wrote */
static
VOID
NTAPI
AddressSpaceThread(
    _In_ PVOID Context)
{
    volatile ULONG *Page;
    PVOID Base;
    SIZE_T Size;
    NTSTATUS Status;
    ULONG First, Cpu, i, Count = KeNumberProcessors;

    UNREFERENCED_PARAMETER(Context);

    ok(PsGetCurrentProcess() == PsInitialSystemProcess, "Not in the system process\n");

    /* Each processor is once the one that touches the new page first */
    for (First = 0; First < Count; First++)
    {
        KeSetSystemAffinityThread(AFFINITY_MASK(First));

        Base = NULL;
        Size = PAGE_SIZE;
        Status = ZwAllocateVirtualMemory(ZwCurrentProcess(),
                                         &Base,
                                         0,
                                         &Size,
                                         MEM_RESERVE | MEM_COMMIT,
                                         PAGE_READWRITE);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            break;

        Page = Base;
        for (i = 0; i < Count; i++)
        {
            Cpu = (First + i) % Count;
            KeSetSystemAffinityThread(AFFINITY_MASK(Cpu));
            ok(KeGetCurrentProcessorNumber() == Cpu, "Not on processor %lu\n", Cpu);
            Page[Cpu] = 0x1000 + Cpu;
        }

        for (Cpu = 0; Cpu < Count; Cpu++)
        {
            KeSetSystemAffinityThread(AFFINITY_MASK(Cpu));
            for (i = 0; i < Count; i++)
            {
                ok(Page[i] == 0x1000 + i,
                   "First %lu: processor %lu reads 0x%lx from processor %lu\n",
                   First, Cpu, Page[i], i);
            }
        }

        KeSetSystemAffinityThread(AFFINITY_MASK(First));
        Size = 0;
        Status = ZwFreeVirtualMemory(ZwCurrentProcess(), &Base, &Size, MEM_RELEASE);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }

    KeRevertToUserAffinityThread();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
LONG
MoveInFilter(
    _In_ ULONG Processor)
{
    KeSetSystemAffinityThread(AFFINITY_MASK(Processor));
    return EXCEPTION_EXECUTE_HANDLER;
}

/* A thread that changes the processor while an exception is handled stays there */
static
VOID
TestException(VOID)
{
    ULONG Count = KeNumberProcessors, From, Filter, Unwind, Handled = 0;

    for (From = 0; From < Count; From++)
    {
        Filter = (From + 1) % Count;
        Unwind = (From + 2) % Count;

        KeSetSystemAffinityThread(AFFINITY_MASK(From));
        _SEH2_TRY
        {
            ExRaiseStatus(STATUS_ACCESS_VIOLATION);
        }
        _SEH2_EXCEPT(MoveInFilter(Filter))
        {
            Handled++;
        }
        _SEH2_END;
        ok(KeGetCurrentProcessorNumber() == Filter,
           "On processor %lu, expected %lu\n", KeGetCurrentProcessorNumber(), Filter);

        KeSetSystemAffinityThread(AFFINITY_MASK(Filter));
        _SEH2_TRY
        {
            _SEH2_TRY
            {
                ExRaiseStatus(STATUS_ACCESS_VIOLATION);
            }
            _SEH2_FINALLY
            {
                KeSetSystemAffinityThread(AFFINITY_MASK(Unwind));
            }
            _SEH2_END;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Handled++;
        }
        _SEH2_END;
        ok(KeGetCurrentProcessorNumber() == Unwind,
           "On processor %lu, expected %lu\n", KeGetCurrentProcessorNumber(), Unwind);
    }

    KeRevertToUserAffinityThread();
    ok_eq_ulong(Handled, 2 * Count);
}

/* More threads than processors, so they move around while they ask who they are */
static
VOID
NTAPI
CurrentThreadThread(
    _In_ PVOID Context)
{
    PKTHREAD Thread = KeGetCurrentThread();
    ULONG Processor = KeGetCurrentProcessorNumber(), Now, i;

    UNREFERENCED_PARAMETER(Context);

    while (KeQueryInterruptTime() < EndTime)
    {
        for (i = 0; i < 100000; i++)
        {
            if (KeGetCurrentThread() != Thread)
                InterlockedIncrement(&WrongThread);
        }

        Now = KeGetCurrentProcessorNumber();
        if (Now != Processor)
        {
            Processor = Now;
            InterlockedIncrement(&Switches);
        }
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

START_TEST(KeProcessorSwitch)
{
    PKTHREAD Threads[MAX_THREADS];
    PKTHREAD Thread;
    ULONG Count, i;

    if (skip(KeNumberProcessors >= 2, "Needs at least two processors\n"))
        return;

    Thread = KmtStartThread(AddressSpaceThread, NULL);
    KmtFinishThread(Thread, NULL);

    TestException();

    WrongThread = 0;
    Switches = 0;
    EndTime = KeQueryInterruptTime() + TEST_SECONDS * 10000000ULL;
    Count = min((ULONG)KeNumberProcessors * THREADS_PER_CPU, MAX_THREADS);
    for (i = 0; i < Count; i++)
        Threads[i] = KmtStartThread(CurrentThreadThread, NULL);
    for (i = 0; i < Count; i++)
        KmtFinishThread(Threads[i], NULL);

    trace("%ld moves to another processor seen\n", Switches);
    ok_eq_long(WrongThread, 0L);
}
