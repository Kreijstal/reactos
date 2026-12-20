/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/wdm/audio/sysaudio/deviface.c
 * PURPOSE:         System Audio graph builder
 * PROGRAMMER:      Johannes Anderwald
 */

#include "sysaudio.h"

#define NDEBUG
#include <debug.h>

NTSTATUS
NTAPI
Pin_fnDeviceIoControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    PDISPATCH_CONTEXT Context;
    NTSTATUS Status;
    PFILE_OBJECT FileObject = NULL;
    PIO_STACK_LOCATION IoStack;

    DPRINT("Pin_fnDeviceIoControl called DeviceObject %p Irp %p\n", DeviceObject, Irp);

    /* Get current stack location */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* The dispatch context is stored in the FsContext member */
    Context = (PDISPATCH_CONTEXT)IoStack->FileObject->FsContext;

    /* Sanity check */
    ASSERT(Context);

    /* acquire real pin file object */
    Status = ObReferenceObjectByHandle(Context->Handle, GENERIC_WRITE, *IoFileObjectType, KernelMode, (PVOID*)&FileObject, NULL);
    if (!NT_SUCCESS(Status))
    {
        Irp->IoStatus.Information = 0;
        Irp->IoStatus.Status = Status;
        /* Complete the irp */
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    /*
     * Pass the request itself on: the pin probes its buffers against the
     * mode of whoever sent it, and a stream write completes when it played,
     * not while this thread waits for it.
     */
    IoSkipCurrentIrpStackLocation(Irp);
    IoGetNextIrpStackLocation(Irp)->FileObject = FileObject;
    Status = IoCallDriver(IoGetRelatedDeviceObject(FileObject), Irp);

    /* the pin handle keeps the file object alive while this pin is open */
    ObDereferenceObject(FileObject);
    return Status;
}

NTSTATUS
NTAPI
Pin_fnWrite(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    PDISPATCH_CONTEXT Context;
    PIO_STACK_LOCATION IoStack;
    PFILE_OBJECT FileObject;
    NTSTATUS Status;

    /* Get current stack location */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* The dispatch context is stored in the FsContext member */
    Context = (PDISPATCH_CONTEXT)IoStack->FileObject->FsContext;

    /* Sanity check */
    ASSERT(Context);

    /* acquire real pin file object */
    Status = ObReferenceObjectByHandle(Context->Handle, GENERIC_WRITE, *IoFileObjectType, KernelMode, (PVOID*)&FileObject, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("failed\n");
        Irp->IoStatus.Information = 0;
        Irp->IoStatus.Status = Status;
        /* Complete the irp */
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    /* skip current irp location */
    IoSkipCurrentIrpStackLocation(Irp);

    /* get next stack location */
    IoStack = IoGetNextIrpStackLocation(Irp);
    /* store file object of next device object */
    IoStack->FileObject = FileObject;
    IoStack->MajorFunction = IRP_MJ_DEVICE_CONTROL;
    //ASSERT(Irp->AssociatedIrp.SystemBuffer);

    /* now call the driver */
    Status = IoCallDriver(IoGetRelatedDeviceObject(FileObject), Irp);

    /* dereference file object */
    ObDereferenceObject(FileObject);

    return Status;

}

NTSTATUS
NTAPI
Pin_fnClose(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    PDISPATCH_CONTEXT Context;
    PIO_STACK_LOCATION IoStack;

    //DPRINT("Pin_fnClose called DeviceObject %p Irp %p\n", DeviceObject, Irp);

    /* Get current stack location */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* The dispatch context is stored in the FsContext member */
    Context = (PDISPATCH_CONTEXT)IoStack->FileObject->FsContext;

    if (Context->Handle)
    {
        ZwClose(Context->Handle);
    }

    if (Context->Graph)
    {
        ReleaseMixerGraph((PSYSAUDIODEVEXT)DeviceObject->DeviceExtension, Context->Graph);
    }

    FreeItem(Context);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static KSDISPATCH_TABLE PinTable =
{
    Pin_fnDeviceIoControl,
    KsDispatchInvalidDeviceRequest,
    Pin_fnWrite,
    KsDispatchInvalidDeviceRequest,
    Pin_fnClose,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    KsDispatchFastIoDeviceControlFailure,
    KsDispatchFastReadFailure,
    KsDispatchFastWriteFailure,
};

static
NTSTATUS
GetPinProperty(
    IN PKSAUDIO_DEVICE_ENTRY DeviceEntry,
    IN ULONG PinId,
    IN ULONG PropertyId,
    OUT PULONG Value)
{
    KSP_PIN PinRequest;
    ULONG BytesReturned;

    PinRequest.PinId = PinId;
    PinRequest.Reserved = 0;
    PinRequest.Property.Set = KSPROPSETID_Pin;
    PinRequest.Property.Flags = KSPROPERTY_TYPE_GET;
    PinRequest.Property.Id = PropertyId;
    return KsSynchronousIoControlDevice(DeviceEntry->FileObject, KernelMode, IOCTL_KS_PROPERTY, &PinRequest,
                                        sizeof(KSP_PIN), Value, sizeof(ULONG), &BytesReturned);
}

/* Streams rendered to a device pin in a wave format are mixed by kmixer */
static
BOOLEAN
IsMixedPin(
    IN PKSAUDIO_DEVICE_ENTRY DeviceEntry,
    IN PKSPIN_CONNECT Connect)
{
    PKSDATAFORMAT_WAVEFORMATEX Format = (PKSDATAFORMAT_WAVEFORMATEX)(Connect + 1);
    ULONG DataFlow, Communication;

    if (Connect->PinToHandle ||
        Format->DataFormat.FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEX) ||
        !IsEqualGUIDAligned(&Format->DataFormat.MajorFormat, &KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(&Format->DataFormat.Specifier, &KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) ||
        (Format->WaveFormatEx.wFormatTag != WAVE_FORMAT_PCM &&
         Format->WaveFormatEx.wFormatTag != WAVE_FORMAT_IEEE_FLOAT &&
         Format->WaveFormatEx.wFormatTag != WAVE_FORMAT_EXTENSIBLE))
    {
        return FALSE;
    }

    if (!NT_SUCCESS(GetPinProperty(DeviceEntry, Connect->PinId, KSPROPERTY_PIN_DATAFLOW, &DataFlow)) ||
        !NT_SUCCESS(GetPinProperty(DeviceEntry, Connect->PinId, KSPROPERTY_PIN_COMMUNICATION, &Communication)))
    {
        return FALSE;
    }
    return DataFlow == KSPIN_DATAFLOW_IN && (Communication & KSPIN_COMMUNICATION_SINK);
}

/* Open a kmixer instance through its interface, which has swenum create the device */
static
NTSTATUS
OpenMixer(
    OUT PHANDLE Handle,
    OUT PFILE_OBJECT *FileObject)
{
    static const GUID MixerCategory = {STATIC_KSCATEGORY_MIXER};
    UNICODE_STRING Name;
    PWSTR Links, Link;
    NTSTATUS Status;

    Status = IoGetDeviceInterfaces(&MixerCategory, NULL, 0, &Links);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = STATUS_OBJECT_NAME_NOT_FOUND;
    for (Link = Links; *Link && !NT_SUCCESS(Status); Link += wcslen(Link) + 1)
    {
        RtlInitUnicodeString(&Name, Link);
        Status = OpenDevice(&Name, Handle, FileObject);
        if (!NT_SUCCESS(Status))
            DPRINT1("Opening kmixer at %wZ failed with %x\n", &Name, Status);
    }
    ExFreePool(Links);
    return Status;
}

static
VOID
CloseMixerGraph(
    IN PMIXER_GRAPH Graph)
{
    /* the source pin stops feeding the device pin before that closes */
    if (Graph->MixerSource)
        ZwClose(Graph->MixerSource);
    if (Graph->DevicePin)
        ZwClose(Graph->DevicePin);
    if (Graph->MixerFileObject)
        ObDereferenceObject(Graph->MixerFileObject);
    if (Graph->Mixer)
        ZwClose(Graph->Mixer);
    FreeItem(Graph);
}

/* Open the device pin in the format kmixer mixes to, and kmixer in front of it */
static
NTSTATUS
OpenMixerGraph(
    IN PKSAUDIO_DEVICE_ENTRY DeviceEntry,
    IN PKSPIN_CONNECT ClientConnect,
    OUT PMIXER_GRAPH *Result)
{
    static const ULONG Rates[] = { 48000, 44100 };
    PKSDATAFORMAT_WAVEFORMATEX Format;
    PKSPIN_CONNECT Connect;
    PMIXER_GRAPH Graph;
    NTSTATUS Status;
    ULONG Index;

    Graph = AllocateItem(NonPagedPool, sizeof(MIXER_GRAPH));
    Connect = AllocateItem(NonPagedPool, sizeof(KSPIN_CONNECT) + sizeof(KSDATAFORMAT_WAVEFORMATEX));
    if (!Graph || !Connect)
    {
        if (Graph)
            FreeItem(Graph);
        if (Connect)
            FreeItem(Connect);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Graph->AudioEntry = DeviceEntry;
    Graph->PinId = ClientConnect->PinId;
    Graph->References = 1;

    /* 16-bit stereo, at the first rate the device pin takes */
    RtlMoveMemory(Connect, ClientConnect, sizeof(KSPIN_CONNECT));
    Format = (PKSDATAFORMAT_WAVEFORMATEX)(Connect + 1);
    Format->DataFormat.FormatSize = sizeof(KSDATAFORMAT_WAVEFORMATEX);
    Format->DataFormat.Flags = 0;
    Format->DataFormat.Reserved = 0;
    Format->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    Format->DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    Format->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
    Format->WaveFormatEx.wFormatTag = WAVE_FORMAT_PCM;
    Format->WaveFormatEx.nChannels = 2;
    Format->WaveFormatEx.wBitsPerSample = 16;
    Format->WaveFormatEx.nBlockAlign = 4;
    Format->WaveFormatEx.cbSize = 0;

    Status = STATUS_NO_MATCH;
    for (Index = 0; Index < ARRAYSIZE(Rates) && !NT_SUCCESS(Status); Index++)
    {
        Format->WaveFormatEx.nSamplesPerSec = Rates[Index];
        Format->WaveFormatEx.nAvgBytesPerSec = Rates[Index] * 4;
        Format->DataFormat.SampleSize = 4;
        Status = KsCreatePin(DeviceEntry->Handle, Connect, GENERIC_READ | GENERIC_WRITE, &Graph->DevicePin);
        { KSPIN_CINSTANCES I = {0}; GetPinInstanceCount(DeviceEntry, &I, Connect);
          DPRINT1("MIXDBG rate %u status %x inst %u/%u iface %x medium %x prio %x\n", Rates[Index], Status, I.CurrentCount, I.PossibleCount, Connect->Interface.Id, Connect->Medium.Id, Connect->Priority.PriorityClass); }
    }
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("The device pin %u takes no mix format: %x\n", ClientConnect->PinId, Status);
        goto cleanup;
    }

    Status = OpenMixer(&Graph->Mixer, &Graph->MixerFileObject);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Opening kmixer failed with %x\n", Status);
        goto cleanup;
    }

    /* the source pin writes to the device pin */
    Connect->PinId = 1;
    Connect->PinToHandle = Graph->DevicePin;
    Status = KsCreatePin(Graph->Mixer, Connect, GENERIC_READ | GENERIC_WRITE, &Graph->MixerSource);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Creating the kmixer source pin failed with %x\n", Status);
        goto cleanup;
    }

    FreeItem(Connect);
    DPRINT1("MIXDBG graph %p opened pin %u rate %u\n", Graph, Graph->PinId, Format->WaveFormatEx.nSamplesPerSec);
    *Result = Graph;
    return STATUS_SUCCESS;

cleanup:
    FreeItem(Connect);
    CloseMixerGraph(Graph);
    return Status;
}

VOID
ReleaseMixerGraph(
    IN PSYSAUDIODEVEXT DeviceExtension,
    IN PMIXER_GRAPH Graph)
{
    KeWaitForSingleObject(&DeviceExtension->MixerGraphLock, Executive, KernelMode, FALSE, NULL);
    DPRINT1("MIXDBG graph %p release refs %ld\n", Graph, Graph->References);
    if (InterlockedDecrement(&Graph->References) == 0)
        RemoveEntryList(&Graph->Entry);
    else
        Graph = NULL;
    KeReleaseMutex(&DeviceExtension->MixerGraphLock, FALSE);

    if (Graph)
        CloseMixerGraph(Graph);
}

/* Give the client a kmixer pin feeding the shared device pin */
static
NTSTATUS
CreateMixedPin(
    IN PKSAUDIO_DEVICE_ENTRY DeviceEntry,
    IN PKSPIN_CONNECT Connect,
    IN PDISPATCH_CONTEXT DispatchContext,
    IN PSYSAUDIODEVEXT DeviceExtension)
{
    PMIXER_GRAPH Graph = NULL;
    PLIST_ENTRY Entry;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG PinId = Connect->PinId;

    KeWaitForSingleObject(&DeviceExtension->MixerGraphLock, Executive, KernelMode, FALSE, NULL);
    for (Entry = DeviceExtension->MixerGraphList.Flink; Entry != &DeviceExtension->MixerGraphList; Entry = Entry->Flink)
    {
        Graph = CONTAINING_RECORD(Entry, MIXER_GRAPH, Entry);
        if (Graph->AudioEntry == DeviceEntry && Graph->PinId == PinId)
        {
            Graph->References++;
            break;
        }
        Graph = NULL;
    }
    if (!Graph)
    {
        Status = OpenMixerGraph(DeviceEntry, Connect, &Graph);
        if (NT_SUCCESS(Status))
            InsertTailList(&DeviceExtension->MixerGraphList, &Graph->Entry);
    }
    KeReleaseMutex(&DeviceExtension->MixerGraphLock, FALSE);

    if (!NT_SUCCESS(Status))
        return Status;

    /* the client's stream comes in on a sink pin in its own format */
    Connect->PinId = 0;
    Status = KsCreatePin(Graph->Mixer, Connect, GENERIC_READ | GENERIC_WRITE, &DispatchContext->Handle);
    Connect->PinId = PinId;
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("kmixer takes no stream in this format: %x\n", Status);
        ReleaseMixerGraph(DeviceExtension, Graph);
        return Status;
    }

    DPRINT1("MIXDBG graph %p sink %p refs %ld\n", Graph, DispatchContext->Handle, Graph->References);
    DispatchContext->Graph = Graph;
    DispatchContext->PinId = PinId;
    DispatchContext->AudioEntry = DeviceEntry;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
InstantiatePins(
    IN PKSAUDIO_DEVICE_ENTRY DeviceEntry,
    IN PKSPIN_CONNECT Connect,
    IN PDISPATCH_CONTEXT DispatchContext,
    IN PSYSAUDIODEVEXT DeviceExtension)
{
    NTSTATUS Status;
    HANDLE RealPinHandle;
    KSPIN_CINSTANCES PinInstances;

    DPRINT("InstantiatePins entered\n");

    DPRINT1("MIXDBG create pin %u mixed %u pid %p\n", Connect->PinId, IsMixedPin(DeviceEntry, Connect), PsGetCurrentProcessId());
    /* several clients render to one device pin through kmixer, as on Windows */
    if (IsMixedPin(DeviceEntry, Connect))
        return CreateMixedPin(DeviceEntry, Connect, DispatchContext, DeviceExtension);

    /* query instance count */
    Status = GetPinInstanceCount(DeviceEntry, &PinInstances, Connect);
    if (!NT_SUCCESS(Status))
    {
        /* failed to query instance count */
        return Status;
    }

    /* can be the pin be instantiated */
    if (PinInstances.PossibleCount == 0 || PinInstances.CurrentCount == PinInstances.PossibleCount)
    {
        return STATUS_UNSUCCESSFUL;
    }

    /* Let's try to create the audio irp pin */
    Status = KsCreatePin(DeviceEntry->Handle, Connect, GENERIC_READ | GENERIC_WRITE, &RealPinHandle);
    if (!NT_SUCCESS(Status))
    {
        return STATUS_UNSUCCESSFUL;
    }

    /* initialize dispatch context */
    DispatchContext->Handle = RealPinHandle;
    DispatchContext->PinId = Connect->PinId;
    DispatchContext->AudioEntry = DeviceEntry;

    DPRINT("RealPinHandle %p\n", RealPinHandle);
    return STATUS_SUCCESS;
}

NTSTATUS
GetConnectRequest(
    IN PIRP Irp,
    OUT PKSPIN_CONNECT * Result)
{
    PIO_STACK_LOCATION IoStack;
    ULONG ObjectLength, ParametersLength;
    PVOID Buffer;

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* get object class length */
    ObjectLength = (wcslen(KSSTRING_Pin) + 1) * sizeof(WCHAR);

    /* check for minium length requirement */
    if (ObjectLength  + sizeof(KSPIN_CONNECT) > IoStack->FileObject->FileName.MaximumLength)
        return STATUS_UNSUCCESSFUL;

    /* extract parameters length */
    ParametersLength = IoStack->FileObject->FileName.MaximumLength - ObjectLength;

    /* allocate buffer */
    Buffer = AllocateItem(NonPagedPool, ParametersLength);
    if (!Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* copy parameters */
    RtlMoveMemory(Buffer, &IoStack->FileObject->FileName.Buffer[ObjectLength / sizeof(WCHAR)], ParametersLength);

    /* store result */
    *Result = (PKSPIN_CONNECT)Buffer;

    return STATUS_SUCCESS;
}



NTSTATUS
NTAPI
DispatchCreateSysAudioPin(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    NTSTATUS Status = STATUS_SUCCESS;
    PIO_STACK_LOCATION IoStack;
    PKSAUDIO_DEVICE_ENTRY DeviceEntry;
    PKSPIN_CONNECT Connect;
    PDISPATCH_CONTEXT DispatchContext;

    DPRINT("DispatchCreateSysAudioPin entered\n");

    /* get current stack location */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* sanity checks */
    ASSERT(IoStack->FileObject);
    ASSERT(IoStack->FileObject->RelatedFileObject);
    ASSERT(IoStack->FileObject->RelatedFileObject->FsContext);

    /* get current attached virtual device */
    DeviceEntry = (PKSAUDIO_DEVICE_ENTRY)IoStack->FileObject->RelatedFileObject->FsContext;

    /* check for success */
    if (!NT_SUCCESS(Status))
    {
        /* failed */
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    /* get connect details */
    Status = GetConnectRequest(Irp, &Connect);

    /* check for success */
    if (!NT_SUCCESS(Status))
    {
        /* failed to obtain connect details */
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }


    /* allocate dispatch context */
    DispatchContext = AllocateItem(NonPagedPool, sizeof(DISPATCH_CONTEXT));
    if (!DispatchContext)
    {
        /* failed */
        Irp->IoStatus.Status = STATUS_INSUFFICIENT_RESOURCES;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* zero dispatch context */
    RtlZeroMemory(DispatchContext, sizeof(DISPATCH_CONTEXT));

    /* allocate object header */
    Status = KsAllocateObjectHeader(&DispatchContext->ObjectHeader, 0, NULL, Irp, &PinTable);
    if (!NT_SUCCESS(Status))
    {
        /* failed */
        FreeItem(DispatchContext);
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    /* now instantiate the pins */
    Status = InstantiatePins(DeviceEntry, Connect, DispatchContext, (PSYSAUDIODEVEXT)DeviceObject->DeviceExtension);
    FreeItem(Connect);
    if (!NT_SUCCESS(Status))
    {
        /* failed */
        KsFreeObjectHeader(DispatchContext->ObjectHeader);
        FreeItem(DispatchContext);
    }
    else
    {
        /* store dispatch context */
        IoStack->FileObject->FsContext = (PVOID)DispatchContext;
    }


    /* FIXME create items for clocks / allocators */
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}
