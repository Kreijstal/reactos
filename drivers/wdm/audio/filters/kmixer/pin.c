/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/wdm/audio/filters/kmixer/pin.c
 * PURPOSE:         Mixer pins: client streams in, one mixed stream out
 * PROGRAMMER:      Johannes Anderwald
 *                  Kreijstal
 */

#include "kmixer.h"

#define NDEBUG
#include <debug.h>

/* Per queued write: where its data is, captured when it arrives */
typedef struct
{
    ULONG Count;
    struct
    {
        PUCHAR Data;
        ULONG Length;
    } Chunk[ANYSIZE_ARRAY];
}KMIXER_WRITE, *PKMIXER_WRITE;

static const GUID TypeAudio = {STATIC_KSDATAFORMAT_TYPE_AUDIO};
static const GUID SpecifierWaveFormatEx = {STATIC_KSDATAFORMAT_SPECIFIER_WAVEFORMATEX};
static const GUID SubtypePcm = {STATIC_KSDATAFORMAT_SUBTYPE_PCM};
static const GUID SubtypeFloat = {STATIC_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT};
static const GUID ConnectionSet = {STATIC_KSPROPSETID_Connection};
static const GUID AudioSet = {STATIC_KSPROPSETID_Audio};

#define WRITE_DATA(Irp) (*(PKMIXER_WRITE*)&(Irp)->Tail.Overlay.DriverContext[0])
#define WRITE_SINK(Irp) (*(PKMIXER_SINK*)&(Irp)->Tail.Overlay.DriverContext[1])

/* Samples are mixed as 16-bit values held in 32 bits, without floating point */

static
LONG
FloatToSample(
    IN ULONG Bits)
{
    LONG Exponent = (Bits >> 23) & 0xFF;
    ULONG Mantissa = (Bits & 0x7FFFFF) | 0x800000;
    LONG Shift, Value;

    if (Exponent == 0)
        return 0;

    /* value * 32768 = mantissa * 2^(exponent - 150 + 15) */
    Shift = Exponent - 135;
    if (Shift >= 8)
        Value = 32768;
    else if (Shift >= 0)
        Value = (LONG)min(Mantissa << Shift, 32768);
    else if (Shift > -32)
        Value = (LONG)min(Mantissa >> -Shift, 32768);
    else
        Value = 0;

    if (Bits & 0x80000000)
        return -Value;
    return min(Value, 32767);
}

static
LONG
DecodeSample(
    IN PKMIXER_SINK Sink,
    IN PUCHAR Data)
{
    if (Sink->Float)
        return FloatToSample(*(PULONG)Data);

    switch (Sink->ContainerBytes)
    {
        case 1:
            return ((LONG)Data[0] - 128) << 8;
        case 2:
            return *(PSHORT)Data;
        case 3:
            return (LONG)(CHAR)Data[2] << 8 | Data[1];
        default:
            return *(PLONG)Data >> 16;
    }
}

static
VOID
FreeWrite(
    IN PIRP Irp,
    IN NTSTATUS Status)
{
    PKMIXER_WRITE Write = WRITE_DATA(Irp);
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    ExFreePoolWithTag(Write, TAG_KMIXER);
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = NT_SUCCESS(Status) ? IoStack->Parameters.DeviceIoControl.OutputBufferLength : 0;
    IoCompleteRequest(Irp, NT_SUCCESS(Status) ? IO_SOUND_INCREMENT : IO_NO_INCREMENT);
}

static
VOID
CompleteWrites(
    IN PLIST_ENTRY List,
    IN NTSTATUS Status)
{
    PIRP Irp;

    while (!IsListEmpty(List))
    {
        Irp = CONTAINING_RECORD(RemoveHeadList(List), IRP, Tail.Overlay.ListEntry);
        FreeWrite(Irp, Status);
    }
}

/*
 * Take every queued write the cancel machinery does not own yet. Called
 * with the filter lock held.
 */
static
VOID
TakeWrites(
    IN PKMIXER_SINK Sink,
    OUT PLIST_ENTRY List)
{
    PLIST_ENTRY Entry, Next;
    PIRP Irp;

    for (Entry = Sink->IrpList.Flink; Entry != &Sink->IrpList; Entry = Next)
    {
        Next = Entry->Flink;
        Irp = CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);
        if (IoSetCancelRoutine(Irp, NULL))
        {
            RemoveEntryList(Entry);
            InsertTailList(List, Entry);
        }
    }
    Sink->Chunk = 0;
    Sink->Offset = 0;
    Sink->BytesQueued = Sink->BytesConsumed;
}

VOID
NTAPI
SinkCancelRoutine(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PKMIXER_SINK Sink = WRITE_SINK(Irp);
    PKMIXER_WRITE Write = WRITE_DATA(Irp);
    ULONG Index, Unplayed = 0;
    KIRQL OldLevel;

    IoReleaseCancelSpinLock(Irp->CancelIrql);

    KeAcquireSpinLock(&Sink->Filter->Lock, &OldLevel);
    for (Index = 0; Index < Write->Count; Index++)
        Unplayed += Write->Chunk[Index].Length;
    if (Sink->IrpList.Flink == &Irp->Tail.Overlay.ListEntry)
    {
        /* it was being played */
        for (Index = 0; Index < Sink->Chunk && Index < Write->Count; Index++)
            Unplayed -= Write->Chunk[Index].Length;
        Unplayed -= min(Sink->Offset, Unplayed);
        Sink->Chunk = 0;
        Sink->Offset = 0;
    }
    Sink->BytesQueued -= min(Unplayed, Sink->BytesQueued - Sink->BytesConsumed);
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
    KeReleaseSpinLock(&Sink->Filter->Lock, OldLevel);

    FreeWrite(Irp, STATUS_CANCELLED);
}

/*
 * Read the next frame of a stream as a stereo pair, completing the writes
 * it used up. Called with the filter lock held.
 */
static
BOOLEAN
SinkReadFrame(
    IN PKMIXER_SINK Sink,
    OUT LONG Frame[2],
    IN OUT PLIST_ENTRY Done)
{
    PKMIXER_WRITE Write;
    PUCHAR Data;
    PIRP Irp;

    for (;;)
    {
        if (IsListEmpty(&Sink->IrpList))
            return FALSE;

        Irp = CONTAINING_RECORD(Sink->IrpList.Flink, IRP, Tail.Overlay.ListEntry);
        Write = WRITE_DATA(Irp);

        if (Sink->Chunk >= Write->Count)
        {
            /* played out; if it is being cancelled, its cancel routine has it */
            if (!IoSetCancelRoutine(Irp, NULL))
                return FALSE;
            RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
            InsertTailList(Done, &Irp->Tail.Overlay.ListEntry);
            Sink->Chunk = 0;
            Sink->Offset = 0;
            continue;
        }

        if (Sink->Offset + Sink->BlockAlign > Write->Chunk[Sink->Chunk].Length)
        {
            /* a partial frame at the end of a buffer is dropped */
            Sink->BytesConsumed += Write->Chunk[Sink->Chunk].Length - Sink->Offset;
            Sink->Chunk++;
            Sink->Offset = 0;
            continue;
        }

        Data = Write->Chunk[Sink->Chunk].Data + Sink->Offset;
        Frame[0] = DecodeSample(Sink, Data);
        Frame[1] = Sink->Channels > 1 ? DecodeSample(Sink, Data + Sink->ContainerBytes) : Frame[0];
        Sink->Offset += Sink->BlockAlign;
        Sink->BytesConsumed += Sink->BlockAlign;
        return TRUE;
    }
}

/* Produce one frame at the mix rate, interpolating linearly */
static
BOOLEAN
SinkMixFrame(
    IN PKMIXER_SINK Sink,
    OUT LONG Frame[2],
    IN OUT PLIST_ENTRY Done)
{
    LONG Next[2];

    while (Sink->Frac >= 0x10000)
    {
        if (!SinkReadFrame(Sink, Next, Done))
            return FALSE;
        Sink->Prev[0] = Sink->Cur[0];
        Sink->Prev[1] = Sink->Cur[1];
        Sink->Cur[0] = Next[0];
        Sink->Cur[1] = Next[1];
        Sink->Frac -= 0x10000;
    }

    Frame[0] = Sink->Prev[0] + (LONG)(((LONGLONG)(Sink->Cur[0] - Sink->Prev[0]) * (LONG)Sink->Frac) >> 16);
    Frame[1] = Sink->Prev[1] + (LONG)(((LONGLONG)(Sink->Cur[1] - Sink->Prev[1]) * (LONG)Sink->Frac) >> 16);
    Sink->Frac += Sink->Step;
    return TRUE;
}

static
VOID
SinkRestart(
    IN PKMIXER_SINK Sink)
{
    /* read two frames before the first output frame */
    Sink->Frac = 0x20000;
    Sink->Prev[0] = Sink->Prev[1] = 0;
    Sink->Cur[0] = Sink->Cur[1] = 0;
}

/* Mix one period of every running stream. Called with the filter lock held. */
static
BOOLEAN
MixPeriod(
    IN PKMIXER_SOURCE Source,
    OUT PSHORT Buffer,
    IN OUT PLIST_ENTRY Done)
{
    PKMIXER_FILTER Filter = Source->Filter;
    PLONG Accumulator = Source->Accumulator;
    PLIST_ENTRY Entry;
    PKMIXER_SINK Sink;
    BOOLEAN Running = FALSE;
    LONG Frame[2];
    ULONG Index;

    RtlZeroMemory(Accumulator, Source->Frames * 2 * sizeof(LONG));

    for (Entry = Filter->SinkList.Flink; Entry != &Filter->SinkList; Entry = Entry->Flink)
    {
        Sink = CONTAINING_RECORD(Entry, KMIXER_SINK, Entry);
        if (Sink->State != KSSTATE_RUN)
            continue;

        Running = TRUE;
        for (Index = 0; Index < Source->Frames; Index++)
        {
            /* a starved stream is silent for the rest of the period */
            if (!SinkMixFrame(Sink, Frame, Done))
                break;
            Accumulator[Index * 2] += Frame[0];
            Accumulator[Index * 2 + 1] += Frame[1];
        }
    }

    for (Index = 0; Index < Source->Frames * 2; Index++)
        Buffer[Index] = (SHORT)max(-32768, min(32767, Accumulator[Index]));

    return Running;
}

static
NTSTATUS
SetDeviceState(
    IN PKMIXER_SOURCE Source,
    IN KSSTATE State)
{
    KSPROPERTY Property;
    KSSTATE Next;
    ULONG BytesReturned;
    NTSTATUS Status = STATUS_SUCCESS;

    Property.Set = ConnectionSet;
    Property.Id = KSPROPERTY_CONNECTION_STATE;
    Property.Flags = KSPROPERTY_TYPE_SET;

    /* go through each state in between */
    while (Source->DeviceState != State)
    {
        Next = Source->DeviceState < State ? Source->DeviceState + 1 : Source->DeviceState - 1;
        Status = KsSynchronousIoControlDevice(Source->DevicePin, KernelMode, IOCTL_KS_PROPERTY,
                                              &Property, sizeof(Property), &Next, sizeof(Next), &BytesReturned);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Setting the device pin to state %u failed with %x\n", Next, Status);
            break;
        }
        Source->DeviceState = Next;
    }
    return Status;
}

NTSTATUS
NTAPI
SlotCompletion(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    IN PVOID Context)
{
    PKMIXER_SLOT Slot = (PKMIXER_SLOT)Context;
    PKMIXER_SOURCE Source = Slot->Source;

    MmUnlockPages(Irp->MdlAddress);
    IoFreeMdl(Irp->MdlAddress);
    IoFreeIrp(Irp);

    Slot->Busy = FALSE;
    InterlockedDecrement(&Source->InFlight);
    KeSetEvent(&Source->Wake, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

/* Write a mixed period to the device pin, as wdmaud writes a client buffer */
static
VOID
SubmitSlot(
    IN PKMIXER_SOURCE Source,
    IN PKMIXER_SLOT Slot)
{
    PDEVICE_OBJECT DeviceObject = IoGetRelatedDeviceObject(Source->DevicePin);
    ULONG Length = Source->Frames * 2 * sizeof(SHORT);
    PIO_STACK_LOCATION IoStack;
    PMDL Mdl;
    PIRP Irp;

    /* lock it as wdmaud locks a client buffer: the device pin maps and unmaps it */
    Mdl = IoAllocateMdl(Slot->Buffer, Length, FALSE, FALSE, NULL);
    if (!Mdl)
        return;
    _SEH2_TRY
    {
        MmProbeAndLockPages(Mdl, KernelMode, IoReadAccess);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        IoFreeMdl(Mdl);
        _SEH2_YIELD(return);
    }
    _SEH2_END;

    Irp = IoAllocateIrp(DeviceObject->StackSize, FALSE);
    if (!Irp)
    {
        MmUnlockPages(Mdl);
        IoFreeMdl(Mdl);
        return;
    }

    RtlZeroMemory(&Slot->Header, sizeof(KSSTREAM_HEADER));
    Slot->Header.Size = sizeof(KSSTREAM_HEADER);
    Slot->Header.PresentationTime.Numerator = 1;
    Slot->Header.PresentationTime.Denominator = 1;
    Slot->Header.Data = Slot->Buffer;
    Slot->Header.FrameExtent = Length;
    Slot->Header.DataUsed = Length;

    Irp->RequestorMode = KernelMode;
    Irp->UserBuffer = &Slot->Header;
    Irp->AssociatedIrp.SystemBuffer = &Slot->Header;
    Irp->MdlAddress = Mdl;
    Irp->Tail.Overlay.OriginalFileObject = Source->DevicePin;

    IoStack = IoGetNextIrpStackLocation(Irp);
    IoStack->MajorFunction = IRP_MJ_DEVICE_CONTROL;
    IoStack->FileObject = Source->DevicePin;
    IoStack->Parameters.DeviceIoControl.IoControlCode = IOCTL_KS_WRITE_STREAM;
    IoStack->Parameters.DeviceIoControl.OutputBufferLength = sizeof(KSSTREAM_HEADER);
    IoStack->Parameters.DeviceIoControl.InputBufferLength = 0;
    IoSetCompletionRoutine(Irp, SlotCompletion, Slot, TRUE, TRUE, TRUE);

    Slot->Busy = TRUE;
    InterlockedIncrement(&Source->InFlight);
    IoCallDriver(DeviceObject, Irp);
}

/* Keeps the device pin fed while any stream runs; the device's pace clocks it */
VOID
NTAPI
MixerThread(
    IN PVOID Context)
{
    PKMIXER_SOURCE Source = (PKMIXER_SOURCE)Context;
    PKMIXER_FILTER Filter = Source->Filter;
    LARGE_INTEGER Timeout;
    LIST_ENTRY Done;
    BOOLEAN Running;
    KIRQL OldLevel;
    ULONG Index;

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    Timeout.QuadPart = -10000LL * KMIXER_PERIOD_MS;

    while (!Source->Stop)
    {
        /* completions and new writes wake it; it sleeps while nothing plays */
        KeWaitForSingleObject(&Source->Wake, Executive, KernelMode, FALSE,
                              Source->DeviceState == KSSTATE_RUN ? &Timeout : NULL);

        Running = FALSE;
        for (Index = 0; Index < KMIXER_SLOTS && !Source->Stop; Index++)
        {
            if (Source->Slots[Index].Busy)
                continue;

            InitializeListHead(&Done);
            KeAcquireSpinLock(&Filter->Lock, &OldLevel);
            Running = MixPeriod(Source, Source->Slots[Index].Buffer, &Done);
            KeReleaseSpinLock(&Filter->Lock, OldLevel);
            CompleteWrites(&Done, STATUS_SUCCESS);

            if (!Running)
                break;
            if (Source->DeviceState != KSSTATE_RUN && !NT_SUCCESS(SetDeviceState(Source, KSSTATE_RUN)))
                break;
            SubmitSlot(Source, &Source->Slots[Index]);
        }

        /* nothing plays: let the device pin rest once it played out */
        if (!Running && Source->InFlight == 0 && Source->DeviceState == KSSTATE_RUN)
            SetDeviceState(Source, KSSTATE_PAUSE);
    }

    /* stopping the device pin cancels what it still holds */
    SetDeviceState(Source, KSSTATE_STOP);
    while (Source->InFlight)
        KeWaitForSingleObject(&Source->Wake, Executive, KernelMode, FALSE, &Timeout);

    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
VOID
WakeSource(
    IN PKMIXER_FILTER Filter)
{
    KIRQL OldLevel;

    KeAcquireSpinLock(&Filter->Lock, &OldLevel);
    if (Filter->Source)
        KeSetEvent(&Filter->Source->Wake, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&Filter->Lock, OldLevel);
}

/* Sink properties */

NTSTATUS
NTAPI
SinkGetState(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PKMIXER_SINK Sink = (PKMIXER_SINK)IoGetCurrentIrpStackLocation(Irp)->FileObject->FsContext;

    *(PKSSTATE)Data = Sink->State;
    Irp->IoStatus.Information = sizeof(KSSTATE);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
SinkSetState(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PKMIXER_SINK Sink = (PKMIXER_SINK)IoGetCurrentIrpStackLocation(Irp)->FileObject->FsContext;
    KSSTATE State = *(PKSSTATE)Data;
    LIST_ENTRY Cancelled;
    KIRQL OldLevel;

    if (State > KSSTATE_RUN)
        return STATUS_INVALID_PARAMETER;

    InitializeListHead(&Cancelled);
    KeAcquireSpinLock(&Sink->Filter->Lock, &OldLevel);
    Sink->State = State;
    if (State == KSSTATE_STOP)
    {
        /* a stopped stream starts over */
        TakeWrites(Sink, &Cancelled);
        Sink->BytesQueued = Sink->BytesConsumed = 0;
        SinkRestart(Sink);
    }
    KeReleaseSpinLock(&Sink->Filter->Lock, OldLevel);
    CompleteWrites(&Cancelled, STATUS_CANCELLED);

    if (State == KSSTATE_RUN)
        WakeSource(Sink->Filter);

    Irp->IoStatus.Information = sizeof(KSSTATE);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
SinkGetFraming(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PKMIXER_SINK Sink = (PKMIXER_SINK)IoGetCurrentIrpStackLocation(Irp)->FileObject->FsContext;
    PKSALLOCATOR_FRAMING Framing = (PKSALLOCATOR_FRAMING)Data;

    RtlZeroMemory(Framing, sizeof(KSALLOCATOR_FRAMING));
    Framing->OptionsFlags = KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY;
    Framing->PoolType = NonPagedPool;
    Framing->Frames = KMIXER_SLOTS * 2;
    Framing->FrameSize = max(Sink->BlockAlign, Sink->AvgBytesPerSec / (1000 / KMIXER_PERIOD_MS) / Sink->BlockAlign * Sink->BlockAlign);
    Framing->FileAlignment = FILE_BYTE_ALIGNMENT;
    Irp->IoStatus.Information = sizeof(KSALLOCATOR_FRAMING);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
SinkGetPosition(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PKMIXER_SINK Sink = (PKMIXER_SINK)IoGetCurrentIrpStackLocation(Irp)->FileObject->FsContext;
    PKSAUDIO_POSITION Position = (PKSAUDIO_POSITION)Data;
    KIRQL OldLevel;

    KeAcquireSpinLock(&Sink->Filter->Lock, &OldLevel);
    Position->PlayOffset = Sink->BytesConsumed;
    Position->WriteOffset = Sink->BytesQueued;
    KeReleaseSpinLock(&Sink->Filter->Lock, OldLevel);

    Irp->IoStatus.Information = sizeof(KSAUDIO_POSITION);
    return STATUS_SUCCESS;
}

static const KSPROPERTY_ITEM SinkConnectionItems[] =
{
    DEFINE_KSPROPERTY_ITEM(KSPROPERTY_CONNECTION_STATE, SinkGetState, sizeof(KSPROPERTY), sizeof(KSSTATE),
                           SinkSetState, NULL, 0, NULL, NULL, 0),
    DEFINE_KSPROPERTY_ITEM(KSPROPERTY_CONNECTION_ALLOCATORFRAMING, SinkGetFraming, sizeof(KSPROPERTY),
                           sizeof(KSALLOCATOR_FRAMING), NULL, NULL, 0, NULL, NULL, 0),
};

static const KSPROPERTY_ITEM SinkAudioItems[] =
{
    DEFINE_KSPROPERTY_ITEM(KSPROPERTY_AUDIO_POSITION, SinkGetPosition, sizeof(KSPROPERTY), sizeof(KSAUDIO_POSITION),
                           NULL, NULL, 0, NULL, NULL, 0),
};

static const KSPROPERTY_SET SinkPropertySets[] =
{
    { &ConnectionSet, RTL_NUMBER_OF_V1(SinkConnectionItems), SinkConnectionItems, 0, NULL },
    { &AudioSet, RTL_NUMBER_OF_V1(SinkAudioItems), SinkAudioItems, 0, NULL },
};

/* Queue a client buffer; the mixer completes it once it is mixed */
static
NTSTATUS
SinkWrite(
    IN PKMIXER_SINK Sink,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PKSSTREAM_HEADER Header;
    PKMIXER_WRITE Write;
    ULONG Length, Count, Index;
    ULONGLONG Bytes = 0;
    KIRQL OldLevel;
    NTSTATUS Status;
    PMDL Mdl;

    Status = KsProbeStreamIrp(Irp, KSSTREAM_WRITE | KSPROBE_ALLOCATEMDL | KSPROBE_PROBEANDLOCK | KSPROBE_SYSTEMADDRESS, 0);
    if (!NT_SUCCESS(Status))
        return Status;

    /* count the headers */
    Header = (PKSSTREAM_HEADER)Irp->AssociatedIrp.SystemBuffer;
    Length = IoStack->Parameters.DeviceIoControl.OutputBufferLength;
    for (Count = 0; Length >= sizeof(KSSTREAM_HEADER) && Header->Size >= sizeof(KSSTREAM_HEADER) && Header->Size <= Length; Count++)
    {
        Length -= Header->Size;
        Header = (PKSSTREAM_HEADER)((ULONG_PTR)Header + Header->Size);
    }
    if (!Count)
        return STATUS_INVALID_BUFFER_SIZE;

    Write = ExAllocatePoolZero(NonPagedPool, FIELD_OFFSET(KMIXER_WRITE, Chunk[Count]), TAG_KMIXER);
    if (!Write)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* the headers may be in the caller's address space; keep what the mixer needs */
    Header = (PKSSTREAM_HEADER)Irp->AssociatedIrp.SystemBuffer;
    Mdl = Irp->MdlAddress;
    for (Index = 0; Index < Count && Mdl; Index++)
    {
        Write->Chunk[Index].Data = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
        if (!Write->Chunk[Index].Data)
        {
            ExFreePoolWithTag(Write, TAG_KMIXER);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        Write->Chunk[Index].Length = min(Header->DataUsed, MmGetMdlByteCount(Mdl));
        Bytes += Write->Chunk[Index].Length;
        Header = (PKSSTREAM_HEADER)((ULONG_PTR)Header + Header->Size);
        Mdl = Mdl->Next;
    }
    Write->Count = Index;

    WRITE_DATA(Irp) = Write;
    WRITE_SINK(Irp) = Sink;
    IoMarkIrpPending(Irp);

    KeAcquireSpinLock(&Sink->Filter->Lock, &OldLevel);
    InsertTailList(&Sink->IrpList, &Irp->Tail.Overlay.ListEntry);
    Sink->BytesQueued += Bytes;
    IoSetCancelRoutine(Irp, SinkCancelRoutine);
    if (Irp->Cancel && IoSetCancelRoutine(Irp, NULL))
    {
        RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
        Sink->BytesQueued -= Bytes;
        KeReleaseSpinLock(&Sink->Filter->Lock, OldLevel);
        FreeWrite(Irp, STATUS_CANCELLED);
        return STATUS_PENDING;
    }
    KeReleaseSpinLock(&Sink->Filter->Lock, OldLevel);

    WakeSource(Sink->Filter);
    return STATUS_PENDING;
}

static
NTSTATUS
SinkReset(
    IN PKMIXER_SINK Sink,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    KSRESET Reset;
    LIST_ENTRY Cancelled;
    KIRQL OldLevel;

    if (IoStack->Parameters.DeviceIoControl.InputBufferLength < sizeof(KSRESET))
        return STATUS_INVALID_BUFFER_SIZE;

    _SEH2_TRY
    {
        if (Irp->RequestorMode == UserMode)
            ProbeForRead(IoStack->Parameters.DeviceIoControl.Type3InputBuffer, sizeof(KSRESET), sizeof(UCHAR));
        Reset = *(KSRESET*)IoStack->Parameters.DeviceIoControl.Type3InputBuffer;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    if (Reset == KSRESET_BEGIN)
    {
        InitializeListHead(&Cancelled);
        KeAcquireSpinLock(&Sink->Filter->Lock, &OldLevel);
        TakeWrites(Sink, &Cancelled);
        KeReleaseSpinLock(&Sink->Filter->Lock, OldLevel);
        CompleteWrites(&Cancelled, STATUS_CANCELLED);
    }
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
Sink_fnDeviceIoControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PKMIXER_SINK Sink = (PKMIXER_SINK)IoStack->FileObject->FsContext;
    NTSTATUS Status;

    switch (IoStack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_KS_WRITE_STREAM:
            Status = SinkWrite(Sink, Irp);
            if (Status == STATUS_PENDING)
                return Status;
            break;
        case IOCTL_KS_PROPERTY:
            Status = KsPropertyHandler(Irp, ARRAYSIZE(SinkPropertySets), SinkPropertySets);
            break;
        case IOCTL_KS_RESET_STATE:
            Status = SinkReset(Sink, Irp);
            break;
        default:
            Status = STATUS_INVALID_DEVICE_REQUEST;
            break;
    }

    if (!NT_SUCCESS(Status))
        Irp->IoStatus.Information = 0;
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

NTSTATUS
NTAPI
Sink_fnClose(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    PKMIXER_SINK Sink = (PKMIXER_SINK)IoGetCurrentIrpStackLocation(Irp)->FileObject->FsContext;
    LIST_ENTRY Cancelled;
    KIRQL OldLevel;

    DPRINT1("MIXDBG sink close %p\n", Sink);
    InitializeListHead(&Cancelled);
    KeAcquireSpinLock(&Sink->Filter->Lock, &OldLevel);
    RemoveEntryList(&Sink->Entry);
    TakeWrites(Sink, &Cancelled);
    KeReleaseSpinLock(&Sink->Filter->Lock, OldLevel);
    CompleteWrites(&Cancelled, STATUS_CANCELLED);

    /* writes reach the pin through a file holding it open, so none is left */
    ASSERT(IsListEmpty(&Sink->IrpList));

    ObDereferenceObject(Sink->FilterFileObject);
    KsFreeObjectHeader(Sink->ObjectHeader);
    ExFreePoolWithTag(Sink, TAG_KMIXER);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
Source_fnDeviceIoControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
}

NTSTATUS
NTAPI
Source_fnClose(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    PKMIXER_SOURCE Source = (PKMIXER_SOURCE)IoGetCurrentIrpStackLocation(Irp)->FileObject->FsContext;
    ULONG Index;
    KIRQL OldLevel;

    DPRINT1("MIXDBG source close %p\n", Source);
    InterlockedExchange(&Source->Stop, TRUE);
    KeSetEvent(&Source->Wake, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(Source->Thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(Source->Thread);

    KeAcquireSpinLock(&Source->Filter->Lock, &OldLevel);
    Source->Filter->Source = NULL;
    KeReleaseSpinLock(&Source->Filter->Lock, OldLevel);

    for (Index = 0; Index < KMIXER_SLOTS; Index++)
        ExFreePoolWithTag(Source->Slots[Index].Buffer, TAG_KMIXER);
    ExFreePoolWithTag(Source->Accumulator, TAG_KMIXER);
    ObDereferenceObject(Source->DevicePin);
    ObDereferenceObject(Source->FilterFileObject);
    KsFreeObjectHeader(Source->ObjectHeader);
    ExFreePoolWithTag(Source, TAG_KMIXER);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static KSDISPATCH_TABLE SinkTable =
{
    Sink_fnDeviceIoControl,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    Sink_fnClose,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    KsDispatchFastIoDeviceControlFailure,
    KsDispatchFastReadFailure,
    KsDispatchFastWriteFailure,
};

static KSDISPATCH_TABLE SourceTable =
{
    Source_fnDeviceIoControl,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    Source_fnClose,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    KsDispatchFastIoDeviceControlFailure,
    KsDispatchFastReadFailure,
    KsDispatchFastWriteFailure,
};

/* The connect request follows the pin object class in the file name */
static
NTSTATUS
GetConnectRequest(
    IN PIRP Irp,
    OUT PKSPIN_CONNECT *Connect,
    OUT PKSDATAFORMAT_WAVEFORMATEX *Format)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    ULONG ObjectLength = (ULONG)(wcslen(KSSTRING_Pin) + 1) * sizeof(WCHAR);
    PKSDATAFORMAT_WAVEFORMATEX WaveFormat;
    ULONG Length;

    if (IoStack->FileObject->FileName.Length < ObjectLength + sizeof(KSPIN_CONNECT) + sizeof(KSDATAFORMAT_WAVEFORMATEX))
        return STATUS_INVALID_PARAMETER;

    Length = IoStack->FileObject->FileName.Length - ObjectLength;
    *Connect = (PKSPIN_CONNECT)((PUCHAR)IoStack->FileObject->FileName.Buffer + ObjectLength);
    WaveFormat = (PKSDATAFORMAT_WAVEFORMATEX)(*Connect + 1);

    if (WaveFormat->DataFormat.FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEX) ||
        WaveFormat->DataFormat.FormatSize > Length - sizeof(KSPIN_CONNECT) ||
        !IsEqualGUIDAligned(&WaveFormat->DataFormat.MajorFormat, &TypeAudio) ||
        !IsEqualGUIDAligned(&WaveFormat->DataFormat.Specifier, &SpecifierWaveFormatEx))
    {
        return STATUS_NO_MATCH;
    }

    *Format = WaveFormat;
    return STATUS_SUCCESS;
}

static
NTSTATUS
CreateSink(
    IN PKMIXER_FILTER Filter,
    IN PIRP Irp,
    IN PWAVEFORMATEX Format)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PWAVEFORMATEXTENSIBLE Extensible = (PWAVEFORMATEXTENSIBLE)Format;
    PKMIXER_SINK Sink;
    PKMIXER_SOURCE Source;
    BOOLEAN Float, Pcm;
    ULONG ContainerBytes;
    KIRQL OldLevel;
    NTSTATUS Status;

    Pcm = Format->wFormatTag == WAVE_FORMAT_PCM;
    Float = Format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (Format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && Format->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
    {
        Pcm = IsEqualGUIDAligned(&Extensible->SubFormat, &SubtypePcm);
        Float = IsEqualGUIDAligned(&Extensible->SubFormat, &SubtypeFloat);
    }

    if (!Format->nChannels || !Format->nSamplesPerSec || !Format->nBlockAlign ||
        Format->nBlockAlign % Format->nChannels)
    {
        return STATUS_NO_MATCH;
    }
    ContainerBytes = Format->nBlockAlign / Format->nChannels;
    if (!(Pcm && ContainerBytes >= 1 && ContainerBytes <= 4) && !(Float && ContainerBytes == 4))
        return STATUS_NO_MATCH;

    Sink = ExAllocatePoolZero(NonPagedPool, sizeof(KMIXER_SINK), TAG_KMIXER);
    if (!Sink)
        return STATUS_INSUFFICIENT_RESOURCES;

    Sink->Filter = Filter;
    Sink->SampleRate = Format->nSamplesPerSec;
    Sink->Channels = Format->nChannels;
    Sink->BlockAlign = Format->nBlockAlign;
    Sink->ContainerBytes = ContainerBytes;
    Sink->Float = Float;
    Sink->AvgBytesPerSec = Format->nSamplesPerSec * Format->nBlockAlign;
    Sink->State = KSSTATE_STOP;
    InitializeListHead(&Sink->IrpList);
    SinkRestart(Sink);

    Status = KsAllocateObjectHeader(&Sink->ObjectHeader, 0, NULL, Irp, &SinkTable);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Sink, TAG_KMIXER);
        return Status;
    }

    Sink->FilterFileObject = IoStack->FileObject->RelatedFileObject;
    ObReferenceObject(Sink->FilterFileObject);
    IoStack->FileObject->FsContext = Sink;

    KeAcquireSpinLock(&Filter->Lock, &OldLevel);
    Source = Filter->Source;
    Sink->Step = Source ? (ULONG)(((ULONGLONG)Sink->SampleRate << 16) / Source->SampleRate) : 0x10000;
    InsertTailList(&Filter->SinkList, &Sink->Entry);
    KeReleaseSpinLock(&Filter->Lock, OldLevel);
    return STATUS_SUCCESS;
}

static
NTSTATUS
CreateSource(
    IN PKMIXER_FILTER Filter,
    IN PIRP Irp,
    IN PKSPIN_CONNECT Connect,
    IN PWAVEFORMATEX Format)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PKMIXER_SOURCE Source;
    PLIST_ENTRY Entry;
    PKMIXER_SINK Sink;
    HANDLE Thread;
    KIRQL OldLevel;
    NTSTATUS Status;
    ULONG Index;

    /* it mixes to 16-bit stereo and writes it to the pin it connects to */
    if (Format->wFormatTag != WAVE_FORMAT_PCM || Format->nChannels != 2 || Format->wBitsPerSample != 16 ||
        Format->nSamplesPerSec < 1000 || !Connect->PinToHandle)
    {
        return STATUS_NO_MATCH;
    }
    if (Filter->Source)
        return STATUS_TOO_MANY_NODES;

    Source = ExAllocatePoolZero(NonPagedPool, sizeof(KMIXER_SOURCE), TAG_KMIXER);
    if (!Source)
        return STATUS_INSUFFICIENT_RESOURCES;

    Source->Filter = Filter;
    Source->SampleRate = Format->nSamplesPerSec;
    Source->Frames = Format->nSamplesPerSec / (1000 / KMIXER_PERIOD_MS);
    Source->DeviceState = KSSTATE_STOP;
    KeInitializeEvent(&Source->Wake, SynchronizationEvent, FALSE);

    Status = ObReferenceObjectByHandle(Connect->PinToHandle, GENERIC_WRITE, *IoFileObjectType, KernelMode,
                                       (PVOID*)&Source->DevicePin, NULL);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Source, TAG_KMIXER);
        return Status;
    }

    Status = STATUS_INSUFFICIENT_RESOURCES;
    Source->Accumulator = ExAllocatePoolZero(NonPagedPool, Source->Frames * 2 * sizeof(LONG), TAG_KMIXER);
    if (!Source->Accumulator)
        goto cleanup;
    for (Index = 0; Index < KMIXER_SLOTS; Index++)
    {
        Source->Slots[Index].Source = Source;
        Source->Slots[Index].Buffer = ExAllocatePoolZero(NonPagedPool, Source->Frames * 2 * sizeof(SHORT), TAG_KMIXER);
        if (!Source->Slots[Index].Buffer)
            goto cleanup;
    }

    Status = KsAllocateObjectHeader(&Source->ObjectHeader, 0, NULL, Irp, &SourceTable);
    if (!NT_SUCCESS(Status))
        goto cleanup;

    Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, MixerThread, Source);
    if (NT_SUCCESS(Status))
    {
        Status = ObReferenceObjectByHandle(Thread, SYNCHRONIZE, *PsThreadType, KernelMode, &Source->Thread, NULL);
        ZwClose(Thread);
    }
    if (!NT_SUCCESS(Status))
    {
        KsFreeObjectHeader(Source->ObjectHeader);
        goto cleanup;
    }

    Source->FilterFileObject = IoStack->FileObject->RelatedFileObject;
    ObReferenceObject(Source->FilterFileObject);
    IoStack->FileObject->FsContext = Source;

    KeAcquireSpinLock(&Filter->Lock, &OldLevel);
    Filter->Source = Source;
    for (Entry = Filter->SinkList.Flink; Entry != &Filter->SinkList; Entry = Entry->Flink)
    {
        Sink = CONTAINING_RECORD(Entry, KMIXER_SINK, Entry);
        Sink->Step = (ULONG)(((ULONGLONG)Sink->SampleRate << 16) / Source->SampleRate);
    }
    KeReleaseSpinLock(&Filter->Lock, OldLevel);
    return STATUS_SUCCESS;

cleanup:
    for (Index = 0; Index < KMIXER_SLOTS; Index++)
    {
        if (Source->Slots[Index].Buffer)
            ExFreePoolWithTag(Source->Slots[Index].Buffer, TAG_KMIXER);
    }
    if (Source->Accumulator)
        ExFreePoolWithTag(Source->Accumulator, TAG_KMIXER);
    ObDereferenceObject(Source->DevicePin);
    ExFreePoolWithTag(Source, TAG_KMIXER);
    return Status;
}

NTSTATUS
CreatePin(
    IN PKMIXER_FILTER Filter,
    IN PIRP Irp)
{
    PKSDATAFORMAT_WAVEFORMATEX Format;
    PKSPIN_CONNECT Connect;
    NTSTATUS Status;

    Status = GetConnectRequest(Irp, &Connect, &Format);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Connect->PinId == KMIXER_SINK_PIN)
        return CreateSink(Filter, Irp, &Format->WaveFormatEx);
    if (Connect->PinId == KMIXER_SOURCE_PIN)
        return CreateSource(Filter, Irp, Connect, &Format->WaveFormatEx);
    return STATUS_INVALID_PARAMETER;
}
