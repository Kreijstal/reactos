/*
 * PROJECT:     ReactOS Native WiFi (802.11) stack
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WPA3-Personal: host side of the external SAE authentication
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * The miniport asks for SAE once it has joined the BSS
 * (NDIS_STATUS_DOT11_ROS_SAE_AUTH_REQUIRED, see nwifi_sae.h), passes up
 * every algorithm-3 Authentication frame it receives, and transmits what we
 * hand it with OID_DOT11_ROS_SAE_SEND_FRAME.  This file runs the SAE engine
 * (rsna_sae.c) over that channel, retransmits on a timer as 12.4.8.6.4
 * asks, keeps a PMKSA cache so a reconnection can skip SAE, and seeds the
 * 4-way handshake supplicant with the PMK.
 *
 * Indications may arrive at DISPATCH_LEVEL while SymCrypt and the OID
 * round-trips need PASSIVE_LEVEL, so every event goes through a small queue
 * drained by one NDIS IO work item; that also serialises the engine.
 */

#include "nwifi.h"
#include <reactos/nwifi_sae.h>
#include <bcrypt.h>
#include <symcrypt.h>
#include <rsna_supplicant.h>
#include <rsna_sha256.h>
#include <rsna_sae.h>

#define NDEBUG
#include <debug.h>

#define NWIFI_SAE_TAG               'ESWN'
#define NWIFI_SAE_QUEUE             8
#define NWIFI_SAE_RETRANS_MS        1000    /* dot11RSNASAERetransPeriod-ish  */
#define NWIFI_SAE_MAX_RETRIES       4       /* dot11RSNASAESync               */
#define NWIFI_SAE_PMKSA_ENTRIES     8
#define NWIFI_SAE_PMKSA_LIFETIME_S  (12 * 60 * 60)

typedef enum _NWIFI_SAE_EVENT_TYPE
{
    NwifiSaeEventStart,
    NwifiSaeEventFrame,
    NwifiSaeEventTimeout,
    NwifiSaeEventStop
} NWIFI_SAE_EVENT_TYPE;

typedef struct _NWIFI_SAE_EVENT
{
    NWIFI_SAE_EVENT_TYPE Type;
    UCHAR Peer[6];
    UCHAR Own[6];
    ULONG Length;
    UCHAR Body[NWIFI_SAE_MAX_BODY];
} NWIFI_SAE_EVENT, *PNWIFI_SAE_EVENT;

typedef struct _NWIFI_PMKSA
{
    BOOLEAN Valid;
    UCHAR Bssid[6];
    DOT11_SSID Ssid;
    UCHAR PasswordHash[32];         /* the PMKSA belongs to this password */
    UCHAR Pmk[32];
    UCHAR Pmkid[16];
    ULONG64 Expiry;                 /* KeQueryInterruptTime units */
} NWIFI_PMKSA, *PNWIFI_PMKSA;

struct _NWIFI_SAE
{
    PNWIFI_MSM Msm;
    NDIS_HANDLE WorkItem;
    NDIS_SPIN_LOCK Lock;
    NWIFI_SAE_EVENT Queue[NWIFI_SAE_QUEUE];
    ULONG Head, Count;
    volatile LONG WorkQueued;

    KTIMER Timer;
    KDPC TimerDpc;
    ULONG Retries;

    /* Engine state; touched only by the work item. */
    BOOLEAN Active;
    BOOLEAN UsingCache;
    RSNA_SAE_CTX Ctx;
    UCHAR Peer[6];
    UCHAR Own[6];
    UCHAR LastFrame[RSNA_SAE_MAX_FRAME];
    ULONG LastFrameLength;

    /* Hash-to-element PT, cached per SSID and password. */
    BOOLEAN PtValid;
    DOT11_SSID PtSsid;
    UCHAR PtPasswordHash[32];
    UCHAR Pt[RSNA_SAE_PT_LEN];

    /* SHA-256 of the password of the attempt in progress. */
    UCHAR PasswordHash[32];

    NWIFI_PMKSA Pmksa[NWIFI_SAE_PMKSA_ENTRIES];
};

/* ===========================================================================
 *  SymCrypt glue: nwifi.sys links its own copy of the library
 * ===========================================================================
 */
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
                                  NWIFI_SAE_TAG);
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
        ExFreePoolWithTag(((PVOID *)Pointer)[-1], NWIFI_SAE_TAG);
}

SYMCRYPT_ERROR
SYMCRYPT_CALL
SymCryptCallbackRandom(PBYTE Buffer, SIZE_T Length)
{
    /* cng.sys: the kernel's system-preferred RNG. */
    if (!NT_SUCCESS(BCryptGenRandom(NULL, Buffer, (ULONG)Length,
                                    BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        return SYMCRYPT_EXTERNAL_FAILURE;
    return SYMCRYPT_NO_ERROR;
}

VOID
NwifiSaeGlobalInit(VOID)
{
    SymCryptInit();
}

/* ===========================================================================
 *  Helpers
 * ===========================================================================
 */
static VOID
NwifiSaeSendFrame(
    _In_ PNWIFI_SAE Sae,
    _In_reads_bytes_(Length) PUCHAR Body,
    _In_ ULONG Length)
{
    UCHAR Buffer[FIELD_OFFSET(NWIFI_SAE_FRAME, Body) + RSNA_SAE_MAX_FRAME];
    PNWIFI_SAE_FRAME Frame = (PNWIFI_SAE_FRAME)Buffer;
    NDIS_STATUS Status;

    if (Length > RSNA_SAE_MAX_FRAME)
        return;
    Frame->Size = FIELD_OFFSET(NWIFI_SAE_FRAME, Body) + Length;
    RtlCopyMemory(Frame->Peer, Sae->Peer, 6);
    Frame->Reserved = 0;
    Frame->BodyLength = Length;
    RtlCopyMemory(Frame->Body, Body, Length);

    /* Remember it for retransmission. */
    RtlCopyMemory(Sae->LastFrame, Body, Length);
    Sae->LastFrameLength = Length;

    Status = NwifiProtocolDoRequest(Sae->Msm->Adapter, NdisRequestSetInformation,
                                    OID_DOT11_ROS_SAE_SEND_FRAME,
                                    Frame, Frame->Size, NULL);
    DPRINT1("NWIFI: SAE send transaction %u (%lu bytes) -> 0x%08lx\n",
            Body[2] | (Body[3] << 8), Length, Status);
}

static VOID
NwifiSaeSendResult(
    _In_ PNWIFI_SAE Sae,
    _In_ NWIFI_SAE_RESULT_CODE Result,
    _In_ USHORT StatusCode,
    _In_opt_ PUCHAR Pmkid)
{
    NWIFI_SAE_RESULT R;

    RtlZeroMemory(&R, sizeof(R));
    R.Size = sizeof(R);
    RtlCopyMemory(R.Peer, Sae->Peer, 6);
    R.Result = Result;
    R.StatusCode = StatusCode;
    R.HashToElement = (Result == NWIFI_SAE_RESULT_SUCCESS) ? (BOOLEAN)Sae->Ctx.h2e
                                                           : FALSE;
    if (Pmkid != NULL)
    {
        R.HavePmkid = TRUE;
        RtlCopyMemory(R.Pmkid, Pmkid, 16);
    }
    NwifiProtocolDoRequest(Sae->Msm->Adapter, NdisRequestSetInformation,
                           OID_DOT11_ROS_SAE_RESULT, &R, sizeof(R), NULL);
}

static VOID
NwifiSaeArmTimer(_In_ PNWIFI_SAE Sae)
{
    LARGE_INTEGER Due;
    Due.QuadPart = -10000LL * NWIFI_SAE_RETRANS_MS;
    KeSetTimer(&Sae->Timer, Due, &Sae->TimerDpc);
}

static VOID
NwifiSaeEnd(_In_ PNWIFI_SAE Sae)
{
    KeCancelTimer(&Sae->Timer);
    if (Sae->Active)
        RsnaSaeClear(&Sae->Ctx);
    Sae->Active = FALSE;
    Sae->UsingCache = FALSE;
    Sae->Retries = 0;
    RtlSecureZeroMemory(Sae->LastFrame, sizeof(Sae->LastFrame));
    Sae->LastFrameLength = 0;
}

static VOID
NwifiSaeFail(_In_ PNWIFI_SAE Sae, _In_ USHORT StatusCode)
{
    DPRINT1("NWIFI: SAE failed (status %u)\n", StatusCode);
    NwifiSaeEnd(Sae);
    NwifiSaeSendResult(Sae, NWIFI_SAE_RESULT_FAILURE, StatusCode, NULL);
}

/* Does the BSS advertise SAE hash-to-element (RSNXE bit 5)? */
static BOOLEAN
NwifiSaeBssSupportsH2e(_In_ PNWIFI_MSM Msm, _In_reads_bytes_(6) PUCHAR Bssid)
{
    ULONG Index;
    BOOLEAN H2e = FALSE;

    NdisAcquireSpinLock(&Msm->Lock);
    for (Index = 0; Index < Msm->BssCount; Index++)
    {
        PNWIFI_BSS_CACHE_ENTRY Bss = &Msm->BssCache[Index];
        PUCHAR Ie, End;

        if (!Bss->Valid || RtlCompareMemory(Bss->Bssid, Bssid, 6) != 6)
            continue;
        Ie = Bss->Ie;
        End = Bss->Ie + Bss->IeLength;
        while (Ie + 2 <= End && Ie + 2 + Ie[1] <= End)
        {
            /* RSN Extension element: Extended RSN Capabilities, the low
             * nibble of the first octet is its length minus one. */
            if (Ie[0] == 244 && Ie[1] >= 1 && (Ie[2] & 0x20))
                H2e = TRUE;
            Ie += 2 + Ie[1];
        }
        break;
    }
    NdisReleaseSpinLock(&Msm->Lock);
    return H2e;
}

static PNWIFI_PMKSA
NwifiSaeFindPmksa(_In_ PNWIFI_SAE Sae, _In_reads_bytes_(6) PUCHAR Bssid,
                  _In_ PDOT11_SSID Ssid, _In_reads_bytes_(32) PUCHAR PasswordHash)
{
    ULONG i;
    ULONG64 Now = KeQueryInterruptTime();

    for (i = 0; i < NWIFI_SAE_PMKSA_ENTRIES; i++)
    {
        PNWIFI_PMKSA P = &Sae->Pmksa[i];
        if (!P->Valid)
            continue;
        if (Now >= P->Expiry)
        {
            RtlSecureZeroMemory(P, sizeof(*P));
            continue;
        }
        if (RtlCompareMemory(P->Bssid, Bssid, 6) == 6 &&
            P->Ssid.uSSIDLength == Ssid->uSSIDLength &&
            RtlCompareMemory(P->Ssid.ucSSID, Ssid->ucSSID, Ssid->uSSIDLength) ==
                Ssid->uSSIDLength)
        {
            /* A PMKSA made with another password (the profile changed)
             * is stale: drop it. */
            if (RtlCompareMemory(P->PasswordHash, PasswordHash, 32) != 32)
            {
                RtlSecureZeroMemory(P, sizeof(*P));
                return NULL;
            }
            return P;
        }
    }
    return NULL;
}

static VOID
NwifiSaeStorePmksa(_In_ PNWIFI_SAE Sae, _In_reads_bytes_(6) PUCHAR Bssid,
                   _In_ PDOT11_SSID Ssid, _In_reads_bytes_(32) PUCHAR PasswordHash,
                   _In_reads_bytes_(32) PUCHAR Pmk, _In_reads_bytes_(16) PUCHAR Pmkid)
{
    PNWIFI_PMKSA P = NwifiSaeFindPmksa(Sae, Bssid, Ssid, PasswordHash);
    ULONG i, Oldest = 0;

    if (P == NULL)
    {
        for (i = 0; i < NWIFI_SAE_PMKSA_ENTRIES; i++)
        {
            if (!Sae->Pmksa[i].Valid)
            {
                Oldest = i;
                break;
            }
            if (Sae->Pmksa[i].Expiry < Sae->Pmksa[Oldest].Expiry)
                Oldest = i;
        }
        P = &Sae->Pmksa[Oldest];
    }
    P->Valid = TRUE;
    RtlCopyMemory(P->Bssid, Bssid, 6);
    P->Ssid = *Ssid;
    RtlCopyMemory(P->PasswordHash, PasswordHash, 32);
    RtlCopyMemory(P->Pmk, Pmk, 32);
    RtlCopyMemory(P->Pmkid, Pmkid, 16);
    P->Expiry = KeQueryInterruptTime() + 10000000ULL * NWIFI_SAE_PMKSA_LIFETIME_S;
}

VOID
NwifiSaeForgetPmksa(_In_ PNWIFI_MSM Msm, _In_reads_bytes_(6) PUCHAR Bssid)
{
    PNWIFI_SAE Sae = Msm->Sae;
    ULONG i;

    if (Sae == NULL)
        return;
    NdisAcquireSpinLock(&Sae->Lock);
    for (i = 0; i < NWIFI_SAE_PMKSA_ENTRIES; i++)
    {
        if (Sae->Pmksa[i].Valid &&
            RtlCompareMemory(Sae->Pmksa[i].Bssid, Bssid, 6) == 6)
            RtlSecureZeroMemory(&Sae->Pmksa[i], sizeof(Sae->Pmksa[i]));
    }
    NdisReleaseSpinLock(&Sae->Lock);
}

/* ===========================================================================
 *  Event processing (work item, PASSIVE_LEVEL)
 * ===========================================================================
 */
static VOID
NwifiSaeStart(_In_ PNWIFI_SAE Sae, _In_ PNWIFI_SAE_EVENT Event)
{
    PNWIFI_MSM Msm = Sae->Msm;
    DOT11_SSID Ssid;
    UCHAR Password[RSNA_PASSPHRASE_MAX + 1];
    ULONG PasswordLength;
    UCHAR Body[RSNA_SAE_MAX_FRAME];
    rsna_size BodyLength = sizeof(Body);
    PNWIFI_PMKSA Cached;
    NWIFI_PMKSA CachedCopy;
    BOOLEAN H2e;
    RSNA_SAE_RESULT R;

    NwifiSaeEnd(Sae);
    RtlCopyMemory(Sae->Peer, Event->Peer, 6);
    RtlCopyMemory(Sae->Own, Event->Own, 6);

    NdisAcquireSpinLock(&Msm->Lock);
    Ssid = Msm->Connect.Ssid;
    NdisReleaseSpinLock(&Msm->Lock);

    if (!NwifiSupplicantGetPassword(Msm, Password, &PasswordLength))
    {
        NwifiSaeFail(Sae, RSNA_SAE_STATUS_UNSPECIFIED);
        return;
    }
    RsnaSha256(Password, PasswordLength, Sae->PasswordHash);

    /* A cached PMKSA for this AP and password skips SAE altogether. */
    NdisAcquireSpinLock(&Sae->Lock);
    Cached = NwifiSaeFindPmksa(Sae, Sae->Peer, &Ssid, Sae->PasswordHash);
    if (Cached != NULL)
        CachedCopy = *Cached;
    NdisReleaseSpinLock(&Sae->Lock);
    if (Cached != NULL &&
        NwifiSupplicantSetSaePmk(Msm, CachedCopy.Pmk) == NDIS_STATUS_SUCCESS)
    {
        DPRINT1("NWIFI: SAE: using the cached PMKSA\n");
        Sae->UsingCache = TRUE;
        NwifiSaeSendResult(Sae, NWIFI_SAE_RESULT_PMKSA_CACHED, 0, CachedCopy.Pmkid);
        RtlSecureZeroMemory(&CachedCopy, sizeof(CachedCopy));
        RtlSecureZeroMemory(Password, sizeof(Password));
        return;
    }
    RtlSecureZeroMemory(&CachedCopy, sizeof(CachedCopy));

    H2e = NwifiSaeBssSupportsH2e(Msm, Sae->Peer);
    if (H2e)
    {
        PUCHAR Hash = Sae->PasswordHash;

        /* The PT depends only on SSID and password: reuse it. */
        if (!Sae->PtValid ||
            Sae->PtSsid.uSSIDLength != Ssid.uSSIDLength ||
            RtlCompareMemory(Sae->PtSsid.ucSSID, Ssid.ucSSID, Ssid.uSSIDLength) !=
                Ssid.uSSIDLength ||
            RtlCompareMemory(Sae->PtPasswordHash, Hash, 32) != 32)
        {
            Sae->PtValid = (RsnaSaeDerivePt(Ssid.ucSSID, Ssid.uSSIDLength,
                                            Password, PasswordLength, NULL, 0,
                                            Sae->Pt) == RSNA_SAE_OK);
            Sae->PtSsid = Ssid;
            RtlCopyMemory(Sae->PtPasswordHash, Hash, 32);
        }
        if (!Sae->PtValid)
            H2e = FALSE;
    }

    R = RsnaSaeInit(&Sae->Ctx, Sae->Own, Sae->Peer, Password, PasswordLength,
                    H2e ? Sae->Pt : NULL, NULL, NULL);
    RtlSecureZeroMemory(Password, sizeof(Password));
    if (R != RSNA_SAE_OK)
    {
        DPRINT1("NWIFI: SAE init failed %d\n", R);
        NwifiSaeFail(Sae, RSNA_SAE_STATUS_UNSPECIFIED);
        return;
    }
    Sae->Active = TRUE;

    DPRINT1("NWIFI: SAE start with %02x:%02x:%02x:%02x:%02x:%02x (%s)\n",
            Sae->Peer[0], Sae->Peer[1], Sae->Peer[2], Sae->Peer[3],
            Sae->Peer[4], Sae->Peer[5], H2e ? "hash-to-element" : "hunting-and-pecking");

    if (RsnaSaeBuildCommit(&Sae->Ctx, Body, &BodyLength) != RSNA_SAE_OK)
    {
        NwifiSaeFail(Sae, RSNA_SAE_STATUS_UNSPECIFIED);
        return;
    }
    NwifiSaeSendFrame(Sae, Body, (ULONG)BodyLength);
    NwifiSaeArmTimer(Sae);
}

static VOID
NwifiSaeFrame(_In_ PNWIFI_SAE Sae, _In_ PNWIFI_SAE_EVENT Event)
{
    UCHAR Reply[RSNA_SAE_MAX_FRAME];
    rsna_size ReplyLength = sizeof(Reply);
    RSNA_SAE_RESULT R;
    RSNA_SAE_STATE Before;

    if (!Sae->Active || RtlCompareMemory(Event->Peer, Sae->Peer, 6) != 6)
        return;

    Before = RsnaSaeGetState(&Sae->Ctx);
    R = RsnaSaeRxFrame(&Sae->Ctx, Event->Body, Event->Length, Reply, &ReplyLength);
    if (R == RSNA_SAE_ERR_REJECTED || R == RSNA_SAE_ERR_CRYPTO)
    {
        NwifiSaeFail(Sae, R == RSNA_SAE_ERR_REJECTED ? Sae->Ctx.lastStatus
                                                     : RSNA_SAE_STATUS_UNSPECIFIED);
        return;
    }
    if (ReplyLength != 0)
    {
        NwifiSaeSendFrame(Sae, Reply, (ULONG)ReplyLength);
        /* A new commit (anti-clogging) or our first confirm restarts the
         * retransmission count. */
        if (RsnaSaeGetState(&Sae->Ctx) != Before ||
            Event->Body[2] == RSNA_SAE_SEQ_COMMIT)
            Sae->Retries = 0;
        NwifiSaeArmTimer(Sae);
    }

    if (RsnaSaeGetState(&Sae->Ctx) == RSNA_SAE_ACCEPTED)
    {
        UCHAR Pmk[32], Pmkid[16];
        DOT11_SSID Ssid;

        KeCancelTimer(&Sae->Timer);
        RsnaSaeGetPmk(&Sae->Ctx, Pmk, Pmkid);
        NdisAcquireSpinLock(&Sae->Msm->Lock);
        Ssid = Sae->Msm->Connect.Ssid;
        NdisReleaseSpinLock(&Sae->Msm->Lock);

        if (NwifiSupplicantSetSaePmk(Sae->Msm, Pmk) != NDIS_STATUS_SUCCESS)
        {
            RtlSecureZeroMemory(Pmk, sizeof(Pmk));
            NwifiSaeFail(Sae, RSNA_SAE_STATUS_UNSPECIFIED);
            return;
        }
        NdisAcquireSpinLock(&Sae->Lock);
        NwifiSaeStorePmksa(Sae, Sae->Peer, &Ssid, Sae->PasswordHash, Pmk, Pmkid);
        NdisReleaseSpinLock(&Sae->Lock);
        RtlSecureZeroMemory(Pmk, sizeof(Pmk));

        DPRINT1("NWIFI: SAE accepted; associating\n");
        NwifiSaeSendResult(Sae, NWIFI_SAE_RESULT_SUCCESS, 0, Pmkid);
        NwifiSaeEnd(Sae);
    }
}

static VOID
NwifiSaeTimeout(_In_ PNWIFI_SAE Sae)
{
    if (!Sae->Active || Sae->LastFrameLength == 0)
        return;
    if (++Sae->Retries > NWIFI_SAE_MAX_RETRIES)
    {
        NwifiSaeFail(Sae, RSNA_SAE_STATUS_UNSPECIFIED);
        return;
    }
    /* Retransmit what we sent last; a confirm carries a fresh
     * send-confirm value. */
    if (RsnaSaeGetState(&Sae->Ctx) == RSNA_SAE_CONFIRMED)
    {
        UCHAR Body[RSNA_SAE_MAX_FRAME];
        rsna_size Length = sizeof(Body);
        if (RsnaSaeBuildConfirm(&Sae->Ctx, Body, &Length) == RSNA_SAE_OK)
            NwifiSaeSendFrame(Sae, Body, (ULONG)Length);
    }
    else
    {
        UCHAR Body[RSNA_SAE_MAX_FRAME];
        ULONG Length = Sae->LastFrameLength;
        RtlCopyMemory(Body, Sae->LastFrame, Length);
        NwifiSaeSendFrame(Sae, Body, Length);
    }
    NwifiSaeArmTimer(Sae);
}

static
VOID
NTAPI
NwifiSaeWorker(
    _In_opt_ PVOID Context,
    _In_ NDIS_HANDLE WorkItem)
{
    PNWIFI_SAE Sae = (PNWIFI_SAE)Context;
    PNWIFI_SAE_EVENT Event;

    UNREFERENCED_PARAMETER(WorkItem);

    Event = NwifiAllocate(sizeof(*Event));
    for (;;)
    {
        NdisAcquireSpinLock(&Sae->Lock);
        if (Sae->Count == 0 || Event == NULL)
        {
            InterlockedExchange(&Sae->WorkQueued, 0);
            NdisReleaseSpinLock(&Sae->Lock);
            break;
        }
        *Event = Sae->Queue[Sae->Head];
        RtlSecureZeroMemory(&Sae->Queue[Sae->Head], sizeof(Sae->Queue[0]));
        Sae->Head = (Sae->Head + 1) % NWIFI_SAE_QUEUE;
        Sae->Count--;
        NdisReleaseSpinLock(&Sae->Lock);

        switch (Event->Type)
        {
            case NwifiSaeEventStart:    NwifiSaeStart(Sae, Event); break;
            case NwifiSaeEventFrame:    NwifiSaeFrame(Sae, Event); break;
            case NwifiSaeEventTimeout:  NwifiSaeTimeout(Sae); break;
            case NwifiSaeEventStop:     NwifiSaeEnd(Sae); break;
        }
    }
    if (Event != NULL)
    {
        RtlSecureZeroMemory(Event, sizeof(*Event));
        NwifiFree(Event);
    }
}

static VOID
NwifiSaeQueue(
    _In_ PNWIFI_SAE Sae,
    _In_ NWIFI_SAE_EVENT_TYPE Type,
    _In_reads_bytes_opt_(6) PUCHAR Peer,
    _In_reads_bytes_opt_(6) PUCHAR Own,
    _In_reads_bytes_opt_(Length) PUCHAR Body,
    _In_ ULONG Length)
{
    PNWIFI_SAE_EVENT Event;

    if (Length > NWIFI_SAE_MAX_BODY)
        return;

    NdisAcquireSpinLock(&Sae->Lock);
    if (Sae->Count == NWIFI_SAE_QUEUE)
    {
        NdisReleaseSpinLock(&Sae->Lock);
        DPRINT1("NWIFI: SAE event queue full, dropping event %d\n", Type);
        return;
    }
    Event = &Sae->Queue[(Sae->Head + Sae->Count) % NWIFI_SAE_QUEUE];
    Sae->Count++;
    Event->Type = Type;
    if (Peer != NULL)
        RtlCopyMemory(Event->Peer, Peer, 6);
    if (Own != NULL)
        RtlCopyMemory(Event->Own, Own, 6);
    Event->Length = Length;
    if (Length != 0)
        RtlCopyMemory(Event->Body, Body, Length);
    NdisReleaseSpinLock(&Sae->Lock);

    if (InterlockedCompareExchange(&Sae->WorkQueued, 1, 0) == 0)
        NdisQueueIoWorkItem(Sae->WorkItem, NwifiSaeWorker, Sae);
}

static
VOID
NTAPI
NwifiSaeTimerDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Arg1,
    _In_opt_ PVOID Arg2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    NwifiSaeQueue((PNWIFI_SAE)Context, NwifiSaeEventTimeout, NULL, NULL, NULL, 0);
}

/* ===========================================================================
 *  Entry points (msm.c)
 * ===========================================================================
 */
NDIS_STATUS
NwifiSaeCreate(_In_ PNWIFI_MSM Msm)
{
    PNWIFI_SAE Sae;
    PNWIFI_ADAPTER Adapter = Msm->Adapter;

    if (Msm->Sae != NULL)
        return NDIS_STATUS_SUCCESS;
    if (Adapter->LowerBindParameters.MiniportHandle == NULL)
        return NDIS_STATUS_FAILURE;

    Sae = NwifiAllocate(sizeof(*Sae));
    if (Sae == NULL)
        return NDIS_STATUS_RESOURCES;
    Sae->Msm = Msm;
    NdisAllocateSpinLock(&Sae->Lock);
    KeInitializeTimer(&Sae->Timer);
    KeInitializeDpc(&Sae->TimerDpc, NwifiSaeTimerDpc, Sae);
    Sae->WorkItem = NdisAllocateIoWorkItem(Adapter->LowerBindParameters.MiniportHandle);
    if (Sae->WorkItem == NULL)
    {
        NdisFreeSpinLock(&Sae->Lock);
        NwifiFree(Sae);
        return NDIS_STATUS_RESOURCES;
    }
    Msm->Sae = Sae;
    return NDIS_STATUS_SUCCESS;
}

VOID
NwifiSaeDestroy(_In_ PNWIFI_MSM Msm)
{
    PNWIFI_SAE Sae = Msm->Sae;

    if (Sae == NULL)
        return;
    KeCancelTimer(&Sae->Timer);
    KeFlushQueuedDpcs();
    /* The caller (unbind) has quiesced the lower binding: no more events.
     * Wait for a worker that may still be running. */
    while (InterlockedCompareExchange(&Sae->WorkQueued, 0, 0) != 0)
    {
        LARGE_INTEGER Delay;
        Delay.QuadPart = -10000LL * 10;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    NwifiSaeEnd(Sae);
    NdisFreeIoWorkItem(Sae->WorkItem);
    NdisFreeSpinLock(&Sae->Lock);
    RtlSecureZeroMemory(Sae, sizeof(*Sae));
    NwifiFree(Sae);
    Msm->Sae = NULL;
}

VOID
NwifiSaeStop(_In_ PNWIFI_MSM Msm)
{
    if (Msm->Sae != NULL)
    {
        KeCancelTimer(&Msm->Sae->Timer);
        NwifiSaeQueue(Msm->Sae, NwifiSaeEventStop, NULL, NULL, NULL, 0);
    }
}

VOID
NwifiSaeIndicate(
    _In_ PNWIFI_MSM Msm,
    _In_ PNDIS_STATUS_INDICATION Indication)
{
    PVOID Buffer = Indication->StatusBuffer;
    ULONG Size = Indication->StatusBufferSize;

    if (Msm->Sae == NULL && NwifiSaeCreate(Msm) != NDIS_STATUS_SUCCESS)
        return;

    if (Indication->StatusCode == NDIS_STATUS_DOT11_ROS_SAE_AUTH_REQUIRED)
    {
        PNWIFI_SAE_AUTH_REQUIRED A = (PNWIFI_SAE_AUTH_REQUIRED)Buffer;
        if (A == NULL || Size < sizeof(*A))
            return;
        NwifiSaeQueue(Msm->Sae, NwifiSaeEventStart, A->Bssid, A->OwnAddress,
                      NULL, 0);
    }
    else if (Indication->StatusCode == NDIS_STATUS_DOT11_ROS_SAE_FRAME_RECEIVED)
    {
        PNWIFI_SAE_FRAME F = (PNWIFI_SAE_FRAME)Buffer;
        if (F == NULL || Size < FIELD_OFFSET(NWIFI_SAE_FRAME, Body) ||
            F->BodyLength > Size - FIELD_OFFSET(NWIFI_SAE_FRAME, Body))
            return;
        NwifiSaeQueue(Msm->Sae, NwifiSaeEventFrame, F->Peer, NULL,
                      F->Body, F->BodyLength);
    }
}
