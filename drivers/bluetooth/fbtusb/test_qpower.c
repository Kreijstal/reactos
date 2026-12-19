/*
 * PROJECT:     ReactOS FreeBT USB Bluetooth driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host unit test for include/fbtqpwr.h
 *
 * Not built by CMake.  Build and run on the host:
 *     gcc -std=c99 -Wall -Wextra -Iinclude -o test_qpower test_qpower.c && ./test_qpower
 *
 * The ASUS X550DP's Bluetooth (USB\Vid_13d3&Pid_3362) has wait-wake armed
 * with SystemWake S3, and failed the S5 query of every restart (#885), then,
 * with that fixed, the D3 query it sends for it.
 */

#include <stdio.h>

#include "fbtqpwr.h"

enum { Working = 1, S1, S2, S3, Hibernate, Shutdown };
enum { D0 = 1, D1, D2, D3 };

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

    /* The D3 query FreeBT sends for an S5 query (ASUS: "failed
     * IRP_MN_QUERY_POWER" after the S5 fix, ring of 2026-12-19 01:16Z) */
    Check("D3 query for S5, wait-wake armed, wakes from D2",
          FreeBT_MustFailDeviceQuery(1, Shutdown, D3, D2), 0);
    Check("D3 query for S4, wait-wake armed, wakes from D2",
          FreeBT_MustFailDeviceQuery(1, Hibernate, D3, D2), 1);
    Check("D3 query for idle, wait-wake armed, wakes from D2",
          FreeBT_MustFailDeviceQuery(1, Working, D3, D2), 1);
    Check("D2 query for S3, wait-wake armed, wakes from D2",
          FreeBT_MustFailDeviceQuery(1, S3, D2, D2), 0);
    Check("D3 query for S3, wait-wake not armed",
          FreeBT_MustFailDeviceQuery(0, S3, D3, D2), 0);

    printf("%s\n", g_fail ? "FAILED" : "all passed");
    return g_fail ? 1 : 0;
}
