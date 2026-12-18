/*
 * PROJECT:     ReactOS FreeBT USB Bluetooth driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host unit test for include/fbtqpwr.h
 *
 * Not built by CMake.  Build and run on the host:
 *     gcc -std=c99 -Wall -Wextra -Iinclude -o test_qpower test_qpower.c && ./test_qpower
 *
 * The ASUS X550DP's Bluetooth (USB\Vid_13d3&Pid_3362) has wait-wake armed
 * with SystemWake S3, and failed the S5 query of every restart (#885).
 */

#include <stdio.h>

#include "fbtqpwr.h"

enum { Working = 1, S1, S2, S3, Hibernate, Shutdown };

static int g_fail = 0;

static void Check(const char *What, int Got, int Expected)
{
    printf("%s %s: got %d expected %d\n",
           Got == Expected ? "ok  " : "FAIL", What, Got, Expected);
    if (Got != Expected)
        g_fail++;
}

int main(void)
{
    Check("S5 query, wait-wake armed, wakes from S3",
          FreeBT_MustFailSystemQuery(1, Shutdown, S3), 0);
    Check("S5 query, wait-wake armed, wakes from S4",
          FreeBT_MustFailSystemQuery(1, Shutdown, Hibernate), 0);
    Check("S4 query, wait-wake armed, wakes from S3",
          FreeBT_MustFailSystemQuery(1, Hibernate, S3), 1);
    Check("S3 query, wait-wake armed, wakes from S3",
          FreeBT_MustFailSystemQuery(1, S3, S3), 0);
    Check("S4 query, wait-wake not armed",
          FreeBT_MustFailSystemQuery(0, Hibernate, S1), 0);
    Check("S1 query, wait-wake armed, wakes from S1",
          FreeBT_MustFailSystemQuery(1, S1, S1), 0);

    printf("%s\n", g_fail ? "FAILED" : "all passed");
    return g_fail ? 1 : 0;
}
