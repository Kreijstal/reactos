/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel routines that run on one processor for a moment keep
 *              the caller's system affinity
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * ExSetTimerResolution and KeSetSystemTime (through ZwSetSystemTime) run on
 * the boot processor while they program the clock, and so does
 * Ke386CallBios while it runs the BIOS in V86 mode. A caller that already
 * has a system affinity of its own must get it back afterwards, not its user
 * affinity: the shutdown thread pins itself to the boot processor, and on
 * x86 resetting the display for the shutdown screen can call the video BIOS
 * on it (videoprt's Int10 through Ke386CallBios).
 */

#include <kmt_test.h>

typedef KAFFINITY (NTAPI *PFN_SET_SYSTEM_AFFINITY_EX)(KAFFINITY);

static PFN_SET_SYSTEM_AFFINITY_EX pSetSystemAffinityEx;

/* Sleeps a few times so that a thread without a system affinity gets a
 * chance to be scheduled elsewhere */
static
VOID
LetSchedulerRun(VOID)
{
    LARGE_INTEGER Interval;
    ULONG i;

    Interval.QuadPart = -10 * 1000; /* 1 ms */
    for (i = 0; i < 5; i++)
        KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static
VOID
CheckPin(
    _In_ PCSTR What,
    _In_ CCHAR Processor)
{
    KAFFINITY Pin = AFFINITY_MASK(Processor);
    KAFFINITY Previous;

    LetSchedulerRun();
    ok(KeGetCurrentProcessorNumber() == (ULONG)Processor,
       "%s (pinned to %d): thread runs on processor %lu\n",
       What, Processor, KeGetCurrentProcessorNumber());

    if (pSetSystemAffinityEx)
    {
        /* Returns the system affinity in force before the call, 0 if none */
        Previous = pSetSystemAffinityEx(Pin);
        ok(Previous == Pin,
           "%s (pinned to %d): system affinity 0x%Ix, expected 0x%Ix\n",
           What, Processor, Previous, Pin);
    }
    else
    {
        /* Before NT 6 nothing answers it but the thread itself */
        ok(KeGetCurrentThread()->SystemAffinityActive != FALSE,
           "%s (pinned to %d): the thread has no system affinity\n",
           What, Processor);
    }

    /* Pin it again for whatever comes next, KeRevertToUserAffinityThread
     * included, should the routine have dropped it */
    KeSetSystemAffinityThread(Pin);
}

static
VOID
TestTimerResolution(
    _In_ CCHAR Processor)
{
    ULONG Maximum = KeQueryTimeIncrement();
    ULONG Increment;

    KeSetSystemAffinityThread(AFFINITY_MASK(Processor));

    /* Ask for the finest resolution, so that the HAL gets called */
    Increment = ExSetTimerResolution(1, TRUE);
    if (Increment >= Maximum)
        trace("Timer resolution did not change (%lu, maximum %lu)\n", Increment, Maximum);
    CheckPin("ExSetTimerResolution(TRUE)", Processor);

    ExSetTimerResolution(0, FALSE);
    CheckPin("ExSetTimerResolution(FALSE)", Processor);

    KeRevertToUserAffinityThread();
}

static
VOID
TestSetSystemTime(
    _In_ CCHAR Processor)
{
    LARGE_INTEGER Now, Previous;
    NTSTATUS Status;

    KeSetSystemAffinityThread(AFFINITY_MASK(Processor));

    /* Set the time it is anyway */
    KeQuerySystemTime(&Now);
    Status = ZwSetSystemTime(&Now, &Previous);
    ok_eq_hex(Status, STATUS_SUCCESS);
    CheckPin("ZwSetSystemTime", Processor);

    KeRevertToUserAffinityThread();
}

#ifdef _M_IX86
/* The process whose low megabyte videoprt maps for the V86 BIOS calls */
static
PEPROCESS
ReferenceCsrss(VOID)
{
    UNICODE_STRING Csrss = RTL_CONSTANT_STRING(L"csrss.exe");
    PSYSTEM_PROCESS_INFORMATION Info, Buffer;
    PEPROCESS Process = NULL;
    ULONG Length = 0x10000;
    NTSTATUS Status;

    for (;;)
    {
        Buffer = ExAllocatePoolWithTag(PagedPool, Length, 'tseT');
        if (!Buffer)
            return NULL;
        Status = ZwQuerySystemInformation(SystemProcessInformation, Buffer, Length, NULL);
        if (Status != STATUS_INFO_LENGTH_MISMATCH)
            break;
        ExFreePoolWithTag(Buffer, 'tseT');
        Length *= 2;
    }

    if (NT_SUCCESS(Status))
    {
        for (Info = Buffer; ; Info = (PSYSTEM_PROCESS_INFORMATION)((PUCHAR)Info + Info->NextEntryOffset))
        {
            if (RtlEqualUnicodeString(&Info->ImageName, &Csrss, TRUE))
            {
                if (!NT_SUCCESS(PsLookupProcessByProcessId(Info->UniqueProcessId, &Process)))
                    Process = NULL;
                break;
            }
            if (!Info->NextEntryOffset)
                break;
        }
    }

    ExFreePoolWithTag(Buffer, 'tseT');
    return Process;
}

/* Commits the V86 memory below the video RAM with Protection, as videoprt
 * does around its BIOS calls */
static
NTSTATUS
ProtectLowMemory(
    _In_ ULONG Protection)
{
    PVOID BaseAddress = (PVOID)1;
    SIZE_T ViewSize = 0xa0000 - PAGE_SIZE;

    return ZwAllocateVirtualMemory(NtCurrentProcess(), &BaseAddress, 0, &ViewSize,
                                   MEM_COMMIT, Protection);
}

static
VOID
TestCallBios(
    _In_ PEPROCESS Csrss,
    _In_ CCHAR Processor)
{
    KAPC_STATE ApcState;
    CONTEXT Context;
    NTSTATUS Status;

    KeSetSystemAffinityThread(AFFINITY_MASK(Processor));

    /* INT 10h, AH = 0Fh: read the video mode, which changes nothing */
    RtlZeroMemory(&Context, sizeof(Context));
    Context.Eax = 0x0F00;

    KeStackAttachProcess((PRKPROCESS)Csrss, &ApcState);

    /* Only there when videoprt runs the video BIOS in V86 mode rather than
     * in its x86 emulator (GraphicsDrivers\DisableEmulator) */
    Status = ProtectLowMemory(PAGE_READWRITE);
    if (!skip(NT_SUCCESS(Status), "No V86 memory in csrss (0x%lx), videoprt uses its emulator\n", Status))
    {
        _SEH2_TRY
        {
            Status = Ke386CallBios(0x10, &Context);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
        ok_eq_hex(ProtectLowMemory(PAGE_NOACCESS), STATUS_SUCCESS);
        KeUnstackDetachProcess(&ApcState);

        ok_eq_hex(Status, STATUS_SUCCESS);
        CheckPin("Ke386CallBios", Processor);
    }
    else
    {
        KeUnstackDetachProcess(&ApcState);
    }

    KeRevertToUserAffinityThread();
}
#endif

START_TEST(KeSystemAffinityCallers)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"KeSetSystemAffinityThreadEx");
    CCHAR Last;

    pSetSystemAffinityEx = (PFN_SET_SYSTEM_AFFINITY_EX)MmGetSystemRoutineAddress(&Name);
    if (!pSetSystemAffinityEx)
        trace("KeSetSystemAffinityThreadEx not exported, checking the processor only\n");

    /* The boot processor, which these routines use themselves, and the
     * last one, which they do not */
    Last = KeNumberProcessors - 1;
    if (Last >= (CCHAR)(sizeof(KAFFINITY) * 8))
        Last = (CCHAR)(sizeof(KAFFINITY) * 8 - 1);

    if (Last == 0)
        trace("One processor: only the boot processor pin is checked\n");

    /* Only the first change reaches the HAL; give it to the pin that differs
     * from the processor ExSetTimerResolution runs on */
    TestTimerResolution(Last);
    if (Last != 0)
        TestTimerResolution(0);

    TestSetSystemTime(0);
    if (Last != 0)
        TestSetSystemTime(Last);

#ifdef _M_IX86
    {
        PEPROCESS Csrss = ReferenceCsrss();

        if (!skip(Csrss != NULL, "No csrss.exe to call the BIOS in\n"))
        {
            TestCallBios(Csrss, 0);
            if (Last != 0)
                TestCallBios(Csrss, Last);
            ObDereferenceObject(Csrss);
        }
    }
#endif
}
