/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Tests for the performance state policy of processr.sys
 * COPYRIGHT:   Copyright 2026 Kreijstal (rainb@tfwno.gf)
 */

#include <apitest.h>
#include <windows.h>

#include "../../../../drivers/processor/processr/pstate_policy.h"

#define STATES 5
#define THROTTLE 97

static ULONG Run(PPROCESSOR_PERF_POLICY Policy, ULONG Samples, ULONG Busy, LONG Temperature)
{
    ULONG i;

    for (i = 0; i < Samples; i++)
        ProcessorPolicyUpdate(Policy, Busy, Temperature);
    return Policy->CurrentState;
}

static void Test_Load(void)
{
    PROCESSOR_PERF_POLICY Policy;
    ULONG i, Cpu, Load[4], Busy, k;

    ProcessorPolicyInit(&Policy, STATES, 0, FALSE, 0, FALSE);
    ok_int(Policy.CurrentState, STATES - 1);

    /* A single busy thread that moves between four processors: no single one is busy */
    for (i = 0; i < 8; i++)
    {
        for (Cpu = 0, Busy = 0; Cpu < 4; Cpu++)
        {
            Load[Cpu] = 25;
            Busy += Load[Cpu];
        }
        ProcessorPolicyUpdate(&Policy, Busy, PROCESSOR_TEMPERATURE_UNKNOWN);
    }
    ok_int(Policy.CurrentState, 0);

    /* One slower state per second once it is idle, never past the slowest */
    ok_int(Run(&Policy, PROCESSOR_DOWN_SAMPLES - 1, 5, 0), 0);
    ok_int(Run(&Policy, 1, 5, 0), 1);
    ok_int(Run(&Policy, 100, 5, 0), STATES - 1);

    /* A medium load keeps the state */
    ok_int(Run(&Policy, 100, 50, 0), STATES - 1);

    /* Full speed with the first busy sample */
    ok_int(Run(&Policy, 1, 100, 0), 0);
    ok_int(Run(&Policy, 100, 50, 0), 0);

    /* The platform limit holds */
    ProcessorPolicyInit(&Policy, STATES, 2, FALSE, 0, FALSE);
    ok_int(Run(&Policy, 100, 400, 0), 2);
    for (k = 1; k <= STATES; k++)
    {
        ProcessorPolicyInit(&Policy, k, 7, FALSE, 0, FALSE);
        ok_int(Run(&Policy, 10, 400, 0), k - 1);
    }
}

static void Test_Temperature(void)
{
    PROCESSOR_PERF_POLICY Policy;
    ULONG i;
    LONG Temperature;

    /* A cool start gets faster step by step */
    ProcessorPolicyInit(&Policy, STATES, 0, TRUE, THROTTLE, TRUE);
    ok_int(Run(&Policy, 1, 400, 50), STATES - 1);
    ok_int(Run(&Policy, PROCESSOR_COOL_SAMPLES, 400, 50), STATES - 2);
    ok_int(Run(&Policy, PROCESSOR_COOL_SAMPLES * STATES, 400, 50), 0);

    /* Below the limit nothing changes */
    ok_int(Run(&Policy, 100, 400, THROTTLE - PROCESSOR_HOT_MARGIN - 1), 0);

    /* Hot: slower at once, then one state per second, whatever the load is */
    ok_int(Run(&Policy, 1, 400, THROTTLE - PROCESSOR_HOT_MARGIN), 1);
    ok_int(Run(&Policy, PROCESSOR_HOT_SAMPLES - 1, 400, THROTTLE - PROCESSOR_HOT_MARGIN), 1);
    ok_int(Run(&Policy, 1, 400, THROTTLE - PROCESSOR_HOT_MARGIN), 2);
    ok_int(Run(&Policy, 100, 400, THROTTLE - PROCESSOR_HOT_MARGIN), STATES - 1);

    /* It does not speed up before it is well below */
    ok_int(Run(&Policy, 1000, 400, THROTTLE - PROCESSOR_COOL_MARGIN), STATES - 1);
    ok_int(Run(&Policy, PROCESSOR_COOL_SAMPLES * STATES, 400, THROTTLE - PROCESSOR_COOL_MARGIN - 1), 0);

    /* Close to the end: the slowest state at once */
    ok_int(Run(&Policy, 1, 400, THROTTLE - PROCESSOR_CRITICAL_MARGIN), STATES - 1);

    /* So does a sensor that stops answering */
    ok_int(Run(&Policy, PROCESSOR_COOL_SAMPLES * STATES, 400, 50), 0);
    ok_int(Run(&Policy, 1, 400, PROCESSOR_TEMPERATURE_UNKNOWN), STATES - 1);

    /* No sensor where one is needed: never faster than the slowest state */
    ProcessorPolicyInit(&Policy, STATES, 0, FALSE, 0, TRUE);
    ok_int(Run(&Policy, 1000, 400, 20), STATES - 1);

    /*
     * A machine whose cooling cannot carry its fastest states: heating depends
     * on the state, and it would pass 107 degrees at full speed.
     */
    ProcessorPolicyInit(&Policy, STATES, 0, TRUE, THROTTLE, TRUE);
    Temperature = 60 * 100;
    for (i = 0; i < 20000; i++)
    {
        /* Settles at 72, 82, 92, 102 and 112 degrees, with a time constant of 20 s */
        LONG Settled = (112 - 10 * (LONG)Policy.CurrentState) * 100;

        Temperature += (Settled - Temperature) / 100;
        ProcessorPolicyUpdate(&Policy, 400, Temperature / 100);
        if (Temperature / 100 >= THROTTLE - PROCESSOR_CRITICAL_MARGIN)
            break;
    }
    ok(i == 20000, "%ld degrees after %lu samples\n", Temperature / 100, i);
}

START_TEST(Processr_Policy)
{
    Test_Load();
    Test_Temperature();
}
