/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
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

#include "ar9485.h"
#include "ath9k/reg.h"
#include "ath9k/ath_reg.h"
#include "ath9k/mac_desc.h"
#include <rsna_mfp.h>

#define NDEBUG
#include <debug.h>

/* ath9k hw.h: the reset path's default receive-signal threshold. */
#define AR9485_INIT_RSSI_THR        0x00000700

/* How long to wait for one management response, and how many times to send
 * it before giving up.  802.11 leaves both to the implementation; these are
 * the values a station typically uses. */
#define AR9485_MGMT_TIMEOUT_MS      500
#define AR9485_MGMT_ATTEMPTS        3
#define AR9485_MGMT_POLL_MS         2

/* Chip-worker cadence.  Interrupts wake it for receives and transmits; the
 * timer is for the link monitor, the calibration and ANI, none of which needs
 * more than this.  The Direct service still runs its timers from the loop. */
#define AR9485_HOUSEKEEPING_MS      100
#define AR9485_POLL_P2P_MS          2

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
#define AR9485_SAE_TIMEOUT_MS       8000

/* Largest RSN element we build: 22 bytes, plus a PMKID and the group
 * management cipher for WPA3. */
#define AR9485_MAX_RSN_IE           (22 + 2 + 16 + 4)

/* WPA1 (pre-RSN) uses the Microsoft OUI 00-50-F2; the cipher/AKM selector
 * numbers are the same as RSN (TKIP=2, CCMP=4, PSK AKM=2). */
#define WPA_SUITE_OUI_0             0x00
#define WPA_SUITE_OUI_1             0x50
#define WPA_SUITE_OUI_2             0xf2
#define WPA_IE_TYPE                 0x01

/* ================================================================== *
 *  Small helpers
 * ================================================================== */

static ULONG
AR9485ReadLe32(_In_reads_bytes_(4) const UCHAR *p)
{
    return (ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) |
           ((ULONG)p[3] << 24);
}

static USHORT
AR9485ReadLe16(_In_reads_bytes_(2) const UCHAR *p)
{
    return (USHORT)(p[0] | ((USHORT)p[1] << 8));
}

static VOID
AR9485WriteLe16(_Out_writes_bytes_(2) PUCHAR p, _In_ USHORT v)
{
    p[0] = (UCHAR)(v & 0xff);
    p[1] = (UCHAR)(v >> 8);
}

static BOOLEAN
AR9485AddressEqual(_In_ const UCHAR *a, _In_ const UCHAR *b)
{
    return RtlCompareMemory(a, b, DOT11_ADDR_LEN) == DOT11_ADDR_LEN;
}

/* Locate one information element inside an IE blob. */
static const UCHAR *
AR9485FindIe(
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

static VOID
AR9485Sleep(_In_ ULONG Milliseconds)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -10000LL * (LONGLONG)Milliseconds;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

/* ================================================================== *
 *  Hardware state that the PHY reset does not restore
 * ================================================================== */

/*
 * ath9k splits this across ath9k_hw_reset_opmode() and
 * ath9k_hw_init_queues(); ar9485_hw_start() performs neither, so the
 * miniport has to.  Every one of these registers reads back zero after a
 * bring-up, and two of them - AR_DQCUMASK and AR_STA_ID0/1 - are what stood
 * between this chip and its first transmitted frame.
 */
VOID
AR9485ProgramMacState(_In_ PAR9485_ADAPTER Adapter)
{
    ULONG i;
    const UCHAR *Mac = Adapter->CurrentMacAddress;

    /* DCU i drives QCU i.  Left at zero, the DCU drives nothing, AR_Q_TXE
     * never clears, and no frame is ever arbitrated onto the air. */
    for (i = 0; i < AR_NUM_DCU; ++i)
        AR9485_WRITE_REG(Adapter, AR_DQCUMASK(i), 1 << i);

    /* Station address.  Without it the MAC has no identity to match against
     * for ACK generation, so nothing we send is ever acknowledged. */
    /* ath9k_hw_set_operating_mode clears the ad-hoc indication for
     * both station and AP. Only the group owner enables AP ACK handling. */
    if (Adapter->P2p)
        AR9485_WRITE_REG(Adapter, AR_CFG, AR9485_READ_REG(Adapter, AR_CFG) &
                         ~AR_CFG_AP_ADHOC_INDICATION);
    AR9485_WRITE_REG(Adapter, AR_STA_ID0, AR9485ReadLe32(Mac));
    AR9485_WRITE_REG(Adapter, AR_STA_ID1,
                     (ULONG)AR9485ReadLe16(Mac + 4) |
                     (Adapter->CurrentOperationMode == DOT11_OPERATION_MODE_WFD_GROUP_OWNER ?
                      AR_STA_ID1_STA_AP : 0) |
                     AR_STA_ID1_RTS_USE_DEF |
                     AR_STA_ID1_CRPT_MIC_ENABLE |
                     AR_STA_ID1_MCAST_KSRCH |
                     /* Look the key cache up for every frame.  ath9k sets
                      * this in ath9k_hw_set_operating_mode() for all opmodes;
                      * this write is wholesale rather than read-modify-write,
                      * so leaving it out clears what the PHY reset set and
                      * silently disables hardware crypto. */
                     AR_STA_ID1_KSRCH_MODE |
                     /* Sequence numbers come from software, as they do in
                      * ath9k: nwifi numbers the data frames it hands down and
                      * AR9485TransmitFrame() numbers everything. */
                     AR_STA_ID1_PRESERVE_SEQNUM);

    /* An all-ones BSSID mask means "match the address exactly"; a station
     * with one virtual interface wants no don't-care bits. */
    AR9485_WRITE_REG(Adapter, AR_BSSMSKL, 0xffffffff);
    AR9485_WRITE_REG(Adapter, AR_BSSMSKU, 0x0000ffff);

    AR9485_WRITE_REG(Adapter, AR_BSS_ID0, AR9485ReadLe32(Adapter->Bssid));
    AR9485_WRITE_REG(Adapter, AR_BSS_ID1,
                     (ULONG)AR9485ReadLe16(Adapter->Bssid + 4) |
                     ((Adapter->AssociationId & 0x3fff) << AR_BSS_ID1_AID_S));

    AR9485_WRITE_REG(Adapter, AR_ISR, 0xffffffff);
    AR9485_WRITE_REG(Adapter, AR_RSSI_THR, AR9485_INIT_RSSI_THR);

    AR9485ResetTransmitQueue(Adapter);
}

/* Republish the BSSID and association id alone, once the AP has told us
 * which AID we hold. */
static VOID
AR9485WriteAssociationId(_In_ PAR9485_ADAPTER Adapter)
{
    AR9485_WRITE_REG(Adapter, AR_BSS_ID0, AR9485ReadLe32(Adapter->Bssid));
    AR9485_WRITE_REG(Adapter, AR_BSS_ID1,
                     (ULONG)AR9485ReadLe16(Adapter->Bssid + 4) |
                     ((Adapter->AssociationId & 0x3fff) << AR_BSS_ID1_AID_S));
}

/* ================================================================== *
 *  Hardware key cache
 * ================================================================== */

/*
 * ath_hw_keysetmac(): the cache stores the peer address shifted right by one
 * bit, with AR_KEYTABLE_VALID marking a unicast entry.  An entry without
 * that bit is usable for multicast decryption, which is exactly what a group
 * key needs.
 */
static VOID
AR9485KeySetMac(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ ULONG Index,
    _In_opt_ const UCHAR *Mac)
{
    ULONG MacLow = 0, MacHigh = 0, UnicastFlag = AR_KEYTABLE_VALID;

    if (Mac != NULL)
    {
        if (Mac[0] & 0x01)
            UnicastFlag = 0;
        MacLow = AR9485ReadLe32(Mac);
        MacHigh = AR9485ReadLe16(Mac + 4);
        MacLow >>= 1;
        MacLow |= (MacHigh & 1) << 31;
        MacHigh >>= 1;
    }

    AR9485_WRITE_REG(Adapter, AR_KEYTABLE_MAC0(Index), MacLow);
    AR9485_WRITE_REG(Adapter, AR_KEYTABLE_MAC1(Index), MacHigh | UnicastFlag);
}

static VOID
AR9485KeyReset(_In_ PAR9485_ADAPTER Adapter, _In_ ULONG Index)
{
    ULONG KeyType = AR9485_READ_REG(Adapter, AR_KEYTABLE_TYPE(Index));

    if (KeyType == AR_KEYTABLE_TYPE_TKIP)
    {
        ULONG MicIndex = Index + 64;
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY0(MicIndex), 0);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY1(MicIndex), 0);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY2(MicIndex), 0);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY3(MicIndex), 0);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY4(MicIndex), 0);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_TYPE(MicIndex), AR_KEYTABLE_TYPE_CLR);
    }

    AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY0(Index), 0);
    AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY1(Index), 0);
    AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY2(Index), 0);
    AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY3(Index), 0);
    AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY4(Index), 0);
    AR9485_WRITE_REG(Adapter, AR_KEYTABLE_TYPE(Index), AR_KEYTABLE_TYPE_CLR);
    AR9485_WRITE_REG(Adapter, AR_KEYTABLE_MAC0(Index), 0);
    AR9485_WRITE_REG(Adapter, AR_KEYTABLE_MAC1(Index), 0);
}

NDIS_STATUS
AR9485SetCipherKey(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ ULONG Index,
    _In_ ULONG CipherAlgorithm,
    _In_reads_bytes_opt_(KeyLength) PUCHAR Key,
    _In_ ULONG KeyLength,
    _In_reads_bytes_opt_(DOT11_ADDR_LEN) PUCHAR MacAddress)
{
    ULONG Key0, Key1, Key2, Key3, Key4, KeyType;

    if (Index >= AR9485_KEY_CACHE_SIZE)
        return NDIS_STATUS_INVALID_PARAMETER;

    if (Key == NULL || KeyLength == 0 ||
        CipherAlgorithm == DOT11_CIPHER_ALGO_NONE)
    {
        AR9485KeyReset(Adapter, Index);
        if (Index == AR9485_KEY_PAIRWISE)
        {
            Adapter->PairwiseKeyValid = FALSE;
            Adapter->PairwiseCipher = DOT11_CIPHER_ALGO_NONE;
            RtlSecureZeroMemory(Adapter->PairwiseTxMic, sizeof(Adapter->PairwiseTxMic));
            Adapter->MgmtTkValid = FALSE;
            RtlSecureZeroMemory(Adapter->MgmtTk, sizeof(Adapter->MgmtTk));
        }
        else
        {
            /* Only this key ID goes: during a rekey the other GTK is still
             * in use. */
            AR9485TkipGroupMicClear(&Adapter->GroupRxMic, Index);
            if (Index < DOT11_MAX_NUM_DEFAULT_KEY)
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
            KeyType = AR_KEYTABLE_TYPE_CCM;
            break;

        case DOT11_CIPHER_ALGO_WEP40:
            if (KeyLength < 5)
                return NDIS_STATUS_INVALID_LENGTH;
            KeyType = AR_KEYTABLE_TYPE_40;
            break;

        case DOT11_CIPHER_ALGO_WEP104:
            if (KeyLength < 13)
                return NDIS_STATUS_INVALID_LENGTH;
            KeyType = AR_KEYTABLE_TYPE_104;
            break;

        case DOT11_CIPHER_ALGO_TKIP:
            /* TK(16) | authenticator TX MIC(8) | authenticator RX MIC(8),
             * the order of the EAPOL key data. */
            if (KeyLength != 32)
                return NDIS_STATUS_INVALID_LENGTH;
            if (Index + 64 >= AR9485_KEY_CACHE_SIZE)
                return NDIS_STATUS_INVALID_PARAMETER;
            KeyType = AR_KEYTABLE_TYPE_TKIP;
            break;

        default:
            DPRINT1("AR9485: cipher 0x%08lx not implemented\n", CipherAlgorithm);
            return NDIS_STATUS_NOT_SUPPORTED;
    }

    /* The split is not arbitrary: the cache is written as five words of
     * 48/48/32 bits (ath_hw_set_keycache_entry). */
    Key0 = AR9485ReadLe32(Key + 0);
    Key1 = AR9485ReadLe16(Key + 4);
    Key2 = AR9485ReadLe32(Key + 6);
    Key3 = AR9485ReadLe16(Key + 10);
    Key4 = AR9485ReadLe32(Key + 12);
    if (KeyType == AR_KEYTABLE_TYPE_40 || KeyType == AR_KEYTABLE_TYPE_104)
        Key4 &= 0xff;

    if (KeyType == AR_KEYTABLE_TYPE_TKIP)
    {
        /*
         * ath_hw_set_keycache_entry, AR_PCU_MIC_NEW_LOC_ENA layout: the
         * Michael keys live in entry Index+64, RX key in key0/key2 and TX
         * key split over key1/key3/key4.  The station's RX MIC key is the
         * authenticator's TX key (offset 16), and vice versa.  key[47:0]
         * goes in inverted first and correct last so the MAC cannot use a
         * half-written entry (the cache needs paired 32-bit writes).
         */
        ULONG MicIndex = Index + 64;
        const UCHAR *RxMic = Key + 16, *TxMic = Key + 24;

        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY0(Index), ~Key0);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY1(Index), ~Key1);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY2(Index), Key2);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY3(Index), Key3);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY4(Index), Key4);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_TYPE(Index), KeyType);
        AR9485KeySetMac(Adapter, Index, MacAddress);

        /* ath_setkey_tkip(): a STA group key is RX-only, so upstream writes
         * the RX MIC into both halves of the MIC entry; only the pairwise
         * entry carries a real TX MIC. */
        const UCHAR *MicTx = (Index == AR9485_KEY_PAIRWISE) ? TxMic : RxMic;

        if (Index != AR9485_KEY_PAIRWISE)
            AR9485TkipGroupMicSet(&Adapter->GroupRxMic, Index, RxMic);
        else
            NdisMoveMemory(Adapter->PairwiseTxMic, TxMic, sizeof(Adapter->PairwiseTxMic));

        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY0(MicIndex), AR9485ReadLe32(RxMic + 0));
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY1(MicIndex), AR9485ReadLe16(MicTx + 2));
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY2(MicIndex), AR9485ReadLe32(RxMic + 4));
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY3(MicIndex), AR9485ReadLe16(MicTx + 0));
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY4(MicIndex), AR9485ReadLe32(MicTx + 4));
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_TYPE(MicIndex), AR_KEYTABLE_TYPE_CLR);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_MAC0(MicIndex), 0);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_MAC1(MicIndex), 0);

        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY0(Index), Key0);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY1(Index), Key1);
    }
    else
    {
        /* A non-TKIP key at this key ID has no Michael key; one left over
         * from an earlier TKIP GTK there would be used on its frames. */
        if (Index != AR9485_KEY_PAIRWISE)
            AR9485TkipGroupMicClear(&Adapter->GroupRxMic, Index);

        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY0(Index), Key0);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY1(Index), Key1);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY2(Index), Key2);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY3(Index), Key3);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_KEY4(Index), Key4);
        AR9485_WRITE_REG(Adapter, AR_KEYTABLE_TYPE(Index), KeyType);
        AR9485KeySetMac(Adapter, Index, MacAddress);
    }

    if (Index == AR9485_KEY_PAIRWISE)
    {
        Adapter->PairwisePn = 1;
        Adapter->PairwiseCipher = CipherAlgorithm;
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
        Adapter->GroupKeyValid = TRUE;
        if (Index < DOT11_MAX_NUM_DEFAULT_KEY)
        {
            Adapter->GroupKeyMask |= 1UL << Index;
            Adapter->LastGroupKeyId = Index;
            Adapter->GroupKeyInstalls++;
        }
    }

    DPRINT1("AR9485: key cache %lu programmed, cipher 0x%08lx, %lu bytes "
            "(group installs %lu)\n",
            Index, CipherAlgorithm, KeyLength, Adapter->GroupKeyInstalls);
    return NDIS_STATUS_SUCCESS;
}

/* ================================================================== *
 *  Status indications
 * ================================================================== */

static VOID
AR9485IndicateStatus(
    _In_ PAR9485_ADAPTER Adapter,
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
AR9485IndicateLinkState(_In_ PAR9485_ADAPTER Adapter, _In_ BOOLEAN Connected)
{
    NDIS_LINK_STATE LinkState;

    NdisZeroMemory(&LinkState, sizeof(LinkState));
    LinkState.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    LinkState.Header.Revision = NDIS_LINK_STATE_REVISION_1;
    LinkState.Header.Size = sizeof(LinkState);
    LinkState.MediaConnectState = Connected ? MediaConnectStateConnected
                                            : MediaConnectStateDisconnected;
    LinkState.MediaDuplexState = MediaDuplexStateFull;
    /* NDIS_LINK_STATE reports bps. Direct uses the basic OFDM rate. */
    LinkState.XmitLinkSpeed = Connected ? (Adapter->P2pAuthorized ? 6000000ULL : 11000000ULL)
                                        : NDIS_LINK_SPEED_UNKNOWN;
    LinkState.RcvLinkSpeed = LinkState.XmitLinkSpeed;
    LinkState.PauseFunctions = NdisPauseFunctionsUnsupported;

    AR9485IndicateStatus(Adapter, NDIS_STATUS_LINK_STATE,
                         &LinkState, sizeof(LinkState));
}

static VOID
AR9485IndicateConnectionStart(_In_ PAR9485_ADAPTER Adapter)
{
    DOT11_CONNECTION_START_PARAMETERS Parameters;

    NdisZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Parameters.Header.Revision = DOT11_CONNECTION_START_PARAMETERS_REVISION_1;
    Parameters.Header.Size = sizeof(Parameters);
    Parameters.BSSType = dot11_BSS_type_infrastructure;

    AR9485IndicateStatus(Adapter, NDIS_STATUS_DOT11_CONNECTION_START,
                         &Parameters, sizeof(Parameters));
}

static VOID
AR9485IndicateConnectionCompletion(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ ULONG Status)
{
    DOT11_CONNECTION_COMPLETION_PARAMETERS Parameters;

    NdisZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Parameters.Header.Revision = DOT11_CONNECTION_COMPLETION_PARAMETERS_REVISION_1;
    Parameters.Header.Size = sizeof(Parameters);
    Parameters.uStatus = Status;

    AR9485IndicateStatus(Adapter, NDIS_STATUS_DOT11_CONNECTION_COMPLETION,
                         &Parameters, sizeof(Parameters));
}

static VOID
AR9485IndicateAssociationStart(_In_ PAR9485_ADAPTER Adapter)
{
    DOT11_ASSOCIATION_START_PARAMETERS Parameters;

    NdisZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Parameters.Header.Revision = DOT11_ASSOCIATION_START_PARAMETERS_REVISION_1;
    Parameters.Header.Size = sizeof(Parameters);
    NdisMoveMemory(Parameters.MacAddr, Adapter->Bssid, DOT11_ADDR_LEN);
    Parameters.SSID = Adapter->DesiredSsid;

    AR9485IndicateStatus(Adapter, NDIS_STATUS_DOT11_ASSOCIATION_START,
                         &Parameters, sizeof(Parameters));
}

static VOID
AR9485IndicateAssociationCompletion(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ ULONG Status)
{
    struct
    {
        DOT11_ASSOCIATION_COMPLETION_PARAMETERS Parameters;
        UCHAR Bodies[sizeof(((PAR9485_ADAPTER)0)->AssocRequestBody) +
                     sizeof(((PAR9485_ADAPTER)0)->AssocResponseBody)];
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

    AR9485IndicateStatus(Adapter, NDIS_STATUS_DOT11_ASSOCIATION_COMPLETION,
                         &Completion, Size);
}

static VOID
AR9485IndicateDisassociation(_In_ PAR9485_ADAPTER Adapter, _In_ ULONG Reason)
{
    DOT11_DISASSOCIATION_PARAMETERS Parameters;

    NdisZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Parameters.Header.Revision = DOT11_DISASSOCIATION_PARAMETERS_REVISION_1;
    Parameters.Header.Size = sizeof(Parameters);
    NdisMoveMemory(Parameters.MacAddr, Adapter->Bssid, DOT11_ADDR_LEN);
    Parameters.uReason = Reason;

    AR9485IndicateStatus(Adapter, NDIS_STATUS_DOT11_DISASSOCIATION,
                         &Parameters, sizeof(Parameters));
}

/* ================================================================== *
 *  Management-frame construction
 * ================================================================== */

static ULONG
AR9485BuildMacHeader(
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
    /* AR9485TransmitFrame() fills the sequence number in, for this frame
     * and for the ones nwifi builds, from one counter. */
    Header->SequenceControl = 0;

    return DOT11_MAC_HEADER_LEN;
}

/* Map a dot11 cipher onto its RSN suite selector. */
static UCHAR
AR9485RsnCipherSuite(_In_ ULONG CipherAlgorithm)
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
AR9485IsRsnaAuth(_In_ ULONG AuthAlgorithm)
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
 * Adapter->MulticastCipher, which AR9485AdoptBss has already reconciled with
 * the beacon.  Offering a group cipher the AP did not choose is refused with
 * status 41 (invalid group cipher).
 */
static ULONG
AR9485BuildRsnIe(_In_ PAR9485_ADAPTER Adapter, _Out_writes_bytes_(AR9485_MAX_RSN_IE) PUCHAR Out)
{
    ULONG i = 0;
    BOOLEAN Sae = (Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE);

    Out[i++] = DOT11_IE_RSN;
    Out[i++] = 0;                            /* length, filled in below */
    AR9485WriteLe16(&Out[i], 1);  i += 2;    /* RSN version */

    Out[i++] = RSN_SUITE_OUI_0; Out[i++] = RSN_SUITE_OUI_1; Out[i++] = RSN_SUITE_OUI_2;
    Out[i++] = AR9485RsnCipherSuite(Adapter->MulticastCipher);

    AR9485WriteLe16(&Out[i], 1);  i += 2;    /* one pairwise suite */
    Out[i++] = RSN_SUITE_OUI_0; Out[i++] = RSN_SUITE_OUI_1; Out[i++] = RSN_SUITE_OUI_2;
    Out[i++] = AR9485RsnCipherSuite(Adapter->UnicastCipher);

    AR9485WriteLe16(&Out[i], 1);  i += 2;    /* one AKM suite */
    Out[i++] = RSN_SUITE_OUI_0; Out[i++] = RSN_SUITE_OUI_1; Out[i++] = RSN_SUITE_OUI_2;
    Out[i++] = Sae ? RSN_AKM_SAE :
               (Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_RSNA_PSK) ? RSN_AKM_PSK
                                                                    : RSN_AKM_8021X;

    if (!Sae)
    {
        AR9485WriteLe16(&Out[i], 0);  i += 2;    /* no RSN capabilities */
    }
    else
    {
        /* WPA3-Personal requires management frame protection (MFPC and
         * MFPR), names the PMKID when it reuses a cached PMKSA, and states
         * the group management cipher (BIP-CMAC-128). */
        AR9485WriteLe16(&Out[i], RSN_CAP_MFPC | RSN_CAP_MFPR);  i += 2;
        if (Adapter->SaeResult.HavePmkid &&
            Adapter->SaeResult.Result == NWIFI_SAE_RESULT_PMKSA_CACHED)
        {
            AR9485WriteLe16(&Out[i], 1);  i += 2;
            NdisMoveMemory(&Out[i], Adapter->SaeResult.Pmkid, 16);
            i += 16;
        }
        else
        {
            AR9485WriteLe16(&Out[i], 0);  i += 2;
        }
        Out[i++] = RSN_SUITE_OUI_0; Out[i++] = RSN_SUITE_OUI_1; Out[i++] = RSN_SUITE_OUI_2;
        Out[i++] = RSN_CIPHER_BIP_CMAC_128;
    }

    Out[1] = (UCHAR)(i - 2);
    NT_ASSERT(i <= AR9485_MAX_RSN_IE);
    return i;
}

/*
 * The WPA1 information element (element 221, Microsoft OUI 00-50-F2 type 1).
 * A pure-WPA AP (hostapd wpa=1) advertises only this element and rejects an
 * association request that carries an RSN element (48) instead -- hostapd logs
 * "No WPA/RSN IE in association request" and the STA never leaves AUTH.  So
 * WPA-PSK must offer the vendor IE.  Suite selectors mirror the RSN numbering
 * (AR9485RsnCipherSuite) under the WPA OUI; the group cipher again echoes the
 * AP's, carried in Adapter->MulticastCipher.
 */
static ULONG
AR9485BuildWpaIe(_In_ PAR9485_ADAPTER Adapter, _Out_writes_bytes_(24) PUCHAR Out)
{
    ULONG i = 0;

    Out[i++] = DOT11_IE_VENDOR_SPECIFIC;
    Out[i++] = 22;
    Out[i++] = WPA_SUITE_OUI_0; Out[i++] = WPA_SUITE_OUI_1; Out[i++] = WPA_SUITE_OUI_2;
    Out[i++] = WPA_IE_TYPE;
    AR9485WriteLe16(&Out[i], 1);  i += 2;    /* WPA version */

    Out[i++] = WPA_SUITE_OUI_0; Out[i++] = WPA_SUITE_OUI_1; Out[i++] = WPA_SUITE_OUI_2;
    Out[i++] = AR9485RsnCipherSuite(Adapter->MulticastCipher);

    AR9485WriteLe16(&Out[i], 1);  i += 2;    /* one pairwise suite */
    Out[i++] = WPA_SUITE_OUI_0; Out[i++] = WPA_SUITE_OUI_1; Out[i++] = WPA_SUITE_OUI_2;
    Out[i++] = AR9485RsnCipherSuite(Adapter->UnicastCipher);

    AR9485WriteLe16(&Out[i], 1);  i += 2;    /* one AKM suite */
    Out[i++] = WPA_SUITE_OUI_0; Out[i++] = WPA_SUITE_OUI_1; Out[i++] = WPA_SUITE_OUI_2;
    Out[i++] = RSN_AKM_PSK;

    NT_ASSERT(i == 24);
    return i;
}

static NDIS_STATUS
AR9485SendAuthenticate(_In_ PAR9485_ADAPTER Adapter)
{
    UCHAR Frame[DOT11_MAC_HEADER_LEN + 6];
    ULONG Length;

    Length = AR9485BuildMacHeader(Frame, DOT11_FC0_SUBTYPE_AUTH,
                                  Adapter->Bssid, Adapter->CurrentMacAddress);
    /* Open System even for WPA2: RSNA authenticates in the 4-way handshake,
     * not in the 802.11 authentication exchange. */
    AR9485WriteLe16(&Frame[Length], DOT11_AUTH_ALG_OPEN);       Length += 2;
    AR9485WriteLe16(&Frame[Length], 1);                          Length += 2;
    AR9485WriteLe16(&Frame[Length], 0);                          Length += 2;

    return AR9485TransmitFrame(Adapter, Frame, Length, AR9485_KEY_NONE,
                               AR9485_RATE_1M, FALSE, NULL);
}

static NDIS_STATUS
AR9485SendAssociate(_In_ PAR9485_ADAPTER Adapter)
{
    UCHAR Frame[DOT11_MAC_HEADER_LEN + 4 + 2 + DOT11_SSID_MAX_LENGTH +
                2 + sizeof(Adapter->BssRates) + AR9485_MAX_RSN_IE + 3];
    ULONG Length;
    USHORT Capability;
    ULONG RateCount, Extended;

    Length = AR9485BuildMacHeader(Frame, DOT11_FC0_SUBTYPE_ASSOC_REQ,
                                  Adapter->Bssid, Adapter->CurrentMacAddress);

    Capability = DOT11_CAPABILITY_ESS | DOT11_CAPABILITY_SHORT_PREAMBLE;
    if (Adapter->BssCapability & DOT11_CAPABILITY_PRIVACY)
        Capability |= DOT11_CAPABILITY_PRIVACY;
    if (Adapter->BssCapability & DOT11_CAPABILITY_SHORT_SLOT)
        Capability |= DOT11_CAPABILITY_SHORT_SLOT;
    AR9485WriteLe16(&Frame[Length], Capability);    Length += 2;
    AR9485WriteLe16(&Frame[Length], 10);            Length += 2;  /* listen interval */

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

    if (AR9485IsRsnaAuth(Adapter->AuthAlgorithm))
        Length += AR9485BuildRsnIe(Adapter, &Frame[Length]);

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
        Length += AR9485BuildWpaIe(Adapter, &Frame[Length]);

    NT_ASSERT(Length <= sizeof(Frame));
    C_ASSERT(sizeof(Frame) - DOT11_MAC_HEADER_LEN <=
             sizeof(Adapter->AssocRequestBody));
    Adapter->AssocRequestLength = Length - DOT11_MAC_HEADER_LEN;
    NdisMoveMemory(Adapter->AssocRequestBody, Frame + DOT11_MAC_HEADER_LEN,
                   Adapter->AssocRequestLength);
    Adapter->AssocResponseLength = 0;
    return AR9485TransmitFrame(Adapter, Frame, Length, AR9485_KEY_NONE,
                               AR9485_RATE_1M, FALSE, NULL);
}

static VOID
AR9485SendDeauthenticate(_In_ PAR9485_ADAPTER Adapter, _In_ USHORT Reason)
{
    UCHAR Frame[DOT11_MAC_HEADER_LEN + 2];
    ULONG Length;

    Length = AR9485BuildMacHeader(Frame, DOT11_FC0_SUBTYPE_DEAUTH,
                                  Adapter->Bssid, Adapter->CurrentMacAddress);
    AR9485WriteLe16(&Frame[Length], Reason);    Length += 2;

    (VOID)AR9485TransmitFrame(Adapter, Frame, Length, AR9485_KEY_NONE,
                              AR9485_RATE_1M, FALSE, NULL);
}

/* ================================================================== *
 *  WPA3: external SAE (nwifi_sae.h)
 * ================================================================== */

static VOID
AR9485IndicateSaeAuthRequired(_In_ PAR9485_ADAPTER Adapter)
{
    NWIFI_SAE_AUTH_REQUIRED Required;

    NdisZeroMemory(&Required, sizeof(Required));
    Required.Size = sizeof(Required);
    NdisMoveMemory(Required.Bssid, Adapter->Bssid, DOT11_ADDR_LEN);
    NdisMoveMemory(Required.OwnAddress, Adapter->CurrentMacAddress, DOT11_ADDR_LEN);
    AR9485IndicateStatus(Adapter, NDIS_STATUS_DOT11_ROS_SAE_AUTH_REQUIRED,
                         &Required, sizeof(Required));
}

static VOID
AR9485IndicateSaeFrame(
    _In_ PAR9485_ADAPTER Adapter,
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
    AR9485IndicateStatus(Adapter, NDIS_STATUS_DOT11_ROS_SAE_FRAME_RECEIVED,
                         Frame, Frame->Size);
}

/* OID_DOT11_ROS_SAE_SEND_FRAME: one SAE Authentication frame from nwifi. */
NDIS_STATUS
AR9485SaeSendFrame(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ PNWIFI_SAE_FRAME SaeFrame)
{
    UCHAR Frame[DOT11_MAC_HEADER_LEN + NWIFI_SAE_MAX_BODY];
    ULONG Length;

    if (Adapter->AuthAlgorithm != DOT11_AUTH_ALGO_WPA3_SAE ||
        Adapter->MlmeState != AR9485MlmeAuthenticating ||
        !AR9485AddressEqual(SaeFrame->Peer, Adapter->Bssid))
        return NDIS_STATUS_INVALID_STATE;
    if (SaeFrame->BodyLength < 6 || SaeFrame->BodyLength > NWIFI_SAE_MAX_BODY ||
        AR9485ReadLe16(SaeFrame->Body) != DOT11_AUTH_ALG_SAE)
        return NDIS_STATUS_INVALID_DATA;

    Length = AR9485BuildMacHeader(Frame, DOT11_FC0_SUBTYPE_AUTH,
                                  Adapter->Bssid, Adapter->CurrentMacAddress);
    NdisMoveMemory(&Frame[Length], SaeFrame->Body, SaeFrame->BodyLength);
    Length += SaeFrame->BodyLength;
    return AR9485TransmitFrame(Adapter, Frame, Length, AR9485_KEY_NONE,
                               AR9485_RATE_1M, FALSE, NULL);
}

/* OID_DOT11_ROS_SAE_RESULT: nwifi's verdict, which the MLME waits for. */
NDIS_STATUS
AR9485SaeSetResult(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ PNWIFI_SAE_RESULT Result)
{
    if (!AR9485AddressEqual(Result->Peer, Adapter->Bssid))
        return NDIS_STATUS_INVALID_DATA;
    Adapter->SaeResult = *Result;
    InterlockedExchange(&Adapter->SaeResultSeen, 1);
    return NDIS_STATUS_SUCCESS;
}

/* The IGTK arrives as a BIP default key at index 4 or 5; it never goes to
 * the key cache (whose index 4 is the pairwise slot). */
NDIS_STATUS
AR9485SetIgtk(
    _In_ PAR9485_ADAPTER Adapter,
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
    DPRINT1("AR9485: IGTK %lu installed; broadcast management frames need BIP\n",
            KeyIndex);
    return NDIS_STATUS_SUCCESS;
}

static ULONG64
AR9485Pn48(_In_reads_bytes_(6) const UCHAR *Pn)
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
AR9485MgmtDisconnectTrusted(
    _In_ PAR9485_ADAPTER Adapter,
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
        Ipn64 = AR9485Pn48(Ipn);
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
AR9485MlmeReceiveManagement(
    _In_ PAR9485_ADAPTER Adapter,
    _In_reads_bytes_(Length) PUCHAR Frame,
    _In_ ULONG Length)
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
    if (Adapter->MlmeState == AR9485MlmeIdle ||
        !AR9485AddressEqual(Header->Address3, Adapter->Bssid))
        return;
    if (!AR9485AddressEqual(Header->Address1, Adapter->CurrentMacAddress) &&
        Subtype != DOT11_FC0_SUBTYPE_BEACON &&
        (Header->Address1[0] & 0x01) == 0)
        return;

    /* A protected management frame (802.11w) is CCMP under the pairwise
     * key; the MAC leaves it encrypted, so open it here. */
    if (Header->FrameControl[1] & DOT11_FC1_PROTECTED)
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
        Pn64 = AR9485Pn48(Pn);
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
            if (AR9485ReadLe16(Body) == DOT11_AUTH_ALG_SAE)
            {
                if (Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE &&
                    Adapter->MlmeState == AR9485MlmeAuthenticating)
                    AR9485IndicateSaeFrame(Adapter, Body, BodyLength);
                return;
            }
            Sequence = AR9485ReadLe16(Body + 2);
            /* Sequence 2 is the AP's half of an Open System exchange. */
            if (Sequence != 2)
                return;
            Adapter->AuthStatus = AR9485ReadLe16(Body + 4);
            InterlockedExchange(&Adapter->AuthResponseSeen, 1);
            DPRINT1("AR9485: authentication response status %u\n",
                    Adapter->AuthStatus);
            break;
        }

        case DOT11_FC0_SUBTYPE_ASSOC_RESP:
        case DOT11_FC0_SUBTYPE_REASSOC_RESP:
        {
            if (BodyLength < 6)
                return;
            Adapter->BssCapability = AR9485ReadLe16(Body);
            Adapter->AssocStatus = AR9485ReadLe16(Body + 2);
            Adapter->AssociationId = AR9485ReadLe16(Body + 4) & 0x3fff;
            Adapter->AssocResponseLength =
                min(BodyLength, (ULONG)sizeof(Adapter->AssocResponseBody));
            NdisMoveMemory(Adapter->AssocResponseBody, Body,
                           Adapter->AssocResponseLength);
            InterlockedExchange(&Adapter->AssocResponseSeen, 1);
            DPRINT1("AR9485: association response status %u AID %u\n",
                    Adapter->AssocStatus, Adapter->AssociationId);
            break;
        }

        case DOT11_FC0_SUBTYPE_DEAUTH:
        case DOT11_FC0_SUBTYPE_DISASSOC:
        {
            if (!AR9485MgmtDisconnectTrusted(Adapter, Frame, Length, Protected))
            {
                if ((++Adapter->MgmtUnprotectedDropped % 100) == 1)
                    DPRINT1("AR9485: ignored an unprotected %s under 802.11w (#%lu)\n",
                            (Subtype == DOT11_FC0_SUBTYPE_DEAUTH) ? "deauthentication"
                                                                  : "disassociation",
                            Adapter->MgmtUnprotectedDropped);
                return;
            }
            Adapter->DeauthReason = (BodyLength >= 2) ? AR9485ReadLe16(Body)
                                                      : DOT11_REASON_UNSPECIFIED;
            InterlockedExchange(&Adapter->DeauthSeen, 1);
            DPRINT1("AR9485: %s from AP, reason %u\n",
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
AR9485WaitForResponse(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ volatile LONG *Flag,
    _In_ ULONG TimeoutMs)
{
    ULONGLONG Deadline;

    /* Count real time, not requested time.  KeDelayExecutionThread rounds a
     * sleep up to the next clock tick (~15.6 ms), so charging the loop the
     * REQUESTED AR9485_MGMT_POLL_MS made a nominal 500 ms wait run for about
     * 4.17 s -- which is exactly the spacing the three "authentication attempt
     * N timed out" lines were observed at.  KeQueryInterruptTime is in 100 ns
     * units and is what the tick actually advances. */
    Deadline = KeQueryInterruptTime() + (ULONGLONG)TimeoutMs * 10000ULL;

    for (;;)
    {
        AR9485ReapTransmitStatus(Adapter);
        AR9485PollReceive(Adapter);

        if (InterlockedCompareExchange(Flag, 0, 0) != 0)
            return TRUE;
        if (InterlockedCompareExchange(&Adapter->DeauthSeen, 0, 0) != 0)
            return FALSE;
        if (Adapter->Flags & AR9485_FLAG_HALTING)
            return FALSE;
        if (KeQueryInterruptTime() >= Deadline)
            return FALSE;

        AR9485Sleep(AR9485_MGMT_POLL_MS);
    }
}

/* The WPA1 vendor element: element 221 whose body opens with the Microsoft
 * OUI 00-50-F2 and type 1.  Beacons carry several vendor elements (WMM, HT
 * capabilities, ...), so the first 221 is not necessarily it. */
static const UCHAR *
AR9485FindWpaIe(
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
AR9485AdoptGroupCipher(_In_ PAR9485_ADAPTER Adapter, _In_ UCHAR Selector)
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
AR9485AdoptBss(_In_ PAR9485_ADAPTER Adapter, _In_ PAR9485_BSS Bss)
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
     * (AR9485BuildRsnIe) and the group-frame receive path (which keys off
     * Adapter->MulticastCipher) agree with the AP; a stale CCMP against a
     * TKIP-group AP (e.g. FRITZ!Box 7330 mixed WPA/WPA2) is refused with
     * status 41 on association and, if it associated at all, would drop every
     * broadcast frame.  The RSN body is version(2) | group-suite
     * OUI(3)+type(1) | ..., so the suite selector is body offset 5 when the
     * OUI is the standard 00-0F-AC. */
    Ie = AR9485FindIe(Bss->Ies, Bss->IeLength, DOT11_IE_RSN, &IeLength);
    if (Ie != NULL && IeLength >= 6 &&
        Ie[2] == RSN_SUITE_OUI_0 && Ie[3] == RSN_SUITE_OUI_1 &&
        Ie[4] == RSN_SUITE_OUI_2)
    {
        AR9485AdoptGroupCipher(Adapter, Ie[5]);
    }
    else
    {
        /* A pre-RSN (WPA1-only) AP advertises the same thing in the vendor
         * element instead: OUI(3)+type(1) | version(2) | group-suite
         * OUI(3)+type(1) | ..., so the selector is body offset 9. */
        Ie = AR9485FindWpaIe(Bss->Ies, Bss->IeLength, &IeLength);
        if (Ie != NULL && IeLength >= 10 &&
            Ie[6] == WPA_SUITE_OUI_0 && Ie[7] == WPA_SUITE_OUI_1 &&
            Ie[8] == WPA_SUITE_OUI_2)
        {
            AR9485AdoptGroupCipher(Adapter, Ie[9]);
        }
    }

    Ie = AR9485FindIe(Bss->Ies, Bss->IeLength, DOT11_IE_SUPPORTED_RATES,
                      &IeLength);
    if (Ie != NULL && IeLength != 0)
    {
        IeLength = min(IeLength, sizeof(Adapter->BssRates));
        NdisMoveMemory(Adapter->BssRates, Ie, IeLength);
        Adapter->BssRateCount = IeLength;
    }

    Ie = AR9485FindIe(Bss->Ies, Bss->IeLength, DOT11_IE_EXTENDED_RATES,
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
        Ie = AR9485FindIe(Bss->Ies, Bss->IeLength, DOT11_IE_SSID, &IeLength);
        if (Ie != NULL && IeLength <= DOT11_SSID_MAX_LENGTH)
        {
            Adapter->DesiredSsid.uSSIDLength = IeLength;
            NdisMoveMemory(Adapter->DesiredSsid.ucSSID, Ie, IeLength);
        }
    }
}

/* Choose the BSS to join: an explicitly named BSSID wins, otherwise the
 * strongest beacon carrying the desired SSID. */
static PAR9485_BSS
AR9485SelectBss(_In_ PAR9485_ADAPTER Adapter)
{
    PAR9485_BSS Best = NULL;
    ULONG i;

    for (i = 0; i < Adapter->BssCount; ++i)
    {
        PAR9485_BSS Bss = &Adapter->Bss[i];
        const UCHAR *Ie;
        ULONG IeLength;

        if (Adapter->HaveDesiredBssid)
        {
            if (AR9485AddressEqual(Bss->Bssid, Adapter->DesiredBssid))
                return Bss;
            continue;
        }

        if (Adapter->DesiredSsid.uSSIDLength == 0)
            continue;

        Ie = AR9485FindIe(Bss->Ies, Bss->IeLength, DOT11_IE_SSID, &IeLength);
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
AR9485TearDownLink(
    _In_ PAR9485_ADAPTER Adapter,
    _In_ BOOLEAN NotifyPeer,
    _In_ ULONG Reason)
{
    BOOLEAN WasAssociated = (Adapter->MlmeState == AR9485MlmeAssociated);

    if (NotifyPeer && Adapter->MlmeState != AR9485MlmeIdle)
        AR9485SendDeauthenticate(Adapter, DOT11_REASON_LEAVING);

    Adapter->MlmeState = AR9485MlmeIdle;
    Adapter->AssociationId = 0;
    Adapter->PairwiseKeyValid = FALSE;
    Adapter->GroupKeyValid = FALSE;
    InterlockedExchange(&Adapter->DeauthSeen, 0);
    Adapter->Pmf = FALSE;
    AR9485SetIgtk(Adapter, 0, NULL, 0);

    /* Drop every key: the next association negotiates fresh ones, and a
     * stale pairwise key would encrypt with something the new AP cannot
     * read. */
    AR9485SetCipherKey(Adapter, AR9485_KEY_PAIRWISE, DOT11_CIPHER_ALGO_NONE,
                       NULL, 0, NULL);
    /* Every default slot: a GTK lives at its key ID (1 or 2 on a rekeying
     * AP), not at slot 0. */
    {
        ULONG KeyId;

        for (KeyId = 0; KeyId < DOT11_MAX_NUM_DEFAULT_KEY; ++KeyId)
            AR9485SetCipherKey(Adapter, KeyId, DOT11_CIPHER_ALGO_NONE,
                               NULL, 0, NULL);
    }

    AR9485FlushTransmitQueue(Adapter);
    AR9485WriteAssociationId(Adapter);

    if (WasAssociated)
    {
        AR9485IndicateLinkState(Adapter, FALSE);
        AR9485IndicateDisassociation(Adapter, Reason);
    }
}

static VOID
AR9485DoConnect(_In_ PAR9485_ADAPTER Adapter)
{
    PAR9485_BSS Bss;
    ULONG Attempt;
    ULONG FailureStatus = DOT11_ASSOC_STATUS_CANDIDATE_LIST_EXHAUSTED;

    if (Adapter->MlmeState != AR9485MlmeIdle)
        AR9485TearDownLink(Adapter, TRUE, DOT11_ASSOC_STATUS_DISASSOCIATED_BY_OS);

    /* A deauthentication left over from a previous attempt would otherwise
     * abort every wait in this one before the AP had a chance to answer. */
    InterlockedExchange(&Adapter->DeauthSeen, 0);

    AR9485IndicateConnectionStart(Adapter);

    Bss = AR9485SelectBss(Adapter);
    if (Bss == NULL)
    {
        /* nwifi normally scans before it connects, but a connect request
         * that arrives with a cold cache should still work. */
        DPRINT1("AR9485: no cached BSS matches; scanning before connect\n");
        AR9485RunScan(Adapter);
        Bss = AR9485SelectBss(Adapter);
    }
    if (Bss == NULL)
    {
        DPRINT1("AR9485: connect failed: requested BSS not found\n");
        goto Failed;
    }

    AR9485AdoptBss(Adapter, Bss);
    Adapter->MlmeState = AR9485MlmeJoining;
    Adapter->AssociationId = 0;

    DPRINT1("AR9485: joining %02x:%02x:%02x:%02x:%02x:%02x on %u MHz\n",
            Adapter->Bssid[0], Adapter->Bssid[1], Adapter->Bssid[2],
            Adapter->Bssid[3], Adapter->Bssid[4], Adapter->Bssid[5],
            Adapter->BssChannelMHz);

    /* Park the radio on the BSS's channel and rebuild everything the reset
     * clears, then arm the receiver so the responses have somewhere to land. */
    if (!AR9485StartHardware(Adapter, Adapter->BssChannelMHz))
    {
        DPRINT1("AR9485: PHY bring-up failed on %u MHz\n", Adapter->BssChannelMHz);
        FailureStatus = DOT11_ASSOC_STATUS_SYSTEM_ERROR;
        goto Failed;
    }
    Adapter->CurrentChannelMHz = Adapter->BssChannelMHz;
    AR9485ProgramMacState(Adapter);
    AR9485ArmReceiver(Adapter);

    AR9485IndicateAssociationStart(Adapter);

    /* --- WPA3: SAE authentication, run by nwifi --- */
    Adapter->MlmeState = AR9485MlmeAuthenticating;
    Adapter->Pmf = FALSE;
    NdisZeroMemory(&Adapter->SaeResult, sizeof(Adapter->SaeResult));
    if (Adapter->AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE)
    {
        InterlockedExchange(&Adapter->SaeResultSeen, 0);
        AR9485IndicateSaeAuthRequired(Adapter);
        if (!AR9485WaitForResponse(Adapter, &Adapter->SaeResultSeen,
                                   AR9485_SAE_TIMEOUT_MS))
        {
            DPRINT1("AR9485: SAE did not finish\n");
            FailureStatus = DOT11_ASSOC_STATUS_UNREACHABLE;
            goto Failed;
        }
        if (Adapter->SaeResult.Result == NWIFI_SAE_RESULT_FAILURE)
        {
            DPRINT1("AR9485: SAE failed, status %u\n", Adapter->SaeResult.StatusCode);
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
    for (Attempt = 0; Attempt < AR9485_MGMT_ATTEMPTS; ++Attempt)
    {
        if (AR9485SendAuthenticate(Adapter) != NDIS_STATUS_SUCCESS)
            continue;
        if (AR9485WaitForResponse(Adapter, &Adapter->AuthResponseSeen,
                                  AR9485_MGMT_TIMEOUT_MS))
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
        DPRINT1("AR9485: authentication attempt %lu timed out "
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
        DPRINT1("AR9485: AP refused authentication, status %u\n",
                Adapter->AuthStatus);
        FailureStatus = DOT11_ASSOC_STATUS_ASSOCIATION_RESPONSE |
                        (Adapter->AuthStatus & DOT11_ASSOC_STATUS_REASON_CODE_MASK);
        goto Failed;
    }

    /* --- Association --- */
    Adapter->MlmeState = AR9485MlmeAssociating;
    InterlockedExchange(&Adapter->AssocResponseSeen, 0);
    for (Attempt = 0; Attempt < AR9485_MGMT_ATTEMPTS; ++Attempt)
    {
        if (AR9485SendAssociate(Adapter) != NDIS_STATUS_SUCCESS)
            continue;
        if (AR9485WaitForResponse(Adapter, &Adapter->AssocResponseSeen,
                                  AR9485_MGMT_TIMEOUT_MS))
            break;
        DPRINT1("AR9485: association attempt %lu timed out\n", Attempt + 1);
    }
    if (!InterlockedCompareExchange(&Adapter->AssocResponseSeen, 0, 0))
    {
        FailureStatus = DOT11_ASSOC_STATUS_UNREACHABLE;
        goto Failed;
    }
    if (Adapter->AssocStatus != DOT11_STATUS_SUCCESS)
    {
        DPRINT1("AR9485: AP refused association, status %u\n",
                Adapter->AssocStatus);
        FailureStatus = DOT11_ASSOC_STATUS_ASSOCIATION_RESPONSE |
                        (Adapter->AssocStatus & DOT11_ASSOC_STATUS_REASON_CODE_MASK);
        goto Failed;
    }

    /* The AID goes into AR_BSS_ID1 so the MAC can recognise its own bit in
     * the traffic-indication map. */
    AR9485WriteAssociationId(Adapter);
    AR9485LinkMonReset(&Adapter->LinkMon, KeQueryInterruptTime());
    AR9485RxDupReset(&Adapter->RxDup);
    /* The bring-up just measured the noise floor; the first long
     * calibration reads it one interval from now. */
    Adapter->LastLongCal = KeQueryInterruptTime();
    /* ath9k_hw_startpcureceive(): the MIB counters and the immunity levels
     * for the link, over the initvals the join's bring-up just wrote. */
    ar9485_hw_ani_start(Adapter->HwContext, &Adapter->Ani);
    Adapter->LastAniPoll = Adapter->LastLongCal;
    Adapter->MlmeState = AR9485MlmeAssociated;

    DPRINT1("AR9485: associated with %02x:%02x:%02x:%02x:%02x:%02x, AID %u\n",
            Adapter->Bssid[0], Adapter->Bssid[1], Adapter->Bssid[2],
            Adapter->Bssid[3], Adapter->Bssid[4], Adapter->Bssid[5],
            Adapter->AssociationId);

    /*
     * The link goes up here for an open network.  For a secure one nwifi
     * keeps the port unauthorized until its supplicant finishes the 4-way
     * handshake; the handshake itself travels over this link, so it has to
     * be up either way.
     */
    AR9485IndicateAssociationCompletion(Adapter, DOT11_ASSOC_STATUS_SUCCESS);
    AR9485IndicateLinkState(Adapter, TRUE);
    AR9485IndicateConnectionCompletion(Adapter, DOT11_CONNECTION_STATUS_SUCCESS);
    return;

Failed:
    Adapter->MlmeState = AR9485MlmeIdle;
    Adapter->AssociationId = 0;
    AR9485WriteAssociationId(Adapter);
    AR9485IndicateAssociationCompletion(Adapter, FailureStatus);
    AR9485IndicateConnectionCompletion(Adapter, DOT11_CONNECTION_STATUS_FAILURE);
}

static VOID
AR9485DoDisconnect(_In_ PAR9485_ADAPTER Adapter)
{
    AR9485TearDownLink(Adapter, TRUE, DOT11_ASSOC_STATUS_DISASSOCIATED_BY_OS);

    /* Back to the parking channel so a later scan starts from a known
     * state. */
    if (AR9485StartHardware(Adapter, AR9485_DEFAULT_CHANNEL_MHZ))
    {
        Adapter->CurrentChannelMHz = AR9485_DEFAULT_CHANNEL_MHZ;
        AR9485ProgramMacState(Adapter);
    }
}

/* ================================================================== *
 *  Connection monitor
 * ================================================================== */

static const char *
AR9485LinkLostReasonName(_In_ ULONG Reason)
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
AR9485MonitorLink(_In_ PAR9485_ADAPTER Adapter)
{
    PAR9485_LINKMON Mon = &Adapter->LinkMon;
    ULONG64 Now = KeQueryInterruptTime();

    switch (AR9485LinkMonTick(Mon, Now, Adapter->TxPending))
    {
        case AR9485LinkMonSendProbe:
            if (Mon->LastProbeReason != AR9485_LINKMON_PROBE_IDLE ||
                (Mon->IdleProbes % 20) == 1)
            {
                DPRINT1("AR9485: linkmon probe #%u (%s): beacon %I64u ms ago, "
                        "ack %I64u ms ago, fails %u, acked %u/%u\n",
                        Mon->ProbesSent,
                        (Mon->LastProbeReason == AR9485_LINKMON_PROBE_IDLE) ? "idle" :
                        (Mon->LastProbeReason == AR9485_LINKMON_PROBE_BEACON) ? "beacon loss"
                                                                             : "retry",
                        (Now - Mon->LastBeacon) / 10000ULL,
                        (Now - Mon->LastAck) / 10000ULL,
                        Mon->ProbeFailures, Mon->ProbesAcked, Mon->ProbesSent - 1);
            }
            if (AR9485TransmitNullData(Adapter) != NDIS_STATUS_SUCCESS)
                AR9485LinkMonOnProbeDone(Mon, Now, FALSE);
            break;

        case AR9485LinkMonLinkLost:
            DPRINT1("AR9485: link lost after %I64u s: %s (beacon %I64u ms ago, "
                    "ack %I64u ms ago, TxPending %lu, probes %u acked %u failed %u "
                    "timed out %u)\n",
                    (Now - Mon->LinkStart) / 10000000ULL,
                    AR9485LinkLostReasonName(Mon->LastLostReason),
                    (Now - Mon->LastBeacon) / 10000ULL,
                    (Now - Mon->LastAck) / 10000ULL,
                    Adapter->TxPending, Mon->ProbesSent, Mon->ProbesAcked,
                    Mon->ProbesFailed, Mon->ProbesTimedOut);
            AR9485TearDownLink(Adapter, FALSE, DOT11_ASSOC_STATUS_UNREACHABLE);
            break;

        default:
            break;
    }
}

/*
 * ath_ani_calibrate()'s long calibration, while associated: every
 * AR9485_NF_LONGCAL_MS, read the noise floor the baseband measured, load
 * the median of the recent ones and start the next measurement
 * (ath9k/hw_calib.c).  Without it the CCA threshold stays what the join
 * measured for as long as the link lives (#338).
 */
static VOID
AR9485LongCalibration(_In_ PAR9485_ADAPTER Adapter)
{
    PAR9485_NFCAL Cal = &Adapter->NfCal;
    ULONG64 Now = KeQueryInterruptTime();
    ULONG Timeouts = Cal->LoadTimeouts;

    if (Now - Adapter->LastLongCal < (ULONG64)AR9485_NF_LONGCAL_MS * 10000ULL)
        return;
    Adapter->LastLongCal = Now;

    if (!ar9485_hw_nfcal_periodic(Adapter->HwContext, Cal))
        return;

    /* One line per ~10 minutes, plus every load that timed out. */
    if (Cal->LoadTimeouts != Timeouts || (Cal->Runs % 20) == 1)
    {
        DPRINT1("AR9485: nfcal #%u: read %d loaded %d dBm (loads %u, pending %u, "
                "timeouts %u)\n",
                Cal->Runs, Cal->LastReading, Cal->LastLoaded, Cal->Loads,
                Cal->Pending, Cal->LoadTimeouts);
    }
}

/*
 * ath_ani_calibrate()'s ANI check, while associated: every
 * AR9485_ANI_POLL_MS, read the OFDM/CCK timing-error counters and move the
 * immunity level (ath9k/hw_ani.c).  Without it the detector thresholds stay
 * the initvals' quiet-channel ones however noisy the air is (#338).
 */
static VOID
AR9485AniPoll(_In_ PAR9485_ADAPTER Adapter)
{
    PAR9485_ANI Ani = &Adapter->Ani;
    ULONG64 Now = KeQueryInterruptTime();
    UCHAR Ofdm = Ani->OfdmLevel, Cck = Ani->CckLevel;

    if (Now - Adapter->LastAniPoll < (ULONG64)AR9485_ANI_POLL_MS * 10000ULL)
        return;
    Adapter->LastAniPoll = Now;

    ar9485_hw_ani_monitor(Adapter->HwContext, Ani);

    if (Ani->OfdmLevel != Ofdm || Ani->CckLevel != Cck)
    {
        DPRINT1("AR9485: ani ofdm %u->%u cck %u->%u (ofdm %u/s cck %u/s, "
                "beacon rssi %d)\n",
                Ofdm, Ani->OfdmLevel, Cck, Ani->CckLevel,
                Ani->LastOfdmRate, Ani->LastCckRate, Ani->BeaconRssi);
    }
}

/* ================================================================== *
 *  The chip worker
 * ================================================================== */

static VOID NTAPI
AR9485ChipWorker(_In_ PVOID Context)
{
    PAR9485_ADAPTER Adapter = (PAR9485_ADAPTER)Context;

    DPRINT1("AR9485: chip worker running\n");

    while (!InterlockedCompareExchange(&Adapter->ChipThreadStop, 0, 0))
    {
        LARGE_INTEGER Interval;
        LONG Command;
        ULONG PollMs = Adapter->P2p ? AR9485_POLL_P2P_MS : AR9485_HOUSEKEEPING_MS;

        Interval.QuadPart = -10000LL * (LONGLONG)PollMs;
        if (KeWaitForSingleObject(&Adapter->ChipWake, Executive, KernelMode,
                                  FALSE, &Interval) == STATUS_TIMEOUT)
        {
            Adapter->WorkerTimeouts++;
        }

        if (InterlockedCompareExchange(&Adapter->ChipThreadStop, 0, 0))
            break;

        /*
         * A lab tool holding the chip is mid-experiment.  Standing down here
         * - and re-checking after the busy flag is up - is what keeps this
         * loop from resetting the PHY underneath a running script.
         */
        if (AR9485LabOwnsChip())
        {
            AR9485P2pService(Adapter);
            continue;
        }

        InterlockedExchange(&Adapter->ChipBusy, 1);
        KeClearEvent(&Adapter->ChipIdleEvent);

        AR9485P2pService(Adapter);
        if (!AR9485LabOwnsChip() && !(Adapter->Flags & AR9485_FLAG_HALTING))
        {
            /* A disconnect first: the OID handler dropped any connect that
             * was queued ahead of it, and one queued after it (nwifi's
             * reconnect) must find the old link already gone. */
            PNDIS_OID_REQUEST Disconnect = (PNDIS_OID_REQUEST)
                InterlockedExchangePointer(
                    (PVOID volatile *)&Adapter->PendingDisconnect, NULL);

            if (Disconnect != NULL)
            {
                AR9485DoDisconnect(Adapter);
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
                    if (Adapter->MlmeState == AR9485MlmeIdle)
                        AR9485RunScan(Adapter);
                    else
                        AR9485IndicateScanConfirm(Adapter, NDIS_STATUS_MEDIA_BUSY);
                    break;
                case AR9485_CMD_CONNECT:
                    AR9485DoConnect(Adapter);
                    break;
                default:
                    break;
            }

            AR9485ReapTransmitStatus(Adapter);
            AR9485PollReceive(Adapter);

            if (InterlockedCompareExchange(&Adapter->DeauthSeen, 0, 0) &&
                Adapter->MlmeState != AR9485MlmeIdle)
            {
                ULONG Reason = DOT11_ASSOC_STATUS_PEER_DEAUTHENTICATED |
                               (Adapter->DeauthReason &
                                DOT11_ASSOC_STATUS_REASON_CODE_MASK);

                if (Adapter->MlmeState == AR9485MlmeAssociated)
                {
                    ULONG64 Now = KeQueryInterruptTime();
                    PAR9485_LINKMON Mon = &Adapter->LinkMon;

                    Adapter->PeerDisconnects++;
                    /* Reason 2/4 here with a recent ack would mean the AP's
                     * idle timer is not what the keep-alive feeds. */
                    DPRINT1("AR9485: AP ended the link after %I64u s, reason %u "
                            "(ack %I64u ms ago, probes %u acked %u)\n",
                            (Now - Mon->LinkStart) / 10000000ULL,
                            Adapter->DeauthReason,
                            (Now - Mon->LastAck) / 10000ULL,
                            Mon->ProbesSent, Mon->ProbesAcked);
                }

                AR9485TearDownLink(Adapter, FALSE, Reason);
            }
            else if (Adapter->MlmeState == AR9485MlmeAssociated)
            {
                AR9485MonitorLink(Adapter);
                if (Adapter->MlmeState == AR9485MlmeAssociated)
                {
                    AR9485LongCalibration(Adapter);
                    AR9485AniPoll(Adapter);
                }
            }
        }

        /* What completed since the rings were drained interrupts right away.
         * The lab waits for ChipBusy before it masks. */
        if (!AR9485LabOwnsChip() && !(Adapter->Flags & AR9485_FLAG_HALTING))
            AR9485UnmaskInterrupts(Adapter);

        InterlockedExchange(&Adapter->ChipBusy, 0);
        KeSetEvent(&Adapter->ChipIdleEvent, IO_NO_INCREMENT, FALSE);
    }

    DPRINT1("AR9485: chip worker exiting\n");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NDIS_STATUS
AR9485StartChipWorker(_In_ PAR9485_ADAPTER Adapter)
{
    HANDLE ThreadHandle;
    NTSTATUS Status;

    KeInitializeEvent(&Adapter->ChipWake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Adapter->ChipIdleEvent, NotificationEvent, TRUE);
    Adapter->ChipCommand = AR9485_CMD_NONE;
    Adapter->ChipThreadStop = 0;

    Status = PsCreateSystemThread(&ThreadHandle, THREAD_ALL_ACCESS, NULL,
                                  NULL, NULL, AR9485ChipWorker, Adapter);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("AR9485: cannot create chip worker: 0x%08lx\n", Status);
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
AR9485StopChipWorker(_In_ PAR9485_ADAPTER Adapter)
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
AR9485QueueCommand(_In_ PAR9485_ADAPTER Adapter, _In_ LONG Command)
{
    /* A scan still waiting in the slot will never run now; its caller is
     * owed a SCAN_CONFIRM all the same (#431). */
    if (AR9485CmdPost(&Adapter->ChipCommand, Command))
    {
        DPRINT1("AR9485: queued scan displaced by command %ld\n", Command);
        AR9485IndicateScanConfirm(Adapter, NDIS_STATUS_MEDIA_BUSY);
    }
    KeSetEvent(&Adapter->ChipWake, IO_NO_INCREMENT, FALSE);
}
