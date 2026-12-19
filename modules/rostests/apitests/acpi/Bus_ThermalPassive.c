/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Unit Tests for the ACPI thermal zone policy (acpi!thermal.c)
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <apitest.h>

#include "../../../../drivers/bus/acpi/busmgr/thermal_passive.h"

/* 102.0 C, _TC1 = 2, _TC2 = 10, _TSP = 10 s, DUTY_WIDTH = 3: the ASUS X550DP THRM zone */
#define PSV     (2732 + 1020)
#define TSP     (100 * 1000000ULL)
#define STEPS   8

static
VOID
Step(
    PACPI_THERMAL_PASSIVE_POLICY Policy,
    LONG Temp,
    ULONGLONG Now,
    ULONG ExpectResult,
    LONG ExpectPerformance,
    ULONG ExpectDuty,
    BOOLEAN ExpectEngaged)
{
    ULONG Result = AcpiThermalPassiveUpdate(Policy, Temp, Now);

    ok(Result == ExpectResult, "T %ld: result 0x%lx, expected 0x%lx\n", Temp, Result, ExpectResult);
    ok(Policy->Performance == ExpectPerformance, "T %ld: performance %ld, expected %ld\n",
       Temp, Policy->Performance, ExpectPerformance);
    ok(Policy->Duty == ExpectDuty, "T %ld: duty %lu, expected %lu\n", Temp, Policy->Duty, ExpectDuty);
    ok(Policy->Engaged == ExpectEngaged, "T %ld: engaged %u, expected %u\n",
       Temp, Policy->Engaged, ExpectEngaged);
}

/* 103.0 C: the ASUS X550DP THRM _CRT */
#define CRT     (2732 + 1030)

static
VOID
Test_Critical(VOID)
{
    UCHAR Count = 0;

    /* What is polled: a zone with only _CRT is (QEMU with a _CRT-only SSDT
     * zone never shut down before), a zone with nothing to act on is not */
    ok(AcpiThermalZoneMonitored(0, FALSE, CRT), "a _CRT-only zone is not monitored\n");
    ok(AcpiThermalZoneMonitored(1, FALSE, 0), "a zone with an active trip is not monitored\n");
    ok(AcpiThermalZoneMonitored(0, TRUE, 0), "a passive zone is not monitored\n");
    ok(!AcpiThermalZoneMonitored(0, FALSE, 0), "a zone with no trip point is monitored\n");

    /* Below _CRT nothing happens */
    ok(AcpiThermalCriticalUpdate(&Count, CRT, CRT - 1) == 0, "below _CRT acted on\n");
    ok(Count == 0, "count %u below _CRT\n", Count);

    /* One reading at _CRT is reported, the second in a row shuts down */
    ok(AcpiThermalCriticalUpdate(&Count, CRT, CRT) == ACPI_THERMAL_CRITICAL_REACHED, "first reading at _CRT\n");
    ok(AcpiThermalCriticalUpdate(&Count, CRT, CRT + 5) == ACPI_THERMAL_CRITICAL_SHUTDOWN, "second reading at _CRT\n");
    ok(AcpiThermalCriticalUpdate(&Count, CRT, CRT + 5) == ACPI_THERMAL_CRITICAL_SHUTDOWN, "third reading at _CRT\n");

    /* A single spike between normal readings never shuts down */
    ok(AcpiThermalCriticalUpdate(&Count, CRT, CRT - 100) == 0, "back below _CRT acted on\n");
    ok(AcpiThermalCriticalUpdate(&Count, CRT, CRT + 1) == ACPI_THERMAL_CRITICAL_REACHED, "spike\n");
    ok(AcpiThermalCriticalUpdate(&Count, CRT, CRT - 100) == 0, "after spike acted on\n");
    ok(AcpiThermalCriticalUpdate(&Count, CRT, CRT + 1) == ACPI_THERMAL_CRITICAL_REACHED, "second spike\n");

    /* No _CRT: never */
    Count = 0;
    ok(AcpiThermalCriticalUpdate(&Count, 0, 4000) == 0, "no _CRT acted on\n");
    ok(AcpiThermalCriticalUpdate(&Count, 0, 4000) == 0, "no _CRT acted on twice\n");
}

START_TEST(Bus_ThermalPassive)
{
    ACPI_THERMAL_PASSIVE_POLICY Policy;
    ULONGLONG Now = 5000;

    AcpiThermalPassiveInit(&Policy, PSV, 2, 10, TSP, STEPS);

    /* Below _PSV nothing happens */
    Step(&Policy, PSV - 10, Now, 0, 100, 0, FALSE);
    Step(&Policy, PSV - 3, Now, 0, 100, 0, FALSE);

    /* Reaching _PSV starts cooling and evaluates at once against the reading
     * before (0.3 K lower): dP = 2 * 0.3 + 10 * 0 = 0% (rounded down) */
    Step(&Policy, PSV, Now, ACPI_THERMAL_PASSIVE_ENGAGED, 100, 0, TRUE);

    /* Hotter, but before _TSP has passed: no evaluation */
    Step(&Policy, PSV + 30, Now + TSP - 1, 0, 100, 0, TRUE);

    /* +1.5 K over one _TSP: dP = 2 * 1.5 + 10 * 1.5 = 18% -> 82%, 6/8 */
    Now += TSP;
    Step(&Policy, PSV + 15, Now, ACPI_THERMAL_PASSIVE_DUTY, 82, 6, TRUE);

    /* +2.5 K: dP = 2 * 1.0 + 10 * 2.5 = 27% -> 55%, 4/8 */
    Now += TSP;
    Step(&Policy, PSV + 25, Now, ACPI_THERMAL_PASSIVE_DUTY, 55, 4, TRUE);

    /* A large overshoot is clamped to one duty step (12%), never to 0 */
    Now += TSP;
    Step(&Policy, PSV + 100, Now, ACPI_THERMAL_PASSIVE_DUTY, 12, 1, TRUE);

    /* Cooling down below _PSV: dP = 2 * -15 + 10 * -5 = -80% -> 92%, 7/8 */
    Now += TSP;
    Step(&Policy, PSV - 50, Now, ACPI_THERMAL_PASSIVE_DUTY, 92, 7, TRUE);

    /* Steady below _PSV: dP = -50% -> 100%, throttling released */
    Now += TSP;
    Step(&Policy, PSV - 50, Now, ACPI_THERMAL_PASSIVE_DUTY | ACPI_THERMAL_PASSIVE_RELEASED, 100, 0, FALSE);

    /* Released: below _PSV stays idle even when the sample time comes */
    Now += TSP;
    Step(&Policy, PSV - 10, Now, 0, 100, 0, FALSE);

    /* Back at _PSV from 1 K below: engaged again, and the rise counts:
     * dP = 2 * 1.0 + 10 * 0 = 2% -> 98%, 7/8 */
    Step(&Policy, PSV, Now, ACPI_THERMAL_PASSIVE_ENGAGED | ACPI_THERMAL_PASSIVE_DUTY, 98, 7, TRUE);

    /* A zone that reaches _PSV while heating up (the ASUS X550DP under load,
     * 1 K per poll) is throttled on the reading that engages: dP = 2 * 1.0 +
     * 10 * 0 = 2% -> 98%, 7/8 */
    AcpiThermalPassiveInit(&Policy, PSV, 2, 10, TSP, STEPS);
    Step(&Policy, PSV - 10, Now, 0, 100, 0, FALSE);
    Step(&Policy, PSV, Now, ACPI_THERMAL_PASSIVE_ENGAGED | ACPI_THERMAL_PASSIVE_DUTY, 98, 7, TRUE);

    /* 1 K over _PSV one _TSP later: dP = 2 * 1.0 + 10 * 1.0 = 12% -> 86%, 6/8 */
    Now += TSP;
    Step(&Policy, PSV + 10, Now, ACPI_THERMAL_PASSIVE_DUTY, 86, 6, TRUE);

    Test_Critical();
}
