/*
 * PROJECT:     ReactOS Native WiFi (802.11) stack
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Reading the status buffer of NDIS_STATUS_DOT11_SCAN_CONFIRM
 *
 * The native 802.11 contract: the miniport sets StatusBuffer to the address
 * of a ULONG holding the NDIS_STATUS of the scan and StatusBufferSize to
 * sizeof(ULONG).  It is not a DOT11_STATUS_INDICATION.
 *
 * No NDIS or kernel dependency on purpose: test_scanconfirm.c builds this
 * on the host.
 */

#ifndef _NWIFI_SCANCONFIRM_H_
#define _NWIFI_SCANCONFIRM_H_

/* Returns the scan's NDIS_STATUS, or 0 (NDIS_STATUS_SUCCESS) for an
 * indication that carries no status. */
static __inline int
NwifiScanConfirmStatus(const void *StatusBuffer, unsigned int StatusBufferSize)
{
    if (StatusBuffer == 0 || StatusBufferSize < sizeof(unsigned int))
        return 0;

    return *(const int *)StatusBuffer;
}

#endif /* _NWIFI_SCANCONFIRM_H_ */
