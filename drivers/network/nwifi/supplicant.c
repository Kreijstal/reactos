/*
 * PROJECT:     ReactOS Native WiFi (802.11) stack
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WPA2-PSK supplicant integration (RSNA 4-way handshake)
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "nwifi.h"

/* The RSNA supplicant library API (pure crypto + 4-way handshake FSM). */
#include <rsna_supplicant.h>
#include <bcrypt.h>

#define NDEBUG
#include <debug.h>

#define EAPOL_ETHERTYPE     0x888E

static const UCHAR NwifiDefaultRsnIe[22] = {
    0x30, 0x14, 0x01, 0x00,
    0x00, 0x0F, 0xAC, 0x04,
    0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04,
    0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02,
    0x00, 0x00
};

/* WPA3-Personal: CCMP pairwise and group, AKM SAE, MFPC|MFPR, no PMKID,
 * BIP-CMAC-128 group management cipher.  Replaced by the element of our
 * association request once it completes. */
static const UCHAR NwifiDefaultSaeRsnIe[28] = {
    0x30, 0x1a, 0x01, 0x00,
    0x00, 0x0F, 0xAC, 0x04,
    0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04,
    0x01, 0x00, 0x00, 0x0F, 0xAC, 0x08,
    0xC0, 0x00,
    0x00, 0x00,
    0x00, 0x0F, 0xAC, 0x06
};

/* Per-interface supplicant session.  Keeps a copy of the seeded passphrase
 * so a session can be re-initialised per SSID (the PMK is SSID-dependent). */
typedef struct _NWIFI_SUPPLICANT
{
    RSNA_CTX  Ctx;
    BOOLEAN   Initialised;          /* RsnaInit done (PMK derived)              */
    BOOLEAN   PassphraseSet;
    UCHAR     Passphrase[RSNA_PASSPHRASE_MAX + 1];
    ULONG     PassphraseLen;
    UCHAR     OwnMac[IEEE80211_ADDR_LEN];
    BOOLEAN   KeysInstalled;
    ULONG     GtkGenInstalled;      /* RsnaGetGtkGeneration() last installed    */
    BOOLEAN   Sae;                  /* WPA3: the PMK comes from SAE             */

    /* The handshake completes in the RX path (possibly DISPATCH_LEVEL), but
     * key install is a blocking OID needing PASSIVE_LEVEL, so it is deferred
     * to this NDIS IO work item. */
    NDIS_HANDLE InstallWorkItem;
    volatile LONG InstallQueued;
    PNWIFI_MSM  Msm;                /* back-pointer for the work item           */
} NWIFI_SUPPLICANT;

/* ===========================================================================
 *  Cipher-key install helpers (build DOT11 cipher-key structs, push down)
 * ===========================================================================
 */

/* Map an RSNA cipher to the dot11 cipher-algorithm id. */
static
DOT11_CIPHER_ALGORITHM
NwifiDot11CipherFromRsna(
    _In_ RSNA_CIPHER Cipher)
{
    return (Cipher == RSNA_CIPHER_TKIP) ? DOT11_CIPHER_ALGO_TKIP
                                        : DOT11_CIPHER_ALGO_CCMP;
}

/* OID_DOT11_CIPHER_KEY_MAPPING_KEY carries a DOT11_BYTE_ARRAY whose ucBuffer
 * is a DOT11_CIPHER_KEY_MAPPING_KEY_VALUE (peer MAC + inlined key). */
NDIS_STATUS
NwifiInstallPairwiseKey(
    _In_ PNWIFI_ADAPTER Adapter,
    _In_ DOT11_CIPHER_ALGORITHM Algorithm,
    _In_reads_bytes_(6) PUCHAR PeerMac,
    _In_reads_bytes_(KeyLength) PUCHAR Key,
    _In_ ULONG KeyLength)
{
    PDOT11_BYTE_ARRAY ByteArray;
    PDOT11_CIPHER_KEY_MAPPING_KEY_VALUE Value;
    ULONG ValueSize;
    ULONG TotalSize;
    NDIS_STATUS Status;

    if (KeyLength == 0 || KeyLength > 64)
    {
        return NDIS_STATUS_INVALID_LENGTH;
    }

    /* DOT11_CIPHER_KEY_MAPPING_KEY_VALUE has a 1-byte ucKey[] placeholder. */
    ValueSize = FIELD_OFFSET(DOT11_CIPHER_KEY_MAPPING_KEY_VALUE, ucKey) + KeyLength;
    TotalSize = FIELD_OFFSET(DOT11_BYTE_ARRAY, ucBuffer) + ValueSize;

    ByteArray = (PDOT11_BYTE_ARRAY)NwifiAllocate(TotalSize);
    if (ByteArray == NULL)
    {
        return NDIS_STATUS_RESOURCES;
    }

    ByteArray->Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    ByteArray->Header.Revision = DOT11_CIPHER_KEY_MAPPING_KEY_VALUE_BYTE_ARRAY_REVISION_1;
    ByteArray->Header.Size = sizeof(DOT11_BYTE_ARRAY);
    ByteArray->uNumOfBytes = ValueSize;
    ByteArray->uTotalNumOfBytes = ValueSize;

    Value = (PDOT11_CIPHER_KEY_MAPPING_KEY_VALUE)ByteArray->ucBuffer;
    RtlCopyMemory(Value->PeerMacAddr, PeerMac, IEEE80211_ADDR_LEN);
    Value->AlgorithmId = Algorithm;
    Value->Direction = DOT11_DIR_BOTH;
    Value->bDelete = FALSE;
    Value->bStatic = FALSE;
    Value->usKeyLength = (USHORT)KeyLength;
    RtlCopyMemory(Value->ucKey, Key, KeyLength);

    Status = NwifiProtocolDoRequest(Adapter, NdisRequestSetInformation,
                                    OID_DOT11_CIPHER_KEY_MAPPING_KEY,
                                    ByteArray, TotalSize, NULL);
    NwifiFree(ByteArray);
    DPRINT1("NWIFI: install pairwise key (cipher %u len %u) -> 0x%08X\n",
            Algorithm, KeyLength, Status);
    return Status;
}

/* OID_DOT11_CIPHER_DEFAULT_KEY carries a DOT11_CIPHER_DEFAULT_KEY_VALUE
 * directly.  Install the GTK at the given index and select it as default. */
NDIS_STATUS
NwifiInstallGroupKey(
    _In_ PNWIFI_ADAPTER Adapter,
    _In_ DOT11_CIPHER_ALGORITHM Algorithm,
    _In_ UCHAR KeyId,
    _In_reads_bytes_(KeyLength) PUCHAR Key,
    _In_ ULONG KeyLength)
{
    PDOT11_CIPHER_DEFAULT_KEY_VALUE Value;
    ULONG ValueSize;
    ULONG DefaultKeyId;
    NDIS_STATUS Status;

    if (KeyLength == 0 || KeyLength > 64)
    {
        return NDIS_STATUS_INVALID_LENGTH;
    }

    ValueSize = FIELD_OFFSET(DOT11_CIPHER_DEFAULT_KEY_VALUE, ucKey) + KeyLength;
    Value = (PDOT11_CIPHER_DEFAULT_KEY_VALUE)NwifiAllocate(ValueSize);
    if (Value == NULL)
    {
        return NDIS_STATUS_RESOURCES;
    }

    Value->Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Value->Header.Revision = DOT11_CIPHER_DEFAULT_KEY_VALUE_REVISION_1;
    Value->Header.Size = sizeof(DOT11_CIPHER_DEFAULT_KEY_VALUE);
    Value->uKeyIndex = KeyId;
    Value->AlgorithmId = Algorithm;
    /* A group key is not bound to a peer; the all-zero MAC means "group". */
    RtlZeroMemory(Value->MacAddr, IEEE80211_ADDR_LEN);
    Value->bDelete = FALSE;
    Value->bStatic = FALSE;
    Value->usKeyLength = (USHORT)KeyLength;
    RtlCopyMemory(Value->ucKey, Key, KeyLength);

    Status = NwifiProtocolDoRequest(Adapter, NdisRequestSetInformation,
                                    OID_DOT11_CIPHER_DEFAULT_KEY,
                                    Value, ValueSize, NULL);
    NwifiFree(Value);

    /* Keys 4 and 5 are integrity group keys (BIP); they never become the
     * default transmit key. */
    if (Status == NDIS_STATUS_SUCCESS && KeyId < 4)
    {
        DefaultKeyId = KeyId;
        NwifiProtocolDoRequest(Adapter, NdisRequestSetInformation,
                               OID_DOT11_CIPHER_DEFAULT_KEY_ID,
                               &DefaultKeyId, sizeof(DefaultKeyId), NULL);
    }
    DPRINT1("NWIFI: install group key id %u (cipher %u len %u) -> 0x%08X\n",
            KeyId, Algorithm, KeyLength, Status);
    return Status;
}

/* ===========================================================================
 *  Session lifecycle
 * ===========================================================================
 */
NDIS_STATUS
NwifiSupplicantSetPassphrase(
    _In_ PNWIFI_MSM Msm,
    _In_reads_bytes_(Length) PUCHAR Passphrase,
    _In_ ULONG Length)
{
    PNWIFI_SUPPLICANT Sup = Msm->Supplicant;

    if (Length == 0 || Length > RSNA_PASSPHRASE_MAX)
    {
        return NDIS_STATUS_INVALID_LENGTH;
    }

    /* The session may not exist yet (SET_KEY can precede CONNECT); allocate a
     * placeholder to stash the passphrase until the connect arms it. */
    if (Sup == NULL)
    {
        Sup = (PNWIFI_SUPPLICANT)NwifiAllocate(sizeof(NWIFI_SUPPLICANT));
        if (Sup == NULL)
        {
            return NDIS_STATUS_RESOURCES;
        }
        Msm->Supplicant = Sup;
    }

    RtlCopyMemory(Sup->Passphrase, Passphrase, Length);
    Sup->Passphrase[Length] = 0;
    Sup->PassphraseLen = Length;
    Sup->PassphraseSet = TRUE;
    DPRINT1("NWIFI: supplicant passphrase seeded (%u bytes)\n", Length);
    return NDIS_STATUS_SUCCESS;
}

/* Our side of the handshake: default RSN element, our address and a random
 * seed for the SNonce generator. */
static VOID
NwifiSupplicantPrepare(
    _In_ PNWIFI_SUPPLICANT Sup,
    _In_ PNWIFI_ADAPTER Adapter)
{
    UCHAR Seed[32];

    /* CONNECT can precede completion of the lower scan.  Seed a valid IE;
     * association completion replaces it with the selected BSS's exact IE
     * before EAPOL processing starts. */
    if (Sup->Sae)
        RsnaSetRsnIe(&Sup->Ctx, NwifiDefaultSaeRsnIe, sizeof(NwifiDefaultSaeRsnIe));
    else
        RsnaSetRsnIe(&Sup->Ctx, NwifiDefaultRsnIe, sizeof(NwifiDefaultRsnIe));

    /* The supplicant is the station (SPA == our MAC). */
    RtlCopyMemory(Sup->OwnMac, Adapter->MacAddress, IEEE80211_ADDR_LEN);
    RsnaSetStaAddr(&Sup->Ctx, Sup->OwnMac);

    /* The SNonce must be unpredictable: seed its generator from the
     * kernel RNG (cng.sys), falling back to MAC and time. */
    if (!NT_SUCCESS(BCryptGenRandom(NULL, Seed, sizeof(Seed),
                                    BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
    {
        ULONG64 Tick = (ULONG64)KeQueryInterruptTime();
        RtlZeroMemory(Seed, sizeof(Seed));
        RtlCopyMemory(Seed, Adapter->MacAddress, IEEE80211_ADDR_LEN);
        RtlCopyMemory(Seed + IEEE80211_ADDR_LEN, &Tick, sizeof(Tick));
    }
    RsnaSeed(&Sup->Ctx, Seed, sizeof(Seed));
    RtlSecureZeroMemory(Seed, sizeof(Seed));
}

NDIS_STATUS
NwifiSupplicantSetSaePmk(
    _In_ PNWIFI_MSM Msm,
    _In_reads_bytes_(32) PUCHAR Pmk)
{
    PNWIFI_SUPPLICANT Sup = Msm->Supplicant;
    PDOT11_SSID Ssid = &Msm->Connect.Ssid;

    if (Sup == NULL || !Sup->Initialised || !Sup->Sae)
        return NDIS_STATUS_FAILURE;

    RsnaInitWithPmk(&Sup->Ctx, Ssid->ucSSID, Ssid->uSSIDLength, Pmk);
    RsnaSetAkm(&Sup->Ctx, RSNA_AKM_SAE);
    NwifiSupplicantPrepare(Sup, Msm->Adapter);
    DPRINT1("NWIFI: supplicant has the SAE PMK\n");
    return NDIS_STATUS_SUCCESS;
}

BOOLEAN
NwifiSupplicantGetPassword(
    _In_ PNWIFI_MSM Msm,
    _Out_writes_bytes_(64) PUCHAR Password,
    _Out_ PULONG Length)
{
    PNWIFI_SUPPLICANT Sup = Msm->Supplicant;

    *Length = 0;
    if (Sup == NULL || !Sup->PassphraseSet || Sup->PassphraseLen == 0 ||
        Sup->PassphraseLen > RSNA_PASSPHRASE_MAX)
        return FALSE;
    RtlCopyMemory(Password, Sup->Passphrase, Sup->PassphraseLen);
    Password[Sup->PassphraseLen] = 0;
    *Length = Sup->PassphraseLen;
    return TRUE;
}

NDIS_STATUS
NwifiSupplicantStart(
    _In_ PNWIFI_MSM Msm)
{
    PNWIFI_SUPPLICANT Sup = Msm->Supplicant;
    PNWIFI_ADAPTER Adapter = Msm->Adapter;
    PDOT11_SSID Ssid = &Msm->Connect.Ssid;
    RSNA_STATUS RStatus;

    /* A passphrase must have been seeded (IOCTL_NWIFI_SET_KEY before connect). */
    if (Sup == NULL || !Sup->PassphraseSet)
    {
        return NDIS_STATUS_FAILURE;
    }

    if (Ssid->uSSIDLength == 0 || Ssid->uSSIDLength > RSNA_SSID_MAX_LEN)
    {
        return NDIS_STATUS_INVALID_DATA;
    }

    Sup->Sae = (Msm->Connect.AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE);
    if (Sup->Sae)
    {
        /* WPA3: the PMK is the outcome of SAE (sae.c), which runs during
         * 802.11 authentication and calls NwifiSupplicantSetSaePmk.  Until
         * then the context holds no PMK and refuses a 4-way handshake. */
        UCHAR NoPmk[RSNA_PMK_LEN] = { 0 };
        RsnaInitWithPmk(&Sup->Ctx, Ssid->ucSSID, Ssid->uSSIDLength, NoPmk);
        Sup->Ctx.pmkValid = 0;
        RsnaSetAkm(&Sup->Ctx, RSNA_AKM_SAE);
    }
    else
    {
        /* Derive the PMK from passphrase + SSID (PBKDF2-SHA1, 4096
         * iterations). */
        RStatus = RsnaInit(&Sup->Ctx,
                           Ssid->ucSSID, Ssid->uSSIDLength,
                           (const char *)Sup->Passphrase, Sup->PassphraseLen);
        if (RStatus != RSNA_OK)
        {
            DPRINT1("NWIFI: RsnaInit failed %d\n", RStatus);
            return NDIS_STATUS_FAILURE;
        }
    }

    NwifiSupplicantPrepare(Sup, Adapter);

    /* Allocate the deferred key-install work item from the lower (dot11)
     * adapter, as the scan work item is: the keys go to that miniport, and
     * the upper one may not exist.  Allocated from the upper handle, a
     * missing upper miniport (after a lower adapter restart) left the item
     * NULL, the install was skipped without a word, and every handshake
     * completed on the AP while the station never got a key. */
    if (Sup->InstallWorkItem == NULL &&
        Adapter->LowerBindParameters.MiniportHandle != NULL)
    {
        Sup->InstallWorkItem =
            NdisAllocateIoWorkItem(Adapter->LowerBindParameters.MiniportHandle);
    }
    if (Sup->InstallWorkItem == NULL)
    {
        DPRINT1("NWIFI: no key-install work item; the link cannot come up\n");
        return NDIS_STATUS_RESOURCES;
    }
    Sup->Msm = Msm;

    Sup->Initialised = TRUE;
    Sup->KeysInstalled = FALSE;
    Sup->InstallQueued = 0;
    DPRINT1("NWIFI: supplicant started for SSID len %u\n", Ssid->uSSIDLength);
    return NDIS_STATUS_SUCCESS;
}

/*
 * Pick the security element out of an IE blob for msg2's Key Data.  The AP
 * compares that byte for byte with the element in our association request:
 * the RSN element (48) for WPA2, the WPA vendor element (221, 00-50-F2 type
 * 1) for WPA1.  'PreferWpa' breaks the tie when a blob (a beacon of a mixed
 * AP) carries both.  Returns the element length including its header, 0 if
 * none.
 */
static ULONG
NwifiFindSecurityIe(
    _In_reads_bytes_(IeLength) PUCHAR Ies,
    _In_ ULONG IeLength,
    _In_ BOOLEAN PreferWpa,
    _Out_writes_bytes_(NWIFI_MAX_BSS_IE) PUCHAR Out)
{
    static const UCHAR WpaOui[4] = { 0x00, 0x50, 0xF2, 0x01 };
    PUCHAR Ie = Ies, End = Ies + IeLength;
    PUCHAR Rsn = NULL, Wpa = NULL, Pick;

    while (Ie + 2 <= End && Ie + 2 + Ie[1] <= End)
    {
        if (Ie[0] == 48 && Rsn == NULL)
            Rsn = Ie;
        else if (Ie[0] == 221 && Ie[1] >= 4 && Wpa == NULL &&
                 RtlCompareMemory(Ie + 2, WpaOui, 4) == 4)
            Wpa = Ie;
        Ie += 2 + Ie[1];
    }

    Pick = (PreferWpa && Wpa != NULL) ? Wpa : (Rsn != NULL) ? Rsn : Wpa;
    if (Pick == NULL || 2UL + Pick[1] > NWIFI_MAX_BSS_IE)
        return 0;
    RtlCopyMemory(Out, Pick, 2UL + Pick[1]);
    return 2UL + Pick[1];
}

VOID
NwifiSupplicantSelectRsnIe(
    _In_ PNWIFI_MSM Msm,
    _In_reads_bytes_(6) PUCHAR Bssid,
    _In_reads_bytes_opt_(IeLength) PUCHAR SelectedIes,
    _In_ ULONG IeLength)
{
    PNWIFI_SUPPLICANT Sup = Msm->Supplicant;
    UCHAR RsnIe[NWIFI_MAX_BSS_IE];
    ULONG RsnIeLength = 0, Index, CacheCount;
    BOOLEAN PreferWpa;

    if (Sup == NULL || !Sup->Initialised)
        return;

    PreferWpa = (Msm->Connect.AuthAlgorithm == DOT11_AUTH_ALGO_WPA_PSK ||
                 Msm->Connect.AuthAlgorithm == DOT11_AUTH_ALGO_WPA);

    CacheCount = Msm->BssCount;
    if (SelectedIes != NULL && IeLength != 0)
    {
        /* Our own association request: whichever element it carries. */
        RsnIeLength = NwifiFindSecurityIe(SelectedIes, IeLength, PreferWpa,
                                          RsnIe);
    }
    else
    {
        NdisAcquireSpinLock(&Msm->Lock);
        CacheCount = Msm->BssCount;
        for (Index = 0; Index < CacheCount; Index++)
        {
            PNWIFI_BSS_CACHE_ENTRY Bss = &Msm->BssCache[Index];

            if (!Bss->Valid ||
                RtlCompareMemory(Bss->Bssid, Bssid, IEEE80211_ADDR_LEN) !=
                    IEEE80211_ADDR_LEN)
                continue;
            RsnIeLength = NwifiFindSecurityIe(Bss->Ie, Bss->IeLength,
                                              PreferWpa, RsnIe);
            break;
        }
        NdisReleaseSpinLock(&Msm->Lock);
    }

    if (RsnIeLength != 0)
        RsnaSetRsnIe(&Sup->Ctx, RsnIe, RsnIeLength);
    DPRINT1("NWIFI: selected BSS %s IE length %lu (cache count %lu)\n",
            (RsnIeLength != 0 && RsnIe[0] == 221) ? "WPA" : "RSN",
            RsnIeLength, CacheCount);
}

VOID
NwifiSupplicantSetApAddr(
    _In_ PNWIFI_MSM Msm,
    _In_reads_bytes_(6) PUCHAR ApMac)
{
    PNWIFI_SUPPLICANT Sup = Msm->Supplicant;

    if (Sup != NULL && Sup->Initialised)
    {
        RsnaSetApAddr(&Sup->Ctx, ApMac);
    }
}

/*
 * Zeroise key material and disarm the session, but do NOT free the object:
 * the RX path may still hold a raw pointer at DISPATCH_LEVEL on another CPU.
 * It is freed only in NwifiSupplicantFree once the data path is quiesced.
 */
VOID
NwifiSupplicantStop(
    _In_ PNWIFI_MSM Msm)
{
    PNWIFI_SUPPLICANT Sup;

    NdisAcquireSpinLock(&Msm->Lock);
    Sup = Msm->Supplicant;
    if (Sup != NULL)
    {
        if (Sup->Initialised)
        {
            RsnaClear(&Sup->Ctx);   /* zeroise PMK / PTK / GTK */
        }
        Sup->Initialised = FALSE;
        Sup->KeysInstalled = FALSE;
        /* Keep PassphraseSet so a reconnect to the same SSID can re-derive. */
    }
    NdisReleaseSpinLock(&Msm->Lock);
}

/* Fully free the supplicant object.  Only safe once the data path is
 * quiesced (NwifiMsmDestroy at unbind). */
VOID
NwifiSupplicantFree(
    _In_ PNWIFI_MSM Msm)
{
    PNWIFI_SUPPLICANT Sup = Msm->Supplicant;

    if (Sup == NULL)
    {
        return;
    }

    if (Sup->InstallWorkItem != NULL)
    {
        NdisFreeIoWorkItem(Sup->InstallWorkItem);
        Sup->InstallWorkItem = NULL;
    }
    if (Sup->Initialised)
    {
        RsnaClear(&Sup->Ctx);
    }
    RtlSecureZeroMemory(Sup->Passphrase, sizeof(Sup->Passphrase));
    Msm->Supplicant = NULL;
    NwifiFree(Sup);
}

/* The integrity group key goes down as a default key with the BIP
 * algorithm at its own index (4 or 5). */
static VOID
NwifiInstallIgtk(
    _In_ PNWIFI_ADAPTER Adapter,
    _In_ RSNA_KEYS *Keys)
{
    NDIS_STATUS Status;

    if (Keys->igtkKeyId != 4 && Keys->igtkKeyId != 5)
        return;
    Status = NwifiInstallGroupKey(Adapter, DOT11_CIPHER_ALGO_BIP,
                                  (UCHAR)Keys->igtkKeyId, (PUCHAR)Keys->igtk,
                                  (ULONG)Keys->igtkLen);
    if (Status != NDIS_STATUS_SUCCESS)
        DPRINT1("NWIFI: the miniport refused the IGTK (0x%08X); broadcast "
                "management frames stay unprotected\n", Status);
}

/* ===========================================================================
 *  Install the derived keys once the 4-way handshake completes
 *
 *  Runs at PASSIVE_LEVEL as a deferred NDIS IO work item; see the
 *  InstallWorkItem comment in NWIFI_SUPPLICANT.
 * ===========================================================================
 */
static
VOID
NTAPI
NwifiSupplicantInstallKeysWorker(
    _In_opt_ PVOID WorkItemContext,
    _In_     NDIS_HANDLE NdisIoWorkItemHandle)
{
    PNWIFI_MSM Msm = (PNWIFI_MSM)WorkItemContext;
    PNWIFI_SUPPLICANT Sup;
    PNWIFI_ADAPTER Adapter;
    RSNA_KEYS Keys;
    DOT11_CIPHER_ALGORITHM Cipher;
    NDIS_STATUS PairwiseStatus, GroupStatus = NDIS_STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(NdisIoWorkItemHandle);

    if (Msm == NULL)
    {
        return;
    }
    Adapter = Msm->Adapter;

    /* Re-validate under the MSM lock: a disconnect/disassoc may have stopped the
     * supplicant between queueing and running this item. */
    NdisAcquireSpinLock(&Msm->Lock);
    Sup = Msm->Supplicant;
    /*
     * The item is running, so the next completed exchange may queue it
     * again.  This used to be cleared only by NwifiSupplicantStart, so the
     * install after the 4-way handshake was the last one of the association:
     * every group-key rekey was answered on the air (the AP moved to the new
     * GTK) and never reached the hardware, and broadcast receive died at the
     * first rekey.  Cleared before the generation is read below, so a rekey
     * that lands while this runs queues a fresh pass instead of being lost.
     */
    if (Sup != NULL)
        InterlockedExchange(&Sup->InstallQueued, 0);
    if (Sup == NULL || !Sup->Initialised)
    {
        NdisReleaseSpinLock(&Msm->Lock);
        return;
    }
    if (RsnaGetKeys(&Sup->Ctx, &Keys) != RSNA_OK)
    {
        NdisReleaseSpinLock(&Msm->Lock);
        return;
    }
    if (Sup->KeysInstalled)
    {
        /* Already up: this run is a group-key rekey.  Install ONLY the new
         * GTK -- re-installing the pairwise key would reset its packet
         * numbers and turn our next frames into replays. */
        ULONG Gen = RsnaGetGtkGeneration(&Sup->Ctx);
        if (Gen == Sup->GtkGenInstalled || Keys.gtkLen == 0)
        {
            NdisReleaseSpinLock(&Msm->Lock);
            return;
        }
        NdisReleaseSpinLock(&Msm->Lock);

        {
            DOT11_CIPHER_ALGORITHM GroupCipher =
                (Keys.gtkLen == 32) ? DOT11_CIPHER_ALGO_TKIP
                                    : NwifiDot11CipherFromRsna(Keys.pairwiseCipher);
            GroupStatus = NwifiInstallGroupKey(Adapter, GroupCipher,
                                               Keys.gtkKeyId, (PUCHAR)Keys.gtk,
                                               (ULONG)Keys.gtkLen);
        }
        if (Keys.igtkLen != 0)
            NwifiInstallIgtk(Adapter, &Keys);
        NdisAcquireSpinLock(&Msm->Lock);
        if (GroupStatus == NDIS_STATUS_SUCCESS && Msm->Supplicant == Sup)
            Sup->GtkGenInstalled = Gen;
        NdisReleaseSpinLock(&Msm->Lock);
        DPRINT1("NWIFI: group rekey: GTK gen %lu install -> 0x%08X\n",
                Gen, GroupStatus);
        return;
    }
    Sup->KeysInstalled = TRUE;
    Sup->GtkGenInstalled = RsnaGetGtkGeneration(&Sup->Ctx);
    NdisReleaseSpinLock(&Msm->Lock);

    Cipher = NwifiDot11CipherFromRsna(Keys.pairwiseCipher);

    /* Pairwise temporal key (PTK TK) for the AP, then the group key (GTK). */
    PairwiseStatus = NwifiInstallPairwiseKey(Adapter, Cipher,
                                             Msm->CurrentBssid,
                                             (PUCHAR)Keys.tk,
                                             (ULONG)Keys.tkLen);

    if (Keys.gtkLen != 0)
    {
        DOT11_CIPHER_ALGORITHM GroupCipher =
            (Keys.gtkLen == 32) ? DOT11_CIPHER_ALGO_TKIP : Cipher;
        GroupStatus = NwifiInstallGroupKey(Adapter, GroupCipher,
                                           Keys.gtkKeyId, (PUCHAR)Keys.gtk,
                                           (ULONG)Keys.gtkLen);
    }

    /* WPA3 networks protect management frames: the IGTK lets the miniport
     * check broadcast deauthentication/disassociation (BIP).  A miniport
     * that cannot take it still carries data, so its refusal is logged,
     * not fatal. */
    if (Keys.igtkLen != 0)
        NwifiInstallIgtk(Adapter, &Keys);

    if (PairwiseStatus != NDIS_STATUS_SUCCESS ||
        GroupStatus != NDIS_STATUS_SUCCESS)
    {
        NdisAcquireSpinLock(&Msm->Lock);
        Sup->KeysInstalled = FALSE;
        NdisReleaseSpinLock(&Msm->Lock);
        DPRINT1("NWIFI: key installation failed; secure link remains down\n");
        return;
    }

    /* Handshake done and keys installed: bring the secure link up. */
    NdisAcquireSpinLock(&Msm->Lock);
    Msm->State = NwifiMsmConnectedSecure;
    RtlCopyMemory(Adapter->Bssid, Msm->CurrentBssid, IEEE80211_ADDR_LEN);
    Adapter->Ssid = Msm->CurrentSsid;
    NdisReleaseSpinLock(&Msm->Lock);

    NdisAcquireSpinLock(&Adapter->DataLock);
    Adapter->Associated = TRUE;
    NdisReleaseSpinLock(&Adapter->DataLock);

    NwifiIndicateLinkState(Adapter, TRUE);
    NwifiQueueNotification(Adapter->InterfaceIndex, NwifiNotifyConnectComplete,
                           NDIS_STATUS_SUCCESS);
    NwifiQueueNotification(Adapter->InterfaceIndex, NwifiNotifyLinkUp,
                           NDIS_STATUS_SUCCESS);
    DPRINT1("NWIFI: 4-way handshake complete; secure link up\n");
}

/* ===========================================================================
 *  EAPOL-Key RX feed
 * ===========================================================================
 */
BOOLEAN
NwifiSupplicantRxEapol(
    _In_ PNWIFI_MSM Msm,
    _In_reads_bytes_(Length) PUCHAR Eapol,
    _In_ ULONG Length,
    _In_ PUCHAR SrcMac,
    _In_ PUCHAR DstMac)
{
    PNWIFI_SUPPLICANT Sup = Msm->Supplicant;
    UCHAR OutFrame[256];
    rsna_size OutLen = sizeof(OutFrame);
    RSNA_STATE NewState;

    UNREFERENCED_PARAMETER(DstMac);

    DPRINT1("NWIFI: sup rx eapol len %lu sup %p\n", Length, Sup);

    /* No supplicant armed (open network, or PSK not seeded): consume the EAPOL
     * frame anyway so it never leaks up to TCP/IP as bogus Ethernet. */
    if (Sup == NULL || !Sup->Initialised)
    {
        return TRUE;
    }

    /* The AP (authenticator) MAC is the frame source. */
    RsnaSetApAddr(&Sup->Ctx, SrcMac);

    NewState = RsnaRxEapol(&Sup->Ctx, Eapol, Length, OutFrame, &OutLen);
    DPRINT1("NWIFI: sup eapol in %lu out %lu state %d err %d\n", Length, (ULONG)OutLen, NewState, RsnaLastError(&Sup->Ctx));

    /* Transmit any reply (msg2 after msg1, msg4 after msg3, group msg2) back
     * to the AP as an EAPOL frame: in the clear during the initial 4-way
     * handshake, under the PTK once one is installed.  Message 4 still goes
     * out in the clear because the key install is deferred to the work item
     * queued below, after this send has reached the miniport. */
    if (OutLen != 0)
    {
        NwifiInjectL2Frame(Msm->Adapter, SrcMac, EAPOL_ETHERTYPE,
                           OutFrame, (ULONG)OutLen, TRUE);
    }

    if (NewState == RSNA_STATE_COMPLETED &&
        (!Sup->KeysInstalled ||
         RsnaGetGtkGeneration(&Sup->Ctx) != Sup->GtkGenInstalled))
    {
        /* Initial install after the 4-way handshake, or a group-key rekey
         * that must reach the hardware.  Runs at PASSIVE_LEVEL via the work
         * item; queue exactly once (the worker re-checks the generation). */
        if (Sup->InstallWorkItem != NULL &&
            InterlockedCompareExchange(&Sup->InstallQueued, 1, 0) == 0)
        {
            NdisQueueIoWorkItem(Sup->InstallWorkItem,
                                NwifiSupplicantInstallKeysWorker, Msm);
        }
    }
    else if (NewState == RSNA_STATE_FAILED)
    {
        DPRINT1("NWIFI: 4-way handshake failed (err %d)\n",
                RsnaLastError(&Sup->Ctx));
        NwifiQueueNotification(Msm->Adapter->InterfaceIndex,
                               NwifiNotifyConnectComplete, NDIS_STATUS_FAILURE);
    }

    return TRUE;        /* EAPOL frames are always consumed by the supplicant. */
}
