/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Check cache manager counters reported by SystemPerformanceInformation
 */

#include <kmt_test.h>

START_TEST(ExPerformanceCounters)
{
    SYSTEM_PERFORMANCE_INFORMATION Before, After;
    NTSTATUS Status;

    Status = ZwQuerySystemInformation(SystemPerformanceInformation, &Before, sizeof(Before), NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    FsRtlIncrementCcFastReadWait();
    FsRtlIncrementCcFastReadNoWait();
    FsRtlIncrementCcFastReadResourceMiss();
    FsRtlIncrementCcFastReadNotPossible();

    Status = ZwQuerySystemInformation(SystemPerformanceInformation, &After, sizeof(After), NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    /* Allow other CPUs to contribute and each unsigned counter to wrap. */
    ok(After.CcFastReadWait != Before.CcFastReadWait, "CcFastReadWait did not change\n");
    ok(After.CcFastReadNoWait != Before.CcFastReadNoWait, "CcFastReadNoWait did not change\n");
    ok(After.CcFastReadResourceMiss != Before.CcFastReadResourceMiss, "CcFastReadResourceMiss did not change\n");
    ok(After.CcFastReadNotPossible != Before.CcFastReadNotPossible, "CcFastReadNotPossible did not change\n");
}
