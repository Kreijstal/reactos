/*
 * PROJECT:     ReactOS WLAN Service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The ACM notification a finished scan is reported with
 *
 * nwifi completes a scan with the NDIS_STATUS the miniport put in its
 * NDIS_STATUS_DOT11_SCAN_CONFIRM (NWIFI_NOTIFICATION.StatusCode).  Windows
 * reports a scan that failed as wlan_notification_acm_scan_fail, whose pData
 * is a WLAN_REASON_CODE, and only a successful one as
 * wlan_notification_acm_scan_complete (no data).  The reason for a scan the
 * driver failed is WLAN_REASON_CODE_SCAN_CALL_FAIL.
 *
 * No Win32 dependency on purpose: test_scanresult.c builds this on the host.
 */

#ifndef _WLANSVC_SCANRESULT_H_
#define _WLANSVC_SCANRESULT_H_

/* wlanapi.h WLAN_REASON_CODE_SCAN_CALL_FAIL: WLAN_REASON_CODE_AC_CONNECT_BASE
 * (L2_REASON_CODE_DOT11_AC_BASE 0x20000 + RANGE_SIZE 0x10000 / 2) + 10. */
#define WLANSVC_REASON_SCAN_CALL_FAIL   0x2800A

/* Returns nonzero for scan_fail and sets *Reason; zero for scan_complete. */
static __inline int
WlanSvcScanFailed(unsigned int NdisStatus, unsigned int *Reason)
{
    if (NdisStatus == 0 /* NDIS_STATUS_SUCCESS */)
    {
        *Reason = 0;    /* WLAN_REASON_CODE_SUCCESS */
        return 0;
    }

    *Reason = WLANSVC_REASON_SCAN_CALL_FAIL;
    return 1;
}

#endif /* _WLANSVC_SCANRESULT_H_ */
