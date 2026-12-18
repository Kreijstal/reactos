/*
 * PROJECT:     ReactOS Native WiFi (802.11) stack
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host unit test for scanconfirm.h
 *
 * Not built by CMake.  Build and run on the host:
 *     gcc -std=c99 -Wall -Wextra -o test_scanconfirm test_scanconfirm.c && ./test_scanconfirm
 *
 * Every miniport in the tree (ar9485, rtl8723be, rtw88, iwlwifi, vwifi)
 * indicates NDIS_STATUS_DOT11_SCAN_CONFIRM the documented way, with a ULONG
 * status and StatusBufferSize 4.  nwifi used to read the status only from an
 * 8-byte DOT11_STATUS_INDICATION, so a failed scan (ar9485's MEDIA_BUSY,
 * #431) reached wlansvc as success (#542).
 */

#include <stdio.h>

#include "scanconfirm.h"

#define STATUS_SUCCESS     0x00000000
#define STATUS_MEDIA_BUSY  ((int)0xC0010014)    /* NDIS_STATUS_MEDIA_BUSY */
#define STATUS_FAILURE     ((int)0xC0000001)

static int g_fail = 0;

static void Check(const char *What, int Got, int Expected)
{
    printf("%s %s: got 0x%08x expected 0x%08x\n",
           Got == Expected ? "ok  " : "FAIL", What, (unsigned)Got, (unsigned)Expected);
    if (Got != Expected)
        g_fail++;
}

int main(void)
{
    unsigned int Ulong;

    Ulong = (unsigned int)STATUS_MEDIA_BUSY;
    Check("ULONG MEDIA_BUSY", NwifiScanConfirmStatus(&Ulong, sizeof(Ulong)), STATUS_MEDIA_BUSY);

    Ulong = (unsigned int)STATUS_FAILURE;
    Check("ULONG FAILURE", NwifiScanConfirmStatus(&Ulong, sizeof(Ulong)), STATUS_FAILURE);

    Ulong = STATUS_SUCCESS;
    Check("ULONG SUCCESS", NwifiScanConfirmStatus(&Ulong, sizeof(Ulong)), STATUS_SUCCESS);

    Check("no buffer", NwifiScanConfirmStatus(0, 0), STATUS_SUCCESS);
    Check("short buffer", NwifiScanConfirmStatus(&Ulong, 2), STATUS_SUCCESS);

    printf("%d failure(s)\n", g_fail);
    return g_fail != 0;
}
