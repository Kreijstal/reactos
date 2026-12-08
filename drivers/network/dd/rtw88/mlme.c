/*
 * PROJECT:     ReactOS Realtek RTL8821CU Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     802.11 station MLME: join, authenticate, associate, and the
 *              single background thread every radio operation runs on.
 *
 * nwifi's media-specific module drives this through the OID surface.  It
 * programs the desired SSID/BSSID, the authentication algorithm and the
 * cipher pair, then issues OID_DOT11_CONNECT_REQUEST, which carries no
 * payload: running scan/join/auth/assoc and reporting progress through the
 * NDIS_STATUS_DOT11_* indications is the miniport's job.  For a secure
 * network nwifi's supplicant then drives the 4-way handshake over the data
 * path and installs the resulting keys through the cipher-key OIDs.
 *
 * Everything that touches the radio - scanning, joining, harvesting the
 * receive ring, reaping transmit status - runs on the chip worker below.
 * That is deliberate: a scan resets the PHY across thirteen channels, and
 * anything running concurrently with that measures nothing.  It also means
 * the MLME can simply poll the receive ring while waiting for an
 * authentication or association response instead of needing a rendezvous
 * with a separate receive path.
 */

#include "rtw88.h"
#include <rsna_mfp.h>

#define NDEBUG
#include <debug.h>


/* How long to wait for one management response, and how many times to send
 * it before giving up.  802.11 leaves both to the implementation; these are
 * the values a station typically uses. */
#define RTW88_MGMT_TIMEOUT_MS      500
#define RTW88_MGMT_ATTEMPTS        3
#define RTW88_MGMT_POLL_MS         2

/* Chip-worker cadence.  Idle costs almost nothing; while a link is up the
 * loop is what moves receives upward and retires transmits. */
#define RTW88_POLL_IDLE_MS         50
#define RTW88_POLL_ACTIVE_MS       20

/* Liveness while associated (keep-alive, beacon loss, TX hang) is the
 * connection monitor's, in linkmon.h. */

/* RSN suite selectors (IEEE 802.11, table 9-131/9-133). */
#define RSN_SUITE_OUI_0             0x00
#define RSN_SUITE_OUI_1             0x0f
#define RSN_SUITE_OUI_2             0xac
#define RSN_CIPHER_USE_GROUP        0
#define RSN_CIPHER_WEP40            1
#define RSN_CIPHER_TKIP             2
#define RSN_CIPHER_CCMP             4
#define RSN_CIPHER_WEP104           5
#define RSN_CIPHER_BIP_CMAC_128     6
#define RSN_AKM_8021X               1
#define RSN_AKM_PSK                 2
#define RSN_AKM_SAE                 8
#define RSN_CAP_MFPR                0x0040
#define RSN_CAP_MFPC                0x0080

/* RSN Extension element (244), Extended RSN Capabilities bit 5. */
#define DOT11_IE_RSNX               244
#define RSNX_SAE_H2E                0x20

#define DOT11_AUTH_ALG_SAE          3
#define DOT11_STATUS_INVALID_PMKID  53

/* How long the host gets for the whole SAE exchange (it retransmits for
 * itself; four tries a second apart, plus the hash-to-element PT). */
#define RTW88_SAE_TIMEOUT_MS       8000

/* Largest RSN element we build: 22 bytes, plus a PMKID and the group
 * management cipher for WPA3. */
#define RTW88_MAX_RSN_IE           (22 + 2 + 16 + 4)

/* WPA1 (pre-RSN) uses the Microsoft OUI 00-50-F2; the cipher/AKM selector
 * numbers are the same as RSN (TKIP=2, CCMP=4, PSK AKM=2). */
#define WPA_SUITE_OUI_0             0x00
#define WPA_SUITE_OUI_1             0x50
#define WPA_SUITE_OUI_2             0xf2
#define WPA_IE_TYPE                 0x01

/* ================================================================== *
 *  Small helpers
 * ================================================================== */

static USHORT
RTW88ReadLe16(_In_reads_bytes_(2) const UCHAR *p)
{
    return (USHORT)(p[0] | ((USHORT)p[1] << 8));
}

static VOID
RTW88WriteLe16(_Out_writes_bytes_(2) PUCHAR p, _In_ USHORT v)
{
    p[0] = (UCHAR)(v & 0xff);
    p[1] = (UCHAR)(v >> 8);
}

static BOOLEAN
RTW88AddressEqual(_In_ const UCHAR *a, _In_ const UCHAR *b)
{
    return RtlCompareMemory(a, b, DOT11_ADDR_LEN) == DOT11_ADDR_LEN;
}

/* Locate one information element inside an IE blob. */
static const UCHAR *
RTW88FindIe(
    _In_reads_bytes_(Length) const UCHAR *Ies,
    _In_ ULONG Length,
    _In_ UCHAR Id,
    _Out_ PULONG IeLength)
{
    ULONG Offset = 0;

    *IeLength = 0;
    while (Offset + 2 <= Length)
    {
        UCHAR ThisId = Ies[Offset];
        ULONG ThisLength = Ies[Offset + 1];

        if (Offset + 2 + ThisLength > Length)
            break;
        if (ThisId == Id)
        {
            *IeLength = ThisLength;
            return &Ies[Offset + 2];
        }
        Offset += 2 + ThisLength;
    }
    return NULL;
}

/* ================================================================== *
 *  Radio and keys, through the rtw88 hardware layer
 * ================================================================== */

/* Retune: rtw_set_channel() for a 20 MHz channel, on the chip worker. */
VOID
RTW88Tune(_In_ PRTW88_ADAPTER Adapter, _In_ ULONG FrequencyMHz)
{
    ULONG Channel;

    if (FrequencyMHz == 2484)
        Channel = 14;
    else if (FrequencyMHz < 5000)
        Channel = (FrequencyMHz - 2407) / 5;
    else
        Channel = (FrequencyMHz - 5000) / 5;

    Rtw88HwSetChannel(Adapter->Hw, Channel);
    Adapter->CurrentChannelMHz = (USHORT)FrequencyMHz;
}

/*
 * The security CAM (sec.c upstream).  Index is nwifi's: 0-3 for the
 * default (group) keys by key ID, RTW88_KEY_PAIRWISE for the pairwise key.
 * The CAM holds only the temporal key; for TKIP the hardware does RC4 and
 * the ICV, and Michael stays in software as it does under mac80211
 * (IEEE80211_KEY_FLAG_GENERATE_MMIC): for a station that is only ever the
 * receive check on group frames (tkiprx.h).  Pairwise TKIP would need the
 * transmit Michael too and is refused, so a TKIP-only network is not
 * offered (oid.c); WPA2 networks with a TKIP group key work.
 */
NDIS_STATUS
RTW88SetCipherKey(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ ULONG Index,
    _In_ ULONG CipherAlgorithm,
    _In_reads_bytes_opt_(KeyLength) PUCHAR Key,
    _In_ ULONG KeyLength,
    _In_reads_bytes_opt_(DOT11_ADDR_LEN) PUCHAR MacAddress)
{
    ULONG HwCipher;
    int Cam;

    if (Index != RTW88_KEY_PAIRWISE && Index >= DOT11_MAX_NUM_DEFAULT_KEY)
        return NDIS_STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        DPRINT1("rtw88: key install at IRQL %u refused\n", KeGetCurrentIrql());
        return NDIS_STATUS_FAILURE;
    }

    if (Key == NULL || KeyLength == 0 ||
        CipherAlgorithm == DOT11_CIPHER_ALGO_NONE)
    {
        if (Index == RTW88_KEY_PAIRWISE)
        {
            if (Adapter->PairwiseCam >= 0)
                Rtw88HwClearKey(Adapter->Hw, Adapter->PairwiseCam);
            Adapter->PairwiseCam = -1;
            Adapter->PairwiseKeyValid = FALSE;
            Adapter->MgmtTkValid = FALSE;
            RtlSecureZeroMemory(Adapter->MgmtTk, sizeof(Adapter->MgmtTk));
        }
        else
        {
            /* Only this key ID goes: during a rekey the other GTK is still
             * in use. */
            if (Adapter->GroupKeyMask & (1UL << Index))
                Rtw88HwClearKey(Adapter->Hw, (int)Index);
            AR9485TkipGroupMicClear(&Adapter->GroupRxMic, Index);
            Adapter->GroupKeyMask &= ~(1UL << Index);
            Adapter->GroupKeyValid = (Adapter->GroupKeyMask != 0);
        }
        return NDIS_STATUS_SUCCESS;
    }

    switch (CipherAlgorithm)
    {
        case DOT11_CIPHER_ALGO_CCMP:
            if (KeyLength != 16)
                return NDIS_STATUS_INVALID_LENGTH;
            HwCipher = RTW88_CIPHER_CCMP;
            break;

        case DOT11_CIPHER_ALGO_WEP40:
            if (KeyLength < 5)
                return NDIS_STATUS_INVALID_LENGTH;
            HwCipher = RTW88_CIPHER_WEP40;
            KeyLength = 5;
            break;

        case DOT11_CIPHER_ALGO_WEP104:
            if (KeyLength < 13)
                return NDIS_STATUS_INVALID_LENGTH;
            HwCipher = RTW88_CIPHER_WEP104;
            KeyLength = 13;
            break;

        case DOT11_CIPHER_ALGO_TKIP:
            /* TK(16) | authenticator TX MIC(8) | authenticator RX MIC(8),
             * the order of the EAPOL key data. */
            if (KeyLength != 32)
                return NDIS_STATUS_INVALID_LENGTH;
            if (Index == RTW88_KEY_PAIRWISE)
            {
                DPRINT1("rtw88: pairwise TKIP is not supported\n");
                return NDIS_STATUS_NOT_SUPPORTED;
            }
            HwCipher = RTW88_CIPHER_TKIP;
            break;

        default:
            DPRINT1("rtw88: cipher 0x%08lx not implemented\n", CipherAlgorithm);
            return NDIS_STATUS_NOT_SUPPORTED;
    }

    if (Index == RTW88_KEY_PAIRWISE)
    {
        if (Adapter->PairwiseCam >= 0)
            Rtw88HwClearKey(Adapter->Hw, Adapter->PairwiseCam);
        Cam = Rtw88HwSetKey(Adapter->Hw, 1, 0, HwCipher, Key,
                            HwCipher == RTW88_CIPHER_TKIP ? 16 : KeyLength,
                            MacAddress ? MacAddress : Adapter->Bssid);
        if (Cam < 0)
        {
            Adapter->PairwiseCam = -1;
            return NDIS_STATUS_RESOURCES;
        }
        Adapter->PairwiseCam = Cam;
        Adapter->PairwisePn = 1;
        Adapter->PairwiseKeyValid = TRUE;
        /* 802.11w: protected management frames use the same TK. */
        Adapter->MgmtTkValid = FALSE;
        if (CipherAlgorithm == DOT11_CIPHER_ALGO_CCMP && KeyLength == 16)
        {
            NdisMoveMemory(Adapter->MgmtTk, Key, 16);
            Adapter->MgmtRxPn = 0;
            Adapter->MgmtTkValid = TRUE;
        }
    }
    else
    {
        Cam = Rtw88HwSetKey(Adapter->Hw, 0, Index, HwCipher, Key,
                            HwCipher == RTW88_CIPHER_TKIP ? 16 : KeyLength, NULL);
        if (Cam < 0)
            return NDIS_STATUS_RESOURCES;

        /* The station's RX Michael key is the authenticator's TX key. */
        if (HwCipher == RTW88_CIPHER_TKIP)
            AR9485TkipGroupMicSet(&Adapter->GroupRxMic, Index, Key + 16);
        else
            AR9485TkipGroupMicClear(&Adapter->GroupRxMic, Index);

        Adapter->GroupKeyValid = TRUE;
        Adapter->GroupKeyMask |= 1UL << Index;
        Adapter->LastGroupKeyId = Index;
        Adapter->GroupKeyInstalls++;
    }

    DPRINT1("rtw88: key %lu -> CAM %d, cipher 0x%08lx, %lu bytes (group installs %lu)\n",
            Index, Cam, CipherAlgorithm, KeyLength, Adapter->GroupKeyInstalls);
    return NDIS_STATUS_SUCCESS;
}

/* ================================================================== *
 *  Status indications
 * ================================================================== */

static VOID
RTW88IndicateStatus(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ NDIS_STATUS StatusCode,
    _In_reads_bytes_(BufferSize) PVOID Buffer,
    _In_ ULONG BufferSize)
{
    NDIS_STATUS_INDICATION Indication;

    NdisZeroMemory(&Indication, sizeof(Indication));
    Indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    Indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    Indication.Header.Size = sizeof(Indication);
    Indication.SourceHandle = Adapter->MiniportAdapterHandle;
    Indication.StatusCode = StatusCode;
    Indication.StatusBuffer = Buffer;
    Indication.StatusBufferSize = BufferSize;
    NdisMIndicateStatusEx(Adapter->MiniportAdapterHandle, &Indication);
}

VOID
RTW88IndicateLinkState(_In_ PRTW88_ADAPTER Adapter, _In_ BOOLEAN Connected)
{
    NDIS_LINK_STATE LinkState;

    NdisZeroMemory(&LinkState, sizeof(LinkState));
    LinkState.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    LinkState.Header.Revision = NDIS_LINK_STATE_REVISION_1;
    LinkState.Header.Size = sizeof(LinkState);
    LinkState.MediaConnectState = Connected ? MediaConnectStateConnected
                                            : MediaConnectStateDisconnected;
    LinkState.MediaDuplexState = MediaDuplexStateFull;
    /* In 100 bps units.  11 Mbit is what the data path actually asks the
     * hardware for, so report that rather than a headline number. */
    LinkState.XmitLinkSpeed = Connected ? 110000ULL : NDIS_LINK_SPEED_UNKNOWN;
    LinkState.RcvLinkSpeed  = Connected ? 110000ULL : NDIS_LINK_SPEED_UNKNOWN;
    LinkState.PauseFunctions = NdisPauseFunctionsUnsupported;

    RTW88IndicateStatus(Adapter, NDIS_STATUS_LINK_STATE,
                         &LinkState, sizeof(LinkState));
}

static VOID
RTW88IndicateConnectionStart(_In_ PRTW88_ADAPTER Adapter)
{
    DOT11_CONNECTION_START_PARAMETERS Parameters;

    NdisZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Parameters.Header.Revision = DOT11_CONNECTION_START_PARAMETERS_REVISION_1;
    Parameters.Header.Size = sizeof(Parameters);
    Parameters.BSSType = dot11_BSS_type_infrastructure;

    RTW88IndicateStatus(Adapter, NDIS_STATUS_DOT11_CONNECTION_START,
                         &Parameters, sizeof(Parameters));
}

static VOID
RTW88IndicateConnectionCompletion(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ ULONG Status)
{
    DOT11_CONNECTION_COMPLETION_PARAMETERS Parameters;

    NdisZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Parameters.Header.Revision = DOT11_CONNECTION_COMPLETION_PARAMETERS_REVISION_1;
    Parameters.Header.Size = sizeof(Parameters);
    Parameters.uStatus = Status;

    RTW88IndicateStatus(Adapter, NDIS_STATUS_DOT11_CONNECTION_COMPLETION,
                         &Parameters, sizeof(Parameters));
}

static VOID
RTW88IndicateAssociationStart(_In_ PRTW88_ADAPTER Adapter)
{
    DOT11_ASSOCIATION_START_PARAMETERS Parameters;

    NdisZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Parameters.Header.Revision = DOT11_ASSOCIATION_START_PARAMETERS_REVISION_1;
    Parameters.Header.Size = sizeof(Parameters);
    NdisMoveMemory(Parameters.MacAddr, Adapter->Bssid, DOT11_ADDR_LEN);
    Parameters.SSID = Adapter->DesiredSsid;

    RTW88IndicateStatus(Adapter, NDIS_STATUS_DOT11_ASSOCIATION_START,
                         &Parameters, sizeof(Parameters));
}

static VOID
RTW88IndicateAssociationCompletion(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ ULONG Status)
{
    struct
    {
        DOT11_ASSOCIATION_COMPLETION_PARAMETERS Parameters;
        UCHAR Bodies[sizeof(((PRTW88_ADAPTER)0)->AssocRequestBody) +
                     sizeof(((PRTW88_ADAPTER)0)->AssocResponseBody)];
    } Completion;
    PDOT11_ASSOCIATION_COMPLETION_PARAMETERS Parameters = &Completion.Parameters;
    ULONG Size = sizeof(*Parameters);

    NdisZeroMemory(&Completion, sizeof(Completion));
    Parameters->Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Parameters->Header.Revision = DOT11_ASSOCIATION_COMPLETION_PARAMETERS_REVISION_1;
    Parameters->Header.Size = sizeof(*Parameters);
    NdisMoveMemory(Parameters->MacAddr, Adapter->Bssid, DOT11_ADDR_LEN);
    Parameters->uStatus = Status;
    Parameters->bPortAuthorized = FALSE;

    if (Status == DOT11_ASSOC_STATUS_SUCCESS)
    {
        Parameters->AuthAlgo = Adapter->AuthAlgorithm;
        Parameters->UnicastCipher = Adapter->UnicastCipher;
        Parameters->MulticastCipher = Adapter->MulticastCipher;
        Parameters->DSInfo = DOT11_DS_UNKNOWN;
    }

    /* The association request and response bodies follow the structure,
     * as on Windows.  The request is what nwifi's supplicant needs: the
     * RSN element in message 2 of the 4-way handshake must be the one we
     * associated with, and only this driver knows what that was. */
    if (Adapter->AssocRequestLength != 0)
    {
        Parameters->uAssocReqOffset = Size;
        Parameters->uAssocReqSize = Adapter->AssocRequestLength;
        NdisMoveMemory((PUCHAR)&Completion + Size, Adapter->AssocRequestBody,
                       Adapter->AssocRequestLength);
        Size += Adapter->AssocRequestLength;
    }
    if (Adapter->AssocResponseLength != 0)
    {
        Parameters->uAssocRespOffset = Size;
        Parameters->uAssocRespSize = Adapter->AssocResponseLength;
        NdisMoveMemory((PUCHAR)&Completion + Size, Adapter->AssocResponseBody,
                       Adapter->AssocResponseLength);
        Size += Adapter->AssocResponseLength;
    }

    RTW88IndicateStatus(Adapter, NDIS_STATUS_DOT11_ASSOCIATION_COMPLETION,
                         &Completion, Size);
}

static VOID
RTW88IndicateDisassociation(_In_ PRTW88_ADAPTER Adapter, _In_ ULONG Reason)
{
    DOT11_DISASSOCIATION_PARAMETERS Parameters;

    NdisZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Parameters.Header.Revision = DOT11_DISASSOCIATION_PARAMETERS_REVISION_1;
    Parameters.Header.Size = sizeof(Parameters);
    NdisMoveMemory(Parameters.MacAddr, Adapter->Bssid, DOT11_ADDR_LEN);
    Parameters.uReason = Reason;

    RTW88IndicateStatus(Adapter, NDIS_STATUS_DOT11_DISASSOCIATION,
                         &Parameters, sizeof(Parameters));
}

/* ================================================================== *
 *  Management-frame construction
 * ================================================================== */

static ULONG
RTW88BuildMacHeader(
    _Out_writes_bytes_(DOT11_MAC_HEADER_LEN) PUCHAR Frame,
    _In_ UCHAR Subtype,
    _In_ const UCHAR *Bssid,
    _In_ const UCHAR *SourceAddress)
{
    PDOT11_MAC_HEADER_3ADDR Header = (PDOT11_MAC_HEADER_3ADDR)Frame;

    NdisZeroMemory(Header, DOT11_MAC_HEADER_LEN);
    Header->FrameControl[0] = (UCHAR)(DOT11_FC0_TYPE_MGMT | Subtype);
    Header->FrameControl[1] = 0;
    Header->Duration = 0;
    /* A management frame to the AP addresses it three times over: receiver,
     * transmitter, and the BSS it belongs to. */
    NdisMoveMemory(Header->Address1, Bssid, DOT11_ADDR_LEN);
    NdisMoveMemory(Header->Address2, SourceAddress, DOT11_ADDR_LEN);
    NdisMoveMemory(Header->Address3, Bssid, DOT11_ADDR_LEN);
    /* RTW88TransmitFrame() fills the sequence number in, for this frame
     * and for the ones nwifi builds, from one counter. */
    Header->SequenceControl = 0;

    return DOT11_MAC_HEADER_LEN;
}

/* Map a dot11 cipher onto its RSN suite selector. */
static UCHAR
RTW88RsnCipherSuite(_In_ ULONG CipherAlgorithm)
{
    switch (CipherAlgorithm)
    {
        case DOT11_CIPHER_ALGO_CCMP:    return RSN_CIPHER_CCMP;
        case DOT11_CIPHER_ALGO_TKIP:    return RSN_CIPHER_TKIP;
        case DOT11_CIPHER_ALGO_WEP40:   return RSN_CIPHER_WEP40;
        case DOT11_CIPHER_ALGO_WEP104:  return RSN_CIPHER_WEP104;
        default:                        return RSN_CIPHER_USE_GROUP;
    }
}

static BOOLEAN
RTW88IsRsnaAuth(_In_ ULONG AuthAlgorithm)
{
    return AuthAlgorithm == DOT11_AUTH_ALGO_RSNA ||
           AuthAlgorithm == DOT11_AUTH_ALGO_RSNA_PSK ||
           AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE;
}

/*
 * The RSN element we offer in the association request.  The pairwise suite is
 * ours to choose from what the AP offers, so it comes from the unicast cipher
 * nwifi programmed.  The group suite is NOT ours to choose: 802.11 requires
 * the request to echo the AP's advertised group cipher, so it comes from
 * Adapter->MulticastCipher, which RTW88AdoptBss has already reconciled with
 * the beacon.  Offering a group cipher the AP did not choose is refused with
 * status 41 (invalid group cipher).
 */
static ULONG
RTW88BuildRsnIe(_In_ PRTW88_ADAPTER Adapter, _Out_writes_bytes_(RTW88_MAX_RSN_IE) PUCHAR Out)
{
    ULONG i = 0;
    BOOLEAN Sae = (Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE);

    Out[i++] = DOT11_IE_RSN;
    Out[i++] = 0;                            /* length, filled in below */
    RTW88WriteLe16(&Out[i], 1);  i += 2;    /* RSN version */

    Out[i++] = RSN_SUITE_OUI_0; Out[i++] = RSN_SUITE_OUI_1; Out[i++] = RSN_SUITE_OUI_2;
    Out[i++] = RTW88RsnCipherSuite(Adapter->MulticastCipher);

    RTW88WriteLe16(&Out[i], 1);  i += 2;    /* one pairwise suite */
    Out[i++] = RSN_SUITE_OUI_0; Out[i++] = RSN_SUITE_OUI_1; Out[i++] = RSN_SUITE_OUI_2;
    Out[i++] = RTW88RsnCipherSuite(Adapter->UnicastCipher);

    RTW88WriteLe16(&Out[i], 1);  i += 2;    /* one AKM suite */
    Out[i++] = RSN_SUITE_OUI_0; Out[i++] = RSN_SUITE_OUI_1; Out[i++] = RSN_SUITE_OUI_2;
    Out[i++] = Sae ? RSN_AKM_SAE :
               (Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_RSNA_PSK) ? RSN_AKM_PSK
                                                                    : RSN_AKM_8021X;

    if (!Sae)
    {
        RTW88WriteLe16(&Out[i], 0);  i += 2;    /* no RSN capabilities */
    }
    else
    {
        /* WPA3-Personal requires management frame protection (MFPC and
         * MFPR), names the PMKID when it reuses a cached PMKSA, and states
         * the group management cipher (BIP-CMAC-128). */
        RTW88WriteLe16(&Out[i], RSN_CAP_MFPC | RSN_CAP_MFPR);  i += 2;
        if (Adapter->SaeResult.HavePmkid &&
            Adapter->SaeResult.Result == NWIFI_SAE_RESULT_PMKSA_CACHED)
        {
            RTW88WriteLe16(&Out[i], 1);  i += 2;
            NdisMoveMemory(&Out[i], Adapter->SaeResult.Pmkid, 16);
            i += 16;
        }
        else
        {
            RTW88WriteLe16(&Out[i], 0);  i += 2;
        }
        Out[i++] = RSN_SUITE_OUI_0; Out[i++] = RSN_SUITE_OUI_1; Out[i++] = RSN_SUITE_OUI_2;
        Out[i++] = RSN_CIPHER_BIP_CMAC_128;
    }

    Out[1] = (UCHAR)(i - 2);
    NT_ASSERT(i <= RTW88_MAX_RSN_IE);
    return i;
}

/*
 * The WPA1 information element (element 221, Microsoft OUI 00-50-F2 type 1).
 * A pure-WPA AP (hostapd wpa=1) advertises only this element and rejects an
 * association request that carries an RSN element (48) instead -- hostapd logs
 * "No WPA/RSN IE in association request" and the STA never leaves AUTH.  So
 * WPA-PSK must offer the vendor IE.  Suite selectors mirror the RSN numbering
 * (RTW88RsnCipherSuite) under the WPA OUI; the group cipher again echoes the
 * AP's, carried in Adapter->MulticastCipher.
 */
static ULONG
RTW88BuildWpaIe(_In_ PRTW88_ADAPTER Adapter, _Out_writes_bytes_(24) PUCHAR Out)
{
    ULONG i = 0;

    Out[i++] = DOT11_IE_VENDOR_SPECIFIC;
    Out[i++] = 22;
    Out[i++] = WPA_SUITE_OUI_0; Out[i++] = WPA_SUITE_OUI_1; Out[i++] = WPA_SUITE_OUI_2;
    Out[i++] = WPA_IE_TYPE;
    RTW88WriteLe16(&Out[i], 1);  i += 2;    /* WPA version */

    Out[i++] = WPA_SUITE_OUI_0; Out[i++] = WPA_SUITE_OUI_1; Out[i++] = WPA_SUITE_OUI_2;
    Out[i++] = RTW88RsnCipherSuite(Adapter->MulticastCipher);

    RTW88WriteLe16(&Out[i], 1);  i += 2;    /* one pairwise suite */
    Out[i++] = WPA_SUITE_OUI_0; Out[i++] = WPA_SUITE_OUI_1; Out[i++] = WPA_SUITE_OUI_2;
    Out[i++] = RTW88RsnCipherSuite(Adapter->UnicastCipher);

    RTW88WriteLe16(&Out[i], 1);  i += 2;    /* one AKM suite */
    Out[i++] = WPA_SUITE_OUI_0; Out[i++] = WPA_SUITE_OUI_1; Out[i++] = WPA_SUITE_OUI_2;
    Out[i++] = RSN_AKM_PSK;

    NT_ASSERT(i == 24);
    return i;
}

static NDIS_STATUS
RTW88SendAuthenticate(_In_ PRTW88_ADAPTER Adapter)
{
    UCHAR Frame[DOT11_MAC_HEADER_LEN + 6];
    ULONG Length;

    Length = RTW88BuildMacHeader(Frame, DOT11_FC0_SUBTYPE_AUTH,
                                  Adapter->Bssid, Adapter->CurrentMacAddress);
    /* Open System even for WPA2: RSNA authenticates in the 4-way handshake,
     * not in the 802.11 authentication exchange. */
    RTW88WriteLe16(&Frame[Length], DOT11_AUTH_ALG_OPEN);       Length += 2;
    RTW88WriteLe16(&Frame[Length], 1);                          Length += 2;
    RTW88WriteLe16(&Frame[Length], 0);                          Length += 2;

    return RTW88TransmitFrame(Adapter, Frame, Length, RTW88_TX_MGMT,
                              RTW88_SEC_NONE, NULL, FALSE);
}

static NDIS_STATUS
RTW88SendAssociate(_In_ PRTW88_ADAPTER Adapter)
{
    UCHAR Frame[DOT11_MAC_HEADER_LEN + 4 + 2 + DOT11_SSID_MAX_LENGTH +
                2 + sizeof(Adapter->BssRates) + RTW88_MAX_RSN_IE + 3];
    ULONG Length;
    USHORT Capability;
    ULONG RateCount, Extended;

    Length = RTW88BuildMacHeader(Frame, DOT11_FC0_SUBTYPE_ASSOC_REQ,
                                  Adapter->Bssid, Adapter->CurrentMacAddress);

    Capability = DOT11_CAPABILITY_ESS | DOT11_CAPABILITY_SHORT_PREAMBLE;
    if (Adapter->BssCapability & DOT11_CAPABILITY_PRIVACY)
        Capability |= DOT11_CAPABILITY_PRIVACY;
    if (Adapter->BssCapability & DOT11_CAPABILITY_SHORT_SLOT)
        Capability |= DOT11_CAPABILITY_SHORT_SLOT;
    RTW88WriteLe16(&Frame[Length], Capability);    Length += 2;
    RTW88WriteLe16(&Frame[Length], 10);            Length += 2;  /* listen interval */

    /* SSID element. */
    Frame[Length++] = DOT11_IE_SSID;
    Frame[Length++] = (UCHAR)Adapter->DesiredSsid.uSSIDLength;
    NdisMoveMemory(&Frame[Length], Adapter->DesiredSsid.ucSSID,
                   Adapter->DesiredSsid.uSSIDLength);
    Length += Adapter->DesiredSsid.uSSIDLength;

    /* Supported rates, echoing what the BSS advertised.  The element holds
     * at most eight; anything beyond goes in the extended element. */
    RateCount = min(Adapter->BssRateCount, 8UL);
    if (RateCount != 0)
    {
        Frame[Length++] = DOT11_IE_SUPPORTED_RATES;
        Frame[Length++] = (UCHAR)RateCount;
        NdisMoveMemory(&Frame[Length], Adapter->BssRates, RateCount);
        Length += RateCount;

        Extended = Adapter->BssRateCount - RateCount;
        if (Extended != 0)
        {
            Frame[Length++] = DOT11_IE_EXTENDED_RATES;
            Frame[Length++] = (UCHAR)Extended;
            NdisMoveMemory(&Frame[Length], Adapter->BssRates + RateCount, Extended);
            Length += Extended;
        }
    }

    if (RTW88IsRsnaAuth(Adapter->AuthAlgorithm))
        Length += RTW88BuildRsnIe(Adapter, &Frame[Length]);

    /* An SAE password element from hash-to-element must be stated in the
     * association request, or the AP assumes a downgrade (12.4.4.2.3). */
    if (Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE &&
        Adapter->SaeResult.HashToElement)
    {
        Frame[Length++] = DOT11_IE_RSNX;
        Frame[Length++] = 1;
        Frame[Length++] = RSNX_SAE_H2E;
    }
    else if (Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_WPA_PSK ||
             Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_WPA)
        Length += RTW88BuildWpaIe(Adapter, &Frame[Length]);

    NT_ASSERT(Length <= sizeof(Frame));
    C_ASSERT(sizeof(Frame) - DOT11_MAC_HEADER_LEN <=
             sizeof(Adapter->AssocRequestBody));
    Adapter->AssocRequestLength = Length - DOT11_MAC_HEADER_LEN;
    NdisMoveMemory(Adapter->AssocRequestBody, Frame + DOT11_MAC_HEADER_LEN,
                   Adapter->AssocRequestLength);
    Adapter->AssocResponseLength = 0;
    return RTW88TransmitFrame(Adapter, Frame, Length, RTW88_TX_MGMT,
                              RTW88_SEC_NONE, NULL, FALSE);
}

static VOID
RTW88SendDeauthenticate(_In_ PRTW88_ADAPTER Adapter, _In_ USHORT Reason)
{
    UCHAR Frame[DOT11_MAC_HEADER_LEN + 2];
    ULONG Length;

    Length = RTW88BuildMacHeader(Frame, DOT11_FC0_SUBTYPE_DEAUTH,
                                  Adapter->Bssid, Adapter->CurrentMacAddress);
    RTW88WriteLe16(&Frame[Length], Reason);    Length += 2;

    (VOID)RTW88TransmitFrame(Adapter, Frame, Length, RTW88_TX_MGMT,
                              RTW88_SEC_NONE, NULL, FALSE);
}

/* ================================================================== *
 *  WPA3: external SAE (nwifi_sae.h)
 * ================================================================== */

static VOID
RTW88IndicateSaeAuthRequired(_In_ PRTW88_ADAPTER Adapter)
{
    NWIFI_SAE_AUTH_REQUIRED Required;

    NdisZeroMemory(&Required, sizeof(Required));
    Required.Size = sizeof(Required);
    NdisMoveMemory(Required.Bssid, Adapter->Bssid, DOT11_ADDR_LEN);
    NdisMoveMemory(Required.OwnAddress, Adapter->CurrentMacAddress, DOT11_ADDR_LEN);
    RTW88IndicateStatus(Adapter, NDIS_STATUS_DOT11_ROS_SAE_AUTH_REQUIRED,
                         &Required, sizeof(Required));
}

static VOID
RTW88IndicateSaeFrame(
    _In_ PRTW88_ADAPTER Adapter,
    _In_reads_bytes_(Length) PUCHAR Body,
    _In_ ULONG Length)
{
    UCHAR Buffer[FIELD_OFFSET(NWIFI_SAE_FRAME, Body) + NWIFI_SAE_MAX_BODY];
    PNWIFI_SAE_FRAME Frame = (PNWIFI_SAE_FRAME)Buffer;

    if (Length > NWIFI_SAE_MAX_BODY)
        return;
    Frame->Size = FIELD_OFFSET(NWIFI_SAE_FRAME, Body) + Length;
    NdisMoveMemory(Frame->Peer, Adapter->Bssid, DOT11_ADDR_LEN);
    Frame->Reserved = 0;
    Frame->BodyLength = Length;
    NdisMoveMemory(Frame->Body, Body, Length);
    RTW88IndicateStatus(Adapter, NDIS_STATUS_DOT11_ROS_SAE_FRAME_RECEIVED,
                         Frame, Frame->Size);
}

/* OID_DOT11_ROS_SAE_SEND_FRAME: one SAE Authentication frame from nwifi. */
NDIS_STATUS
RTW88SaeSendFrame(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ PNWIFI_SAE_FRAME SaeFrame)
{
    UCHAR Frame[DOT11_MAC_HEADER_LEN + NWIFI_SAE_MAX_BODY];
    ULONG Length;

    if (Adapter->AuthAlgorithm != DOT11_AUTH_ALGO_WPA3_SAE ||
        Adapter->MlmeState != RTW88MlmeAuthenticating ||
        !RTW88AddressEqual(SaeFrame->Peer, Adapter->Bssid))
        return NDIS_STATUS_INVALID_STATE;
    if (SaeFrame->BodyLength < 6 || SaeFrame->BodyLength > NWIFI_SAE_MAX_BODY ||
        RTW88ReadLe16(SaeFrame->Body) != DOT11_AUTH_ALG_SAE)
        return NDIS_STATUS_INVALID_DATA;

    Length = RTW88BuildMacHeader(Frame, DOT11_FC0_SUBTYPE_AUTH,
                                  Adapter->Bssid, Adapter->CurrentMacAddress);
    NdisMoveMemory(&Frame[Length], SaeFrame->Body, SaeFrame->BodyLength);
    Length += SaeFrame->BodyLength;
    return RTW88TransmitFrame(Adapter, Frame, Length, RTW88_TX_MGMT,
                              RTW88_SEC_NONE, NULL, FALSE);
}

/* OID_DOT11_ROS_SAE_RESULT: nwifi's verdict, which the MLME waits for. */
NDIS_STATUS
RTW88SaeSetResult(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ PNWIFI_SAE_RESULT Result)
{
    if (!RTW88AddressEqual(Result->Peer, Adapter->Bssid))
        return NDIS_STATUS_INVALID_DATA;
    Adapter->SaeResult = *Result;
    InterlockedExchange(&Adapter->SaeResultSeen, 1);
    return NDIS_STATUS_SUCCESS;
}

/* The IGTK arrives as a BIP default key at index 4 or 5; it never goes to
 * the key cache (whose index 4 is the pairwise slot). */
NDIS_STATUS
RTW88SetIgtk(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ ULONG KeyIndex,
    _In_reads_bytes_opt_(KeyLength) PUCHAR Key,
    _In_ ULONG KeyLength)
{
    if (Key == NULL || KeyLength == 0)
    {
        RtlSecureZeroMemory(Adapter->Igtk, sizeof(Adapter->Igtk));
        Adapter->IgtkValid = FALSE;
        return NDIS_STATUS_SUCCESS;
    }
    if (KeyLength != sizeof(Adapter->Igtk) || (KeyIndex != 4 && KeyIndex != 5))
        return NDIS_STATUS_INVALID_DATA;
    NdisMoveMemory(Adapter->Igtk, Key, KeyLength);
    Adapter->IgtkKeyId = (USHORT)KeyIndex;
    Adapter->IgtkRxIpn = 0;
    Adapter->IgtkValid = TRUE;
    DPRINT1("rtw88: IGTK %lu installed; broadcast management frames need BIP\n",
            KeyIndex);
    return NDIS_STATUS_SUCCESS;
}

static ULONG64
RTW88Pn48(_In_reads_bytes_(6) const UCHAR *Pn)
{
    return ((ULONG64)Pn[0] << 40) | ((ULONG64)Pn[1] << 32) |
           ((ULONG64)Pn[2] << 24) | ((ULONG64)Pn[3] << 16) |
           ((ULONG64)Pn[4] << 8) | (ULONG64)Pn[5];
}

/*
 * 802.11w for deauthentication and disassociation: once the link has its
 * keys, an individually addressed one must be CCMP-protected and a group
 * addressed one must carry a valid MMIE, or it is a forgery to ignore
 * (12.6.20).  Before the keys, they are taken as they come.
 */
static BOOLEAN
RTW88MgmtDisconnectTrusted(
    _In_ PRTW88_ADAPTER Adapter,
    _In_reads_bytes_(Length) PUCHAR Frame,
    _In_ ULONG Length,
    _In_ BOOLEAN WasProtected)
{
    BOOLEAN Group = (Frame[4] & 0x01) != 0;

    if (!Adapter->Pmf || !Adapter->MgmtTkValid)
        return TRUE;

    if (!Group)
        return WasProtected;

    if (!Adapter->IgtkValid)
        return TRUE;
    {
        USHORT KeyId;
        UCHAR Ipn[6];
        ULONG64 Ipn64;

        if (RsnaBipVerify(Adapter->Igtk, Frame, Length, &KeyId, Ipn) != 0 ||
            KeyId != Adapter->IgtkKeyId)
            return FALSE;
        Ipn64 = RTW88Pn48(Ipn);
        if (Ipn64 <= Adapter->IgtkRxIpn)
            return FALSE;
        Adapter->IgtkRxIpn = Ipn64;
        return TRUE;
    }
}

/* ================================================================== *
 *  Management-frame reception
 * ================================================================== */

VOID
RTW88MlmeReceiveManagement(
    _In_ PRTW88_ADAPTER Adapter,
    _In_reads_bytes_(Length) PUCHAR Frame,
    _In_ ULONG Length,
    _In_ BOOLEAN HwDecrypted)
{
    PDOT11_MAC_HEADER_3ADDR Header = (PDOT11_MAC_HEADER_3ADDR)Frame;
    PUCHAR Body = Frame + DOT11_MAC_HEADER_LEN;
    ULONG BodyLength = Length - DOT11_MAC_HEADER_LEN;
    UCHAR Subtype;
    UCHAR Plain[256];
    BOOLEAN Protected = FALSE;

    if (Length < DOT11_MAC_HEADER_LEN)
        return;

    Subtype = Header->FrameControl[0] & DOT11_FC0_SUBTYPE_MASK;

    /* Only the BSS we are joining or hold has anything to say to us. */
    if (Adapter->MlmeState == RTW88MlmeIdle ||
        !RTW88AddressEqual(Header->Address3, Adapter->Bssid))
        return;
    if (!RTW88AddressEqual(Header->Address1, Adapter->CurrentMacAddress) &&
        Subtype != DOT11_FC0_SUBTYPE_BEACON &&
        (Header->Address1[0] & 0x01) == 0)
        return;

    /* A protected management frame (802.11w) is CCMP under the pairwise
     * key.  The RTL8821C's key search may already have decrypted it (the
     * receive descriptor says so), leaving the CCMP header and MIC around
     * the plaintext as it does for data; otherwise open it here. */
    if ((Header->FrameControl[1] & DOT11_FC1_PROTECTED) && HwDecrypted)
    {
        ULONG64 Pn64;
        const UCHAR *Iv = Frame + DOT11_MAC_HEADER_LEN;

        if (!Adapter->MgmtTkValid || (Header->Address1[0] & 0x01) ||
            Length <= DOT11_MAC_HEADER_LEN + RSNA_CCMP_HDR_LEN + RSNA_CCMP_MIC_LEN ||
            Length - DOT11_MAC_HEADER_LEN - RSNA_CCMP_HDR_LEN - RSNA_CCMP_MIC_LEN >
                sizeof(Plain))
        {
            Adapter->MgmtUnprotectedDropped++;
            return;
        }
        Pn64 = (ULONG64)Iv[0] | ((ULONG64)Iv[1] << 8) | ((ULONG64)Iv[4] << 16) |
               ((ULONG64)Iv[5] << 24) | ((ULONG64)Iv[6] << 32) | ((ULONG64)Iv[7] << 40);
        if (Pn64 <= Adapter->MgmtRxPn)
        {
            Adapter->MgmtUnprotectedDropped++;
            return;
        }
        Adapter->MgmtRxPn = Pn64;
        BodyLength = Length - DOT11_MAC_HEADER_LEN - RSNA_CCMP_HDR_LEN - RSNA_CCMP_MIC_LEN;
        NdisMoveMemory(Plain, Frame + DOT11_MAC_HEADER_LEN + RSNA_CCMP_HDR_LEN, BodyLength);
        Body = Plain;
        Protected = TRUE;
    }
    else if (Header->FrameControl[1] & DOT11_FC1_PROTECTED)
    {
        UCHAR Pn[6];
        rsna_size PlainLength;
        ULONG64 Pn64;

        if (!Adapter->MgmtTkValid || (Header->Address1[0] & 0x01) ||
            Length > DOT11_MAC_HEADER_LEN + RSNA_CCMP_HDR_LEN +
                     sizeof(Plain) + RSNA_CCMP_MIC_LEN ||
            RsnaCcmpDecryptMgmt(Adapter->MgmtTk, Frame, Length, Plain,
                                &PlainLength, Pn) != 0)
        {
            Adapter->MgmtUnprotectedDropped++;
            return;
        }
        Pn64 = RTW88Pn48(Pn);
        if (Pn64 <= Adapter->MgmtRxPn)
        {
            Adapter->MgmtUnprotectedDropped++;
            return;
        }
        Adapter->MgmtRxPn = Pn64;
        Body = Plain;
        BodyLength = (ULONG)PlainLength;
        Protected = TRUE;
    }

    switch (Subtype)
    {
        case DOT11_FC0_SUBTYPE_AUTH:
        {
            USHORT Sequence;

            if (BodyLength < 6)
                return;
            /* WPA3: SAE frames belong to nwifi's SAE engine. */
            if (RTW88ReadLe16(Body) == DOT11_AUTH_ALG_SAE)
            {
                if (Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE &&
                    Adapter->MlmeState == RTW88MlmeAuthenticating)
                    RTW88IndicateSaeFrame(Adapter, Body, BodyLength);
                return;
            }
            Sequence = RTW88ReadLe16(Body + 2);
            /* Sequence 2 is the AP's half of an Open System exchange. */
            if (Sequence != 2)
                return;
            Adapter->AuthStatus = RTW88ReadLe16(Body + 4);
            InterlockedExchange(&Adapter->AuthResponseSeen, 1);
            DPRINT1("rtw88: authentication response status %u\n",
                    Adapter->AuthStatus);
            break;
        }

        case DOT11_FC0_SUBTYPE_ASSOC_RESP:
        case DOT11_FC0_SUBTYPE_REASSOC_RESP:
        {
            if (BodyLength < 6)
                return;
            Adapter->BssCapability = RTW88ReadLe16(Body);
            Adapter->AssocStatus = RTW88ReadLe16(Body + 2);
            Adapter->AssociationId = RTW88ReadLe16(Body + 4) & 0x3fff;
            Adapter->AssocResponseLength =
                min(BodyLength, (ULONG)sizeof(Adapter->AssocResponseBody));
            NdisMoveMemory(Adapter->AssocResponseBody, Body,
                           Adapter->AssocResponseLength);
            InterlockedExchange(&Adapter->AssocResponseSeen, 1);
            DPRINT1("rtw88: association response status %u AID %u\n",
                    Adapter->AssocStatus, Adapter->AssociationId);
            break;
        }

        case DOT11_FC0_SUBTYPE_DEAUTH:
        case DOT11_FC0_SUBTYPE_DISASSOC:
        {
            if (!RTW88MgmtDisconnectTrusted(Adapter, Frame, Length, Protected))
            {
                if ((++Adapter->MgmtUnprotectedDropped % 100) == 1)
                    DPRINT1("rtw88: ignored an unprotected %s under 802.11w (#%lu)\n",
                            (Subtype == DOT11_FC0_SUBTYPE_DEAUTH) ? "deauthentication"
                                                                  : "disassociation",
                            Adapter->MgmtUnprotectedDropped);
                return;
            }
            Adapter->DeauthReason = (BodyLength >= 2) ? RTW88ReadLe16(Body)
                                                      : DOT11_REASON_UNSPECIFIED;
            InterlockedExchange(&Adapter->DeauthSeen, 1);
            DPRINT1("rtw88: %s from AP, reason %u\n",
                    (Subtype == DOT11_FC0_SUBTYPE_DEAUTH) ? "deauthentication"
                                                          : "disassociation",
                    Adapter->DeauthReason);
            break;
        }

        default:
            break;
    }
}

/* ================================================================== *
 *  Join / authenticate / associate
 * ================================================================== */

/*
 * Poll the radio until a flag the receive path sets goes up, or the timeout
 * expires.  Both the MLME and the receive path run on the chip worker, so
 * this is what lets a linear connect sequence see a response at all.
 */
static BOOLEAN
RTW88WaitForResponse(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ volatile LONG *Flag,
    _In_ ULONG TimeoutMs)
{
    ULONGLONG Deadline;

    /* Count real time, not requested time.  KeDelayExecutionThread rounds a
     * sleep up to the next clock tick (~15.6 ms), so charging the loop the
     * REQUESTED RTW88_MGMT_POLL_MS made a nominal 500 ms wait run for about
     * 4.17 s -- which is exactly the spacing the three "authentication attempt
     * N timed out" lines were observed at.  KeQueryInterruptTime is in 100 ns
     * units and is what the tick actually advances. */
    Deadline = KeQueryInterruptTime() + (ULONGLONG)TimeoutMs * 10000ULL;

    for (;;)
    {
        RTW88PollReceive(Adapter);

        if (InterlockedCompareExchange(Flag, 0, 0) != 0)
            return TRUE;
        if (InterlockedCompareExchange(&Adapter->DeauthSeen, 0, 0) != 0)
            return FALSE;
        if (Adapter->Flags & RTW88_FLAG_HALTING)
            return FALSE;
        if (KeQueryInterruptTime() >= Deadline)
            return FALSE;

        /* Woken early by every bulk-in completion. */
        {
            LARGE_INTEGER Interval;

            Interval.QuadPart = -10000LL * RTW88_MGMT_POLL_MS;
            KeWaitForSingleObject(&Adapter->ChipWake, Executive, KernelMode,
                                  FALSE, &Interval);
        }
    }
}

/* The WPA1 vendor element: element 221 whose body opens with the Microsoft
 * OUI 00-50-F2 and type 1.  Beacons carry several vendor elements (WMM, HT
 * capabilities, ...), so the first 221 is not necessarily it. */
static const UCHAR *
RTW88FindWpaIe(
    _In_reads_bytes_(Length) const UCHAR *Ies,
    _In_ ULONG Length,
    _Out_ PULONG IeLength)
{
    ULONG Offset = 0;

    *IeLength = 0;
    while (Offset + 2 <= Length)
    {
        UCHAR ThisId = Ies[Offset];
        ULONG ThisLength = Ies[Offset + 1];
        const UCHAR *Body = &Ies[Offset + 2];

        if (Offset + 2 + ThisLength > Length)
            break;
        if (ThisId == DOT11_IE_VENDOR_SPECIFIC && ThisLength >= 4 &&
            Body[0] == WPA_SUITE_OUI_0 && Body[1] == WPA_SUITE_OUI_1 &&
            Body[2] == WPA_SUITE_OUI_2 && Body[3] == WPA_IE_TYPE)
        {
            *IeLength = ThisLength;
            return Body;
        }
        Offset += 2 + ThisLength;
    }
    return NULL;
}

/* Map the AP's advertised group-suite selector onto Adapter->MulticastCipher;
 * an unrecognised selector keeps what nwifi programmed. */
static VOID
RTW88AdoptGroupCipher(_In_ PRTW88_ADAPTER Adapter, _In_ UCHAR Selector)
{
    switch (Selector)
    {
        case RSN_CIPHER_TKIP:
            Adapter->MulticastCipher = DOT11_CIPHER_ALGO_TKIP;
            break;
        case RSN_CIPHER_CCMP:
            Adapter->MulticastCipher = DOT11_CIPHER_ALGO_CCMP;
            break;
        case RSN_CIPHER_WEP40:
            Adapter->MulticastCipher = DOT11_CIPHER_ALGO_WEP40;
            break;
        case RSN_CIPHER_WEP104:
            Adapter->MulticastCipher = DOT11_CIPHER_ALGO_WEP104;
            break;
        default:
            break;
    }
}

/* Pull the SSID, the supported-rate set and the channel out of a cached
 * beacon so the association request can echo them back. */
static VOID
RTW88AdoptBss(_In_ PRTW88_ADAPTER Adapter, _In_ PRTW88_BSS Bss)
{
    const UCHAR *Ie;
    ULONG IeLength;

    NdisMoveMemory(Adapter->Bssid, Bss->Bssid, DOT11_ADDR_LEN);
    Adapter->BssChannelMHz = (USHORT)Bss->ChannelMHz;
    Adapter->BssCapability = Bss->CapabilityInformation;
    Adapter->BssRateCount = 0;

    /* The group cipher is the AP's to choose, not ours: whatever nwifi
     * programmed as the multicast cipher from the profile, the value that
     * must actually be used is the one the AP advertises in its beacon RSN
     * element.  Adopt it here so both the association-request RSN IE
     * (RTW88BuildRsnIe) and the group-frame receive path (which keys off
     * Adapter->MulticastCipher) agree with the AP; a stale CCMP against a
     * TKIP-group AP (e.g. FRITZ!Box 7330 mixed WPA/WPA2) is refused with
     * status 41 on association and, if it associated at all, would drop every
     * broadcast frame.  The RSN body is version(2) | group-suite
     * OUI(3)+type(1) | ..., so the suite selector is body offset 5 when the
     * OUI is the standard 00-0F-AC. */
    Ie = RTW88FindIe(Bss->Ies, Bss->IeLength, DOT11_IE_RSN, &IeLength);
    if (Ie != NULL && IeLength >= 6 &&
        Ie[2] == RSN_SUITE_OUI_0 && Ie[3] == RSN_SUITE_OUI_1 &&
        Ie[4] == RSN_SUITE_OUI_2)
    {
        RTW88AdoptGroupCipher(Adapter, Ie[5]);
    }
    else
    {
        /* A pre-RSN (WPA1-only) AP advertises the same thing in the vendor
         * element instead: OUI(3)+type(1) | version(2) | group-suite
         * OUI(3)+type(1) | ..., so the selector is body offset 9. */
        Ie = RTW88FindWpaIe(Bss->Ies, Bss->IeLength, &IeLength);
        if (Ie != NULL && IeLength >= 10 &&
            Ie[6] == WPA_SUITE_OUI_0 && Ie[7] == WPA_SUITE_OUI_1 &&
            Ie[8] == WPA_SUITE_OUI_2)
        {
            RTW88AdoptGroupCipher(Adapter, Ie[9]);
        }
    }

    Ie = RTW88FindIe(Bss->Ies, Bss->IeLength, DOT11_IE_SUPPORTED_RATES,
                      &IeLength);
    if (Ie != NULL && IeLength != 0)
    {
        IeLength = min(IeLength, sizeof(Adapter->BssRates));
        NdisMoveMemory(Adapter->BssRates, Ie, IeLength);
        Adapter->BssRateCount = IeLength;
    }

    Ie = RTW88FindIe(Bss->Ies, Bss->IeLength, DOT11_IE_EXTENDED_RATES,
                      &IeLength);
    if (Ie != NULL && IeLength != 0)
    {
        ULONG Room = sizeof(Adapter->BssRates) - Adapter->BssRateCount;

        IeLength = min(IeLength, Room);
        NdisMoveMemory(Adapter->BssRates + Adapter->BssRateCount, Ie, IeLength);
        Adapter->BssRateCount += IeLength;
    }

    /* An SSID the caller did not name comes from the beacon, so a
     * BSSID-only connect request still produces a correct association
     * request and a correct ASSOCIATION_START indication. */
    if (Adapter->DesiredSsid.uSSIDLength == 0)
    {
        Ie = RTW88FindIe(Bss->Ies, Bss->IeLength, DOT11_IE_SSID, &IeLength);
        if (Ie != NULL && IeLength <= DOT11_SSID_MAX_LENGTH)
        {
            Adapter->DesiredSsid.uSSIDLength = IeLength;
            NdisMoveMemory(Adapter->DesiredSsid.ucSSID, Ie, IeLength);
        }
    }
}

/* Choose the BSS to join: an explicitly named BSSID wins, otherwise the
 * strongest beacon carrying the desired SSID. */
static PRTW88_BSS
RTW88SelectBss(_In_ PRTW88_ADAPTER Adapter)
{
    PRTW88_BSS Best = NULL;
    ULONG i;

    for (i = 0; i < Adapter->BssCount; ++i)
    {
        PRTW88_BSS Bss = &Adapter->Bss[i];
        const UCHAR *Ie;
        ULONG IeLength;

        if (Adapter->HaveDesiredBssid)
        {
            if (RTW88AddressEqual(Bss->Bssid, Adapter->DesiredBssid))
                return Bss;
            continue;
        }

        if (Adapter->DesiredSsid.uSSIDLength == 0)
            continue;

        Ie = RTW88FindIe(Bss->Ies, Bss->IeLength, DOT11_IE_SSID, &IeLength);
        if (Ie == NULL || IeLength != Adapter->DesiredSsid.uSSIDLength)
            continue;
        if (RtlCompareMemory(Ie, Adapter->DesiredSsid.ucSSID, IeLength) != IeLength)
            continue;

        if (Best == NULL || Bss->Rssi > Best->Rssi)
            Best = Bss;
    }

    return Best;
}

static VOID
RTW88TearDownLink(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ BOOLEAN NotifyPeer,
    _In_ ULONG Reason)
{
    BOOLEAN WasAssociated = (Adapter->MlmeState == RTW88MlmeAssociated);

    if (NotifyPeer && Adapter->MlmeState != RTW88MlmeIdle)
        RTW88SendDeauthenticate(Adapter, DOT11_REASON_LEAVING);

    Adapter->MlmeState = RTW88MlmeIdle;
    Adapter->AssociationId = 0;
    Adapter->PairwiseKeyValid = FALSE;
    Adapter->GroupKeyValid = FALSE;
    InterlockedExchange(&Adapter->DeauthSeen, 0);
    Adapter->Pmf = FALSE;
    RTW88SetIgtk(Adapter, 0, NULL, 0);

    /* Drop every key: the next association negotiates fresh ones, and a
     * stale pairwise key would encrypt with something the new AP cannot
     * read. */
    RTW88SetCipherKey(Adapter, RTW88_KEY_PAIRWISE, DOT11_CIPHER_ALGO_NONE,
                       NULL, 0, NULL);
    /* Every default slot: a GTK lives at its key ID (1 or 2 on a rekeying
     * AP), not at slot 0. */
    {
        ULONG KeyId;

        for (KeyId = 0; KeyId < DOT11_MAX_NUM_DEFAULT_KEY; ++KeyId)
            RTW88SetCipherKey(Adapter, KeyId, DOT11_CIPHER_ALGO_NONE,
                               NULL, 0, NULL);
    }

    /* sta_remove + bss_info_changed(!ASSOC, BSSID 0): media status to the
     * firmware, the port back to "no link", no BSSID filter. */
    Rtw88HwDisassociated(Adapter->Hw);
    Rtw88HwSetBssid(Adapter->Hw, NULL);
    Adapter->ProbeOutstanding = FALSE;

    if (WasAssociated)
    {
        RTW88IndicateLinkState(Adapter, FALSE);
        RTW88IndicateDisassociation(Adapter, Reason);
    }
}

static VOID
RTW88DoConnect(_In_ PRTW88_ADAPTER Adapter)
{
    PRTW88_BSS Bss;
    ULONG Attempt;
    ULONG FailureStatus = DOT11_ASSOC_STATUS_CANDIDATE_LIST_EXHAUSTED;

    if (Adapter->MlmeState != RTW88MlmeIdle)
        RTW88TearDownLink(Adapter, TRUE, DOT11_ASSOC_STATUS_DISASSOCIATED_BY_OS);

    /* A deauthentication left over from a previous attempt would otherwise
     * abort every wait in this one before the AP had a chance to answer. */
    InterlockedExchange(&Adapter->DeauthSeen, 0);

    RTW88IndicateConnectionStart(Adapter);

    Bss = RTW88SelectBss(Adapter);
    if (Bss == NULL)
    {
        /* nwifi normally scans before it connects, but a connect request
         * that arrives with a cold cache should still work. */
        DPRINT1("rtw88: no cached BSS matches; scanning before connect\n");
        RTW88RunScan(Adapter);
        Bss = RTW88SelectBss(Adapter);
    }
    if (Bss == NULL)
    {
        DPRINT1("rtw88: connect failed: requested BSS not found\n");
        goto Failed;
    }

    RTW88AdoptBss(Adapter, Bss);
    Adapter->MlmeState = RTW88MlmeJoining;
    Adapter->AssociationId = 0;

    DPRINT1("rtw88: joining %02x:%02x:%02x:%02x:%02x:%02x on %u MHz\n",
            Adapter->Bssid[0], Adapter->Bssid[1], Adapter->Bssid[2],
            Adapter->Bssid[3], Adapter->Bssid[4], Adapter->Bssid[5],
            Adapter->BssChannelMHz);

    /* Park the radio on the BSS's channel, filter on its BSSID, and run the
     * RF calibration mac80211 asks for in mgd_prepare_tx() before the first
     * frame of a join. */
    RTW88Tune(Adapter, Adapter->BssChannelMHz);
    Rtw88HwSetBssid(Adapter->Hw, Adapter->Bssid);
    Rtw88HwPrepareJoin(Adapter->Hw);

    RTW88IndicateAssociationStart(Adapter);

    /* --- WPA3: SAE authentication, run by nwifi --- */
    Adapter->MlmeState = RTW88MlmeAuthenticating;
    Adapter->Pmf = FALSE;
    NdisZeroMemory(&Adapter->SaeResult, sizeof(Adapter->SaeResult));
    if (Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE)
    {
        InterlockedExchange(&Adapter->SaeResultSeen, 0);
        RTW88IndicateSaeAuthRequired(Adapter);
        if (!RTW88WaitForResponse(Adapter, &Adapter->SaeResultSeen,
                                   RTW88_SAE_TIMEOUT_MS))
        {
            DPRINT1("rtw88: SAE did not finish\n");
            FailureStatus = DOT11_ASSOC_STATUS_UNREACHABLE;
            goto Failed;
        }
        if (Adapter->SaeResult.Result == NWIFI_SAE_RESULT_FAILURE)
        {
            DPRINT1("rtw88: SAE failed, status %u\n", Adapter->SaeResult.StatusCode);
            FailureStatus = DOT11_ASSOC_STATUS_ASSOCIATION_RESPONSE |
                            (Adapter->SaeResult.StatusCode &
                             DOT11_ASSOC_STATUS_REASON_CODE_MASK);
            goto Failed;
        }
        Adapter->Pmf = TRUE;
    }

    /* --- 802.11 authentication (Open System; a cached SAE PMKSA too) --- */
    InterlockedExchange(&Adapter->AuthResponseSeen, 0);
    if (Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE &&
        Adapter->SaeResult.Result == NWIFI_SAE_RESULT_SUCCESS)
        InterlockedExchange(&Adapter->AuthResponseSeen, 1);
    else
    for (Attempt = 0; Attempt < RTW88_MGMT_ATTEMPTS; ++Attempt)
    {
        if (RTW88SendAuthenticate(Adapter) != NDIS_STATUS_SUCCESS)
            continue;
        if (RTW88WaitForResponse(Adapter, &Adapter->AuthResponseSeen,
                                  RTW88_MGMT_TIMEOUT_MS))
            break;
        /*
         * A silent timeout cannot distinguish "the frame never left" from
         * "the AP did not answer", and those need opposite fixes.  The reap
         * counters settle it: TxFrameCount rises only when the hardware
         * wrote a status descriptor carrying AR_FrmXmitOK, so a frame that
         * was really transmitted and acknowledged shows up here, while a
         * TX path that is not running leaves TxPending stuck instead.
         *
         * Only the driver's own counters are read here.  AR_TFCNT and
         * AR_ACK_FAIL would say the same thing straight from the hardware,
         * but they are CLEAR-ON-READ: three back-to-back reads during
         * bring-up returned 8, then 7, then 9.  Reading them from this path
         * would silently zero them for every other observer -- including the
         * user-mode lab, which is the only instrument on this board that can
         * see them at all -- so the temptation is recorded and refused.
         */
        DPRINT1("rtw88: authentication attempt %lu timed out "
                "(TxOk %I64u TxFail %I64u TxPending %lu)\n",
                Attempt + 1,
                Adapter->TxFrameCount, Adapter->TxFailureCount,
                Adapter->TxPending);
    }
    if (!InterlockedCompareExchange(&Adapter->AuthResponseSeen, 0, 0))
    {
        FailureStatus = DOT11_ASSOC_STATUS_UNREACHABLE;
        goto Failed;
    }
    if (Adapter->AuthStatus != DOT11_STATUS_SUCCESS &&
        !(Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE &&
          Adapter->SaeResult.Result == NWIFI_SAE_RESULT_SUCCESS))
    {
        DPRINT1("rtw88: AP refused authentication, status %u\n",
                Adapter->AuthStatus);
        FailureStatus = DOT11_ASSOC_STATUS_ASSOCIATION_RESPONSE |
                        (Adapter->AuthStatus & DOT11_ASSOC_STATUS_REASON_CODE_MASK);
        goto Failed;
    }

    /* --- Association --- */
    Adapter->MlmeState = RTW88MlmeAssociating;
    InterlockedExchange(&Adapter->AssocResponseSeen, 0);
    for (Attempt = 0; Attempt < RTW88_MGMT_ATTEMPTS; ++Attempt)
    {
        if (RTW88SendAssociate(Adapter) != NDIS_STATUS_SUCCESS)
            continue;
        if (RTW88WaitForResponse(Adapter, &Adapter->AssocResponseSeen,
                                  RTW88_MGMT_TIMEOUT_MS))
            break;
        DPRINT1("rtw88: association attempt %lu timed out\n", Attempt + 1);
    }
    if (!InterlockedCompareExchange(&Adapter->AssocResponseSeen, 0, 0))
    {
        FailureStatus = DOT11_ASSOC_STATUS_UNREACHABLE;
        goto Failed;
    }
    if (Adapter->AssocStatus != DOT11_STATUS_SUCCESS)
    {
        DPRINT1("rtw88: AP refused association, status %u\n",
                Adapter->AssocStatus);
        FailureStatus = DOT11_ASSOC_STATUS_ASSOCIATION_RESPONSE |
                        (Adapter->AssocStatus & DOT11_ASSOC_STATUS_REASON_CODE_MASK);
        goto Failed;
    }

    /* bss_info_changed(ASSOC) + sta_add: the AID into the port, media
     * status and the rate-adaptation mask to the firmware. */
    Rtw88HwAssociated(Adapter->Hw, Adapter->AssociationId,
                      Adapter->BssRates, Adapter->BssRateCount);
    AR9485LinkMonReset(&Adapter->LinkMon, KeQueryInterruptTime());
    Adapter->MlmeState = RTW88MlmeAssociated;

    DPRINT1("rtw88: associated with %02x:%02x:%02x:%02x:%02x:%02x, AID %u\n",
            Adapter->Bssid[0], Adapter->Bssid[1], Adapter->Bssid[2],
            Adapter->Bssid[3], Adapter->Bssid[4], Adapter->Bssid[5],
            Adapter->AssociationId);

    /*
     * The link goes up here for an open network.  For a secure one nwifi
     * keeps the port unauthorized until its supplicant finishes the 4-way
     * handshake; the handshake itself travels over this link, so it has to
     * be up either way.
     */
    RTW88IndicateAssociationCompletion(Adapter, DOT11_ASSOC_STATUS_SUCCESS);
    RTW88IndicateLinkState(Adapter, TRUE);
    RTW88IndicateConnectionCompletion(Adapter, DOT11_CONNECTION_STATUS_SUCCESS);
    return;

Failed:
    Adapter->MlmeState = RTW88MlmeIdle;
    Adapter->AssociationId = 0;
    Rtw88HwSetBssid(Adapter->Hw, NULL);
    RTW88IndicateAssociationCompletion(Adapter, FailureStatus);
    RTW88IndicateConnectionCompletion(Adapter, DOT11_CONNECTION_STATUS_FAILURE);
}

static VOID
RTW88DoDisconnect(_In_ PRTW88_ADAPTER Adapter)
{
    RTW88TearDownLink(Adapter, TRUE, DOT11_ASSOC_STATUS_DISASSOCIATED_BY_OS);

    /* Back to the parking channel so a later scan starts from a known
     * state. */
    RTW88Tune(Adapter, RTW88_DEFAULT_CHANNEL_MHZ);
}

/* ================================================================== *
 *  Connection monitor
 * ================================================================== */

static const char *
RTW88LinkLostReasonName(_In_ ULONG Reason)
{
    switch (Reason)
    {
        case AR9485_LINKMON_LOST_PROBE:     return "AP stopped acknowledging";
        case AR9485_LINKMON_LOST_BEACON:    return "no beacon";
        case AR9485_LINKMON_LOST_TX_STALL:  return "transmit hang";
        default:                            return "?";
    }
}

/*
 * One connection-monitor pass (linkmon.h has the policy and why).  Runs on
 * the chip worker after the RX/TX harvest, while associated.  Every line it
 * logs is rare -- a probe outside the 30 s idle rhythm, or the end of a link
 * -- so the 16 KB log ring keeps hours of history.
 */
static VOID
RTW88MonitorLink(_In_ PRTW88_ADAPTER Adapter)
{
    PAR9485_LINKMON Mon = &Adapter->LinkMon;
    ULONG64 Now = KeQueryInterruptTime();

    switch (AR9485LinkMonTick(Mon, Now, Adapter->TxPending))
    {
        case AR9485LinkMonSendProbe:
            if (Mon->LastProbeReason != AR9485_LINKMON_PROBE_IDLE ||
                (Mon->IdleProbes % 20) == 1)
            {
                DPRINT1("rtw88: linkmon probe #%u (%s): beacon %I64u ms ago, "
                        "ack %I64u ms ago, fails %u, acked %u/%u\n",
                        Mon->ProbesSent,
                        (Mon->LastProbeReason == AR9485_LINKMON_PROBE_IDLE) ? "idle" :
                        (Mon->LastProbeReason == AR9485_LINKMON_PROBE_BEACON) ? "beacon loss"
                                                                             : "retry",
                        (Now - Mon->LastBeacon) / 10000ULL,
                        (Now - Mon->LastAck) / 10000ULL,
                        Mon->ProbeFailures, Mon->ProbesAcked, Mon->ProbesSent - 1);
            }
            if (RTW88TransmitNullData(Adapter) != NDIS_STATUS_SUCCESS)
                AR9485LinkMonOnProbeDone(Mon, Now, FALSE);
            break;

        case AR9485LinkMonLinkLost:
            DPRINT1("rtw88: link lost after %I64u s: %s (beacon %I64u ms ago, "
                    "ack %I64u ms ago, TxPending %lu, probes %u acked %u failed %u "
                    "timed out %u)\n",
                    (Now - Mon->LinkStart) / 10000000ULL,
                    RTW88LinkLostReasonName(Mon->LastLostReason),
                    (Now - Mon->LastBeacon) / 10000ULL,
                    (Now - Mon->LastAck) / 10000ULL,
                    Adapter->TxPending, Mon->ProbesSent, Mon->ProbesAcked,
                    Mon->ProbesFailed, Mon->ProbesTimedOut);
            RTW88TearDownLink(Adapter, FALSE, DOT11_ASSOC_STATUS_UNREACHABLE);
            break;

        default:
            break;
    }
}

/* ================================================================== *
 *  The chip worker
 * ================================================================== */

static VOID NTAPI
RTW88ChipWorker(_In_ PVOID Context)
{
    PRTW88_ADAPTER Adapter = (PRTW88_ADAPTER)Context;

    DPRINT1("rtw88: chip worker running\n");

    while (!InterlockedCompareExchange(&Adapter->ChipThreadStop, 0, 0))
    {
        LARGE_INTEGER Interval;
        LONG Command;
        ULONG PollMs = (Adapter->MlmeState == RTW88MlmeIdle)
                           ? RTW88_POLL_IDLE_MS : RTW88_POLL_ACTIVE_MS;

        Interval.QuadPart = -10000LL * (LONGLONG)PollMs;
        KeWaitForSingleObject(&Adapter->ChipWake, Executive, KernelMode,
                              FALSE, &Interval);

        if (InterlockedCompareExchange(&Adapter->ChipThreadStop, 0, 0))
            break;

        InterlockedExchange(&Adapter->ChipBusy, 1);
        KeClearEvent(&Adapter->ChipIdleEvent);

        if (!(Adapter->Flags & RTW88_FLAG_HALTING))
        {
            /* A disconnect first: the OID handler dropped any connect that
             * was queued ahead of it, and one queued after it (nwifi's
             * reconnect) must find the old link already gone. */
            PNDIS_OID_REQUEST Disconnect = (PNDIS_OID_REQUEST)
                InterlockedExchangePointer(
                    (PVOID volatile *)&Adapter->PendingDisconnect, NULL);

            if (Disconnect != NULL)
            {
                RTW88DoDisconnect(Adapter);
                NdisMOidRequestComplete(Adapter->MiniportAdapterHandle,
                                        Disconnect, NDIS_STATUS_SUCCESS);
            }

            Command = AR9485CmdTake(&Adapter->ChipCommand);
            switch (Command)
            {
                case AR9485_CMD_SCAN:
                    /* StartScan saw MlmeIdle, but a connect queued or run
                     * since then may have left it; only this thread moves
                     * MlmeState, so the check here is the one that holds. */
                    if (Adapter->MlmeState == RTW88MlmeIdle)
                        RTW88RunScan(Adapter);
                    else
                        RTW88IndicateScanConfirm(Adapter, NDIS_STATUS_MEDIA_BUSY);
                    break;
                case AR9485_CMD_CONNECT:
                    RTW88DoConnect(Adapter);
                    break;
                default:
                    break;
            }

            RTW88PollReceive(Adapter);

            if (InterlockedCompareExchange(&Adapter->DeauthSeen, 0, 0) &&
                Adapter->MlmeState != RTW88MlmeIdle)
            {
                ULONG Reason = DOT11_ASSOC_STATUS_PEER_DEAUTHENTICATED |
                               (Adapter->DeauthReason &
                                DOT11_ASSOC_STATUS_REASON_CODE_MASK);

                if (Adapter->MlmeState == RTW88MlmeAssociated)
                {
                    ULONG64 Now = KeQueryInterruptTime();
                    PAR9485_LINKMON Mon = &Adapter->LinkMon;

                    Adapter->PeerDisconnects++;
                    /* Reason 2/4 here with a recent ack would mean the AP's
                     * idle timer is not what the keep-alive feeds. */
                    DPRINT1("rtw88: AP ended the link after %I64u s, reason %u "
                            "(ack %I64u ms ago, probes %u acked %u)\n",
                            (Now - Mon->LinkStart) / 10000000ULL,
                            Adapter->DeauthReason,
                            (Now - Mon->LastAck) / 10000ULL,
                            Mon->ProbesSent, Mon->ProbesAcked);
                }

                RTW88TearDownLink(Adapter, FALSE, Reason);
            }
            else if (Adapter->MlmeState == RTW88MlmeAssociated)
            {
                RTW88MonitorLink(Adapter);
            }
        }

        InterlockedExchange(&Adapter->ChipBusy, 0);
        KeSetEvent(&Adapter->ChipIdleEvent, IO_NO_INCREMENT, FALSE);
    }

    DPRINT1("rtw88: chip worker exiting\n");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NDIS_STATUS
RTW88StartChipWorker(_In_ PRTW88_ADAPTER Adapter)
{
    HANDLE ThreadHandle;
    NTSTATUS Status;

    KeInitializeEvent(&Adapter->ChipWake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Adapter->ChipIdleEvent, NotificationEvent, TRUE);
    Adapter->ChipCommand = AR9485_CMD_NONE;
    Adapter->ChipThreadStop = 0;

    Status = PsCreateSystemThread(&ThreadHandle, THREAD_ALL_ACCESS, NULL,
                                  NULL, NULL, RTW88ChipWorker, Adapter);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("rtw88: cannot create chip worker: 0x%08lx\n", Status);
        return NDIS_STATUS_RESOURCES;
    }

    /* Keep a referenced pointer so the halt path can wait for the thread to
     * leave the adapter alone before the adapter is freed. */
    Status = ObReferenceObjectByHandle(ThreadHandle, THREAD_ALL_ACCESS, NULL,
                                       KernelMode, &Adapter->ChipThread, NULL);
    ZwClose(ThreadHandle);
    if (!NT_SUCCESS(Status))
    {
        Adapter->ChipThread = NULL;
        InterlockedExchange(&Adapter->ChipThreadStop, 1);
        KeSetEvent(&Adapter->ChipWake, IO_NO_INCREMENT, FALSE);
        return NDIS_STATUS_RESOURCES;
    }

    return NDIS_STATUS_SUCCESS;
}

VOID
RTW88StopChipWorker(_In_ PRTW88_ADAPTER Adapter)
{
    if (Adapter->ChipThread == NULL)
        return;

    InterlockedExchange(&Adapter->ChipThreadStop, 1);
    KeSetEvent(&Adapter->ChipWake, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(Adapter->ChipThread, Executive, KernelMode,
                          FALSE, NULL);
    ObDereferenceObject(Adapter->ChipThread);
    Adapter->ChipThread = NULL;

    /* A disconnect the worker never got to: nobody else would complete it. */
    {
        PNDIS_OID_REQUEST Disconnect = (PNDIS_OID_REQUEST)
            InterlockedExchangePointer(
                (PVOID volatile *)&Adapter->PendingDisconnect, NULL);

        if (Disconnect != NULL)
            NdisMOidRequestComplete(Adapter->MiniportAdapterHandle, Disconnect,
                                    NDIS_STATUS_REQUEST_ABORTED);
    }
}

VOID
RTW88QueueCommand(_In_ PRTW88_ADAPTER Adapter, _In_ LONG Command)
{
    /* A scan still waiting in the slot will never run now; its caller is
     * owed a SCAN_CONFIRM all the same (#431). */
    if (AR9485CmdPost(&Adapter->ChipCommand, Command))
    {
        DPRINT1("rtw88: queued scan displaced by command %ld\n", Command);
        RTW88IndicateScanConfirm(Adapter, NDIS_STATUS_MEDIA_BUSY);
    }
    KeSetEvent(&Adapter->ChipWake, IO_NO_INCREMENT, FALSE);
}
