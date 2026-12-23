/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The adapter's worker thread: link resets, receive-mode
 *              updates, reader recovery and link-state indications
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Linux usbnet runs everything that needs a control transfer from a work
 * item (usbnet_deferred_kevent); this thread is that work item.  Events
 * are bits in WorkerEvents, set from any IRQL by UsbNetDeferEvent().
 */

#include "usbnet.h"

#define NDEBUG
#include <debug.h>

/* A CDC device that never notifies is taken to be connected after this
 * long, as Linux does for devices without FLAG_LINK_INTR. */
#define USBNET_LINK_ASSUME_MS   3000

VOID
UsbNetSleep(_In_ ULONG Milliseconds)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -10000LL * (LONGLONG)Milliseconds;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

VOID
UsbNetDeferEvent(_In_ PUSBNET_ADAPTER Adapter, _In_ LONG Event)
{
    InterlockedOr(&Adapter->WorkerEvents, Event);
    KeSetEvent(&Adapter->WorkerWake, IO_NO_INCREMENT, FALSE);
}

VOID
UsbNetLinkChange(
    _In_ PUSBNET_ADAPTER Adapter,
    _In_ BOOLEAN Up,
    _In_ ULONG64 SpeedBps,
    _In_ BOOLEAN FullDuplex)
{
    Adapter->LinkKnown = TRUE;
    Adapter->LinkUp = Up;
    if (Up)
    {
        Adapter->LinkSpeed = SpeedBps;
        Adapter->FullDuplex = FullDuplex;
    }
    if (Adapter->LinkReported != Up || (Up && Adapter->LinkReportedSpeed != SpeedBps))
        UsbNetDeferEvent(Adapter, USBNET_EVENT_LINK_INDICATE);
}

static VOID
UsbNetIndicateLink(_In_ PUSBNET_ADAPTER Adapter)
{
    NDIS_STATUS_INDICATION Indication;
    NDIS_LINK_STATE LinkState;
    BOOLEAN Up = Adapter->LinkUp;
    ULONG64 Speed = Adapter->LinkSpeed;

    if (Adapter->LinkReported == Up && (!Up || Adapter->LinkReportedSpeed == Speed))
        return;

    NdisZeroMemory(&LinkState, sizeof(LinkState));
    LinkState.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    LinkState.Header.Revision = NDIS_LINK_STATE_REVISION_1;
    LinkState.Header.Size = sizeof(LinkState);
    LinkState.MediaConnectState = Up ? MediaConnectStateConnected
                                     : MediaConnectStateDisconnected;
    LinkState.MediaDuplexState = !Up ? MediaDuplexStateUnknown :
                                 Adapter->FullDuplex ? MediaDuplexStateFull
                                                     : MediaDuplexStateHalf;
    LinkState.XmitLinkSpeed = Up ? Speed : NDIS_LINK_SPEED_UNKNOWN;
    LinkState.RcvLinkSpeed = Up ? Speed : NDIS_LINK_SPEED_UNKNOWN;
    LinkState.PauseFunctions = NdisPauseFunctionsUnsupported;

    NdisZeroMemory(&Indication, sizeof(Indication));
    Indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    Indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    Indication.Header.Size = sizeof(Indication);
    Indication.SourceHandle = Adapter->MiniportAdapterHandle;
    Indication.StatusCode = NDIS_STATUS_LINK_STATE;
    Indication.StatusBuffer = &LinkState;
    Indication.StatusBufferSize = sizeof(LinkState);

    Adapter->LinkReported = Up;
    Adapter->LinkReportedSpeed = Speed;

    if (Up)
        DPRINT1("usbnet: link up, %I64u Mbit/s %s duplex\n", Speed / 1000000,
                Adapter->FullDuplex ? "full" : "half");
    else
        DPRINT1("usbnet: link down\n");

    NdisMIndicateStatusEx(Adapter->MiniportAdapterHandle, &Indication);
}

static VOID NTAPI
UsbNetWorker(_In_ PVOID Context)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)Context;
    LARGE_INTEGER Timeout;

    for (;;)
    {
        LONG Events;

        Timeout.QuadPart = -10000LL * 500;
        KeWaitForSingleObject(&Adapter->WorkerWake, Executive, KernelMode, FALSE, &Timeout);

        Events = InterlockedExchange(&Adapter->WorkerEvents, 0);
        if (Events & USBNET_EVENT_STOP)
            break;
        if (Adapter->Flags & (USBNET_STATE_HALTING | USBNET_STATE_REMOVED))
            continue;

        if ((Events & USBNET_EVENT_LINK_RESET) && Adapter->Info->LinkReset)
            Adapter->Info->LinkReset(Adapter);

        if ((Events & USBNET_EVENT_SET_RX_MODE) && Adapter->Info->SetRxMode)
            Adapter->Info->SetRxMode(Adapter);

        if (Events & (USBNET_EVENT_RX_RESUBMIT | USBNET_EVENT_INTR_RESUBMIT))
            UsbNetRecoverReaders(Adapter, (Events & USBNET_EVENT_RX_RESUBMIT) != 0,
                                 (Events & USBNET_EVENT_INTR_RESUBMIT) != 0);

        /* A class device that has said nothing about its link by now is
         * used as if it had said "connected". */
        if (!Adapter->LinkKnown && (Adapter->Info->Flags & USBNET_FLAG_LINK_INTR) &&
            Adapter->OpenTime.QuadPart != 0)
        {
            LARGE_INTEGER Now;

            KeQuerySystemTime(&Now);
            if (Now.QuadPart - Adapter->OpenTime.QuadPart >
                10000LL * USBNET_LINK_ASSUME_MS)
            {
                DPRINT1("usbnet: no link notification from the device; assuming link up\n");
                UsbNetLinkChange(Adapter, TRUE, Adapter->LinkSpeed ? Adapter->LinkSpeed
                                                                   : 100000000ULL, TRUE);
                Events |= USBNET_EVENT_LINK_INDICATE;
            }
        }

        if (Events & USBNET_EVENT_LINK_INDICATE ||
            Adapter->LinkReported != Adapter->LinkUp)
            UsbNetIndicateLink(Adapter);
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

NDIS_STATUS
UsbNetStartWorker(_In_ PUSBNET_ADAPTER Adapter)
{
    HANDLE Thread;
    NTSTATUS Status;

    KeInitializeEvent(&Adapter->WorkerWake, SynchronizationEvent, FALSE);
    Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                  UsbNetWorker, Adapter);
    if (!NT_SUCCESS(Status))
        return NDIS_STATUS_RESOURCES;

    Status = ObReferenceObjectByHandle(Thread, THREAD_ALL_ACCESS, NULL, KernelMode,
                                       &Adapter->WorkerThread, NULL);
    ZwClose(Thread);
    if (!NT_SUCCESS(Status))
    {
        Adapter->WorkerThread = NULL;
        UsbNetDeferEvent(Adapter, USBNET_EVENT_STOP);
        return NDIS_STATUS_RESOURCES;
    }
    return NDIS_STATUS_SUCCESS;
}

VOID
UsbNetStopWorker(_In_ PUSBNET_ADAPTER Adapter)
{
    if (Adapter->WorkerThread == NULL)
        return;

    UsbNetDeferEvent(Adapter, USBNET_EVENT_STOP);
    KeWaitForSingleObject(Adapter->WorkerThread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(Adapter->WorkerThread);
    Adapter->WorkerThread = NULL;
}
