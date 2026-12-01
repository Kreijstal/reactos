/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ExSetTimerResolution reference counting, user part
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * A process holds at most one timer resolution request, however many times
 * it calls NtSetTimerResolution(TRUE), and kernel-mode requests count apart
 * from it. The clock gets its default increment back only once neither holds
 * a request. A later request of the process replaces its earlier one, and the
 * clock runs at the finest of the requests held now.
 */

#include <kmt_test.h>
#include <ndk/kefuncs.h>

static
ULONG
QueryIncrement(VOID)
{
    ULONG Minimum = 0, Maximum = 0, Actual = 0;
    NTSTATUS Status;

    Status = NtQueryTimerResolution(&Minimum, &Maximum, &Actual);
    ok_eq_hex(Status, STATUS_SUCCESS);
    return Actual;
}

static
NTSTATUS
SetResolution(
    _In_ ULONG Desired,
    _In_ BOOLEAN Set,
    _Out_ PULONG Current)
{
    *Current = 0;
    return NtSetTimerResolution(Desired, Set, Current);
}

START_TEST(ExTimerResolution)
{
    ULONG Default, Finest, Fine, Current;
    NTSTATUS Status;

    /* The kernel-mode requests alone */
    KmtRunKernelTest("ExTimerResolution");

    Status = NtQueryTimerResolution(&Default, &Finest, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (Current != Default)
    {
        skip(FALSE, "The timer resolution is already changed (%lu, default %lu)\n", Current, Default);
        return;
    }

    /* A release without a request */
    Status = SetResolution(0, FALSE, &Current);
    ok_eq_hex(Status, STATUS_TIMER_RESOLUTION_NOT_SET);
    ok_eq_ulong(Current, Default);

    /* The process asks twice: it holds one request */
    Status = SetResolution(Finest, TRUE, &Fine);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (Fine >= Default)
    {
        SetResolution(0, FALSE, &Current);
        skip(FALSE, "The HAL cannot change the timer resolution (%lu, default %lu)\n", Fine, Default);
        return;
    }
    Status = SetResolution(Finest, TRUE, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Current, Fine);

    Status = SetResolution(0, FALSE, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(Current == Default, "Process released: increment %lu, expected the default %lu\n", Current, Default);
    ok_eq_ulong(QueryIncrement(), Default);

    Status = SetResolution(0, FALSE, &Current);
    ok_eq_hex(Status, STATUS_TIMER_RESOLUTION_NOT_SET);

    /* The process holds a request while a kernel request comes and goes */
    Status = SetResolution(Finest, TRUE, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Current, Fine);
    KmtRunKernelTest("ExTimerResolutionRequest");
    KmtRunKernelTest("ExTimerResolutionRelease");
    ok(QueryIncrement() == Fine, "Kernel released, process holds: increment %lu, expected %lu\n", QueryIncrement(), Fine);

    Status = SetResolution(0, FALSE, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(Current == Default, "Both released: increment %lu, expected the default %lu\n", Current, Default);
    ok_eq_ulong(QueryIncrement(), Default);

    /* A kernel request outlives the request of the process */
    KmtRunKernelTest("ExTimerResolutionRequest");
    Status = SetResolution(Finest, TRUE, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = SetResolution(0, FALSE, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(Current == Fine, "Process released, kernel holds: increment %lu, expected %lu\n", Current, Fine);
    ok_eq_ulong(QueryIncrement(), Fine);

    KmtRunKernelTest("ExTimerResolutionRelease");
    ok(QueryIncrement() == Default, "Kernel released: increment %lu, expected the default %lu\n", QueryIncrement(), Default);

    /* A later request of the process replaces its earlier one */
    Status = SetResolution(Finest, TRUE, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Current, Fine);
    Status = SetResolution(Default, TRUE, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(Current == Default, "Coarser request replaced the finer one: increment %lu, expected the default %lu\n", Current, Default);
    ok_eq_ulong(QueryIncrement(), Default);
    Status = SetResolution(Finest, TRUE, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(Current == Fine, "Finer request again: increment %lu, expected %lu\n", Current, Fine);

    /* The clock runs at the finest of the requests held now */
    KmtRunKernelTest("ExTimerResolutionRequest");
    Status = SetResolution(Default + 1, TRUE, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(Current == Fine, "Process coarse, kernel fine: increment %lu, expected %lu\n", Current, Fine);
    KmtRunKernelTest("ExTimerResolutionRelease");
    ok(QueryIncrement() == Default, "Kernel released, process coarse: increment %lu, expected the default %lu\n", QueryIncrement(), Default);

    Status = SetResolution(0, FALSE, &Current);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Current, Default);
    Status = SetResolution(0, FALSE, &Current);
    ok_eq_hex(Status, STATUS_TIMER_RESOLUTION_NOT_SET);
}
