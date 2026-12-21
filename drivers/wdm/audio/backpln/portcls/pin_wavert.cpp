/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/wdm/audio/backpln/portcls/pin_wavert.cpp
 * PURPOSE:         WaveRT IRP Audio Pin
 * PROGRAMMER:      Johannes Anderwald
 */

#include <ntifs.h>
#include "private.hpp"

#define NDEBUG
#include <debug.h>

class CPortPinWaveRT : public CUnknownImpl<IPortPinWaveRT>
{
public:
    STDMETHODIMP QueryInterface( REFIID InterfaceId, PVOID* Interface);

    IMP_IPortPinWaveRT;
    CPortPinWaveRT(IUnknown *OuterUnknown)
    {
        KeInitializeMutex(&m_RenderLock, 0);
        KeInitializeEvent(&m_Wake, SynchronizationEvent, FALSE);
        m_Reset = KSRESET_END;
    }
    virtual ~CPortPinWaveRT(){}

protected:

    IPortWaveRT * m_Port;
    IPortFilterWaveRT * m_Filter;
    KSPIN_DESCRIPTOR * m_KsPinDescriptor;
    PMINIPORTWAVERT m_Miniport;
    PMINIPORTWAVERTSTREAM m_Stream;
    PPORTWAVERTSTREAM m_PortStream;
    KSSTATE m_State;
    PKSDATAFORMAT m_Format;
    ULONG m_PinId;

    PVOID m_CommonBuffer;
    ULONG m_CommonBufferSize;
    ULONG m_CommonBufferOffset;

    IIrpQueue * m_IrpQueue;

    BOOL m_Capture;

    KMUTEX m_RenderLock;
    KEVENT m_Wake;
    HANDLE m_Thread;
    volatile LONG m_Stopping;
    KSRESET m_Reset;
    ULONG m_ReadyBytes;
    ULONG m_LastPlay;
    KSAUDIO_POSITION m_Position;

    MEMORY_CACHING_TYPE m_CacheType;
    PMDL m_Mdl;

    NTSTATUS NTAPI HandleKsProperty(IN PIRP Irp);
    NTSTATUS NTAPI HandleKsStream(IN PIRP Irp);
    VOID ResetBuffer();
    VOID Render();
    static VOID NTAPI RenderThread(PVOID Context);
    VOID ReleaseStream();

};

//==================================================================================================================================

NTSTATUS
NTAPI
CPortPinWaveRT::QueryInterface(
    IN  REFIID refiid,
    OUT PVOID* Output)
{
    DPRINT("IServiceSink_fnQueryInterface entered\n");

    if (IsEqualGUIDAligned(refiid, IID_IIrpTarget) ||
        IsEqualGUIDAligned(refiid, IID_IUnknown))
    {
        *Output = PVOID(PUNKNOWN((IIrpTarget*)this));
        PUNKNOWN(*Output)->AddRef();
        return STATUS_SUCCESS;
    }
    return STATUS_UNSUCCESSFUL;
}

//==================================================================================================================================

NTSTATUS
NTAPI
CPortPinWaveRT::NewIrpTarget(
    OUT struct IIrpTarget **OutTarget,
    IN PCWSTR Name,
    IN PUNKNOWN Unknown,
    IN POOL_TYPE PoolType,
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    IN KSOBJECT_CREATE *CreateObject)
{
    UNIMPLEMENTED;
    return STATUS_UNSUCCESSFUL;
}

NTSTATUS
NTAPI
CPortPinWaveRT::HandleKsProperty(
    IN PIRP Irp)
{
    PKSPROPERTY Property;
    NTSTATUS Status;
    UNICODE_STRING GuidString;
    PIO_STACK_LOCATION IoStack;

    IoStack = IoGetCurrentIrpStackLocation(Irp);

    DPRINT("IPortPinWave_HandleKsProperty entered\n");

    if (IoStack->Parameters.DeviceIoControl.InputBufferLength < sizeof(KSPROPERTY))
    {
        Irp->IoStatus.Information = 0;
        Irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_PARAMETER;
    }

    Property = (PKSPROPERTY)IoStack->Parameters.DeviceIoControl.Type3InputBuffer;

    if (IsEqualGUIDAligned(Property->Set, KSPROPSETID_Audio) &&
        Property->Id == KSPROPERTY_AUDIO_POSITION && (Property->Flags & KSPROPERTY_TYPE_GET))
    {
        Status = STATUS_BUFFER_TOO_SMALL;
        if (IoStack->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(m_Position))
        {
            KeWaitForSingleObject(&m_RenderLock, Executive, KernelMode, FALSE, NULL);
            *(PKSAUDIO_POSITION)Irp->UserBuffer = m_Position;
            KeReleaseMutex(&m_RenderLock, FALSE);
            Status = STATUS_SUCCESS;
        }
        Irp->IoStatus.Information = sizeof(m_Position);
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    if (IsEqualGUIDAligned(Property->Set, KSPROPSETID_Connection))
    {
        if (Property->Id == KSPROPERTY_CONNECTION_STATE)
        {
            PKSSTATE State = (PKSSTATE)Irp->UserBuffer;

            if (IoStack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(KSSTATE))
            {
                Irp->IoStatus.Information = sizeof(KSSTATE);
                Irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                return STATUS_BUFFER_TOO_SMALL;
            }

            if (Property->Flags & KSPROPERTY_TYPE_SET)
            {
                Status = STATUS_UNSUCCESSFUL;
                Irp->IoStatus.Information = 0;

                if (m_Stream)
                {
                    KSSTATE Requested = *State;
                    KeWaitForSingleObject(&m_RenderLock, Executive, KernelMode, FALSE, NULL);
                    if (Requested == KSSTATE_RUN && m_State != KSSTATE_RUN && !m_Capture)
                        Render();
                    Status = m_Stream->SetState(Requested);

                    DPRINT("Setting state %u %x\n", *State, Status);
                    if (NT_SUCCESS(Status))
                    {
                        m_State = Requested;
                        if (Requested == KSSTATE_STOP)
                            ResetBuffer();
                    }
                    KeReleaseMutex(&m_RenderLock, FALSE);
                    KeSetEvent(&m_Wake, IO_NO_INCREMENT, FALSE);
                }
                Irp->IoStatus.Status = Status;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                return Status;
            }
            else if (Property->Flags & KSPROPERTY_TYPE_GET)
            {
                *State = m_State;
                Irp->IoStatus.Information = sizeof(KSSTATE);
                Irp->IoStatus.Status = STATUS_SUCCESS;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                return STATUS_SUCCESS;
            }
        }
        else if (Property->Id == KSPROPERTY_CONNECTION_DATAFORMAT)
        {
            PKSDATAFORMAT DataFormat = (PKSDATAFORMAT)Irp->UserBuffer;
            if (Property->Flags & KSPROPERTY_TYPE_SET)
            {
                PKSDATAFORMAT NewDataFormat;
                if (IoStack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(*DataFormat) ||
                    DataFormat->FormatSize < sizeof(*DataFormat) ||
                    DataFormat->FormatSize > IoStack->Parameters.DeviceIoControl.OutputBufferLength)
                {
                    Irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
                    Irp->IoStatus.Information = 0;
                    IoCompleteRequest(Irp, IO_NO_INCREMENT);
                    return STATUS_INVALID_PARAMETER;
                }
                if (DataFormat->FormatSize == m_Format->FormatSize &&
                    RtlEqualMemory(DataFormat, m_Format, DataFormat->FormatSize))
                {
                    Irp->IoStatus.Information = DataFormat->FormatSize;
                    Irp->IoStatus.Status = STATUS_SUCCESS;
                    IoCompleteRequest(Irp, IO_NO_INCREMENT);
                    return STATUS_SUCCESS;
                }

                NewDataFormat = (PKSDATAFORMAT)AllocateItem(NonPagedPool, DataFormat->FormatSize, TAG_PORTCLASS);
                if (!NewDataFormat)
                {
                    Irp->IoStatus.Information = 0;
                    Irp->IoStatus.Status = STATUS_NO_MEMORY;
                    IoCompleteRequest(Irp, IO_NO_INCREMENT);
                    return STATUS_NO_MEMORY;
                }
                RtlMoveMemory(NewDataFormat, DataFormat, DataFormat->FormatSize);

                if (m_Stream)
                {
#if 0
                    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
                    ASSERT(NewDataFormat->FormatSize == sizeof(KSDATAFORMAT_WAVEFORMATEX));
                    ASSERT(IsEqualGUIDAligned(&((PKSDATAFORMAT_WAVEFORMATEX)NewDataFormat)->DataFormat.MajorFormat, &KSDATAFORMAT_TYPE_AUDIO));
                    ASSERT(IsEqualGUIDAligned(&((PKSDATAFORMAT_WAVEFORMATEX)NewDataFormat)->DataFormat.SubFormat, &KSDATAFORMAT_SUBTYPE_PCM));
                    ASSERT(IsEqualGUIDAligned(&((PKSDATAFORMAT_WAVEFORMATEX)NewDataFormat)->DataFormat.Specifier, &KSDATAFORMAT_SPECIFIER_WAVEFORMATEX));

                    ASSERT(m_State == KSSTATE_STOP);
#endif
                    DPRINT("NewDataFormat: Channels %u Bits %u Samples %u\n", ((PKSDATAFORMAT_WAVEFORMATEX)NewDataFormat)->WaveFormatEx.nChannels,
                                                                                 ((PKSDATAFORMAT_WAVEFORMATEX)NewDataFormat)->WaveFormatEx.wBitsPerSample,
                                                                                 ((PKSDATAFORMAT_WAVEFORMATEX)NewDataFormat)->WaveFormatEx.nSamplesPerSec);

                    Status = m_Stream->SetFormat(NewDataFormat);
                    if (NT_SUCCESS(Status))
                    {
                        if (m_Format)
                            FreeItem(m_Format, TAG_PORTCLASS);

                        m_Format = NewDataFormat;
                        Irp->IoStatus.Information = DataFormat->FormatSize;
                        Irp->IoStatus.Status = STATUS_SUCCESS;
                        IoCompleteRequest(Irp, IO_NO_INCREMENT);
                        return STATUS_SUCCESS;
                    }
                }
                FreeItem(NewDataFormat, TAG_PORTCLASS);
                DPRINT("Failed to set format\n");
                Irp->IoStatus.Information = 0;
                Irp->IoStatus.Status = STATUS_UNSUCCESSFUL;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                return STATUS_UNSUCCESSFUL;
            }
            else if (Property->Flags & KSPROPERTY_TYPE_GET)
            {
                if (!m_Format)
                {
                    DPRINT("No format\n");
                    Irp->IoStatus.Information = 0;
                    Irp->IoStatus.Status = STATUS_UNSUCCESSFUL;
                    IoCompleteRequest(Irp, IO_NO_INCREMENT);
                    return STATUS_UNSUCCESSFUL;
                }
                if (m_Format->FormatSize > IoStack->Parameters.DeviceIoControl.OutputBufferLength)
                {
                    Irp->IoStatus.Information = m_Format->FormatSize;
                    Irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
                    IoCompleteRequest(Irp, IO_NO_INCREMENT);
                    return STATUS_BUFFER_TOO_SMALL;
                }

                RtlMoveMemory(DataFormat, m_Format, m_Format->FormatSize);
                Irp->IoStatus.Information = DataFormat->FormatSize;
                Irp->IoStatus.Status = STATUS_SUCCESS;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                return STATUS_SUCCESS;
            }
        }

    }
    RtlStringFromGUID(Property->Set, &GuidString);
    DPRINT("Unhandled property Set |%S| Id %u Flags %x\n", GuidString.Buffer, Property->Id, Property->Flags);
    RtlFreeUnicodeString(&GuidString);

    Irp->IoStatus.Status = STATUS_NOT_IMPLEMENTED;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_NOT_IMPLEMENTED;
}

VOID
CPortPinWaveRT::ResetBuffer()
{
    m_IrpQueue->CancelBuffers();
    m_ReadyBytes = m_LastPlay = 0;
    RtlZeroMemory(&m_Position, sizeof(m_Position));
    if (!m_Capture)
        RtlZeroMemory(m_CommonBuffer, m_CommonBufferSize);
}

// Legacy KS clients write packets instead of mapping a WaveRT ring. Keep
// the unread interval intact and clear played samples to silence on underrun.
VOID
CPortPinWaveRT::Render()
{
    KSAUDIO_POSITION Position;
    PUCHAR Ring = (PUCHAR)m_CommonBuffer;
    ULONG Play, Consumed, First;

    if (m_Reset != KSRESET_END || !NT_SUCCESS(m_Stream->GetPosition(&Position)))
        return;
    Play = (ULONG)(Position.PlayOffset % m_CommonBufferSize);
    Consumed = Play >= m_LastPlay ? Play - m_LastPlay : m_CommonBufferSize - m_LastPlay + Play;
    First = min(Consumed, m_CommonBufferSize - m_LastPlay);
    RtlZeroMemory(Ring + m_LastPlay, First);
    RtlZeroMemory(Ring, Consumed - First);
    Consumed = min(Consumed, m_ReadyBytes);
    m_ReadyBytes -= Consumed;
    m_Position.PlayOffset += Consumed;
    m_LastPlay = Play;

    while (m_ReadyBytes < m_CommonBufferSize)
    {
        ULONG Offset = (Play + m_ReadyBytes) % m_CommonBufferSize;
        ULONG Count = min(m_CommonBufferSize - Offset, m_CommonBufferSize - m_ReadyBytes);
        ULONG Available;
        PUCHAR Source;
        if (!NT_SUCCESS(m_IrpQueue->GetMapping(&Source, &Available)))
            break;
        Count = min(Count, Available);
        RtlCopyMemory(Ring + Offset, Source, Count);
        m_ReadyBytes += Count;
        m_IrpQueue->UpdateMapping(Count);
        if (!Count)
            break;
    }
}

VOID NTAPI
CPortPinWaveRT::RenderThread(PVOID Context)
{
    CPortPinWaveRT *Pin = (CPortPinWaveRT*)Context;
    LARGE_INTEGER Interval;
    Interval.QuadPart = -100000; // 10 ms
    while (!Pin->m_Stopping)
    {
        KeWaitForSingleObject(&Pin->m_RenderLock, Executive, KernelMode, FALSE, NULL);
        BOOLEAN Running = Pin->m_State == KSSTATE_RUN && Pin->m_Reset == KSRESET_END;
        if (Running)
            Pin->Render();
        KeReleaseMutex(&Pin->m_RenderLock, FALSE);
        KeWaitForSingleObject(&Pin->m_Wake, Executive, KernelMode, FALSE, Running ? &Interval : NULL);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS
NTAPI
CPortPinWaveRT::HandleKsStream(IN PIRP Irp)
{
    NTSTATUS Status = STATUS_NOT_SUPPORTED;
    ULONG Data;
    if (!m_Capture && IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_WRITE_STREAM)
    {
        KeWaitForSingleObject(&m_RenderLock, Executive, KernelMode, FALSE, NULL);
        Status = (m_Reset == KSRESET_END && !m_Stopping) ?
            m_IrpQueue->AddMapping(Irp, &Data) : STATUS_DEVICE_NOT_READY;
        if (NT_SUCCESS(Status))
            m_Position.WriteOffset += Data;
        KeReleaseMutex(&m_RenderLock, FALSE);
        if (NT_SUCCESS(Status))
        {
            KeSetEvent(&m_Wake, IO_NO_INCREMENT, FALSE);
            return STATUS_PENDING;
        }
    }
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

NTSTATUS
NTAPI
CPortPinWaveRT::DeviceIoControl(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;

    IoStack = IoGetCurrentIrpStackLocation(Irp);

    switch (IoStack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_KS_PROPERTY:
            return HandleKsProperty(Irp);

        case IOCTL_KS_ENABLE_EVENT:
            /* FIXME UNIMPLEMENTED */
            UNIMPLEMENTED_ONCE;
            break;

        case IOCTL_KS_DISABLE_EVENT:
            /* FIXME UNIMPLEMENTED */
            UNIMPLEMENTED_ONCE;
            break;

        case IOCTL_KS_HANDSHAKE:
            /* FIXME UNIMPLEMENTED */
            UNIMPLEMENTED_ONCE;
            break;

        case IOCTL_KS_METHOD:
            /* FIXME UNIMPLEMENTED */
            UNIMPLEMENTED_ONCE;
            return KsDefaultDeviceIoCompletion(DeviceObject, Irp);

        case IOCTL_KS_RESET_STATE:
        {
            KSRESET Reset;
            NTSTATUS Status = KsAcquireResetValue(Irp, &Reset);
            if (NT_SUCCESS(Status))
            {
                KeWaitForSingleObject(&m_RenderLock, Executive, KernelMode, FALSE, NULL);
                m_Reset = Reset;
                if (Reset == KSRESET_BEGIN)
                    ResetBuffer();
                KeReleaseMutex(&m_RenderLock, FALSE);
                KeSetEvent(&m_Wake, IO_NO_INCREMENT, FALSE);
            }
            Irp->IoStatus.Information = 0;
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;
        }

        case IOCTL_KS_WRITE_STREAM:
        case IOCTL_KS_READ_STREAM:
            return HandleKsStream(Irp);

        default:
            return KsDefaultDeviceIoCompletion(DeviceObject, Irp);
    }

    Irp->IoStatus.Information = 0;
    Irp->IoStatus.Status = STATUS_UNSUCCESSFUL;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return STATUS_UNSUCCESSFUL;
}

NTSTATUS
NTAPI
CPortPinWaveRT::Read(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    return KsDispatchInvalidDeviceRequest(DeviceObject, Irp);
}

NTSTATUS
NTAPI
CPortPinWaveRT::Write(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    return KsDispatchInvalidDeviceRequest(DeviceObject, Irp);
}

NTSTATUS
NTAPI
CPortPinWaveRT::Flush(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    return KsDispatchInvalidDeviceRequest(DeviceObject, Irp);
}

VOID
CPortPinWaveRT::ReleaseStream()
{
    InterlockedExchange(&m_Stopping, TRUE);
    if (m_Thread)
    {
        KeSetEvent(&m_Wake, IO_NO_INCREMENT, FALSE);
        ZwWaitForSingleObject(m_Thread, FALSE, NULL);
        ZwClose(m_Thread);
        m_Thread = NULL;
    }

    if (m_Stream && m_State != KSSTATE_STOP)
        m_Stream->SetState(KSSTATE_STOP);
    if (m_IrpQueue)
    {
        m_IrpQueue->CancelBuffers();
        m_IrpQueue->Release();
        m_IrpQueue = NULL;
    }
    if (m_Mdl)
    {
        m_Stream->FreeAudioBuffer(m_Mdl, m_CommonBufferSize);
        m_Mdl = NULL;
    }
    if (m_Stream)
    {
        m_Stream->Release();
        m_Stream = NULL;
    }
    if (m_PortStream)
    {
        m_PortStream->Release();
        m_PortStream = NULL;
    }
    if (m_Format)
    {
        FreeItem(m_Format, TAG_PORTCLASS);
        m_Format = NULL;
    }
    m_Filter->Release();
    m_Port->Release();
}

NTSTATUS
NTAPI
CPortPinWaveRT::Close(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PSUBDEVICE_DESCRIPTOR Descriptor;
    ISubdevice *SubDevice;

    // IRP_MJ_CLOSE runs at PASSIVE_LEVEL. Drain and release the stream
    // before allowing another open against this pin.
    NTSTATUS Status = m_Port->QueryInterface(IID_ISubdevice, (PVOID*)&SubDevice);
    ReleaseStream();
    if (NT_SUCCESS(Status))
    {
        if (NT_SUCCESS(SubDevice->GetDescriptor(&Descriptor)))
            InterlockedDecrement((PLONG)&Descriptor->Factory.Instances[m_PinId].CurrentPinInstanceCount);
        SubDevice->Release();
    }
    Irp->IoStatus.Information = 0;
    Irp->IoStatus.Status = STATUS_SUCCESS;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
CPortPinWaveRT::QuerySecurity(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    return KsDispatchInvalidDeviceRequest(DeviceObject, Irp);
}

NTSTATUS
NTAPI
CPortPinWaveRT::SetSecurity(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    return KsDispatchInvalidDeviceRequest(DeviceObject, Irp);
}

BOOLEAN
NTAPI
CPortPinWaveRT::FastDeviceIoControl(
    IN PFILE_OBJECT FileObject,
    IN BOOLEAN Wait,
    IN PVOID InputBuffer,
    IN ULONG InputBufferLength,
    OUT PVOID OutputBuffer,
    IN ULONG OutputBufferLength,
    IN ULONG IoControlCode,
    OUT PIO_STATUS_BLOCK StatusBlock,
    IN PDEVICE_OBJECT DeviceObject)
{
    return FALSE;
}

BOOLEAN
NTAPI
CPortPinWaveRT::FastRead(
    IN PFILE_OBJECT FileObject,
    IN PLARGE_INTEGER FileOffset,
    IN ULONG Length,
    IN BOOLEAN Wait,
    IN ULONG LockKey,
    IN PVOID Buffer,
    OUT PIO_STATUS_BLOCK StatusBlock,
    IN PDEVICE_OBJECT DeviceObject)
{
    return FALSE;
}

BOOLEAN
NTAPI
CPortPinWaveRT::FastWrite(
    IN PFILE_OBJECT FileObject,
    IN PLARGE_INTEGER FileOffset,
    IN ULONG Length,
    IN BOOLEAN Wait,
    IN ULONG LockKey,
    IN PVOID Buffer,
    OUT PIO_STATUS_BLOCK StatusBlock,
    IN PDEVICE_OBJECT DeviceObject)
{
    return FALSE;
}

NTSTATUS
NTAPI
CPortPinWaveRT::Init(
    IN PPORTWAVERT Port,
    IN PPORTFILTERWAVERT Filter,
    IN KSPIN_CONNECT * ConnectDetails,
    IN KSPIN_DESCRIPTOR * KsPinDescriptor,
    IN PDEVICE_OBJECT DeviceObject)
{
    NTSTATUS Status;
    PKSDATAFORMAT DataFormat;
    OBJECT_ATTRIBUTES Attributes;
    KSRTAUDIO_HWLATENCY Latency;

    Port->AddRef();
    Filter->AddRef();

    m_Port = Port;
    m_Filter = Filter;
    m_KsPinDescriptor = KsPinDescriptor;
    m_PinId = ConnectDetails->PinId;
    m_Miniport = GetWaveRTMiniport(Port);

    DataFormat = (PKSDATAFORMAT)(ConnectDetails + 1);

    DPRINT("CPortPinWaveRT::Init entered\n");

    m_Format = (PKSDATAFORMAT)AllocateItem(NonPagedPool, DataFormat->FormatSize, TAG_PORTCLASS);
    if (!m_Format)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto cleanup;
    }

    RtlMoveMemory(m_Format, DataFormat, DataFormat->FormatSize);

    Status = NewIrpQueue(&m_IrpQueue);
    if (!NT_SUCCESS(Status))
    {
        goto cleanup;
    }

    Status = m_IrpQueue->Init(ConnectDetails, KsPinDescriptor, 0, 0, FALSE);
    if (!NT_SUCCESS(Status))
    {
        goto cleanup;
    }

    Status = NewPortWaveRTStream(&m_PortStream);
    if (!NT_SUCCESS(Status))
    {
        goto cleanup;
    }

    if (KsPinDescriptor->Communication == KSPIN_COMMUNICATION_SINK && KsPinDescriptor->DataFlow == KSPIN_DATAFLOW_IN)
    {
        m_Capture = FALSE;
    }
    else if (KsPinDescriptor->Communication == KSPIN_COMMUNICATION_SINK && KsPinDescriptor->DataFlow == KSPIN_DATAFLOW_OUT)
    {
        m_Capture = TRUE;
    }
    else
    {
        DPRINT("Unexpected Communication %u DataFlow %u\n", KsPinDescriptor->Communication, KsPinDescriptor->DataFlow);
        Status = STATUS_INVALID_PARAMETER;
        goto cleanup;
    }

    Status = m_Miniport->NewStream(&m_Stream, m_PortStream, ConnectDetails->PinId, m_Capture, m_Format);
    DPRINT("CPortPinWaveRT::Init Status %x\n", Status);

    if (!NT_SUCCESS(Status))
        goto cleanup;

    m_Stream->GetHWLatency(&Latency);
    Status = m_Stream->AllocateAudioBuffer(16384, &m_Mdl, &m_CommonBufferSize, &m_CommonBufferOffset, &m_CacheType);
    if (!NT_SUCCESS(Status))
        goto cleanup;
    if (!m_Mdl || !m_CommonBufferSize || m_CommonBufferOffset > MmGetMdlByteCount(m_Mdl) ||
        m_CommonBufferSize > MmGetMdlByteCount(m_Mdl) - m_CommonBufferOffset)
    {
        Status = STATUS_INVALID_BUFFER_SIZE;
        goto cleanup;
    }

    m_CommonBuffer = MmGetSystemAddressForMdlSafe(m_Mdl, NormalPagePriority);
    if (!m_CommonBuffer)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto cleanup;
    }
    m_CommonBuffer = (PUCHAR)m_CommonBuffer + m_CommonBufferOffset;

    Status = m_Stream->SetState(KSSTATE_ACQUIRE);
    if (!NT_SUCCESS(Status))
        goto cleanup;
    m_State = KSSTATE_ACQUIRE;
    Status = m_Stream->SetState(KSSTATE_PAUSE);
    if (!NT_SUCCESS(Status))
        goto cleanup;
    m_State = KSSTATE_PAUSE;
    if (!m_Capture)
    {
        RtlZeroMemory(m_CommonBuffer, m_CommonBufferSize);
        InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        Status = PsCreateSystemThread(&m_Thread, SYNCHRONIZE, &Attributes, NULL, NULL, RenderThread, this);
        if (!NT_SUCCESS(Status))
            goto cleanup;
    }
    return STATUS_SUCCESS;

cleanup:
    ReleaseStream();
    return Status;
}

NTSTATUS
NewPortPinWaveRT(
    OUT IPortPinWaveRT ** OutPin)
{
    CPortPinWaveRT * This;

    This = new(NonPagedPool, TAG_PORTCLASS) CPortPinWaveRT(NULL);
    if (!This)
        return STATUS_INSUFFICIENT_RESOURCES;

    This->AddRef();

    // store result
    *OutPin = (PPORTPINWAVERT)This;

    return STATUS_SUCCESS;
}
