/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ExSetTimerResolution reference counting, kernel part
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * Kernel-mode requests are counted: the clock goes back to its default
 * (largest) increment when the last one is released, unless a process still
 * holds a request made with NtSetTimerResolution. The user part of the test
 * (ExTimerResolution_user.c) checks the interplay with such a request and
 * uses the hidden helpers below to make and release kernel requests.
 */

#include <kmt_test.h>

/* The current increment, without changing it: a request for the coarsest
 * resolution never changes the clock, and is given back right away */
static
ULONG
QueryIncrement(VOID)
{
    ULONG Increment;

    Increment = ExSetTimerResolution(MAXULONG, TRUE);
    ExSetTimerResolution(0, FALSE);
    return Increment;
}

START_TEST(ExTimerResolution)
{
    ULONG Default = KeQueryTimeIncrement();
    ULONG Fine, Increment;

    Increment = QueryIncrement();
    if (Increment != Default)
    {
        skip(FALSE, "The timer resolution is already changed (%lu, default %lu)\n", Increment, Default);
        return;
    }

    /* One request, released */
    Fine = ExSetTimerResolution(1, TRUE);
    if (Fine >= Default)
    {
        ExSetTimerResolution(0, FALSE);
        skip(FALSE, "The HAL cannot change the timer resolution (%lu, default %lu)\n", Fine, Default);
        return;
    }
    ok(QueryIncrement() == Fine, "Increment %lu, expected %lu\n", QueryIncrement(), Fine);

    Increment = ExSetTimerResolution(0, FALSE);
    ok(Increment == Default, "After the only release: increment %lu, expected the default %lu\n", Increment, Default);
    ok(QueryIncrement() == Default, "After the only release: increment %lu, expected the default %lu\n", QueryIncrement(), Default);

    /* Two requests: the first release keeps the finer resolution */
    ok(ExSetTimerResolution(1, TRUE) == Fine, "Second test: no fine increment\n");
    ok(ExSetTimerResolution(MAXULONG, TRUE) == Fine, "A coarser request changed the increment\n");

    Increment = ExSetTimerResolution(0, FALSE);
    ok(Increment == Fine, "With one request left: increment %lu, expected %lu\n", Increment, Fine);

    Increment = ExSetTimerResolution(0, FALSE);
    ok(Increment == Default, "After the last release: increment %lu, expected the default %lu\n", Increment, Default);

    /* A release without a request changes nothing and is not counted */
    Increment = ExSetTimerResolution(0, FALSE);
    ok(Increment == Default, "Extra release: increment %lu, expected the default %lu\n", Increment, Default);
    ok(ExSetTimerResolution(1, TRUE) == Fine, "Third test: no fine increment\n");
    Increment = ExSetTimerResolution(0, FALSE);
    ok(Increment == Default, "After an extra release: increment %lu, expected the default %lu\n", Increment, Default);
}

/* Helpers for the user part: they run in the context of kmtest.exe */

START_TEST(ExTimerResolutionRequest)
{
    ULONG Increment = ExSetTimerResolution(1, TRUE);

    ok(Increment < KeQueryTimeIncrement(), "Kernel request: increment %lu, default %lu\n",
       Increment, KeQueryTimeIncrement());
}

START_TEST(ExTimerResolutionRelease)
{
    ExSetTimerResolution(0, FALSE);
}
