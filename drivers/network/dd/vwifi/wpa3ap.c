/*
 * PROJECT:     ReactOS Virtual Native 802.11 (dot11) Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A simulated WPA3-Personal access point ("ReactOS-WPA3")
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * The AP side of everything a WPA3 station does, so the whole host stack
 * (wlansvc profile -> nwifi SAE engine -> external SAE authentication ->
 * association with AKM 8 and MFP -> 4-way handshake with GTK and IGTK ->
 * key install) can be exercised without a radio:
 *
 *  - SAE as the AP: the station's commit is answered with our commit and
 *    confirm (hash-to-element when the station uses it), its confirm is
 *    verified, and a PMKSA is kept so a reconnection with its PMKID skips
 *    SAE as 12.6.10.3 allows.
 *  - The authenticator of the 4-way handshake: message 1, a check of
 *    message 2's MIC and RSN element against the association request,
 *    message 3 with the GTK and IGTK KDEs wrapped under the KEK, and a
 *    check of message 4.
 *
 * EAPOL frames reach us as 802.11 data frames on the send path and leave as
 * received data frames, as they would over the air.  The password of the
 * simulated network is VWIFI_WPA3_PASSWORD.
 */

#include "vwifi.h"
#include <reactos/nwifi_sae.h>
#include <bcrypt.h>
#include <symcrypt.h>
#include <rsna_supplicant.h>
#include <rsna_eapol.h>
#include <rsna_cmac.h>
#include <rsna_keywrap.h>
#include <rsna_sae.h>

#include <debug.h>

#define VWIFI_SAE_TAG   'ESWV'

/* SymCrypt allocations and randomness (nwifi.sys has its own copy). */
PVOID
SYMCRYPT_CALL
SymCryptCallbackAlloc(SIZE_T Size)
{
    PVOID Block;
    PVOID *Object;

    if (Size > MAXULONG - SYMCRYPT_ASYM_ALIGN_VALUE - sizeof(PVOID))
        return NULL;
    Block = ExAllocatePoolWithTag(NonPagedPool,
                                  Size + SYMCRYPT_ASYM_ALIGN_VALUE + sizeof(PVOID),
                                  VWIFI_SAE_TAG);
    if (Block == NULL)
        return NULL;
    Object = ALIGN_UP_POINTER_BY((PUCHAR)Block + sizeof(PVOID), SYMCRYPT_ASYM_ALIGN_VALUE);
    Object[-1] = Block;
    return Object;
}

VOID
SYMCRYPT_CALL
SymCryptCallbackFree(PVOID Pointer)
{
    if (Pointer != NULL)
        ExFreePoolWithTag(((PVOID *)Pointer)[-1], VWIFI_SAE_TAG);
}

SYMCRYPT_ERROR
SYMCRYPT_CALL
SymCryptCallbackRandom(PBYTE Buffer, SIZE_T Length)
{
    if (!NT_SUCCESS(BCryptGenRandom(NULL, Buffer, (ULONG)Length,
                                    BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        return SYMCRYPT_EXTERNAL_FAILURE;
    return SYMCRYPT_NO_ERROR;
}

VOID
VWifiWpa3GlobalInit(VOID)
{
    SymCryptInit();
}

/* What the AP's beacon says: CCMP, AKM SAE, MFPC|MFPR, BIP-CMAC-128, and
 * (RSNXE) hash-to-element support. */
ULONG
VWifiWpa3BeaconIes(OUT PUCHAR Buffer, IN ULONG BufferLength)
{
    static const UCHAR Ies[] = {
        0x30, 0x1a, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
        0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
        0x01, 0x00, 0x00, 0x0f, 0xac, 0x08,
        0xc0, 0x00, 0x00, 0x00, 0x00, 0x0f, 0xac, 0x06,
        0xf4, 0x01, 0x20
    };

    if (BufferLength < sizeof(Ies))
        return 0;
    RtlCopyMemory(Buffer, Ies, sizeof(Ies));
    return sizeof(Ies);
}

static PVWIFI_FAKE_BSS
VWifiWpa3Bss(IN PVWIFI_ADAPTER Adapter)
{
    ULONG i;
    for (i = 0; i < Adapter->BssCount; i++)
        if (Adapter->Bss[i].AuthAlgorithm == DOT11_AUTH_ALGO_WPA3_SAE)
            return &Adapter->Bss[i];
    return NULL;
}

static VOID
VWifiIndicateStatus(IN PVWIFI_ADAPTER Adapter, IN NDIS_STATUS Code,
                    IN PVOID Buffer, IN ULONG Size)
{
    NDIS_STATUS_INDICATION Indication;

    RtlZeroMemory(&Indication, sizeof(Indication));
    Indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    Indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    Indication.Header.Size = sizeof(NDIS_STATUS_INDICATION);
    Indication.SourceHandle = Adapter->MiniportAdapterHandle;
    Indication.StatusCode = Code;
    Indication.StatusBuffer = Buffer;
    Indication.StatusBufferSize = Size;
    NdisMIndicateStatusEx(Adapter->MiniportAdapterHandle, &Indication);
}

static VOID
VWifiSaeIndicateFrame(IN PVWIFI_ADAPTER Adapter, IN PVWIFI_FAKE_BSS Bss,
                      IN PUCHAR Body, IN ULONG Length)
{
    UCHAR Buffer[FIELD_OFFSET(NWIFI_SAE_FRAME, Body) + RSNA_SAE_MAX_FRAME];
    PNWIFI_SAE_FRAME Frame = (PNWIFI_SAE_FRAME)Buffer;

    if (Length > RSNA_SAE_MAX_FRAME)
        return;
    Frame->Size = FIELD_OFFSET(NWIFI_SAE_FRAME, Body) + Length;
    RtlCopyMemory(Frame->Peer, Bss->Bssid, 6);
    Frame->Reserved = 0;
    Frame->BodyLength = Length;
    RtlCopyMemory(Frame->Body, Body, Length);
    VWifiIndicateStatus(Adapter, NDIS_STATUS_DOT11_ROS_SAE_FRAME_RECEIVED,
                        Frame, Frame->Size);
}

/* The connect engine reached a WPA3 BSS: hand authentication to the host. */
VOID
VWifiWpa3StartAuthentication(IN PVWIFI_ADAPTER Adapter, IN PVWIFI_FAKE_BSS Bss)
{
    NWIFI_SAE_AUTH_REQUIRED Required;
    PVWIFI_WPA3_AP Ap = &Adapter->Wpa3;

    if (Ap->SaeActive)
        RsnaSaeClear(&Ap->Sae);
    Ap->SaeActive = FALSE;
    Ap->SaeAccepted = FALSE;
    Ap->HandshakeState = VWifiHsIdle;

    RtlZeroMemory(&Required, sizeof(Required));
    Required.Size = sizeof(Required);
    RtlCopyMemory(Required.Bssid, Bss->Bssid, 6);
    RtlCopyMemory(Required.OwnAddress, Adapter->CurrentAddress, 6);
    DPRINT1("VWIFI: WPA3 AP: SAE authentication required\n");
    VWifiIndicateStatus(Adapter, NDIS_STATUS_DOT11_ROS_SAE_AUTH_REQUIRED,
                        &Required, sizeof(Required));
}

/* OID_DOT11_ROS_SAE_SEND_FRAME: the station's commit or confirm. */
NDIS_STATUS
VWifiWpa3SaeFrame(IN PVWIFI_ADAPTER Adapter, IN PNWIFI_SAE_FRAME Frame)
{
    PVWIFI_WPA3_AP Ap = &Adapter->Wpa3;
    PVWIFI_FAKE_BSS Bss = VWifiWpa3Bss(Adapter);
    UCHAR Out[RSNA_SAE_MAX_FRAME];
    rsna_size OutLength;
    RSNA_SAE_RESULT R;
    USHORT Seq, Status;

    if (Bss == NULL || Adapter->ConnState != VWifiAssociating ||
        RtlCompareMemory(Frame->Peer, Bss->Bssid, 6) != 6 || Frame->BodyLength < 6)
        return NDIS_STATUS_INVALID_STATE;

    Seq = Frame->Body[2] | (Frame->Body[3] << 8);
    Status = Frame->Body[4] | (Frame->Body[5] << 8);

    if (Seq == RSNA_SAE_SEQ_COMMIT && !Ap->SaeActive)
    {
        UCHAR Pt[RSNA_SAE_PT_LEN];
        BOOLEAN H2e = (Status == RSNA_SAE_STATUS_HASH_TO_ELEMENT);

        if (H2e && RsnaSaeDerivePt(Bss->Ssid, Bss->SsidLength,
                                   (PUCHAR)VWIFI_WPA3_PASSWORD,
                                   sizeof(VWIFI_WPA3_PASSWORD) - 1,
                                   NULL, 0, Pt) != RSNA_SAE_OK)
            return NDIS_STATUS_FAILURE;
        if (RsnaSaeInit(&Ap->Sae, Bss->Bssid, Adapter->CurrentAddress,
                        (PUCHAR)VWIFI_WPA3_PASSWORD, sizeof(VWIFI_WPA3_PASSWORD) - 1,
                        H2e ? Pt : NULL, NULL, NULL) != RSNA_SAE_OK)
            return NDIS_STATUS_FAILURE;
        Ap->SaeActive = TRUE;
        Ap->H2e = H2e;

        /* Our commit first, then (below) our confirm. */
        OutLength = sizeof(Out);
        RsnaSaeBuildCommit(&Ap->Sae, Out, &OutLength);
        VWifiSaeIndicateFrame(Adapter, Bss, Out, (ULONG)OutLength);
    }
    if (!Ap->SaeActive)
        return NDIS_STATUS_INVALID_STATE;

    OutLength = sizeof(Out);
    R = RsnaSaeRxFrame(&Ap->Sae, Frame->Body, Frame->BodyLength, Out, &OutLength);
    DPRINT1("VWIFI: WPA3 AP: SAE transaction %u -> %d, state %d\n",
            Seq, R, RsnaSaeGetState(&Ap->Sae));
    if (OutLength != 0)
        VWifiSaeIndicateFrame(Adapter, Bss, Out, (ULONG)OutLength);

    if (RsnaSaeGetState(&Ap->Sae) == RSNA_SAE_ACCEPTED && !Ap->SaeAccepted)
    {
        RsnaSaeGetPmk(&Ap->Sae, Ap->Pmk, Ap->Pmkid);
        Ap->SaeAccepted = TRUE;
        Ap->PmksaValid = TRUE;
        DPRINT1("VWIFI: WPA3 AP: SAE accepted the station\n");
    }
    return NDIS_STATUS_SUCCESS;
}

/* OID_DOT11_ROS_SAE_RESULT: the host is done; associate or refuse. */
NDIS_STATUS
VWifiWpa3SaeResult(IN PVWIFI_ADAPTER Adapter, IN PNWIFI_SAE_RESULT Result)
{
    PVWIFI_WPA3_AP Ap = &Adapter->Wpa3;

    Ap->HostResult = *Result;
    Ap->AssocStatus = DOT11_ASSOC_STATUS_SUCCESS;

    if (Result->Result == NWIFI_SAE_RESULT_FAILURE)
        Ap->AssocStatus = DOT11_ASSOC_STATUS_FAILURE;
    else if (Result->Result == NWIFI_SAE_RESULT_PMKSA_CACHED)
    {
        /* Open System authentication naming a PMKID we must know. */
        if (!Ap->PmksaValid || !Result->HavePmkid ||
            RtlCompareMemory(Ap->Pmkid, Result->Pmkid, 16) != 16)
            Ap->AssocStatus = DOT11_ASSOC_STATUS_ASSOCIATION_RESPONSE | 53;
        else
            DPRINT1("VWIFI: WPA3 AP: PMKSA caching, SAE skipped\n");
    }
    else if (!Ap->SaeAccepted)
    {
        Ap->AssocStatus = DOT11_ASSOC_STATUS_FAILURE;
    }

    if (Ap->SaeActive)
        RsnaSaeClear(&Ap->Sae);
    Ap->SaeActive = FALSE;

    VWifiScheduleJob(Adapter, VWifiJobWpa3Associate, 10);
    return NDIS_STATUS_SUCCESS;
}

/* The RSN (and RSN extension) element of the station's association
 * request, as nwifi would make the miniport build it. */
ULONG
VWifiWpa3AssocRequestIes(IN PVWIFI_ADAPTER Adapter, OUT PUCHAR Out)
{
    PVWIFI_WPA3_AP Ap = &Adapter->Wpa3;
    ULONG i = 0;
    BOOLEAN Cached = (Ap->HostResult.Result == NWIFI_SAE_RESULT_PMKSA_CACHED);

    Out[i++] = 0x30;
    Out[i++] = 0;
    Out[i++] = 1; Out[i++] = 0;
    Out[i++] = 0x00; Out[i++] = 0x0f; Out[i++] = 0xac; Out[i++] = 4;
    Out[i++] = 1; Out[i++] = 0;
    Out[i++] = 0x00; Out[i++] = 0x0f; Out[i++] = 0xac; Out[i++] = 4;
    Out[i++] = 1; Out[i++] = 0;
    Out[i++] = 0x00; Out[i++] = 0x0f; Out[i++] = 0xac; Out[i++] = 8;
    Out[i++] = 0xc0; Out[i++] = 0x00;
    if (Cached)
    {
        Out[i++] = 1; Out[i++] = 0;
        RtlCopyMemory(&Out[i], Ap->HostResult.Pmkid, 16);
        i += 16;
    }
    else
    {
        Out[i++] = 0; Out[i++] = 0;
    }
    Out[i++] = 0x00; Out[i++] = 0x0f; Out[i++] = 0xac; Out[i++] = 6;
    Out[1] = (UCHAR)(i - 2);
    Ap->StaRsnIeLength = i;
    RtlCopyMemory(Ap->StaRsnIe, Out, i);
    if (Ap->HostResult.HashToElement)
    {
        Out[i++] = 0xf4; Out[i++] = 1; Out[i++] = 0x20;
    }
    return i;
}

/* ---- 4-way handshake (authenticator) ---------------------------------- */

static VOID
VWifiIndicateEapol(IN PVWIFI_ADAPTER Adapter, IN PVWIFI_FAKE_BSS Bss,
                   IN PUCHAR Eapol, IN ULONG Length)
{
    static const UCHAR Snap[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e };
    PUCHAR Frame;
    ULONG FrameLength = 24 + sizeof(Snap) + Length;
    PMDL Mdl;
    PNET_BUFFER_LIST Nbl;

    Frame = ExAllocatePoolWithTag(NonPagedPool, FrameLength, VWIFI_SAE_TAG);
    if (Frame == NULL)
        return;
    RtlZeroMemory(Frame, 24);
    Frame[0] = 0x08;                        /* data */
    Frame[1] = 0x02;                        /* FromDS */
    RtlCopyMemory(Frame + 4, Adapter->CurrentAddress, 6);   /* A1: DA */
    RtlCopyMemory(Frame + 10, Bss->Bssid, 6);               /* A2: BSSID */
    RtlCopyMemory(Frame + 16, Bss->Bssid, 6);               /* A3: SA */
    Frame[22] = (UCHAR)((Adapter->Wpa3.RxSeq++ & 0x0f) << 4);
    RtlCopyMemory(Frame + 24, Snap, sizeof(Snap));
    RtlCopyMemory(Frame + 24 + sizeof(Snap), Eapol, Length);

    Mdl = NdisAllocateMdl(Adapter->MiniportAdapterHandle, Frame, FrameLength);
    Nbl = (Mdl != NULL && Adapter->RxNblPool != NULL)
              ? NdisAllocateNetBufferAndNetBufferList(Adapter->RxNblPool, 0, 0,
                                                       Mdl, 0, FrameLength)
              : NULL;
    if (Nbl == NULL)
    {
        if (Mdl != NULL)
            NdisFreeMdl(Mdl);
        ExFreePoolWithTag(Frame, VWIFI_SAE_TAG);
        return;
    }
    Nbl->SourceHandle = Adapter->MiniportAdapterHandle;
    /* NDIS_RECEIVE_FLAGS_RESOURCES: the NBL comes back before this
     * returns, so it is freed right here. */
    NdisMIndicateReceiveNetBufferLists(Adapter->MiniportAdapterHandle, Nbl, 0, 1,
                                       NDIS_RECEIVE_FLAGS_RESOURCES);
    NdisFreeNetBufferList(Nbl);
    NdisFreeMdl(Mdl);
    ExFreePoolWithTag(Frame, VWIFI_SAE_TAG);
    Adapter->RxOkCount++;
}

static ULONG
VWifiBuildKeyFrame(IN PVWIFI_WPA3_AP Ap, OUT PUCHAR Out, IN USHORT KeyInfo,
                   IN PUCHAR KeyData, IN ULONG KeyDataLength, IN BOOLEAN Mic)
{
    ULONG BodyLength = KEYDESC_FIXED_LEN + KeyDataLength;
    ULONG FrameLength = EAPOL_HDR_LEN + BodyLength;
    PUCHAR Body = Out + EAPOL_HDR_LEN;
    ULONG i;

    RtlZeroMemory(Out, FrameLength);
    Out[EAPOL_OFF_VERSION] = EAPOL_VERSION_2004;
    Out[EAPOL_OFF_TYPE] = EAPOL_TYPE_KEY;
    Out[EAPOL_OFF_LENGTH] = (UCHAR)(BodyLength >> 8);
    Out[EAPOL_OFF_LENGTH + 1] = (UCHAR)BodyLength;
    Body[KEYDESC_OFF_TYPE] = EAPOL_KEY_DESC_RSN;
    Body[KEYDESC_OFF_KEYINFO] = (UCHAR)(KeyInfo >> 8);
    Body[KEYDESC_OFF_KEYINFO + 1] = (UCHAR)KeyInfo;
    Body[KEYDESC_OFF_KEYLEN + 1] = 16;
    for (i = 0; i < 8; i++)
        Body[KEYDESC_OFF_REPLAY + i] = (UCHAR)(Ap->Replay >> (56 - 8 * i));
    RtlCopyMemory(&Body[KEYDESC_OFF_NONCE], Ap->ANonce, 32);
    Body[KEYDESC_OFF_DATALEN] = (UCHAR)(KeyDataLength >> 8);
    Body[KEYDESC_OFF_DATALEN + 1] = (UCHAR)KeyDataLength;
    if (KeyDataLength != 0)
        RtlCopyMemory(&Body[KEYDESC_OFF_DATA], KeyData, KeyDataLength);
    if (Mic)
        RsnaEapolKeyMic(RSNA_AKM_SAE, 0, Ap->Ptk, Out, FrameLength,
                        &Body[KEYDESC_OFF_MIC]);
    return FrameLength;
}

VOID
VWifiWpa3StartHandshake(IN PVWIFI_ADAPTER Adapter)
{
    PVWIFI_WPA3_AP Ap = &Adapter->Wpa3;
    PVWIFI_FAKE_BSS Bss = VWifiWpa3Bss(Adapter);
    UCHAR Frame[256];
    ULONG Length;

    if (Bss == NULL)
        return;
    BCryptGenRandom(NULL, Ap->ANonce, sizeof(Ap->ANonce), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    BCryptGenRandom(NULL, Ap->Gtk, sizeof(Ap->Gtk), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    BCryptGenRandom(NULL, Ap->Igtk, sizeof(Ap->Igtk), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    Ap->Replay++;
    Ap->HandshakeState = VWifiHsSentMsg1;
    Length = VWifiBuildKeyFrame(Ap, Frame, KEYINFO_KEY_TYPE | KEYINFO_KEY_ACK,
                                NULL, 0, FALSE);
    DPRINT1("VWIFI: WPA3 AP: 4-way handshake message 1\n");
    VWifiIndicateEapol(Adapter, Bss, Frame, Length);
}

/* An EAPOL-Key frame the station sent. */
static VOID
VWifiWpa3RxEapol(IN PVWIFI_ADAPTER Adapter, IN PUCHAR Eapol, IN ULONG Length)
{
    PVWIFI_WPA3_AP Ap = &Adapter->Wpa3;
    PVWIFI_FAKE_BSS Bss = VWifiWpa3Bss(Adapter);
    UCHAR Copy[512], Mic[16], Frame[512];
    PUCHAR Body = Eapol + EAPOL_HDR_LEN;
    USHORT KeyInfo, DataLength;
    ULONG FrameLength;

    if (Bss == NULL || Length < EAPOL_KEY_FRAME_FIXED_LEN || Length > sizeof(Copy))
        return;
    KeyInfo = (Body[KEYDESC_OFF_KEYINFO] << 8) | Body[KEYDESC_OFF_KEYINFO + 1];
    DataLength = (Body[KEYDESC_OFF_DATALEN] << 8) | Body[KEYDESC_OFF_DATALEN + 1];
    if ((KeyInfo & KEYINFO_VERSION_MASK) != 0 || !(KeyInfo & KEYINFO_KEY_MIC) ||
        EAPOL_KEY_FRAME_FIXED_LEN + DataLength > Length)
    {
        DPRINT1("VWIFI: WPA3 AP: bad EAPOL-Key (info 0x%04x)\n", KeyInfo);
        return;
    }

    if (Ap->HandshakeState == VWifiHsSentMsg1)
    {
        /* Message 2: derive the PTK from its SNonce, check its MIC and that
         * it repeats the RSN element of the association request. */
        PUCHAR Pmk = (Ap->HostResult.Result == NWIFI_SAE_RESULT_PMKSA_CACHED ||
                      Ap->SaeAccepted) ? Ap->Pmk : NULL;
        UCHAR Kd[96], Wrapped[104];
        ULONG KdLength = 0, i;

        if (Pmk == NULL)
            return;
        RsnaDerivePtkAkm(RSNA_AKM_SAE, Pmk, Bss->Bssid, Adapter->CurrentAddress,
                         Ap->ANonce, &Body[KEYDESC_OFF_NONCE], Ap->Ptk, sizeof(Ap->Ptk));
        RtlCopyMemory(Copy, Eapol, Length);
        RtlZeroMemory(Copy + EAPOL_HDR_LEN + KEYDESC_OFF_MIC, 16);
        RsnaEapolKeyMic(RSNA_AKM_SAE, 0, Ap->Ptk, Copy, Length, Mic);
        if (RtlCompareMemory(Mic, &Body[KEYDESC_OFF_MIC], 16) != 16)
        {
            DPRINT1("VWIFI: WPA3 AP: message 2 MIC is wrong (wrong password?)\n");
            Ap->HandshakeState = VWifiHsIdle;
            return;
        }
        if (DataLength != Ap->StaRsnIeLength ||
            RtlCompareMemory(&Body[KEYDESC_OFF_DATA], Ap->StaRsnIe, DataLength) != DataLength)
        {
            DPRINT1("VWIFI: WPA3 AP: message 2 RSN element differs from the association\n");
            Ap->HandshakeState = VWifiHsIdle;
            return;
        }

        /* Message 3: GTK KDE (key 1) and IGTK KDE (key 4), padded, wrapped. */
        Kd[KdLength++] = 0xdd; Kd[KdLength++] = 22;
        Kd[KdLength++] = 0x00; Kd[KdLength++] = 0x0f; Kd[KdLength++] = 0xac; Kd[KdLength++] = 1;
        Kd[KdLength++] = 0x01; Kd[KdLength++] = 0x00;
        RtlCopyMemory(&Kd[KdLength], Ap->Gtk, 16); KdLength += 16;
        Kd[KdLength++] = 0xdd; Kd[KdLength++] = 28;
        Kd[KdLength++] = 0x00; Kd[KdLength++] = 0x0f; Kd[KdLength++] = 0xac; Kd[KdLength++] = 9;
        Kd[KdLength++] = 0x04; Kd[KdLength++] = 0x00;
        for (i = 0; i < 6; i++)
            Kd[KdLength++] = 0;
        RtlCopyMemory(&Kd[KdLength], Ap->Igtk, 16); KdLength += 16;
        Kd[KdLength++] = 0xdd;
        while (KdLength % 8)
            Kd[KdLength++] = 0;
        RsnaAesWrap(Ap->Ptk + 16, 128, Kd, KdLength / 8, Wrapped);
        RtlSecureZeroMemory(Kd, sizeof(Kd));

        Ap->Replay++;
        FrameLength = VWifiBuildKeyFrame(Ap, Frame,
                                         KEYINFO_KEY_TYPE | KEYINFO_KEY_ACK | KEYINFO_KEY_MIC |
                                         KEYINFO_INSTALL | KEYINFO_SECURE |
                                         KEYINFO_ENCRYPTED_DATA,
                                         Wrapped, KdLength + 8, TRUE);
        Ap->HandshakeState = VWifiHsSentMsg3;
        DPRINT1("VWIFI: WPA3 AP: message 2 verified, sending message 3\n");
        VWifiIndicateEapol(Adapter, Bss, Frame, FrameLength);
    }
    else if (Ap->HandshakeState == VWifiHsSentMsg3)
    {
        RtlCopyMemory(Copy, Eapol, Length);
        RtlZeroMemory(Copy + EAPOL_HDR_LEN + KEYDESC_OFF_MIC, 16);
        RsnaEapolKeyMic(RSNA_AKM_SAE, 0, Ap->Ptk, Copy, Length, Mic);
        if (RtlCompareMemory(Mic, &Body[KEYDESC_OFF_MIC], 16) != 16)
        {
            DPRINT1("VWIFI: WPA3 AP: message 4 MIC is wrong\n");
            return;
        }
        Ap->HandshakeState = VWifiHsDone;
        DPRINT1("VWIFI: WPA3 AP: 4-way handshake complete\n");
    }
}

/* Send path hook: does this 802.11 frame carry EAPOL for our AP? */
BOOLEAN
VWifiWpa3TxFrame(IN PVWIFI_ADAPTER Adapter, IN PUCHAR Frame, IN ULONG Length)
{
    static const UCHAR Snap[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e };

    if (Length < 24 + sizeof(Snap) || (Frame[0] & 0x0c) != 0x08 ||
        RtlCompareMemory(Frame + 24, Snap, sizeof(Snap)) != sizeof(Snap))
        return FALSE;
    VWifiWpa3RxEapol(Adapter, Frame + 24 + sizeof(Snap), Length - 24 - sizeof(Snap));
    return TRUE;
}

VOID
VWifiWpa3Reset(IN PVWIFI_ADAPTER Adapter)
{
    PVWIFI_WPA3_AP Ap = &Adapter->Wpa3;

    if (Ap->SaeActive)
        RsnaSaeClear(&Ap->Sae);
    Ap->SaeActive = FALSE;
    Ap->SaeAccepted = FALSE;
    Ap->HandshakeState = VWifiHsIdle;
    RtlSecureZeroMemory(Ap->Ptk, sizeof(Ap->Ptk));
}
