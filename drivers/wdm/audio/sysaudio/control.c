/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/wdm/audio/sysaudio/control.c
 * PURPOSE:         System Audio graph builder
 * PROGRAMMER:      Johannes Anderwald
 */

#include "sysaudio.h"

#define NDEBUG
#include <debug.h>

const GUID KSPROPSETID_Sysaudio                 = {0xCBE3FAA0L, 0xCC75, 0x11D0, {0xB4, 0x65, 0x00, 0x00, 0x1A, 0x18, 0x18, 0xE6}};
const GUID KSPROPSETID_Sysaudio_Pin             = {0xA3A53220L, 0xC6E4, 0x11D0, {0xB4, 0x65, 0x00, 0x00, 0x1A, 0x18, 0x18, 0xE6}};
const GUID KSPROPSETID_General                  = {0x1464EDA5L, 0x6A8F, 0x11D1, {0x9A, 0xA7, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96}};
const GUID KSPROPSETID_Pin                     = {0x8C134960L, 0x51AD, 0x11CF, {0x87, 0x8A, 0x94, 0xF8, 0x01, 0xC1, 0x00, 0x00}};
const GUID KSPROPSETID_Connection              = {0x1D58C920L, 0xAC9B, 0x11CF, {0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00}};
const GUID KSPROPSETID_Topology                 = {0x720D4AC0L, 0x7533, 0x11D0, {0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00}};
const GUID KSDATAFORMAT_TYPE_AUDIO              = {0x73647561L, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID KSDATAFORMAT_SUBTYPE_PCM             = {0x00000001L, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID KSDATAFORMAT_SPECIFIER_WAVEFORMATEX  = {0x05589f81L, 0xc356, 0x11ce, {0xbf, 0x01, 0x00, 0xaa, 0x00, 0x55, 0x59, 0x5a}};

NTSTATUS
SetIrpIoStatus(
    IN PIRP Irp,
    IN NTSTATUS Status,
    IN ULONG Length)
{
    Irp->IoStatus.Information = Length;
    Irp->IoStatus.Status = Status;
    if (Status != STATUS_PENDING)
    {
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }
    else
    {
        IoMarkIrpPending(Irp);
    }
    return Status;

}

PKSAUDIO_DEVICE_ENTRY
GetListEntry(
    IN PLIST_ENTRY Head,
    IN ULONG Index)
{
    PLIST_ENTRY Entry = Head->Flink;

    while(Index-- && Entry != Head)
        Entry = Entry->Flink;

    if (Entry == Head)
        return NULL;

    return (PKSAUDIO_DEVICE_ENTRY)CONTAINING_RECORD(Entry, KSAUDIO_DEVICE_ENTRY, Entry);
}

static
NTSTATUS
SysAudioOpenVirtualDevice(
    IN PIRP Irp,
    IN ULONG DeviceNumber,
    PSYSAUDIODEVEXT DeviceExtension)
{
    PKSAUDIO_DEVICE_ENTRY Entry;
    PIO_STACK_LOCATION IoStack;

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* sanity check */
    ASSERT(IoStack->FileObject);

    /* get device context */
    Entry = GetListEntry(&DeviceExtension->KsAudioDeviceList, DeviceNumber);
    if (!Entry)
    {
        /* invalid device index */
        return STATUS_INVALID_PARAMETER;
    }

    /* store device entry in FsContext
     * see pin.c DispatchCreateSysAudioPin for details
     */
    IoStack->FileObject->FsContext = (PVOID)Entry;

    return STATUS_SUCCESS;
}

/*
 * Forwards a request for a pin or a node of a virtual device to its filter.
 * The caller must provide a KSP_PIN struct, where the Reserved member is the
 * index of the virtual device.
 */
static
NTSTATUS
ForwardFilterProperty(
    IN PSYSAUDIODEVEXT DeviceExtension,
    IN PKSPROPERTY Property,
    IN ULONG PropertyLength,
    IN OUT PVOID Data,
    IN ULONG DataLength,
    OUT PULONG Information)
{
    PKSAUDIO_DEVICE_ENTRY Entry;

    if (PropertyLength < sizeof(KSP_PIN))
    {
        /* too small buffer */
        *Information = sizeof(KSP_PIN);
        return STATUS_BUFFER_TOO_SMALL;
    }

    Entry = GetListEntry(&DeviceExtension->KsAudioDeviceList, ((PKSP_PIN)Property)->Reserved);
    if (!Entry)
    {
        /* invalid device index */
        return STATUS_INVALID_PARAMETER;
    }

    /* forward request to the filter implementing the property */
    return KsSynchronousIoControlDevice(Entry->FileObject, KernelMode, IOCTL_KS_PROPERTY,
                                        Property, PropertyLength,
                                        Data, DataLength,
                                        Information);
}


NTSTATUS
ComputeCompatibleFormat(
    IN PKSAUDIO_DEVICE_ENTRY Entry,
    IN ULONG PinId,
    IN PKSDATAFORMAT_WAVEFORMATEX ClientFormat,
    OUT PKSDATAFORMAT_WAVEFORMATEX MixerFormat)
{
    BOOL bFound;
    ULONG BytesReturned;
    PKSP_PIN PinRequest;
    NTSTATUS Status;
    PKSMULTIPLE_ITEM MultipleItem;
    ULONG Length;
    PKSDATARANGE_AUDIO AudioRange;
    ULONG Index;

    Length = sizeof(KSP_PIN) + sizeof(KSMULTIPLE_ITEM) + ClientFormat->DataFormat.FormatSize;
    PinRequest = AllocateItem(NonPagedPool, Length);
    if (!PinRequest)
        return STATUS_UNSUCCESSFUL;

    PinRequest->PinId = PinId;
    PinRequest->Property.Set = KSPROPSETID_Pin;
    PinRequest->Property.Flags = KSPROPERTY_TYPE_GET;
    PinRequest->Property.Id = KSPROPERTY_PIN_DATAINTERSECTION;

    MultipleItem = (PKSMULTIPLE_ITEM)(PinRequest + 1);
    MultipleItem->Count = 1;
    MultipleItem->Size = ClientFormat->DataFormat.FormatSize;

    RtlMoveMemory(MultipleItem + 1, ClientFormat, ClientFormat->DataFormat.FormatSize);
    /* Query the miniport data intersection handler */
    Status = KsSynchronousIoControlDevice(Entry->FileObject, KernelMode, IOCTL_KS_PROPERTY, (PVOID)PinRequest, Length, (PVOID)MixerFormat, sizeof(KSDATAFORMAT_WAVEFORMATEX), &BytesReturned);

    DPRINT("Status %x\n", Status);

    if (NT_SUCCESS(Status))
    {
        FreeItem(PinRequest);
        return Status;
    }

    /* Setup request block */
    PinRequest->Property.Id = KSPROPERTY_PIN_DATARANGES;
    /* Query pin data ranges */
    Status = KsSynchronousIoControlDevice(Entry->FileObject, KernelMode, IOCTL_KS_PROPERTY, (PVOID)PinRequest, sizeof(KSP_PIN), NULL, 0, &BytesReturned);

    if (Status != STATUS_BUFFER_OVERFLOW && Status != STATUS_MORE_ENTRIES)
    {
        /* Failed to get data ranges */
        FreeItem(PinRequest);
        return NT_SUCCESS(Status) ? STATUS_UNSUCCESSFUL : Status;
    }

    MultipleItem = AllocateItem(NonPagedPool, BytesReturned);
    if (!MultipleItem)
    {
        FreeItem(PinRequest);
        return STATUS_NO_MEMORY;
    }

    Status = KsSynchronousIoControlDevice(Entry->FileObject, KernelMode, IOCTL_KS_PROPERTY, (PVOID)PinRequest, sizeof(KSP_PIN), (PVOID)MultipleItem, BytesReturned, &BytesReturned);
    if (!NT_SUCCESS(Status))
    {
        DPRINT("Property Request KSPROPERTY_PIN_DATARANGES failed with %x\n", Status);
        FreeItem(MultipleItem);
        FreeItem(PinRequest);
        return STATUS_UNSUCCESSFUL;
    }

    AudioRange = (PKSDATARANGE_AUDIO)(MultipleItem + 1);
    bFound = FALSE;
    for(Index = 0; Index < MultipleItem->Count; Index++)
    {
        if (AudioRange->DataRange.FormatSize != sizeof(KSDATARANGE_AUDIO))
        {
            UNIMPLEMENTED;
            AudioRange = (PKSDATARANGE_AUDIO)((PUCHAR)AudioRange + AudioRange->DataRange.FormatSize);
            continue;
        }
        /* Select best quality available */

        MixerFormat->DataFormat.FormatSize = sizeof(KSDATAFORMAT) + sizeof(WAVEFORMATEX);
        MixerFormat->DataFormat.Flags = 0;
        MixerFormat->DataFormat.Reserved = 0;
        MixerFormat->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
        MixerFormat->DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
        MixerFormat->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
        MixerFormat->DataFormat.SampleSize = 4;
        MixerFormat->WaveFormatEx.wFormatTag = ClientFormat->WaveFormatEx.wFormatTag;
#ifndef NO_AC97_HACK
        /* HACK: AC97 does not support mono render / record */
        MixerFormat->WaveFormatEx.nChannels = 2;
        /*HACK: AC97 only supports 16-Bit Bits */
        MixerFormat->WaveFormatEx.wBitsPerSample = 16;

#else
        MixerFormat->WaveFormatEx.nChannels = min(ClientFormat->WaveFormatEx.nChannels, AudioRange->MaximumChannels);
        MixerFormat->WaveFormatEx.wBitsPerSample = AudioRange->MaximumBitsPerSample;
#endif

#ifdef KMIXER_RESAMPLING_IMPLEMENTED
        MixerFormat->WaveFormatEx.nSamplesPerSec = AudioRange->MaximumSampleFrequency;
#else
        MixerFormat->WaveFormatEx.nSamplesPerSec = max(AudioRange->MinimumSampleFrequency, min(ClientFormat->WaveFormatEx.nSamplesPerSec, AudioRange->MaximumSampleFrequency));
#endif

        MixerFormat->WaveFormatEx.cbSize = 0;
        MixerFormat->WaveFormatEx.nBlockAlign = (MixerFormat->WaveFormatEx.nChannels * MixerFormat->WaveFormatEx.wBitsPerSample) / 8;
        MixerFormat->WaveFormatEx.nAvgBytesPerSec = MixerFormat->WaveFormatEx.nChannels * MixerFormat->WaveFormatEx.nSamplesPerSec * (MixerFormat->WaveFormatEx.wBitsPerSample / 8);

        bFound = TRUE;
        break;

        AudioRange = (PKSDATARANGE_AUDIO)((PUCHAR)AudioRange + AudioRange->DataRange.FormatSize);
    }

#if 0
    DPRINT1("\nNum Max Channels %u Channels %u Old Channels %u\n Max SampleRate %u SampleRate %u Old SampleRate %u\n Max BitsPerSample %u BitsPerSample %u Old BitsPerSample %u\n",
           AudioRange->MaximumChannels, MixerFormat->WaveFormatEx.nChannels, ClientFormat->WaveFormatEx.nChannels,
           AudioRange->MaximumSampleFrequency, MixerFormat->WaveFormatEx.nSamplesPerSec, ClientFormat->WaveFormatEx.nSamplesPerSec,
           AudioRange->MaximumBitsPerSample, MixerFormat->WaveFormatEx.wBitsPerSample, ClientFormat->WaveFormatEx.wBitsPerSample);


#endif

    FreeItem(MultipleItem);
    FreeItem(PinRequest);

    if (bFound)
        return STATUS_SUCCESS;
    else
        return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
GetPinInstanceCount(
    PKSAUDIO_DEVICE_ENTRY Entry,
    PKSPIN_CINSTANCES PinInstances,
    PKSPIN_CONNECT PinConnect)
{
    KSP_PIN PinRequest;
    ULONG BytesReturned;

    /* query the instance count */
    PinRequest.PinId = PinConnect->PinId;
    PinRequest.Property.Set = KSPROPSETID_Pin;
    PinRequest.Property.Flags = KSPROPERTY_TYPE_GET;
    PinRequest.Property.Id = KSPROPERTY_PIN_CINSTANCES;
	ASSERT(Entry->FileObject);
    return KsSynchronousIoControlDevice(Entry->FileObject, KernelMode, IOCTL_KS_PROPERTY, (PVOID)&PinRequest, sizeof(KSP_PIN), (PVOID)PinInstances, sizeof(KSPIN_CINSTANCES), &BytesReturned);

}

/* Property and Data are copies in kernel memory */
static
NTSTATUS
HandleCapturedProperty(
    IN PSYSAUDIODEVEXT DeviceExtension,
    IN PIRP Irp,
    IN PKSPROPERTY Property,
    IN ULONG PropertyLength,
    IN OUT PVOID Data,
    IN ULONG DataLength,
    OUT PULONG Information)
{
    NTSTATUS Status;
    KSPROPERTY PropertyRequest;
    PKSAUDIO_DEVICE_ENTRY Entry;
    ULONG BytesReturned;
    UNICODE_STRING GuidString;
    LPWSTR DeviceName;

    if (IsEqualGUIDAligned(&Property->Set, &KSPROPSETID_Pin) ||
        IsEqualGUIDAligned(&Property->Set, &KSPROPSETID_Topology))
    {
        return ForwardFilterProperty(DeviceExtension, Property, PropertyLength, Data, DataLength, Information);
    }
    else if (IsEqualGUIDAligned(&Property->Set, &KSPROPSETID_Sysaudio))
    {
        if (Property->Id == KSPROPERTY_SYSAUDIO_DEVICE_INTERFACE_NAME ||
            Property->Id == KSPROPERTY_SYSAUDIO_COMPONENT_ID)
        {
            if (PropertyLength < sizeof(KSPROPERTY) + sizeof(ULONG))
            {
                /* too small buffer */
                *Information = sizeof(KSPROPERTY) + sizeof(ULONG);
                return Property->Id == KSPROPERTY_SYSAUDIO_COMPONENT_ID ? STATUS_BUFFER_TOO_SMALL : STATUS_UNSUCCESSFUL;
            }

            Entry = GetListEntry(&DeviceExtension->KsAudioDeviceList, *(PULONG)(Property + 1));
            if (!Entry)
            {
                /* invalid index */
                return STATUS_INVALID_PARAMETER;
            }

            if (Property->Id == KSPROPERTY_SYSAUDIO_DEVICE_INTERFACE_NAME)
            {
                *Information = Entry->DeviceName.Length + sizeof(WCHAR);
                if (DataLength < *Information)
                {
                    /* too small buffer */
                    return STATUS_BUFFER_TOO_SMALL;
                }

                /* copy device name */
                DeviceName = Data;
                RtlCopyMemory(DeviceName, Entry->DeviceName.Buffer, Entry->DeviceName.Length);
                DeviceName[Entry->DeviceName.Length / sizeof(WCHAR)] = L'\0';
                return STATUS_SUCCESS;
            }

            *Information = sizeof(KSCOMPONENTID);
            if (DataLength < sizeof(KSCOMPONENTID))
            {
                /* too small buffer */
                return STATUS_BUFFER_TOO_SMALL;
            }

            PropertyRequest.Set = KSPROPSETID_General;
            PropertyRequest.Id = KSPROPERTY_GENERAL_COMPONENTID;
            PropertyRequest.Flags = KSPROPERTY_TYPE_GET;

            /* call the filter */
            Status = KsSynchronousIoControlDevice(Entry->FileObject, KernelMode, IOCTL_KS_PROPERTY, (PVOID)&PropertyRequest, sizeof(KSPROPERTY), Data, sizeof(KSCOMPONENTID), &BytesReturned);
            if (!NT_SUCCESS(Status))
            {
                DPRINT("KsSynchronousIoControlDevice failed with %x for KSPROPERTY_GENERAL_COMPONENTID\n", Status);
                *Information = 0;
            }
            return Status;
        }
        else if (Property->Id == KSPROPERTY_SYSAUDIO_DEVICE_COUNT)
        {
            *Information = sizeof(ULONG);
            if (DataLength < sizeof(ULONG))
            {
                /* too small buffer */
                return STATUS_BUFFER_TOO_SMALL;
            }

            *(PULONG)Data = DeviceExtension->NumberOfKsAudioDevices;
            return STATUS_SUCCESS;
        }
        else if (Property->Id == KSPROPERTY_SYSAUDIO_DEVICE_INSTANCE)
        {
            if (DataLength < sizeof(ULONG))
            {
                /* too small buffer */
                *Information = sizeof(ULONG);
                return STATUS_BUFFER_TOO_SMALL;
            }

            if (Property->Flags & KSPROPERTY_TYPE_SET)
                return SysAudioOpenVirtualDevice(Irp, *(PULONG)Data, DeviceExtension);
        }
        else if (Property->Id == KSPROPERTY_SYSAUDIO_INSTANCE_INFO)
        {
            if (PropertyLength < sizeof(SYSAUDIO_INSTANCE_INFO))
            {
                /* too small buffer */
                *Information = sizeof(SYSAUDIO_INSTANCE_INFO);
                return STATUS_BUFFER_TOO_SMALL;
            }

            if (Property->Flags & KSPROPERTY_TYPE_SET)
                return SysAudioOpenVirtualDevice(Irp, ((PSYSAUDIO_INSTANCE_INFO)Property)->DeviceNumber, DeviceExtension);
        }
    }

    if (NT_SUCCESS(RtlStringFromGUID(&Property->Set, &GuidString)))
    {
        DPRINT1("Unhandled property Set |%S| Id %u Flags %x\n", GuidString.Buffer, Property->Id, Property->Flags);
        RtlFreeUnicodeString(&GuidString);
    }
    return STATUS_UNSUCCESSFUL;
}

NTSTATUS
SysAudioHandleProperty(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    ULONG PropertyLength = IoStack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG DataLength = IoStack->Parameters.DeviceIoControl.OutputBufferLength;
    PKSPROPERTY Property;
    PVOID Data = NULL;
    ULONG Information = 0;
    NTSTATUS Status = STATUS_SUCCESS;

    if (PropertyLength < sizeof(KSPROPERTY))
    {
        /* buffer must be at least of sizeof KSPROPERTY */
        return SetIrpIoStatus(Irp, STATUS_BUFFER_TOO_SMALL, sizeof(KSPROPERTY));
    }

    /*
     * The buffers are those of the caller, who can also change them at any
     * time. The filters trust those of a request from kernel mode, so they
     * must never see the original ones.
     */
    Property = AllocateItem(NonPagedPool, PropertyLength);
    if (DataLength)
        Data = AllocateItem(NonPagedPool, DataLength);
    if (!Property || (DataLength && !Data))
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Complete;
    }

    _SEH2_TRY
    {
        if (Irp->RequestorMode != KernelMode)
        {
            ProbeForRead(IoStack->Parameters.DeviceIoControl.Type3InputBuffer, PropertyLength, sizeof(UCHAR));
            ProbeForRead(Irp->UserBuffer, DataLength, sizeof(UCHAR));
        }
        RtlCopyMemory(Property, IoStack->Parameters.DeviceIoControl.Type3InputBuffer, PropertyLength);
        if ((Property->Flags & KSPROPERTY_TYPE_SET) && DataLength)
            RtlCopyMemory(Data, Irp->UserBuffer, DataLength);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    if (!NT_SUCCESS(Status))
        goto Complete;

    Status = HandleCapturedProperty((PSYSAUDIODEVEXT)DeviceObject->DeviceExtension,
                                    Irp,
                                    Property,
                                    PropertyLength,
                                    Data,
                                    DataLength,
                                    &Information);

    if (!NT_ERROR(Status) && !(Property->Flags & KSPROPERTY_TYPE_SET) && DataLength && Information)
    {
        _SEH2_TRY
        {
            if (Irp->RequestorMode != KernelMode)
                ProbeForWrite(Irp->UserBuffer, min(Information, DataLength), sizeof(UCHAR));
            RtlCopyMemory(Irp->UserBuffer, Data, min(Information, DataLength));
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
            Information = 0;
        }
        _SEH2_END;
    }

Complete:
    if (Data)
        FreeItem(Data);
    if (Property)
        FreeItem(Property);
    return SetIrpIoStatus(Irp, Status, Information);
}
