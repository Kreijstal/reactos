/*
 * PROJECT:     ReactOS Native WiFi (802.11) stack
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host-driven (external) SAE authentication between nwifi.sys and
 *              ExtSTA miniports
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * WPA3-Personal authenticates in the 802.11 Authentication exchange itself
 * (SAE, algorithm 3) instead of after it.  The miniport owns the MLME and the
 * radio; nwifi owns the password and the SAE engine.  As with nl80211's
 * external authentication and WDI's SAE parameters, the miniport therefore
 * hands the exchange to the host:
 *
 *   miniport                                 nwifi
 *   --------                                 -----
 *   CONNECT_REQUEST with ENABLED_AUTH_ALGORITHM = DOT11_AUTH_ALGO_WPA3_SAE
 *   joins the BSS, then indicates
 *   NDIS_STATUS_DOT11_ROS_SAE_AUTH_REQUIRED  ->  starts SAE, sets
 *                                         <-   OID_DOT11_ROS_SAE_SEND_FRAME (commit)
 *   transmits it as an Authentication frame
 *   AP's Authentication frames (algorithm 3)
 *   NDIS_STATUS_DOT11_ROS_SAE_FRAME_RECEIVED ->  feeds the engine, answers
 *                                         <-   OID_DOT11_ROS_SAE_SEND_FRAME (confirm)
 *                                         <-   OID_DOT11_ROS_SAE_RESULT (success, PMKID)
 *   associates (RSN element AKM 00-0F-AC:8, MFPC|MFPR, RSNXE when H2E),
 *   then ASSOCIATION_COMPLETION as usual; the 4-way handshake follows.
 *
 * A result of NWIFI_SAE_RESULT_PMKSA_CACHED instead tells the miniport to
 * authenticate with Open System and to name the cached PMKID in the RSN
 * element (IEEE 802.11-2020 12.6.10.3).  Any other failure result ends the
 * connect attempt with a failed ASSOCIATION_COMPLETION.
 *
 * The OID and status values sit in ranges the Native 802.11 definitions do
 * not use; they are private to ReactOS.
 */

#ifndef _NWIFI_SAE_H_
#define _NWIFI_SAE_H_

#define OID_DOT11_ROS_SAE_SEND_FRAME            0x0D010F01
#define OID_DOT11_ROS_SAE_RESULT                0x0D010F02

#define NDIS_STATUS_DOT11_ROS_SAE_AUTH_REQUIRED     ((NDIS_STATUS)0x40030F01L)
#define NDIS_STATUS_DOT11_ROS_SAE_FRAME_RECEIVED    ((NDIS_STATUS)0x40030F02L)

#define NWIFI_SAE_MAX_BODY          600

/* Body of NDIS_STATUS_DOT11_ROS_SAE_AUTH_REQUIRED. */
typedef struct _NWIFI_SAE_AUTH_REQUIRED
{
    ULONG Size;                     /* sizeof(NWIFI_SAE_AUTH_REQUIRED)        */
    UCHAR Bssid[6];
    UCHAR OwnAddress[6];
} NWIFI_SAE_AUTH_REQUIRED, *PNWIFI_SAE_AUTH_REQUIRED;

/* OID_DOT11_ROS_SAE_SEND_FRAME (set) and NDIS_STATUS_DOT11_ROS_SAE_FRAME_RECEIVED:
 * one Authentication frame body, from the Authentication Algorithm Number on. */
typedef struct _NWIFI_SAE_FRAME
{
    ULONG Size;                     /* FIELD_OFFSET(..., Body) + BodyLength   */
    UCHAR Peer[6];
    USHORT Reserved;
    ULONG BodyLength;
    UCHAR Body[1];
} NWIFI_SAE_FRAME, *PNWIFI_SAE_FRAME;

typedef enum _NWIFI_SAE_RESULT_CODE
{
    NWIFI_SAE_RESULT_SUCCESS = 0,       /* SAE accepted: associate with PMKID */
    NWIFI_SAE_RESULT_PMKSA_CACHED,      /* skip SAE: Open System + PMKID       */
    NWIFI_SAE_RESULT_FAILURE            /* give up                             */
} NWIFI_SAE_RESULT_CODE;

/* OID_DOT11_ROS_SAE_RESULT (set) */
typedef struct _NWIFI_SAE_RESULT
{
    ULONG Size;                     /* sizeof(NWIFI_SAE_RESULT)               */
    UCHAR Peer[6];
    USHORT StatusCode;              /* IEEE status for the failure            */
    NWIFI_SAE_RESULT_CODE Result;
    BOOLEAN HashToElement;          /* put an RSNXE with SAE-H2E in the assoc */
    BOOLEAN HavePmkid;
    UCHAR Pmkid[16];
} NWIFI_SAE_RESULT, *PNWIFI_SAE_RESULT;

#endif /* _NWIFI_SAE_H_ */
