/*
 * PROJECT:     ReactOS WLAN Service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host unit test for scanresult.h
 *
 * Not built by CMake.  Build and run on the host:
 *     gcc -std=c99 -Wall -Wextra -o test_scanresult test_scanresult.c && ./test_scanresult
 *
 * nwifi hands wlansvc the miniport's scan status (#542); wlansvc used to
 * report every scan as wlan_notification_acm_scan_complete, so a client
 * never saw ar9485's MEDIA_BUSY (#431) or any other failed scan.  The
 * reason code value is checked against the Windows SDK definition:
 * l2cmn.h L2_REASON_CODE_DOT11_AC_BASE 0x20000, wlanapi.h
 * WLAN_REASON_CODE_AC_CONNECT_BASE = AC_BASE + RANGE_SIZE (0x10000) / 2,
 * WLAN_REASON_CODE_SCAN_CALL_FAIL = AC_CONNECT_BASE + 10.
 */

#include <stdio.h>

#include "scanresult.h"

#define SCAN_CALL_FAIL  (0x20000u + 0x10000u / 2 + 10)

static int g_fail = 0;

static void Check(const char *What, unsigned Status, int ExpectFail, unsigned ExpectReason)
{
    unsigned Reason = 0xdeadbeef;
    int Failed = WlanSvcScanFailed(Status, &Reason);
    int Ok = (Failed != 0) == (ExpectFail != 0) && Reason == ExpectReason;

    printf("%s %s: %s reason 0x%x\n", Ok ? "ok  " : "FAIL", What,
           Failed ? "scan_fail" : "scan_complete", Reason);
    if (!Ok)
        g_fail++;
}

int main(void)
{
    Check("SUCCESS", 0x00000000, 0, 0);
    Check("MEDIA_BUSY", 0xC0010014, 1, SCAN_CALL_FAIL);
    Check("FAILURE", 0xC0000001, 1, SCAN_CALL_FAIL);
    Check("REQUEST_ABORTED", 0xC001000C, 1, SCAN_CALL_FAIL);

    printf("%d failure(s)\n", g_fail);
    return g_fail != 0;
}
