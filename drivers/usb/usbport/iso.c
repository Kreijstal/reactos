/*
 * PROJECT:     ReactOS USB Port Driver
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     USBPort isochronous transfer functions
 * COPYRIGHT:   Copyright 2017 Vadim Galyant <vgal@rambler.ru>
 *              Copyright 2026 Kreijstal
 */

#include "usbport.h"

#define NDEBUG
#include <debug.h>

/* The most packets one URB may have, see the documentation of
 * struct _URB_ISOCH_TRANSFER */
#define USBPORT_MAX_HS_ISO_PACKETS  1024
#define USBPORT_MAX_FS_ISO_PACKETS  255

/* A transfer can still be scheduled for a frame this far ahead of the current
 * one. Controllers may have read the schedule of the next frame already. */
#define USBPORT_ISO_MIN_DELAY  2

/* How far ahead a new stream starts */
#define USBPORT_ISO_START_DELAY  4

/* The schedule of one endpoint, in terms of frames */
typedef struct _USBPORT_ISO_PERIOD {
  ULONG PacketsPerFrame;
  ULONG MicroframesPerPacket;
  ULONG FirstMicroframe;
  ULONG FrameInterval; // From one frame with packets to the next
  ULONG FrameOffset; // Below FrameInterval
} USBPORT_ISO_PERIOD, *PUSBPORT_ISO_PERIOD;

static
VOID
USBPORT_GetIsoPeriod(IN PUSBPORT_ENDPOINT Endpoint,
                     OUT PUSBPORT_ISO_PERIOD IsoPeriod)
{
    PUSBPORT_ENDPOINT_PROPERTIES Properties = &Endpoint->EndpointProperties;
    ULONG Mask;

    IsoPeriod->PacketsPerFrame = 1;
    IsoPeriod->MicroframesPerPacket = 0;
    IsoPeriod->FirstMicroframe = 0;
    IsoPeriod->FrameInterval = 1;
    IsoPeriod->FrameOffset = 0;

    /* The period is one frame for full speed */
    if (Properties->DeviceSpeed != UsbHighSpeed)
        return;

    ASSERT(Properties->Period != 0);
    ASSERT(Properties->InterruptScheduleMask != 0);

    for (Mask = Properties->InterruptScheduleMask; !(Mask & 1); Mask >>= 1)
        IsoPeriod->FirstMicroframe++;

    if (Properties->Period < USB2_MICROFRAMES)
    {
        IsoPeriod->PacketsPerFrame = USB2_MICROFRAMES / Properties->Period;
        IsoPeriod->MicroframesPerPacket = Properties->Period;
    }
    else
    {
        IsoPeriod->FrameInterval = Properties->Period / USB2_MICROFRAMES;
        IsoPeriod->FrameOffset = Properties->ScheduleOffset;
    }
}

NTSTATUS
NTAPI
USBPORT_ValidateIsoURB(IN PURB Urb)
{
    struct _URB_ISOCH_TRANSFER * IsoUrb = &Urb->UrbIsochronousTransfer;
    PUSBPORT_PIPE_HANDLE PipeHandle = IsoUrb->PipeHandle;
    PUSBPORT_ENDPOINT Endpoint;
    USBPORT_ISO_PERIOD IsoPeriod;
    ULONG MaxPackets;
    ULONG NextOffset;
    ULONG ix;

    if (PipeHandle->Flags & PIPE_HANDLE_FLAG_NULL_PACKET_SIZE)
        goto Invalid;

    Endpoint = PipeHandle->Endpoint;

    if (Endpoint->EndpointProperties.TransferType != USBPORT_TRANSFER_TYPE_ISOCHRONOUS)
        goto Invalid;

    if (Endpoint->EndpointProperties.DeviceSpeed == UsbHighSpeed)
        MaxPackets = USBPORT_MAX_HS_ISO_PACKETS;
    else
        MaxPackets = USBPORT_MAX_FS_ISO_PACKETS;

    if (IsoUrb->NumberOfPackets == 0 ||
        IsoUrb->NumberOfPackets > MaxPackets ||
        IsoUrb->TransferBufferLength == 0)
    {
        goto Invalid;
    }

    /* A transfer is made of whole frames */
    USBPORT_GetIsoPeriod(Endpoint, &IsoPeriod);

    if (IsoUrb->NumberOfPackets % IsoPeriod.PacketsPerFrame)
        goto Invalid;

    /* A packet reaches up to where the next one starts */
    NextOffset = IsoUrb->TransferBufferLength;

    for (ix = IsoUrb->NumberOfPackets; ix > 0; ix--)
    {
        if (IsoUrb->IsoPacket[ix - 1].Offset > NextOffset ||
            NextOffset - IsoUrb->IsoPacket[ix - 1].Offset >
            Endpoint->EndpointProperties.TotalMaxPacketSize)
        {
            goto Invalid;
        }

        NextOffset = IsoUrb->IsoPacket[ix - 1].Offset;
    }

    return STATUS_SUCCESS;

Invalid:

    DPRINT1("USBPORT_ValidateIsoURB: Not valid parameter, Urb - %p, packets - %lu, length - %lx\n",
            Urb,
            IsoUrb->NumberOfPackets,
            IsoUrb->TransferBufferLength);

    return USBPORT_USBDStatusToNtStatus(Urb, USBD_STATUS_INVALID_PARAMETER);
}

/* Takes the packets over from the URB. The caller owns that one, and it only
 * gets the results, see USBPORT_FinishIsoUrb. */
VOID
NTAPI
USBPORT_InitializeIsoBlock(IN struct _URB_ISOCH_TRANSFER * Urb,
                           OUT PUSBPORT_ISO_BLOCK IsoBlock)
{
    PUSBPORT_ISO_PACKET Packet;
    ULONG NextOffset;
    ULONG ix;

    IsoBlock->PacketCount = Urb->NumberOfPackets;

    for (ix = 0; ix < Urb->NumberOfPackets; ix++)
    {
        Packet = &IsoBlock->Packets[ix];

        if (ix + 1 < Urb->NumberOfPackets)
            NextOffset = Urb->IsoPacket[ix + 1].Offset;
        else
            NextOffset = Urb->TransferBufferLength;

        Packet->Length = NextOffset - Urb->IsoPacket[ix].Offset;
        Packet->TransferredLength = 0;
        Packet->Status = USBD_STATUS_NOT_ACCESSED;
    }
}

/* Called once the buffer is mapped: gives every packet its buffer and its
 * place on the bus, and queues the transfer for the miniport */
USBD_STATUS
NTAPI
USBPORT_InitializeIsoTransfer(IN PDEVICE_OBJECT FdoDevice,
                              IN struct _URB_ISOCH_TRANSFER * Urb,
                              IN PUSBPORT_TRANSFER Transfer)
{
    PUSBPORT_DEVICE_EXTENSION FdoExtension = FdoDevice->DeviceExtension;
    PUSBPORT_REGISTRATION_PACKET MpPacket = &FdoExtension->MiniPortInterface->Packet;
    PUSBPORT_ENDPOINT Endpoint = Transfer->Endpoint;
    PUSBPORT_ISO_BLOCK IsoBlock = Transfer->IsoBlockPtr;
    PUSBPORT_SCATTER_GATHER_ELEMENT Element;
    PUSBPORT_ISO_PACKET Packet;
    USBPORT_ISO_PERIOD IsoPeriod;
    ULONG CurrentFrame;
    ULONG StartFrame;
    ULONG Offset;
    ULONG ElementOffset;
    ULONG Remainder;
    ULONG ix;
    KIRQL OldIrql;

    /* The elements cover the buffer in order, one page or less each */
    Element = &Transfer->SgList.SgElement[0];

    /* Packet 0 does not have to be at the start of the buffer */
    Offset = Transfer->TransferParameters.TransferBufferLength;

    for (ix = 0; ix < IsoBlock->PacketCount; ix++)
        Offset -= IsoBlock->Packets[ix].Length;

    for (ix = 0; ix < IsoBlock->PacketCount; ix++)
    {
        Packet = &IsoBlock->Packets[ix];

        while (Offset - Element->SgOffset >= Element->SgTransferLength &&
               Element + 1 < &Transfer->SgList.SgElement[Transfer->SgList.SgElementCount])
        {
            Element++;
        }

        ElementOffset = Offset - Element->SgOffset;

        /* An empty packet at the very end of the buffer has no element. It
         * transfers nothing, any address inside of the buffer will do. */
        if (ElementOffset == Element->SgTransferLength)
        {
            ASSERT(Packet->Length == 0);
            ElementOffset--;
        }

        Packet->FirstBufferPA = Element->SgPhysicalAddress.LowPart + ElementOffset;
        Packet->FirstBufferLength = min(Packet->Length,
                                        Element->SgTransferLength - ElementOffset);

        if (Packet->FirstBufferLength < Packet->Length)
        {
            ASSERT(Element + 1 < &Transfer->SgList.SgElement[Transfer->SgList.SgElementCount]);
            ASSERT(Packet->Length - Packet->FirstBufferLength <= Element[1].SgTransferLength);

            Packet->SecondBufferPA = Element[1].SgPhysicalAddress.LowPart;
        }

        Offset += Packet->Length;
    }

    USBPORT_GetIsoPeriod(Endpoint, &IsoPeriod);

    KeAcquireSpinLock(&Endpoint->EndpointSpinLock, &Endpoint->EndpointOldIrql);

    KeAcquireSpinLock(&FdoExtension->MiniportSpinLock, &OldIrql);
    CurrentFrame = MpPacket->Get32BitFrameNumber(FdoExtension->MiniPortExt);
    KeReleaseSpinLock(&FdoExtension->MiniportSpinLock, OldIrql);

    if (Urb->TransferFlags & USBD_START_ISO_TRANSFER_ASAP)
    {
        /* Go on where the previous transfer ends, or start a new stream if
         * there is none or it ran dry */
        StartFrame = Endpoint->IsoNextFrame;

        if ((LONG)(StartFrame - CurrentFrame) < USBPORT_ISO_MIN_DELAY ||
            (LONG)(StartFrame - CurrentFrame) > USBD_ISO_START_FRAME_RANGE)
        {
            StartFrame = CurrentFrame + USBPORT_ISO_START_DELAY;
        }
    }
    else
    {
        StartFrame = Urb->StartFrame;

        if ((LONG)(StartFrame - CurrentFrame) < -USBD_ISO_START_FRAME_RANGE ||
            (LONG)(StartFrame - CurrentFrame) > USBD_ISO_START_FRAME_RANGE)
        {
            KeReleaseSpinLock(&Endpoint->EndpointSpinLock,
                              Endpoint->EndpointOldIrql);

            DPRINT1("USBPORT_InitializeIsoTransfer: StartFrame - %lx, CurrentFrame - %lx\n",
                    StartFrame,
                    CurrentFrame);

            return USBD_STATUS_BAD_START_FRAME;
        }
    }

    /* Up to the next frame the endpoint has bandwidth in */
    Remainder = (StartFrame - IsoPeriod.FrameOffset) % IsoPeriod.FrameInterval;

    if (Remainder)
        StartFrame += IsoPeriod.FrameInterval - Remainder;

    for (ix = 0; ix < IsoBlock->PacketCount; ix++)
    {
        Packet = &IsoBlock->Packets[ix];

        Packet->Frame = StartFrame +
                        ix / IsoPeriod.PacketsPerFrame * IsoPeriod.FrameInterval;
        Packet->Microframe = IsoPeriod.FirstMicroframe +
                             ix % IsoPeriod.PacketsPerFrame * IsoPeriod.MicroframesPerPacket;
    }

    IsoBlock->StartFrame = StartFrame;
    IsoBlock->LastFrame = IsoBlock->Packets[IsoBlock->PacketCount - 1].Frame;

    Endpoint->IsoNextFrame = IsoBlock->LastFrame + 1;
    Urb->StartFrame = StartFrame;

    RemoveEntryList(&Transfer->MappingLink);
    InsertTailList(&Endpoint->TransferList, &Transfer->TransferLink);

    KeReleaseSpinLock(&Endpoint->EndpointSpinLock, Endpoint->EndpointOldIrql);

    return USBD_STATUS_SUCCESS;
}

/* Gives the results of the packets to the URB, however the transfer ended */
VOID
NTAPI
USBPORT_FinishIsoUrb(IN PUSBPORT_TRANSFER Transfer)
{
    struct _URB_ISOCH_TRANSFER * Urb = &Transfer->Urb->UrbIsochronousTransfer;
    PUSBPORT_ISO_BLOCK IsoBlock = Transfer->IsoBlockPtr;
    ULONG ix;

    Urb->ErrorCount = 0;

    for (ix = 0; ix < IsoBlock->PacketCount; ix++)
    {
        Urb->IsoPacket[ix].Status = IsoBlock->Packets[ix].Status;

        /* Only an IN transfer returns the lengths */
        if (Transfer->Direction == USBPORT_DMA_DIRECTION_FROM_DEVICE)
            Urb->IsoPacket[ix].Length = IsoBlock->Packets[ix].TransferredLength;

        if (!USBD_SUCCESS(IsoBlock->Packets[ix].Status))
            Urb->ErrorCount++;
    }
}

/* The miniport is done with a transfer, see also the rules for calling
 * USBPORT_MiniportCompleteTransfer */
ULONG
NTAPI
USBPORT_CompleteIsoTransfer(IN PVOID MiniPortExtension,
                            IN PVOID MiniPortEndpoint,
                            IN PVOID TransferParameters,
                            IN ULONG TransferLength)
{
    PUSBPORT_TRANSFER Transfer;
    PUSBPORT_ISO_BLOCK IsoBlock;
    USBD_STATUS USBDStatus = USBD_STATUS_ISOCH_REQUEST_FAILED;
    ULONG ix;

    Transfer = CONTAINING_RECORD(TransferParameters,
                                 USBPORT_TRANSFER,
                                 TransferParameters);

    ASSERT(Transfer->Flags & TRANSFER_FLAG_ISO);
    IsoBlock = Transfer->IsoBlockPtr;

    /* The transfer as a whole only fails if every single packet did */
    for (ix = 0; ix < IsoBlock->PacketCount; ix++)
    {
        if (USBD_SUCCESS(IsoBlock->Packets[ix].Status))
        {
            USBDStatus = USBD_STATUS_SUCCESS;
            break;
        }
    }

    USBPORT_MiniportCompleteTransfer(MiniPortExtension,
                                     MiniPortEndpoint,
                                     TransferParameters,
                                     USBDStatus,
                                     TransferLength);

    return 0;
}
