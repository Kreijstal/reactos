/*
* PROJECT:     ReactOS Universal Audio Class Driver
* LICENSE:     GPL - See COPYING in the top level directory
* FILE:        drivers/usb/usbaudio/pin.c
* PURPOSE:     USB Audio device driver.
* PROGRAMMERS:
*              Johannes Anderwald (johannes.anderwald@reactos.org)
*/

#include "usbaudio.h"

static
NTSTATUS
PinSetSampleRate(
    IN PPIN_CONTEXT PinContext,
    IN ULONG SampleRate)
{
    PURB Urb;
    PUCHAR Buffer;
    NTSTATUS Status;

    /* the urb and the three bytes it sends */
    Urb = AllocFunction(sizeof(struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST) + sizeof(ULONG));
    if (!Urb)
    {
        /* no memory */
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Buffer = (PUCHAR)Urb + sizeof(struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST);
    Buffer[0] = (UCHAR)SampleRate;
    Buffer[1] = (UCHAR)(SampleRate >> 8);
    Buffer[2] = (UCHAR)(SampleRate >> 16);

    UsbBuildVendorRequest(Urb,
        URB_FUNCTION_CLASS_ENDPOINT,
        sizeof(struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST),
        USBD_TRANSFER_DIRECTION_OUT,
        0,
        0x01, // SET_CUR
        0x100,
        PinContext->EndpointAddress,
        Buffer,
        NULL,
        3,
        NULL);

    /* submit urb */
    Status = SubmitUrbSync(PinContext->LowerDevice, Urb);
    FreeFunction(Urb);
    return Status;
}

/* Finds the setting of the interface that has the format of the connection */
static
NTSTATUS
PinFindInterface(
    IN PKSPIN Pin,
    IN const KSDATAFORMAT *ConnectionFormat,
    OUT PUSB_INTERFACE_DESCRIPTOR *OutInterface,
    OUT PUSB_AUDIO_STREAMING_FORMAT_TYPE_DESCRIPTOR *OutFormat)
{
    PPIN_CONTEXT PinContext = Pin->Context;
    PUSB_CONFIGURATION_DESCRIPTOR Configuration = PinContext->DeviceExtension->ConfigurationDescriptor;
    PUSB_AUDIO_CONTROL_INPUT_TERMINAL_DESCRIPTOR Terminal;
    PUSB_AUDIO_STREAMING_FORMAT_TYPE_DESCRIPTOR Format;
    PUSB_INTERFACE_DESCRIPTOR Interface;
    const WAVEFORMATEX *Wave;
    UCHAR TerminalId;

    if (ConnectionFormat->FormatSize < sizeof(KSDATAFORMAT) + sizeof(WAVEFORMATEX) ||
        !IsEqualGUIDAligned(&ConnectionFormat->MajorFormat, &KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(&ConnectionFormat->SubFormat, &KSDATAFORMAT_SUBTYPE_PCM) ||
        !IsEqualGUIDAligned(&ConnectionFormat->Specifier, &KSDATAFORMAT_SPECIFIER_WAVEFORMATEX))
    {
        return STATUS_NO_MATCH;
    }

    /* there are transfers only for rates with a sample in every frame of the bus */
    Wave = (const WAVEFORMATEX *)(ConnectionFormat + 1);
    if (Wave->wFormatTag != WAVE_FORMAT_PCM ||
        Wave->nSamplesPerSec < 1000 ||
        Wave->nBlockAlign != Wave->nChannels * (Wave->wBitsPerSample / 8))
    {
        return STATUS_NO_MATCH;
    }

    /* search for terminal descriptor of that irp sink / irp source */
    Terminal = UsbAudioGetStreamingTerminalDescriptorByIndex(Configuration, Pin->Id);
    if (!Terminal)
        return STATUS_INVALID_PARAMETER;

    for (Interface = UsbAudioNextInterface(Configuration, Configuration, USB_AUDIO_SUBCLASS_STREAMING);
         Interface != NULL;
         Interface = UsbAudioNextInterface(Configuration, Interface, USB_AUDIO_SUBCLASS_STREAMING))
    {
        if (UsbAudioGetStreamingFormat(Configuration, Interface, &TerminalId, &Format) &&
            TerminalId == Terminal->bTerminalID &&
            Format->bNrChannels == Wave->nChannels &&
            Format->bBitResolution == Wave->wBitsPerSample &&
            UsbAudioHasSampleRate(Format, Wave->nSamplesPerSec))
        {
            *OutInterface = Interface;
            *OutFormat = Format;
            return STATUS_SUCCESS;
        }
    }

    return STATUS_NO_MATCH;
}

/* Selects a setting of an interface, and takes over the pipe for the samples */
static
NTSTATUS
PinSelectInterface(
    IN PKSPIN Pin,
    IN UCHAR InterfaceNumber,
    IN UCHAR AlternateSetting,
    IN UCHAR NumEndpoints)
{
    PPIN_CONTEXT PinContext = Pin->Context;
    PUSBD_INTERFACE_INFORMATION Interface;
    PUSBD_PIPE_INFORMATION Pipe;
    USHORT UrbSize = (USHORT)GET_SELECT_INTERFACE_REQUEST_SIZE(NumEndpoints);
    BOOLEAN Capture = (Pin->DataFlow == KSPIN_DATAFLOW_OUT);
    NTSTATUS Status;
    ULONG Index;
    PURB Urb;

    Urb = AllocFunction(max(UrbSize, sizeof(URB)));
    if (!Urb)
    {
        /* no memory */
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* now prepare interface urb */
    UsbBuildSelectInterfaceRequest(Urb, UrbSize, PinContext->DeviceExtension->ConfigurationHandle, InterfaceNumber, AlternateSetting);
    Interface = &Urb->UrbSelectInterface.Interface;
    Interface->NumberOfPipes = NumEndpoints;
    for (Index = 0; Index < NumEndpoints; Index++)
        Interface->Pipes[Index].MaximumTransferSize = USBD_DEFAULT_MAXIMUM_TRANSFER_SIZE;

    /* now select the interface */
    Status = SubmitUrbSync(PinContext->LowerDevice, Urb);
    if (NT_SUCCESS(Status) && NumEndpoints != 0)
    {
        PinContext->InterfaceNumber = InterfaceNumber;
        PinContext->InterfaceSelected = TRUE;

        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        for (Index = 0; Index < min(Interface->NumberOfPipes, NumEndpoints); Index++)
        {
            Pipe = &Interface->Pipes[Index];
            if (Pipe->PipeType == UsbdPipeTypeIsochronous &&
                Pipe->MaximumPacketSize != 0 &&
                (USBD_PIPE_DIRECTION_IN(Pipe) != 0) == Capture)
            {
                PinContext->PipeHandle = Pipe->PipeHandle;
                PinContext->EndpointAddress = Pipe->EndpointAddress;
                PinContext->MaxPacketSize = Pipe->MaximumPacketSize;
                Status = STATUS_SUCCESS;
                break;
            }
        }
    }

    /* free urb */
    FreeFunction(Urb);
    return Status;
}

static
PPIN_TRANSFER
PinGetTransfer(
    IN PPIN_CONTEXT PinContext,
    IN PLIST_ENTRY List)
{
    PPIN_TRANSFER Transfer = NULL;
    KIRQL OldLevel;

    KeAcquireSpinLock(&PinContext->Lock, &OldLevel);
    if (!IsListEmpty(List))
        Transfer = CONTAINING_RECORD(RemoveHeadList(List), PIN_TRANSFER, ListEntry);
    KeReleaseSpinLock(&PinContext->Lock, OldLevel);

    return Transfer;
}

static
NTSTATUS
NTAPI
PinTransferComplete(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    IN PVOID Context)
{
    PPIN_TRANSFER Transfer = Context;
    PPIN_CONTEXT PinContext = Transfer->PinContext;
    PURB Urb = Transfer->Urb;
    BOOLEAN Capture = (PinContext->Pin->DataFlow == KSPIN_DATAFLOW_OUT);
    BOOLEAN Success = NT_SUCCESS(Irp->IoStatus.Status) && USBD_SUCCESS(Urb->UrbHeader.Status);
    ULONG Index, Length;
    KIRQL OldLevel;

    Transfer->Used = 0;
    Transfer->Offset = 0;
    if (Capture && Success)
    {
        /* the packets are seldom full: close the gaps between them */
        for (Index = 0; Index < PACKET_COUNT; Index++)
        {
            Length = Urb->UrbIsochronousTransfer.IsoPacket[Index].Length;
            if (!USBD_SUCCESS(Urb->UrbIsochronousTransfer.IsoPacket[Index].Status) || Length > PinContext->MaxPacketSize)
                continue;

            RtlMoveMemory(&Transfer->Buffer[Transfer->Used], &Transfer->Buffer[Index * PinContext->MaxPacketSize], Length);
            Transfer->Used += Length;
        }
    }

    KeAcquireSpinLock(&PinContext->Lock, &OldLevel);
    if (Success)
        PinContext->Errors = 0;
    else
        PinContext->Errors++;

    InsertTailList(Capture ? &PinContext->DoneList : &PinContext->ReadyList, &Transfer->ListEntry);
    PinContext->PendingTransfers--;

    if (PinContext->Streaming)
        KsPinAttemptProcessing(PinContext->Pin, TRUE);

    /* PinStop gets the lock once more, so the pin exists until it is released */
    if (PinContext->PendingTransfers == 0)
        KeSetEvent(&PinContext->TransfersDone, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&PinContext->Lock, OldLevel);

    return STATUS_MORE_PROCESSING_REQUIRED;
}

/* Gives a transfer to the lower device, or puts it back when the pin has stopped */
static
BOOLEAN
PinStartTransfer(
    IN PPIN_CONTEXT PinContext,
    IN PPIN_TRANSFER Transfer)
{
    PIO_STACK_LOCATION IoStack;
    BOOLEAN Streaming;
    KIRQL OldLevel;

    KeAcquireSpinLock(&PinContext->Lock, &OldLevel);
    Streaming = PinContext->Streaming;
    if (!Streaming)
        InsertTailList(&PinContext->ReadyList, &Transfer->ListEntry);
    else if (PinContext->PendingTransfers++ == 0)
        KeClearEvent(&PinContext->TransfersDone);
    KeReleaseSpinLock(&PinContext->Lock, OldLevel);
    if (!Streaming)
        return FALSE;

    IoReuseIrp(Transfer->Irp, STATUS_NOT_SUPPORTED);
    IoStack = IoGetNextIrpStackLocation(Transfer->Irp);
    IoStack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    IoStack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    IoStack->Parameters.Others.Argument1 = Transfer->Urb;
    IoSetCompletionRoutine(Transfer->Irp, PinTransferComplete, Transfer, TRUE, TRUE, TRUE);
    IoCallDriver(PinContext->LowerDevice, Transfer->Irp);
    return TRUE;
}

static
VOID
PinInitializeUrb(
    IN PPIN_CONTEXT PinContext,
    IN PPIN_TRANSFER Transfer,
    IN ULONG Flags)
{
    PURB Urb = Transfer->Urb;

    RtlZeroMemory(Urb, GET_ISO_URB_SIZE(PACKET_COUNT));
    Urb->UrbIsochronousTransfer.Hdr.Function = URB_FUNCTION_ISOCH_TRANSFER;
    Urb->UrbIsochronousTransfer.PipeHandle = PinContext->PipeHandle;
    Urb->UrbIsochronousTransfer.TransferFlags = Flags | USBD_START_ISO_TRANSFER_ASAP;
    Urb->UrbIsochronousTransfer.TransferBuffer = Transfer->Buffer;
}

static
BOOLEAN
CaptureStartTransfer(
    IN PPIN_CONTEXT PinContext,
    IN PPIN_TRANSFER Transfer)
{
    PURB Urb = Transfer->Urb;
    ULONG Index;

    PinInitializeUrb(PinContext, Transfer, USBD_TRANSFER_DIRECTION_IN);
    Urb->UrbIsochronousTransfer.Hdr.Length = GET_ISO_URB_SIZE(PACKET_COUNT);
    Urb->UrbIsochronousTransfer.TransferBufferLength = PACKET_COUNT * PinContext->MaxPacketSize;
    Urb->UrbIsochronousTransfer.NumberOfPackets = PACKET_COUNT;
    for (Index = 0; Index < PACKET_COUNT; Index++)
        Urb->UrbIsochronousTransfer.IsoPacket[Index].Offset = Index * PinContext->MaxPacketSize;

    return PinStartTransfer(PinContext, Transfer);
}

/* A frame of the bus takes a millisecond. The packets have different sizes when
 * the sample rate is not a multiple of 1000 */
static
ULONG
RenderNextPacket(
    IN PPIN_CONTEXT PinContext,
    IN OUT PULONG Remainder)
{
    ULONG Samples = (PinContext->SampleRate + *Remainder) / 1000;

    *Remainder = (PinContext->SampleRate + *Remainder) % 1000;
    return Samples * PinContext->BlockAlign;
}

static
ULONG
RenderFullSize(
    IN PPIN_CONTEXT PinContext)
{
    ULONG Remainder = PinContext->Remainder;
    ULONG Index, Size = 0;

    for (Index = 0; Index < PACKET_COUNT; Index++)
        Size += RenderNextPacket(PinContext, &Remainder);

    return Size;
}

/* Plays the whole packets of a transfer, and keeps the rest for the next one */
static
BOOLEAN
RenderStartTransfer(
    IN PPIN_CONTEXT PinContext,
    IN PPIN_TRANSFER Transfer)
{
    PURB Urb = Transfer->Urb;
    ULONG Remainder = PinContext->Remainder;
    ULONG Count, Size, Offset = 0;

    PinInitializeUrb(PinContext, Transfer, USBD_TRANSFER_DIRECTION_OUT);
    for (Count = 0; Count < PACKET_COUNT; Count++)
    {
        Size = RenderNextPacket(PinContext, &Remainder);
        if (Offset + Size > Transfer->Used)
            break;

        Urb->UrbIsochronousTransfer.IsoPacket[Count].Offset = Offset;
        Offset += Size;
        PinContext->Remainder = Remainder;
    }
    ASSERT(Count != 0);
    Urb->UrbIsochronousTransfer.Hdr.Length = GET_ISO_URB_SIZE(Count);
    Urb->UrbIsochronousTransfer.TransferBufferLength = Offset;
    Urb->UrbIsochronousTransfer.NumberOfPackets = Count;

    PinContext->CarryLength = Transfer->Used - Offset;
    RtlCopyMemory(PinContext->Carry, &Transfer->Buffer[Offset], PinContext->CarryLength);

    return PinStartTransfer(PinContext, Transfer);
}

/* The data is copied: a frame of the client is complete, and its memory gone,
 * once the last byte is taken from it */
static
VOID
PinRenderProcess(
    IN PKSPIN Pin)
{
    PPIN_CONTEXT PinContext = Pin->Context;
    PKSSTREAM_POINTER Leading;
    PPIN_TRANSFER Transfer;
    ULONG Size, Length, Remainder, Pending;
    KIRQL OldLevel;

    for (;;)
    {
        Transfer = PinContext->Current;
        if (!Transfer)
        {
            /* a completed transfer calls us again */
            Transfer = PinGetTransfer(PinContext, &PinContext->ReadyList);
            if (!Transfer)
                return;

            RtlCopyMemory(Transfer->Buffer, PinContext->Carry, PinContext->CarryLength);
            Transfer->Used = PinContext->CarryLength;
            PinContext->CarryLength = 0;
            PinContext->Current = Transfer;
        }

        Size = RenderFullSize(PinContext);
        while (Transfer->Used < Size)
        {
            Leading = KsPinGetLeadingEdgeStreamPointer(Pin, KSSTREAM_POINTER_STATE_LOCKED);
            if (!Leading)
                break;

            if (!Leading->OffsetIn.Data)
            {
                KsStreamPointerUnlock(Leading, TRUE);
                continue;
            }

            Length = min(Leading->OffsetIn.Remaining, Size - Transfer->Used);
            RtlCopyMemory(&Transfer->Buffer[Transfer->Used], Leading->OffsetIn.Data, Length);
            Transfer->Used += Length;
            KsStreamPointerAdvanceOffsetsAndUnlock(Leading, Length, 0, FALSE);
        }

        if (Transfer->Used < Size)
        {
            /* No more data: wait for it while there is something to play */
            KeAcquireSpinLock(&PinContext->Lock, &OldLevel);
            Pending = PinContext->PendingTransfers;
            KeReleaseSpinLock(&PinContext->Lock, OldLevel);

            Remainder = PinContext->Remainder;
            if (Pending < 2 && Transfer->Used >= RenderNextPacket(PinContext, &Remainder))
            {
                PinContext->Current = NULL;
                RenderStartTransfer(PinContext, Transfer);
            }
            return;
        }

        PinContext->Current = NULL;
        if (!RenderStartTransfer(PinContext, Transfer))
            return;
    }
}

static
VOID
PinCaptureProcess(
    IN PKSPIN Pin)
{
    PPIN_CONTEXT PinContext = Pin->Context;
    PKSSTREAM_POINTER Leading;
    PPIN_TRANSFER Transfer;
    ULONG Length;
    KIRQL OldLevel;

    for (;;)
    {
        Transfer = PinContext->Current;
        if (!Transfer)
        {
            Transfer = PinGetTransfer(PinContext, &PinContext->DoneList);
            if (!Transfer)
                return;

            PinContext->Current = Transfer;
        }

        while (Transfer->Offset < Transfer->Used)
        {
            /* the next frame of the client calls us again */
            Leading = KsPinGetLeadingEdgeStreamPointer(Pin, KSSTREAM_POINTER_STATE_LOCKED);
            if (!Leading)
                return;

            if (!Leading->OffsetOut.Data)
            {
                KsStreamPointerUnlock(Leading, TRUE);
                continue;
            }

            Length = min(Leading->OffsetOut.Remaining, Transfer->Used - Transfer->Offset);
            RtlCopyMemory(Leading->OffsetOut.Data, &Transfer->Buffer[Transfer->Offset], Length);
            Transfer->Offset += Length;
            KsStreamPointerAdvanceOffsetsAndUnlock(Leading, 0, Length, FALSE);
        }

        PinContext->Current = NULL;
        if (PinContext->Errors >= 4 * TRANSFER_COUNT)
        {
            /* The device does not answer. Do not try this for ever */
            KeAcquireSpinLock(&PinContext->Lock, &OldLevel);
            InsertTailList(&PinContext->ReadyList, &Transfer->ListEntry);
            KeReleaseSpinLock(&PinContext->Lock, OldLevel);
            continue;
        }

        CaptureStartTransfer(PinContext, Transfer);
    }
}

/* Takes the transfers back from the lower device. On return none is left, and
 * none can start before the next KSSTATE_RUN */
static
VOID
PinStop(
    IN PPIN_CONTEXT PinContext)
{
    struct _URB_PIPE_REQUEST Urb;
    LARGE_INTEGER Timeout;
    PPIN_TRANSFER Transfer;
    BOOLEAN Pending;
    KIRQL OldLevel;
    NTSTATUS Status;

    KeAcquireSpinLock(&PinContext->Lock, &OldLevel);
    PinContext->Streaming = FALSE;
    Pending = (PinContext->PendingTransfers != 0);
    KeReleaseSpinLock(&PinContext->Lock, OldLevel);

    if (Pending && PinContext->Pin->DataFlow == KSPIN_DATAFLOW_IN && !PinContext->DeviceExtension->Removed)
    {
        /* The client got the frames back when their data was copied, so it can
         * stop the pin before the end of its sound is played. This is the time
         * that all transfers take */
        Timeout.QuadPart = -10000LL * PACKET_COUNT * (TRANSFER_COUNT + 1);
        Status = KeWaitForSingleObject(&PinContext->TransfersDone, Executive, KernelMode, FALSE, &Timeout);
        Pending = (Status == STATUS_TIMEOUT);
    }

    if (Pending)
    {
        RtlZeroMemory(&Urb, sizeof(Urb));
        Urb.Hdr.Function = URB_FUNCTION_ABORT_PIPE;
        Urb.Hdr.Length = sizeof(Urb);
        Urb.PipeHandle = PinContext->PipeHandle;

        /* Without the device this fails, but then the transfers end as well */
        Status = SubmitUrbSync(PinContext->LowerDevice, (PURB)&Urb);
        if (!NT_SUCCESS(Status))
            DPRINT1("Aborting the transfers failed with %lx\n", Status);
    }
    KeWaitForSingleObject(&PinContext->TransfersDone, Executive, KernelMode, FALSE, NULL);

    /* The rest of the old data does not belong to the next stream */
    KsPinAcquireProcessingMutex(PinContext->Pin);
    KeAcquireSpinLock(&PinContext->Lock, &OldLevel);
    if (!PinContext->Streaming)
    {
        if (PinContext->Current)
            InsertTailList(&PinContext->ReadyList, &PinContext->Current->ListEntry);
        PinContext->Current = NULL;
        while (!IsListEmpty(&PinContext->DoneList))
        {
            Transfer = CONTAINING_RECORD(RemoveHeadList(&PinContext->DoneList), PIN_TRANSFER, ListEntry);
            InsertTailList(&PinContext->ReadyList, &Transfer->ListEntry);
        }
        PinContext->CarryLength = 0;
        PinContext->Remainder = 0;
    }
    KeReleaseSpinLock(&PinContext->Lock, OldLevel);
    KsPinReleaseProcessingMutex(PinContext->Pin);
}

/* The device is gone: all its pins give the memory of their clients back */
VOID
USBAudioStopPins(
    IN PDEVICE_EXTENSION DeviceExtension)
{
    PLIST_ENTRY Entry;

    KeWaitForSingleObject(&DeviceExtension->PinListMutex, Executive, KernelMode, FALSE, NULL);
    for (Entry = DeviceExtension->PinList.Flink; Entry != &DeviceExtension->PinList; Entry = Entry->Flink)
        PinStop(CONTAINING_RECORD(Entry, PIN_CONTEXT, DeviceListEntry));
    KeReleaseMutex(&DeviceExtension->PinListMutex, FALSE);
}

static
VOID
PinFreeContext(
    IN PKSPIN Pin)
{
    PPIN_CONTEXT PinContext = Pin->Context;
    PDEVICE_EXTENSION DeviceExtension = PinContext->DeviceExtension;
    ULONG Index;

    KeWaitForSingleObject(&DeviceExtension->PinListMutex, Executive, KernelMode, FALSE, NULL);
    RemoveEntryList(&PinContext->DeviceListEntry);
    KeReleaseMutex(&DeviceExtension->PinListMutex, FALSE);

    PinStop(PinContext);

    /* the setting without bandwidth */
    if (PinContext->InterfaceSelected && !DeviceExtension->Removed)
        PinSelectInterface(Pin, PinContext->InterfaceNumber, 0, 0);

    for (Index = 0; Index < TRANSFER_COUNT; Index++)
    {
        if (PinContext->Transfers[Index].Irp)
            IoFreeIrp(PinContext->Transfers[Index].Irp);
        if (PinContext->Transfers[Index].Urb)
            FreeFunction(PinContext->Transfers[Index].Urb);
        if (PinContext->Transfers[Index].Buffer)
            FreeFunction(PinContext->Transfers[Index].Buffer);
    }
    if (PinContext->Carry)
        FreeFunction(PinContext->Carry);

    Pin->Context = NULL;
    FreeFunction(PinContext);
}

static
NTSTATUS
PinAllocateTransfers(
    IN PPIN_CONTEXT PinContext)
{
    PPIN_TRANSFER Transfer;
    ULONG Index;

    PinContext->Carry = AllocFunction(PinContext->MaxPacketSize);
    if (!PinContext->Carry)
        return STATUS_INSUFFICIENT_RESOURCES;

    for (Index = 0; Index < TRANSFER_COUNT; Index++)
    {
        Transfer = &PinContext->Transfers[Index];
        Transfer->PinContext = PinContext;
        Transfer->Irp = IoAllocateIrp(PinContext->LowerDevice->StackSize, FALSE);
        Transfer->Urb = AllocFunction(GET_ISO_URB_SIZE(PACKET_COUNT));
        Transfer->Buffer = AllocFunction(PACKET_COUNT * PinContext->MaxPacketSize);
        if (!Transfer->Irp || !Transfer->Urb || !Transfer->Buffer)
            return STATUS_INSUFFICIENT_RESOURCES;

        InsertTailList(&PinContext->ReadyList, &Transfer->ListEntry);
    }

    return STATUS_SUCCESS;
}

/* Uses the sample rate of a format that belongs to the selected interface */
static
NTSTATUS
PinSetFormat(
    IN PPIN_CONTEXT PinContext,
    IN const KSDATAFORMAT *ConnectionFormat,
    IN PUSB_AUDIO_STREAMING_FORMAT_TYPE_DESCRIPTOR Format)
{
    const WAVEFORMATEX *Wave = (const WAVEFORMATEX *)(ConnectionFormat + 1);
    NTSTATUS Status = STATUS_SUCCESS;

    if (PinContext->Pin->DataFlow == KSPIN_DATAFLOW_IN &&
        (Wave->nSamplesPerSec + 999) / 1000 * Wave->nBlockAlign > PinContext->MaxPacketSize)
    {
        /* the samples of a frame do not fit into a packet */
        return STATUS_NO_MATCH;
    }

    /* a device with a single rate has no control for it */
    if (Format->bSamFreqType != 1)
        Status = PinSetSampleRate(PinContext, Wave->nSamplesPerSec);

    if (NT_SUCCESS(Status))
    {
        PinContext->SampleRate = Wave->nSamplesPerSec;
        PinContext->BlockAlign = Wave->nBlockAlign;
    }
    return Status;
}

NTSTATUS
NTAPI
USBAudioPinCreate(
    _In_ PKSPIN Pin,
    _In_ PIRP Irp)
{
    PUSB_AUDIO_STREAMING_FORMAT_TYPE_DESCRIPTOR Format;
    PUSB_INTERFACE_DESCRIPTOR Interface;
    PDEVICE_EXTENSION DeviceExtension;
    PKSFILTER Filter;
    PFILTER_CONTEXT FilterContext;
    PPIN_CONTEXT PinContext;
    NTSTATUS Status;

    Filter = KsPinGetParentFilter(Pin);
    if (Filter == NULL)
    {
        /* invalid parameter */
        return STATUS_INVALID_PARAMETER;
    }

    /* get filter context */
    FilterContext = Filter->Context;
    DeviceExtension = FilterContext->DeviceExtension;

    /* allocate pin context */
    PinContext = AllocFunction(sizeof(PIN_CONTEXT));
    if (!PinContext)
    {
        /* no memory*/
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* init pin context */
    PinContext->Pin = Pin;
    PinContext->DeviceExtension = DeviceExtension;
    PinContext->LowerDevice = FilterContext->LowerDevice;
    InitializeListHead(&PinContext->ReadyList);
    InitializeListHead(&PinContext->DoneList);
    KeInitializeSpinLock(&PinContext->Lock);
    KeInitializeEvent(&PinContext->TransfersDone, NotificationEvent, TRUE);

    /* store pin context*/
    Pin->Context = PinContext;

    KeWaitForSingleObject(&DeviceExtension->PinListMutex, Executive, KernelMode, FALSE, NULL);
    InsertTailList(&DeviceExtension->PinList, &PinContext->DeviceListEntry);
    KeReleaseMutex(&DeviceExtension->PinListMutex, FALSE);

    Status = PinFindInterface(Pin, Pin->ConnectionFormat, &Interface, &Format);
    if (NT_SUCCESS(Status))
        Status = PinSelectInterface(Pin, Interface->bInterfaceNumber, Interface->bAlternateSetting, Interface->bNumEndpoints);
    if (NT_SUCCESS(Status))
    {
        PinContext->InterfaceDescriptor = Interface;
        Status = PinSetFormat(PinContext, Pin->ConnectionFormat, Format);
    }
    if (NT_SUCCESS(Status))
        Status = PinAllocateTransfers(PinContext);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("The pin %lu cannot be opened: %lx\n", Pin->Id, Status);
        PinFreeContext(Pin);
    }

    return Status;
}

NTSTATUS
NTAPI
USBAudioPinClose(
    _In_ PKSPIN Pin,
    _In_ PIRP Irp)
{
    PinFreeContext(Pin);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
USBAudioPinProcess(
    _In_ PKSPIN Pin)
{
    if (Pin->DataFlow == KSPIN_DATAFLOW_OUT)
        PinCaptureProcess(Pin);
    else
        PinRenderProcess(Pin);

    /* new frames and completed transfers call us again */
    return STATUS_PENDING;
}

NTSTATUS
NTAPI
USBAudioPinSetDataFormat(
    _In_ PKSPIN Pin,
    _In_opt_ PKSDATAFORMAT OldFormat,
    _In_opt_ PKSMULTIPLE_ITEM OldAttributeList,
    _In_ const KSDATARANGE* DataRange,
    _In_opt_ const KSATTRIBUTE_LIST* AttributeRange)
{
    PUSB_AUDIO_STREAMING_FORMAT_TYPE_DESCRIPTOR Format;
    PUSB_INTERFACE_DESCRIPTOR Interface;
    PPIN_CONTEXT PinContext = Pin->Context;
    NTSTATUS Status;

    /* USBAudioPinCreate checks the first format */
    if (OldFormat == NULL || PinContext == NULL)
        return STATUS_SUCCESS;

    /* The interface was selected for the size of a sample */
    Status = PinFindInterface(Pin, Pin->ConnectionFormat, &Interface, &Format);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Interface != PinContext->InterfaceDescriptor)
        return STATUS_NO_MATCH;

    return PinSetFormat(PinContext, Pin->ConnectionFormat, Format);
}

NTSTATUS
NTAPI
USBAudioPinSetDeviceState(
    _In_ PKSPIN Pin,
    _In_ KSSTATE ToState,
    _In_ KSSTATE FromState)
{
    PPIN_CONTEXT PinContext = Pin->Context;
    PPIN_TRANSFER Transfer;
    KIRQL OldLevel;

    if (ToState == KSSTATE_STOP)
    {
        PinStop(PinContext);
        return STATUS_SUCCESS;
    }

    /* A paused pin plays what is at the lower device, and starts nothing new */
    KeAcquireSpinLock(&PinContext->Lock, &OldLevel);
    PinContext->Streaming = (ToState == KSSTATE_RUN && !PinContext->DeviceExtension->Removed);
    PinContext->Errors = 0;
    KeReleaseSpinLock(&PinContext->Lock, OldLevel);

    if (ToState == KSSTATE_RUN)
    {
        if (PinContext->DeviceExtension->Removed)
            return STATUS_DEVICE_REMOVED;

        if (Pin->DataFlow == KSPIN_DATAFLOW_OUT)
        {
            while ((Transfer = PinGetTransfer(PinContext, &PinContext->ReadyList)) != NULL)
            {
                if (!CaptureStartTransfer(PinContext, Transfer))
                    break;
            }
        }

        /* the client can have queued frames before */
        KsPinAttemptProcessing(Pin, TRUE);
    }

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
UsbAudioPinDataIntersect(
    _In_  PVOID        Context,
    _In_  PIRP         Irp,
    _In_  PKSP_PIN     Pin,
    _In_  PKSDATARANGE DataRange,
    _In_  PKSDATARANGE MatchingDataRange,
    _In_  ULONG        DataBufferSize,
    _Out_ PVOID        Data,
    _Out_ PULONG       DataSize)
{
    PKSFILTER Filter;
    PKSPIN_DESCRIPTOR_EX PinDescriptor;
    PKSDATAFORMAT_WAVEFORMATEX DataFormat;
    PKSDATARANGE_AUDIO DataRangeAudio;

    /* get filter from irp*/
    Filter = KsGetFilterFromIrp(Irp);
    if (!Filter)
    {
        /* no match*/
        return STATUS_NO_MATCH;
    }

    /* get pin descriptor */
    PinDescriptor = (PKSPIN_DESCRIPTOR_EX)&Filter->Descriptor->PinDescriptors[Pin->PinId];
    if (PinDescriptor->PinDescriptor.DataRangesCount == 0)
    {
        /* the device has no format that we can use */
        return STATUS_NO_MATCH;
    }

    *DataSize = sizeof(KSDATAFORMAT_WAVEFORMATEX);
    if (DataBufferSize == 0)
    {
        /* buffer too small */
        return STATUS_BUFFER_OVERFLOW;
    }
    if (DataBufferSize < sizeof(KSDATAFORMAT_WAVEFORMATEX))
        return STATUS_BUFFER_TOO_SMALL;

    DataRangeAudio = (PKSDATARANGE_AUDIO)PinDescriptor->PinDescriptor.DataRanges[0];

    DataFormat = Data;
    DataFormat->WaveFormatEx.wFormatTag = WAVE_FORMAT_PCM;
    DataFormat->WaveFormatEx.nChannels = DataRangeAudio->MaximumChannels;
    DataFormat->WaveFormatEx.nSamplesPerSec = DataRangeAudio->MaximumSampleFrequency;
    DataFormat->WaveFormatEx.nAvgBytesPerSec = DataRangeAudio->MaximumSampleFrequency * (DataRangeAudio->MaximumBitsPerSample / 8) * DataRangeAudio->MaximumChannels;
    DataFormat->WaveFormatEx.nBlockAlign = (DataRangeAudio->MaximumBitsPerSample / 8) * DataRangeAudio->MaximumChannels;
    DataFormat->WaveFormatEx.wBitsPerSample = DataRangeAudio->MaximumBitsPerSample;
    DataFormat->WaveFormatEx.cbSize = 0;

    DataFormat->DataFormat.FormatSize = sizeof(KSDATAFORMAT) + sizeof(WAVEFORMATEX);
    DataFormat->DataFormat.Flags = 0;
    DataFormat->DataFormat.Reserved = 0;
    DataFormat->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    DataFormat->DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    DataFormat->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
    DataFormat->DataFormat.SampleSize = (DataRangeAudio->MaximumBitsPerSample / 8) * DataRangeAudio->MaximumChannels;

    return STATUS_SUCCESS;
}
