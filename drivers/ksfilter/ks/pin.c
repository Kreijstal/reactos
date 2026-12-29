/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/ksfilter/ks/worker.c
 * PURPOSE:         KS pin functions
 * PROGRAMMER:      Johannes Anderwald
 */

#include "precomp.h"

#include <bdamedia.h>

#define NDEBUG
#include <debug.h>

typedef struct _KSISTREAM_POINTER
{
    PFNKSSTREAMPOINTER CancelCallback;
    PFNKSSTREAMPOINTER TimeoutCallback;
    KTIMER Timer;
    KDPC TimerDpc;
    LONG References;                    /* the driver, and a pending timer */
    BOOLEAN Deleted;
    BOOLEAN Canceled;                   /* CancelCallback was called for the frame */
    BOOLEAN Locked;
    struct _KSISTREAM_POINTER *Next;
    PIRP Irp;                           /* the frame, NULL if there is none yet */
    ULONG Number;                       /* of the frame, or of the one it waits for */
    PKSPIN Pin;
    PVOID Data;
    ULONG Offset;
    ULONG Length;
    KSSTREAM_POINTER StreamPointer;     /* last, the context of the driver follows */
}KSISTREAM_POINTER, *PKSISTREAM_POINTER;

/* A frame is a stream request that a stream pointer has reached. It is in the
 * frame list of the pin until the leading edge and all clones have left it.
 * All of this is protected by the frame lock of the pin. */
typedef struct
{
    USHORT Clones;
    BOOLEAN Leading;                    /* the leading edge has not left it */
    UCHAR Cancel;
} KSPFRAME_STATE, *PKSPFRAME_STATE;

C_ASSERT(sizeof(KSPFRAME_STATE) <= sizeof(PVOID));

#define FRAME_CANCEL_NONE 0
#define FRAME_CANCEL_ROUTINE 1          /* its cancel routine is about to run */
#define FRAME_CANCEL_REQUESTED 2        /* the clones have to be told */
#define FRAME_CANCEL_DONE 3

/* KSQUEUE_SPINLOCK_IRP_STORAGE is DriverContext[1] */
#define FRAME_STATE(Irp) ((PKSPFRAME_STATE)&(Irp)->Tail.Overlay.DriverContext[0])
#define FRAME_LOCKS(Irp) (*(PLONG)&(Irp)->Tail.Overlay.DriverContext[2])
#define FRAME_NUMBER(Irp) (*(PULONG)&(Irp)->Tail.Overlay.DriverContext[3])

typedef struct
{
    KSBASIC_HEADER BasicHeader;
    KSPIN Pin;
    PKSIOBJECT_HEADER ObjectHeader;
    KSPROCESSPIN ProcessPin;
    LIST_ENTRY Entry;               /* in the pin list of the device */
    volatile LONG DeviceRemoved;

    LONG ref;

    IKsFilter * Filter;
    KMUTEX ProcessingMutex;
    PFILE_OBJECT FileObject;
    PFILE_OBJECT FilterFileObject;  /* referenced, the filter stays as long as the pin */
    PKSOBJECT_CREATE_ITEM CreateItems;
    PKSPIN_DESCRIPTOR_EX Descriptor;    /* ours, the driver can put another into the pin */

    PKSGATE AttachedGate;
    BOOL OrGate;

    LIST_ENTRY IrpList;
    KSPIN_LOCK IrpListLock;
    volatile LONG Closing;

    KSPIN_LOCK FrameLock;           /* taken before IrpListLock */
    LIST_ENTRY FrameList;
    LIST_ENTRY FinishedList;
    ULONG NextFrame;

    PKSISTREAM_POINTER ClonedStreamPointer;
    KSISTREAM_POINTER LeadingEdgeStreamPointer;
    KSISTREAM_POINTER TrailingStreamPointer;

    PFNKSPINPOWER  Sleep;
    PFNKSPINPOWER  Wake;
    PFNKSPINHANDSHAKE  Handshake;
    PFNKSPINFRAMERETURN  FrameReturn;
    PFNKSPINIRPCOMPLETION  IrpCompletion;

    KSCLOCK_FUNCTIONTABLE ClockTable;
    PFILE_OBJECT ClockFileObject;
    IKsReferenceClockVtbl * lpVtblReferenceClock;
    PKSDEFAULTCLOCK DefaultClock;

    PKSWORKER PinWorker;
    WORK_QUEUE_ITEM PinWorkQueueItem;
    KEVENT FrameComplete;
    ULONG FrameSize;
    ULONG NumFrames;
    PDMA_ADAPTER Dma;
    ULONG MapRegisters;

}IKsPinImpl;

static VOID KspFailStreamIrps(IKsPinImpl *This, NTSTATUS Status);
NTSTATUS NTAPI IKsPin_PinStatePropertyHandler(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);
NTSTATUS NTAPI IKsPin_PinDataFormatPropertyHandler(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);
NTSTATUS NTAPI IKsPin_PinAllocatorFramingPropertyHandler(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);
NTSTATUS NTAPI IKsPin_PinStreamAllocator(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);
NTSTATUS NTAPI IKsPin_PinMasterClock(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);
NTSTATUS NTAPI IKsPin_PinPipeId(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);



DEFINE_KSPROPERTY_CONNECTIONSET(PinConnectionSet, IKsPin_PinStatePropertyHandler, IKsPin_PinDataFormatPropertyHandler, IKsPin_PinAllocatorFramingPropertyHandler);
DEFINE_KSPROPERTY_STREAMSET(PinStreamSet, IKsPin_PinStreamAllocator, IKsPin_PinMasterClock, IKsPin_PinPipeId);

//TODO
// KSPROPSETID_Connection
//    KSPROPERTY_CONNECTION_ACQUIREORDERING
// KSPROPSETID_StreamInterface
//     KSPROPERTY_STREAMINTERFACE_HEADERSIZE

KSPROPERTY_SET PinPropertySet[] =
{
    {
        &KSPROPSETID_Connection,
        sizeof(PinConnectionSet) / sizeof(KSPROPERTY_ITEM),
        (const KSPROPERTY_ITEM*)&PinConnectionSet,
        0,
        NULL
    },
    {
        &KSPROPSETID_Stream,
        sizeof(PinStreamSet) / sizeof(KSPROPERTY_ITEM),
        (const KSPROPERTY_ITEM*)&PinStreamSet,
        0,
        NULL
    }
};

const GUID KSPROPSETID_Connection              = {0x1D58C920L, 0xAC9B, 0x11CF, {0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00}};
const GUID KSPROPSETID_Stream                  = {0x65aaba60L, 0x98ae, 0x11cf, {0xa1, 0x0d, 0x00, 0x20, 0xaf, 0xd1, 0x56, 0xe4}};
const GUID KSPROPSETID_Clock                   = {0xDF12A4C0L, 0xAC17, 0x11CF, {0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00}};
const GUID KSEVENTSETID_Clock                    = {STATIC_KSEVENTSETID_Clock};

NTSTATUS
NTAPI
IKsPin_PinStreamAllocator(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

static
VOID
IKsPin_ReleaseMasterClock(
    IN IKsPinImpl * This)
{
    PFILE_OBJECT FileObject = This->ClockFileObject;

    RtlZeroMemory(&This->ClockTable, sizeof(KSCLOCK_FUNCTIONTABLE));
    This->ClockFileObject = NULL;

    if (FileObject)
        ObDereferenceObject(FileObject);
}

NTSTATUS
NTAPI
IKsPin_PinMasterClock(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PIO_STACK_LOCATION IoStack;
    PKSIOBJECT_HEADER ObjectHeader;
    IKsPinImpl * This;
    NTSTATUS Status = STATUS_SUCCESS;
    PHANDLE Handle;
    PFILE_OBJECT FileObject;
    KPROCESSOR_MODE Mode;
    KSPROPERTY Property;
    KSCLOCK_FUNCTIONTABLE ClockTable;
    ULONG BytesReturned;

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    DPRINT("IKsPin_PinMasterClock\n");

    /* sanity check */
    ASSERT(IoStack->FileObject);
    ASSERT(IoStack->FileObject->FsContext2);

    /* get the object header */
    ObjectHeader = (PKSIOBJECT_HEADER)IoStack->FileObject->FsContext2;

    /* sanity check */
    ASSERT(ObjectHeader);

    /* locate ks pin implementation from KSPIN offset */
    This = (IKsPinImpl*)CONTAINING_RECORD(ObjectHeader->ObjectType, IKsPinImpl, Pin);

    /* sanity check */
    ASSERT(This);

    Handle = (PHANDLE)Data;

    if (Request->Flags & KSPROPERTY_TYPE_GET)
    {
        if (This->Pin.Descriptor->PinDescriptor.Communication != KSPIN_COMMUNICATION_NONE &&
            This->Pin.Descriptor->Dispatch &&
            (This->Pin.Descriptor->Flags & KSPIN_FLAG_IMPLEMENT_CLOCK))
        {
            *Handle = NULL;
            Status = STATUS_SUCCESS;
        }
        else
        {
            /* no clock available */
            Status = STATUS_UNSUCCESSFUL;
        }
    }
    else if (Request->Flags & KSPROPERTY_TYPE_SET)
    {
        if (This->Pin.ClientState != KSSTATE_STOP)
        {
            /* can only set in stopped state */
            Status = STATUS_INVALID_DEVICE_STATE;
        }
        else
        {
            if (*Handle)
            {
                Mode = ExGetPreviousMode();

                Status = ObReferenceObjectByHandle(*Handle, SYNCHRONIZE | DIRECTORY_QUERY, *IoFileObjectType, Mode, (PVOID*)&FileObject, NULL);

                DPRINT("IKsPin_PinMasterClock ObReferenceObjectByHandle %lx\n", Status);
                if (NT_SUCCESS(Status))
                {
                    Property.Set = KSPROPSETID_Clock;
                    Property.Id = KSPROPERTY_CLOCK_FUNCTIONTABLE;
                    Property.Flags = KSPROPERTY_TYPE_GET;

                    RtlZeroMemory(&ClockTable, sizeof(ClockTable));
                    BytesReturned = 0;
                    Status = KsSynchronousIoControlDevice(FileObject, KernelMode, IOCTL_KS_PROPERTY, &Property, sizeof(KSPROPERTY), &ClockTable, sizeof(KSCLOCK_FUNCTIONTABLE), &BytesReturned);
                    if (NT_SUCCESS(Status) && BytesReturned != sizeof(KSCLOCK_FUNCTIONTABLE))
                    {
                        /* this is not a clock */
                        Status = STATUS_INVALID_PARAMETER;
                    }

                    DPRINT("IKsPin_PinMasterClock KSPROPERTY_CLOCK_FUNCTIONTABLE %lx\n", Status);

                    if (NT_SUCCESS(Status))
                    {
                        /* the pin holds a reference to its clock until it gets another one */
                        IKsPin_ReleaseMasterClock(This);
                        This->ClockTable = ClockTable;
                        This->ClockFileObject = FileObject;
                    }
                    else
                    {
                        ObDereferenceObject(FileObject);
                    }
                }
            }
            else
            {
                /* zeroing clock handle */
                IKsPin_ReleaseMasterClock(This);
                Status = STATUS_SUCCESS;
            }
        }
    }

    DPRINT("IKsPin_PinMasterClock Status %lx\n", Status);
    return Status;
}



NTSTATUS
NTAPI
IKsPin_PinPipeId(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}


NTSTATUS
NTAPI
IKsPin_PinStatePropertyHandler(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PIO_STACK_LOCATION IoStack;
    PKSIOBJECT_HEADER ObjectHeader;
    IKsPinImpl * This;
    NTSTATUS Status = STATUS_SUCCESS;
    KSSTATE OldState;
    PKSSTATE NewState;

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    DPRINT("IKsPin_PinStatePropertyHandler\n");

    /* sanity check */
    ASSERT(IoStack->FileObject);
    ASSERT(IoStack->FileObject->FsContext2);

    /* get the object header */
    ObjectHeader = (PKSIOBJECT_HEADER)IoStack->FileObject->FsContext2;

    /* locate ks pin implementation from KSPIN offset */
    This = (IKsPinImpl*)CONTAINING_RECORD(ObjectHeader->ObjectType, IKsPinImpl, Pin);

    /* acquire control mutex */
    KeWaitForSingleObject(This->BasicHeader.ControlMutex, Executive, KernelMode, FALSE, NULL);

    /* grab state */
    NewState = (PKSSTATE)Data;

    if (Request->Flags & KSPROPERTY_TYPE_GET)
    {
        *NewState = This->Pin.DeviceState;
        Irp->IoStatus.Information = sizeof(KSSTATE);
    }
    else if (Request->Flags & KSPROPERTY_TYPE_SET)
    {
        if (This->Pin.Descriptor->Dispatch && This->Pin.Descriptor->Dispatch->SetDeviceState)
        {
            /* backup old state */
            OldState = This->Pin.ClientState;

            /* set new state */
            This->Pin.ClientState  = *NewState;
            This->Pin.DeviceState = KSSTATE_RUN;

            /* check if it supported */
            Status = This->Pin.Descriptor->Dispatch->SetDeviceState(&This->Pin, *NewState, OldState);

            DPRINT("IKsPin_PinStatePropertyHandler NewState %lu Result %lx\n", *NewState, Status);

            if (!NT_SUCCESS(Status))
            {
                /* revert to old state */
                This->Pin.ClientState = OldState;
                This->Pin.DeviceState = OldState;
                DPRINT("IKsPin_PinStatePropertyHandler failed to set state %lx Result %lx\n", *NewState, Status);
            }
            else
            {
                /* update device state */
                This->Pin.DeviceState = *NewState;
            }
        }
        else
        {
            /* just set new state */
            This->Pin.DeviceState = *NewState;
            This->Pin.ClientState = *NewState;
        }

        /* The clock of the pin runs while the pin does */
        if (NT_SUCCESS(Status) && This->DefaultClock)
        {
            if (KsGetDefaultClockState(This->DefaultClock) == KSSTATE_STOP)
                KsSetDefaultClockTime(This->DefaultClock, 0);
            KsSetDefaultClockState(This->DefaultClock, *NewState);
        }

        /* A stopped pin keeps no frames. Clients wait for them to come back */
        if (NT_SUCCESS(Status) && *NewState == KSSTATE_STOP)
            KspFailStreamIrps(This, STATUS_CANCELLED);
    }

    /* release processing mutex */
    KeReleaseMutex(This->BasicHeader.ControlMutex, FALSE);

    DPRINT("IKsPin_PinStatePropertyHandler Status %lx\n", Status);
    return Status;
}

NTSTATUS
NTAPI
IKsPin_PinAllocatorFramingPropertyHandler(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PIO_STACK_LOCATION IoStack;
    PKSIOBJECT_HEADER ObjectHeader;
    IKsPinImpl * This;
    ULONG Size;
    NTSTATUS Status = STATUS_SUCCESS;

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* sanity check */
    ASSERT(IoStack->FileObject);
    ASSERT(IoStack->FileObject->FsContext2);

    /* get the object header */
    ObjectHeader = (PKSIOBJECT_HEADER)IoStack->FileObject->FsContext2;

    /* locate ks pin implementation from KSPIN offset */
    This = (IKsPinImpl*)CONTAINING_RECORD(ObjectHeader->ObjectType, IKsPinImpl, Pin);

    /* setting allocator flags is not supported */
    ASSERT(!(Request->Flags & KSPROPERTY_TYPE_SET));

    /* acquire control mutex */
    KeWaitForSingleObject(This->BasicHeader.ControlMutex, Executive, KernelMode, FALSE, NULL);

    if (This->Pin.Descriptor->AllocatorFraming)
    {
        /* calculate size */
        Size = FIELD_OFFSET(KSALLOCATOR_FRAMING_EX, FramingItem[0]) + This->Pin.Descriptor->AllocatorFraming->CountItems * sizeof(KS_FRAMING_ITEM);

        if (IoStack->Parameters.DeviceIoControl.OutputBufferLength == 0)
        {
            /* no buffer */
            Status = STATUS_BUFFER_OVERFLOW;
        }
        else if (Size > IoStack->Parameters.DeviceIoControl.OutputBufferLength)
        {
            /* buffer too small */
            Status = STATUS_BUFFER_TOO_SMALL;
        }
        else
        {
            /* copy buffer */
            RtlMoveMemory(Data, This->Pin.Descriptor->AllocatorFraming, Size);
        }

        /* store size */
        Irp->IoStatus.Information = Size;
    }
    else
    {
        /* no allocator framing details */
        Status = STATUS_NOT_FOUND;
    }

    /* release processing mutex */
    KeReleaseMutex(This->BasicHeader.ControlMutex, FALSE);

    DPRINT("IKsPin_PinAllocatorFramingPropertyHandler Status %lx\n", Status);

    return Status;
}

NTSTATUS
NTAPI
IKsPin_PinDataFormatPropertyHandler(
    IN PIRP Irp,
    IN PKSPROPERTY Request,
    IN OUT PVOID Data)
{
    PIO_STACK_LOCATION IoStack;
    PKSIOBJECT_HEADER ObjectHeader;
    IKsPinImpl * This;
    NTSTATUS Status = STATUS_SUCCESS;

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    DPRINT("IKsPin_PinDataFormatPropertyHandler\n");

    /* sanity check */
    ASSERT(IoStack->FileObject);
    ASSERT(IoStack->FileObject->FsContext2);

    /* get the object header */
    ObjectHeader = (PKSIOBJECT_HEADER)IoStack->FileObject->FsContext2;

    /* locate ks pin implementation from KSPIN offset */
    This = (IKsPinImpl*)CONTAINING_RECORD(ObjectHeader->ObjectType, IKsPinImpl, Pin);

    /* acquire control mutex */
    KeWaitForSingleObject(This->BasicHeader.ControlMutex, Executive, KernelMode, FALSE, NULL);

    if (Request->Flags & KSPROPERTY_TYPE_GET)
    {
        if (IoStack->Parameters.DeviceIoControl.OutputBufferLength < This->Pin.ConnectionFormat->FormatSize)
        {
            /* buffer too small */
            Irp->IoStatus.Information = This->Pin.ConnectionFormat->FormatSize;
            Status = STATUS_BUFFER_TOO_SMALL;
        }
        else
        {
            /* copy format */
            RtlMoveMemory(Data, This->Pin.ConnectionFormat, This->Pin.ConnectionFormat->FormatSize);
        }
    }
    else if (Request->Flags & KSPROPERTY_TYPE_SET)
    {
        /* set format */
        if (This->Pin.Descriptor->Flags & KSPIN_FLAG_FIXED_FORMAT)
        {
            /* format cannot be changed */
            Status = STATUS_INVALID_DEVICE_REQUEST;
        }
        else if (IoStack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(KSDATAFORMAT) ||
                 ((PKSDATAFORMAT)Data)->FormatSize < sizeof(KSDATAFORMAT) ||
                 ((PKSDATAFORMAT)Data)->FormatSize > IoStack->Parameters.DeviceIoControl.OutputBufferLength)
        {
            /* we rely on the size later */
            Status = STATUS_INVALID_BUFFER_SIZE;
        }
        else
        {
            /* FIXME check if the format is supported */
            Status = _KsEdit(This->Pin.Bag, (PVOID*)&This->Pin.ConnectionFormat, IoStack->Parameters.DeviceIoControl.OutputBufferLength, This->Pin.ConnectionFormat->FormatSize, 0);

            if (NT_SUCCESS(Status))
            {
                /* store new format */
                RtlMoveMemory(This->Pin.ConnectionFormat, Data, IoStack->Parameters.DeviceIoControl.OutputBufferLength);
            }
        }
    }

    /* release processing mutex */
    KeReleaseMutex(This->BasicHeader.ControlMutex, FALSE);

    DPRINT("IKsPin_PinDataFormatPropertyHandler Status %lx\n", Status);

    return Status;
}

NTSTATUS
NTAPI
IKsPin_fnQueryInterface(
    IKsPin * iface,
    IN  REFIID refiid,
    OUT PVOID* Output)
{
    NTSTATUS Status;
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, BasicHeader.OuterUnknown);

    if (IsEqualGUIDAligned(refiid, &IID_IUnknown))
    {
        *Output = &This->BasicHeader.OuterUnknown;
        _InterlockedIncrement(&This->ref);
        return STATUS_SUCCESS;
    }


    if (This->BasicHeader.ClientAggregate)
    {
         /* using client aggregate */
         Status = This->BasicHeader.ClientAggregate->lpVtbl->QueryInterface(This->BasicHeader.ClientAggregate, refiid, Output);

         if (NT_SUCCESS(Status))
         {
             /* client aggregate supports interface */
             return Status;
         }
    }

    DPRINT("IKsPin_fnQueryInterface no interface\n");
    return STATUS_NOT_SUPPORTED;
}

ULONG
NTAPI
IKsPin_fnAddRef(
    IKsPin * iface)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, BasicHeader.OuterUnknown);

    return InterlockedIncrement(&This->ref);
}

ULONG
NTAPI
IKsPin_fnRelease(
    IKsPin * iface)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, BasicHeader.OuterUnknown);

    InterlockedDecrement(&This->ref);

    if (This->ref == 0)
    {
        FreeItem(This);
        return 0;
    }
    /* Return new reference count */
    return This->ref;
}

NTSTATUS
NTAPI
IKsPin_fnTransferKsIrp(
    IN IKsPin *iface,
    IN PIRP Irp,
    IN IKsTransport **OutTransport)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

VOID
NTAPI
IKsPin_fnDiscardKsIrp(
    IN IKsPin *iface,
    IN PIRP Irp,
    IN IKsTransport * *OutTransport)
{
    UNIMPLEMENTED;
}


NTSTATUS
NTAPI
IKsPin_fnConnect(
    IN IKsPin *iface,
    IN IKsTransport * TransportIn,
    OUT IKsTransport ** OutTransportIn,
    OUT IKsTransport * *OutTransportOut,
    IN KSPIN_DATAFLOW DataFlow)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
IKsPin_fnSetDeviceState(
    IN IKsPin *iface,
    IN KSSTATE OldState,
    IN KSSTATE NewState,
    IN IKsTransport * *OutTransport)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

VOID
NTAPI
IKsPin_fnSetResetState(
    IN IKsPin *iface,
    IN KSRESET ResetState,
    OUT IKsTransport * * OutTransportOut)
{
    UNIMPLEMENTED;
}

NTSTATUS
NTAPI
IKsPin_fnGetTransportConfig(
    IN IKsPin *iface,
    IN struct KSPTRANSPORTCONFIG * TransportConfig,
    OUT IKsTransport ** OutTransportIn,
    OUT IKsTransport ** OutTransportOut)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
IKsPin_fnSetTransportConfig(
    IN IKsPin *iface,
    IN struct KSPTRANSPORTCONFIG const * TransportConfig,
    OUT IKsTransport ** OutTransportIn,
    OUT IKsTransport ** OutTransportOut)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
IKsPin_fnResetTransportConfig(
    IN IKsPin *iface,
    OUT IKsTransport ** OutTransportIn,
    OUT IKsTransport ** OutTransportOut)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

PKSPIN
NTAPI
IKsPin_fnGetStruct(
    IN IKsPin *iface)
{
    UNIMPLEMENTED;
    return NULL;
}

PKSPROCESSPIN
NTAPI
IKsPin_fnGetProcessPin(
    IN IKsPin *iface)
{
    UNIMPLEMENTED;
    return NULL;
}

NTSTATUS
NTAPI
IKsPin_fnAttemptBypass(
    IN IKsPin *iface)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
IKsPin_fnAttemptUnbypass(
    IN IKsPin *iface)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

VOID
NTAPI
IKsPin_fnGenerateConnectionEvents(
    IN IKsPin *iface,
    IN ULONG EventMask)
{
    UNIMPLEMENTED;
}

NTSTATUS
NTAPI
IKsPin_fnClientSetDeviceState(
    IN IKsPin *iface,
    IN KSSTATE StateIn,
    IN KSSTATE StateOut)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

static IKsPinVtbl vt_IKsPin =
{
    IKsPin_fnQueryInterface,
    IKsPin_fnAddRef,
    IKsPin_fnRelease,
    IKsPin_fnTransferKsIrp,
    IKsPin_fnDiscardKsIrp,
    IKsPin_fnConnect,
    IKsPin_fnSetDeviceState,
    IKsPin_fnSetResetState,
    IKsPin_fnGetTransportConfig,
    IKsPin_fnSetTransportConfig,
    IKsPin_fnResetTransportConfig,
    IKsPin_fnGetStruct,
    IKsPin_fnGetProcessPin,
    IKsPin_fnAttemptBypass,
    IKsPin_fnAttemptUnbypass,
    IKsPin_fnGenerateConnectionEvents,
    IKsPin_fnClientSetDeviceState
};


//==============================================================

NTSTATUS
NTAPI
IKsReferenceClock_fnQueryInterface(
    IKsReferenceClock * iface,
    IN  REFIID refiid,
    OUT PVOID* Output)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, lpVtblReferenceClock);

    return IKsPin_fnQueryInterface((IKsPin*)&This->BasicHeader.OuterUnknown, refiid, Output);
}

ULONG
NTAPI
IKsReferenceClock_fnAddRef(
    IKsReferenceClock * iface)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, lpVtblReferenceClock);

    return IKsPin_fnAddRef((IKsPin*)&This->BasicHeader.OuterUnknown);
}

ULONG
NTAPI
IKsReferenceClock_fnRelease(
    IKsReferenceClock * iface)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, lpVtblReferenceClock);

    return IKsPin_fnRelease((IKsPin*)&This->BasicHeader.OuterUnknown);
}

LONGLONG
NTAPI
IKsReferenceClock_fnGetTime(
    IKsReferenceClock * iface)
{
    LONGLONG Result;

    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, lpVtblReferenceClock);


    DPRINT("IKsReferenceClock_fnGetTime\n");

    if (!This->ClockFileObject || !This->ClockTable.GetTime)
    {
        Result = 0;
    }
    else
    {
        Result = This->ClockTable.GetTime(This->ClockFileObject);
    }

    return Result;
}

LONGLONG
NTAPI
IKsReferenceClock_fnGetPhysicalTime(
    IKsReferenceClock * iface)
{
    LONGLONG Result;

    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, lpVtblReferenceClock);

    DPRINT("IKsReferenceClock_fnGetPhysicalTime\n");


    if (!This->ClockFileObject || !This->ClockTable.GetPhysicalTime)
    {
        Result = 0;
    }
    else
    {
        Result = This->ClockTable.GetPhysicalTime(This->ClockFileObject);
    }

    return Result;
}


LONGLONG
NTAPI
IKsReferenceClock_fnGetCorrelatedTime(
    IKsReferenceClock * iface,
    OUT PLONGLONG SystemTime)
{
    LONGLONG Result;

    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, lpVtblReferenceClock);

    DPRINT("IKsReferenceClock_fnGetCorrelatedTime\n");

    if (!This->ClockFileObject || !This->ClockTable.GetCorrelatedTime)
    {
        Result = 0;
    }
    else
    {
        Result = This->ClockTable.GetCorrelatedTime(This->ClockFileObject, SystemTime);
    }

    return Result;
}


LONGLONG
NTAPI
IKsReferenceClock_fnGetCorrelatedPhysicalTime(
    IKsReferenceClock * iface,
    OUT PLONGLONG SystemTime)
{
    LONGLONG Result;

    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, lpVtblReferenceClock);

    DPRINT("IKsReferenceClock_fnGetCorrelatedPhysicalTime\n");

    if (!This->ClockFileObject || !This->ClockTable.GetCorrelatedPhysicalTime)
    {
        Result = 0;
    }
    else
    {
        Result = This->ClockTable.GetCorrelatedPhysicalTime(This->ClockFileObject, SystemTime);
    }

    return Result;
}

NTSTATUS
NTAPI
IKsReferenceClock_fnGetResolution(
    IKsReferenceClock * iface,
    OUT PKSRESOLUTION Resolution)
{
    KSPROPERTY Property;
    ULONG BytesReturned;

    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, lpVtblReferenceClock);

    DPRINT("IKsReferenceClock_fnGetResolution\n");

    if (!This->ClockFileObject)
    {
        Resolution->Error = 0;
        Resolution->Granularity = 1;
        DPRINT("IKsReferenceClock_fnGetResolution Using HACK\n");
        return STATUS_SUCCESS;
    }


    if (!This->ClockFileObject)
        return STATUS_DEVICE_NOT_READY;


    Property.Set = KSPROPSETID_Clock;
    Property.Id = KSPROPERTY_CLOCK_RESOLUTION;
    Property.Flags = KSPROPERTY_TYPE_GET;

    return KsSynchronousIoControlDevice(This->ClockFileObject, KernelMode, IOCTL_KS_PROPERTY, &Property, sizeof(KSPROPERTY), Resolution, sizeof(KSRESOLUTION), &BytesReturned);

}

NTSTATUS
NTAPI
IKsReferenceClock_fnGetState(
    IKsReferenceClock * iface,
     OUT PKSSTATE State)
{
    KSPROPERTY Property;
    ULONG BytesReturned;

    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(iface, IKsPinImpl, lpVtblReferenceClock);

    DPRINT("IKsReferenceClock_fnGetState\n");

    if (!This->ClockFileObject)
    {
        *State = This->Pin.ClientState;
        DPRINT("IKsReferenceClock_fnGetState Using HACK\n");
        return STATUS_SUCCESS;
    }


    if (!This->ClockFileObject)
        return STATUS_DEVICE_NOT_READY;


    Property.Set = KSPROPSETID_Clock;
    Property.Id = KSPROPERTY_CLOCK_STATE;
    Property.Flags = KSPROPERTY_TYPE_GET;

    return KsSynchronousIoControlDevice(This->ClockFileObject, KernelMode, IOCTL_KS_PROPERTY, &Property, sizeof(KSPROPERTY), State, sizeof(KSSTATE), &BytesReturned);
}

static IKsReferenceClockVtbl vt_ReferenceClock =
{
    IKsReferenceClock_fnQueryInterface,
    IKsReferenceClock_fnAddRef,
    IKsReferenceClock_fnRelease,
    IKsReferenceClock_fnGetTime,
    IKsReferenceClock_fnGetPhysicalTime,
    IKsReferenceClock_fnGetCorrelatedTime,
    IKsReferenceClock_fnGetCorrelatedPhysicalTime,
    IKsReferenceClock_fnGetResolution,
    IKsReferenceClock_fnGetState
};


//==============================================================


/*
    @implemented
*/
VOID
NTAPI
KsPinAcquireProcessingMutex(
    IN PKSPIN  Pin)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    KeWaitForSingleObject(&This->ProcessingMutex, Executive, KernelMode, FALSE, NULL);
}

/*
    @implemented
*/
VOID
NTAPI
KsPinAttachAndGate(
    IN PKSPIN Pin,
    IN PKSGATE AndGate OPTIONAL)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    /* FIXME attach to filter's and gate (filter-centric processing) */

    This->AttachedGate = AndGate;
    This->OrGate = FALSE;
}

/*
    @implemented
*/
VOID
NTAPI
KsPinAttachOrGate(
    IN PKSPIN Pin,
    IN PKSGATE OrGate OPTIONAL)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    /* FIXME attach to filter's and gate (filter-centric processing) */

    This->AttachedGate = OrGate;
    This->OrGate = TRUE;
}

/*
    @implemented
*/
PKSGATE
NTAPI
KsPinGetAndGate(
    IN PKSPIN  Pin)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    return This->AttachedGate;
}

/* Both USB completions and newly queued buffers can wake a pin.
 * Count attempts, not IRPs: buffers can wait on a frame and vice versa. */
static VOID
KspProcessPin(IKsPinImpl *This)
{
    KsPinAcquireProcessingMutex(&This->Pin);
    if (!This->Closing && !This->DeviceRemoved &&
        (!(This->Pin.Descriptor->Flags & KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY) ||
         This->Pin.DeviceState == KSSTATE_RUN))
    {
        This->Pin.Descriptor->Dispatch->Process(&This->Pin);
    }
    KsPinReleaseProcessingMutex(&This->Pin);
}

VOID
NTAPI
KsPinAttemptProcessing(
    IN PKSPIN Pin,
    IN BOOLEAN Asynchronous)
{
    IKsPinImpl *This = CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    if (!This->PinWorker || This->Closing || This->DeviceRemoved)
        return;
    if (Asynchronous || KeGetCurrentIrql() != PASSIVE_LEVEL)
        KsIncrementCountedWorker(This->PinWorker);
    else
        KspProcessPin(This);
}

/*
    @unimplemented
*/
NTSTATUS
NTAPI
KsPinGetAvailableByteCount(
    IN PKSPIN  Pin,
    OUT PLONG  InputDataBytes OPTIONAL,
    OUT PLONG  OutputBufferBytes OPTIONAL)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

/*
    @unimplemented
*/
NTSTATUS
NTAPI
KsPinGetConnectedFilterInterface(
    IN PKSPIN  Pin,
    IN const GUID*  InterfaceId,
    OUT PVOID*  Interface)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

/*
    @unimplemented
*/
PDEVICE_OBJECT
NTAPI
KsPinGetConnectedPinDeviceObject(
    IN PKSPIN Pin)
{
    UNIMPLEMENTED;
    return NULL;
}

/*
    @unimplemented
*/
PFILE_OBJECT
NTAPI
KsPinGetConnectedPinFileObject(
    IN PKSPIN Pin)
{
    UNIMPLEMENTED;
    return NULL;
}

/*
    @unimplemented
*/
NTSTATUS
NTAPI
KsPinGetConnectedPinInterface(
    IN PKSPIN  Pin,
    IN const GUID*  InterfaceId,
    OUT PVOID*  Interface)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

/*
    @unimplemented
*/
VOID
NTAPI
KsPinGetCopyRelationships(
    IN PKSPIN Pin,
    OUT PKSPIN* CopySource,
    OUT PKSPIN* DelegateBranch)
{
    UNIMPLEMENTED;
}

/*
    @implemented
*/
PKSPIN
NTAPI
KsPinGetNextSiblingPin(
    IN PKSPIN  Pin)
{
    return KsGetNextSibling((PVOID)Pin);
}

/*
    @implemented
*/
PKSFILTER
NTAPI
KsPinGetParentFilter(
    IN PKSPIN  Pin)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    /* return parent filter */
    return This->BasicHeader.Parent.KsFilter;
}

/*
    @implemented
*/
NTSTATUS
NTAPI
KsPinGetReferenceClockInterface(
    IN PKSPIN  Pin,
    OUT PIKSREFERENCECLOCK*  Interface)
{
    NTSTATUS Status = STATUS_DEVICE_NOT_READY;
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    if (This->ClockFileObject)
    {
        /* clock is available */
        *Interface = (PIKSREFERENCECLOCK)&This->lpVtblReferenceClock;
        Status = STATUS_SUCCESS;
    }

    DPRINT("KsPinGetReferenceClockInterface Pin %p Interface %p Status %x\n", Pin, Interface, Status);
    return Status;
}

/*
    @implemented
*/
VOID
NTAPI
KsPinRegisterFrameReturnCallback(
    IN PKSPIN  Pin,
    IN PFNKSPINFRAMERETURN  FrameReturn)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    /* register frame return callback */
    This->FrameReturn = FrameReturn;
}

/*
    @implemented
*/
VOID
NTAPI
KsPinRegisterHandshakeCallback(
    IN PKSPIN  Pin,
    IN PFNKSPINHANDSHAKE  Handshake)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    /* register private protocol handshake callback */
    This->Handshake = Handshake;
}

/*
    @implemented
*/
VOID
NTAPI
KsPinRegisterIrpCompletionCallback(
    IN PKSPIN  Pin,
    IN PFNKSPINIRPCOMPLETION  IrpCompletion)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    /* register irp completion callback */
    This->IrpCompletion = IrpCompletion;
}

/*
    @implemented
*/
VOID
NTAPI
KsPinRegisterPowerCallbacks(
    IN PKSPIN  Pin,
    IN PFNKSPINPOWER  Sleep OPTIONAL,
    IN PFNKSPINPOWER  Wake OPTIONAL)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    /* register power callbacks */
    This->Sleep = Sleep;
    This->Wake = Wake;
}

/*
    @implemented
*/
VOID
NTAPI
KsPinReleaseProcessingMutex(
    IN PKSPIN  Pin)
{
    IKsPinImpl * This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    /* release processing mutex */
    KeReleaseMutex(&This->ProcessingMutex, FALSE);
}

/*
    @implemented
*/
KSDDKAPI
PKSPIN
NTAPI
KsGetPinFromIrp(
    IN PIRP Irp)
{
    PKSIOBJECT_HEADER ObjectHeader;
    PKSPIN Pin;
    PKSBASIC_HEADER Header;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    DPRINT("KsGetPinFromIrp\n");

    /* get object header */
    ObjectHeader = (PKSIOBJECT_HEADER)IoStack->FileObject->FsContext2;

    if (!ObjectHeader)
        return NULL;

    Pin = (PKSPIN)ObjectHeader->ObjectType;
    Header = (PKSBASIC_HEADER)((ULONG_PTR)Pin - sizeof(KSBASIC_HEADER));

    /* sanity check */
    ASSERT(Header->Type == KsObjectTypePin);

    /* return object type */
    return Pin;
}



/*
    @unimplemented
*/
VOID
NTAPI
KsPinSetPinClockTime(
    IN PKSPIN  Pin,
    IN LONGLONG  Time)
{
    UNIMPLEMENTED;
}

/*
    @unimplemented
*/
NTSTATUS
NTAPI
KsPinSubmitFrame(
    IN PKSPIN  Pin,
    IN PVOID  Data  OPTIONAL,
    IN ULONG  Size  OPTIONAL,
    IN PKSSTREAM_HEADER  StreamHeader  OPTIONAL,
    IN PVOID  Context  OPTIONAL)
{
    UNIMPLEMENTED;
    return STATUS_UNSUCCESSFUL;
}

/*
    @unimplemented
*/
KSDDKAPI
NTSTATUS
NTAPI
KsPinSubmitFrameMdl(
    IN PKSPIN  Pin,
    IN PMDL  Mdl  OPTIONAL,
    IN PKSSTREAM_HEADER  StreamHeader  OPTIONAL,
    IN PVOID  Context  OPTIONAL)
{
    UNIMPLEMENTED;
    return STATUS_UNSUCCESSFUL;
}

/*
    @unimplemented
*/
KSDDKAPI
BOOLEAN
NTAPI
KsProcessPinUpdate(
    IN PKSPROCESSPIN  ProcessPin)
{
    UNIMPLEMENTED;
    return FALSE;
}

static
PKSSTREAM_HEADER
KspGetStreamHeader(
    _In_ PIRP Irp)
{
    if (Irp->RequestorMode == UserMode)
        return Irp->AssociatedIrp.SystemBuffer;
    return Irp->UserBuffer;
}

static
VOID
KspAddPointerReference(
    _Inout_ PKSISTREAM_POINTER Pointer)
{
    InterlockedIncrement(&Pointer->References);
}

static
VOID
KspReleasePointer(
    _Inout_ PKSISTREAM_POINTER Pointer)
{
    /* The leading edge is a part of the pin, its last reference stays */
    if (InterlockedDecrement(&Pointer->References) == 0)
        FreeItem(Pointer);
}

static KDEFERRED_ROUTINE KspStreamPointerTimeout;

static
VOID
NTAPI
KspStreamPointerTimeout(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PKSISTREAM_POINTER Pointer = DeferredContext;

    /* This can delete the stream pointer */
    if (!Pointer->Deleted)
        Pointer->TimeoutCallback(&Pointer->StreamPointer);
    KspReleasePointer(Pointer);
}

static
VOID
KspInitializePointer(
    _In_ IKsPinImpl *This,
    _Out_ PKSISTREAM_POINTER Pointer)
{
    RtlZeroMemory(Pointer, sizeof(*Pointer));
    KeInitializeTimer(&Pointer->Timer);
    KeInitializeDpc(&Pointer->TimerDpc, KspStreamPointerTimeout, Pointer);
    Pointer->References = 1;
    Pointer->Pin = &This->Pin;
    Pointer->StreamPointer.Pin = &This->Pin;
    if (This->Pin.Descriptor->PinDescriptor.DataFlow == KSPIN_DATAFLOW_IN)
        Pointer->StreamPointer.Offset = &Pointer->StreamPointer.OffsetIn;
    else
        Pointer->StreamPointer.Offset = &Pointer->StreamPointer.OffsetOut;
}

/* Move a frame that nobody uses any more to the finished ones */
static
VOID
KspCheckFrame(
    _In_ IKsPinImpl *This,
    _In_ PIRP Irp)
{
    PKSPFRAME_STATE State = FRAME_STATE(Irp);

    if (State->Clones || State->Leading)
        return;

    if (State->Cancel == FRAME_CANCEL_NONE && !IoSetCancelRoutine(Irp, NULL))
        State->Cancel = FRAME_CANCEL_ROUTINE;

    /* Otherwise the cancellation comes back to it */
    if (State->Cancel == FRAME_CANCEL_NONE || State->Cancel == FRAME_CANCEL_DONE)
    {
        RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
        InsertTailList(&This->FinishedList, &Irp->Tail.Overlay.ListEntry);
    }
}

/* Every use of the frames ends here: tell the clones about canceled frames,
 * release the lock, and complete the finished requests. The pin can be gone
 * when the last request is completed. */
static
VOID
KspReleaseFrameLock(
    _In_ IKsPinImpl *This,
    _In_ KIRQL OldIrql);

static
VOID
NTAPI
KspCancelStreamIrp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PKSIOBJECT_HEADER ObjectHeader = IoGetCurrentIrpStackLocation(Irp)->FileObject->FsContext2;
    IKsPinImpl *This = CONTAINING_RECORD(ObjectHeader->ObjectType, IKsPinImpl, Pin);
    KIRQL OldIrql;

    IoReleaseCancelSpinLock(Irp->CancelIrql);

    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    Irp->IoStatus.Status = STATUS_CANCELLED;
    FRAME_STATE(Irp)->Cancel = FRAME_CANCEL_REQUESTED;
    KspReleaseFrameLock(This, OldIrql);
}

/* The frame has no locked stream pointer */
static
VOID
KspMakeFrameCancelable(
    _In_ PIRP Irp)
{
    if (FRAME_STATE(Irp)->Cancel != FRAME_CANCEL_NONE)
        return;

    IoSetCancelRoutine(Irp, KspCancelStreamIrp);
    if (Irp->Cancel)
    {
        if (IoSetCancelRoutine(Irp, NULL))
        {
            Irp->IoStatus.Status = STATUS_CANCELLED;
            FRAME_STATE(Irp)->Cancel = FRAME_CANCEL_REQUESTED;
        }
        else
        {
            FRAME_STATE(Irp)->Cancel = FRAME_CANCEL_ROUTINE;
        }
    }
}

static
VOID
KspUnlockPointer(
    _Inout_ PKSISTREAM_POINTER Pointer)
{
    if (!Pointer->Locked)
        return;
    Pointer->Locked = FALSE;
    if (--FRAME_LOCKS(Pointer->Irp) == 0)
        KspMakeFrameCancelable(Pointer->Irp);
}

static
VOID
KspLeaveFrame(
    _In_ IKsPinImpl *This,
    _Inout_ PKSISTREAM_POINTER Pointer)
{
    PIRP Irp = Pointer->Irp;

    if (!Irp)
        return;

    KspUnlockPointer(Pointer);
    if (Pointer == &This->LeadingEdgeStreamPointer)
        FRAME_STATE(Irp)->Leading = FALSE;
    else
        FRAME_STATE(Irp)->Clones--;
    Pointer->Number = FRAME_NUMBER(Irp) + 1;
    Pointer->Irp = NULL;
    Pointer->Canceled = FALSE;
    Pointer->Offset = Pointer->Length = 0;
    Pointer->StreamPointer.StreamHeader = NULL;
    Pointer->StreamPointer.Offset->Data = NULL;
    Pointer->StreamPointer.Offset->Count = 0;
    Pointer->StreamPointer.Offset->Remaining = 0;
    KspCheckFrame(This, Irp);
}

static
VOID
KspEnterFrame(
    _In_ IKsPinImpl *This,
    _Inout_ PKSISTREAM_POINTER Pointer,
    _In_ PIRP Irp)
{
    PKSSTREAM_HEADER Header = KspGetStreamHeader(Irp);

    if (Pointer != &This->LeadingEdgeStreamPointer)
        FRAME_STATE(Irp)->Clones++;
    Pointer->Irp = Irp;
    Pointer->Number = FRAME_NUMBER(Irp);
    Pointer->Offset = 0;

    /* The data to play, or the space to fill */
    if (Pointer->StreamPointer.Offset == &Pointer->StreamPointer.OffsetIn)
        Pointer->Length = Header->DataUsed;
    else
        Pointer->Length = Header->FrameExtent;

    /* The probed MDL is mapped in system space. Leave the user address in
     * the header that buffered I/O will copy back on completion. */
    Pointer->Data = Irp->RequestorMode == UserMode
                    ? MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority)
                    : Header->Data;

    Pointer->StreamPointer.StreamHeader = Header;
    Pointer->StreamPointer.Offset->Data = Pointer->Data;
    Pointer->StreamPointer.Offset->Count = Pointer->Length;
    Pointer->StreamPointer.Offset->Remaining = Pointer->Length;
}

/* Find the frame that a stream pointer without one waits for */
static
BOOLEAN
KspFindFrame(
    _In_ IKsPinImpl *This,
    _Inout_ PKSISTREAM_POINTER Pointer)
{
    PLIST_ENTRY Entry;
    PKSISTREAM_POINTER Clone;
    PIRP Irp;

    for (Entry = This->FrameList.Flink; Entry != &This->FrameList; Entry = Entry->Flink)
    {
        Irp = CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);
        if (FRAME_STATE(Irp)->Cancel == FRAME_CANCEL_NONE &&
            (FRAME_STATE(Irp)->Leading || Pointer != &This->LeadingEdgeStreamPointer) &&
            (LONG)(FRAME_NUMBER(Irp) - Pointer->Number) >= 0)
        {
            KspEnterFrame(This, Pointer, Irp);
            return TRUE;
        }
    }

    for (;;)
    {
        Irp = KsRemoveIrpFromCancelableQueue(&This->IrpList, &This->IrpListLock,
                                             KsListEntryHead, KsAcquireAndRemove);
        if (!Irp)
            return FALSE;

        Irp->IoStatus.Status = STATUS_SUCCESS;
        FRAME_STATE(Irp)->Clones = 0;
        FRAME_STATE(Irp)->Leading = TRUE;
        FRAME_STATE(Irp)->Cancel = FRAME_CANCEL_NONE;
        FRAME_LOCKS(Irp) = 0;
        FRAME_NUMBER(Irp) = This->NextFrame++;
        InsertTailList(&This->FrameList, &Irp->Tail.Overlay.ListEntry);
        KspMakeFrameCancelable(Irp);
        if (FRAME_STATE(Irp)->Cancel != FRAME_CANCEL_NONE)
            continue;

        /* The leading edge can be faster than clones that wait for it too */
        for (Clone = This->ClonedStreamPointer; Clone; Clone = Clone->Next)
        {
            if (!Clone->Irp)
                KspEnterFrame(This, Clone, Irp);
        }
        if (!Pointer->Irp)
            KspEnterFrame(This, Pointer, Irp);
        return TRUE;
    }
}

static
BOOLEAN
KspLockPointer(
    _In_ IKsPinImpl *This,
    _Inout_ PKSISTREAM_POINTER Pointer)
{
    PIRP Irp;

    if (Pointer->Locked)
        return TRUE;

    while (Pointer->Irp || KspFindFrame(This, Pointer))
    {
        Irp = Pointer->Irp;
        if (FRAME_STATE(Irp)->Cancel == FRAME_CANCEL_NONE &&
            FRAME_LOCKS(Irp) == 0 && !IoSetCancelRoutine(Irp, NULL))
        {
            FRAME_STATE(Irp)->Cancel = FRAME_CANCEL_ROUTINE;
        }
        if (FRAME_STATE(Irp)->Cancel == FRAME_CANCEL_NONE)
        {
            FRAME_LOCKS(Irp)++;
            Pointer->Locked = TRUE;
            return TRUE;
        }

        /* A clone is told that its frame was canceled, the leading edge goes on */
        if (Pointer != &This->LeadingEdgeStreamPointer)
            break;
        KspLeaveFrame(This, Pointer);
    }
    return FALSE;
}

static
VOID
KspReleaseFrameLock(
    _In_ IKsPinImpl *This,
    _In_ KIRQL OldIrql)
{
    LIST_ENTRY Finished;
    PLIST_ENTRY Entry;
    PKSISTREAM_POINTER Clone;
    PIRP Irp;

    Entry = This->FrameList.Flink;
    while (Entry != &This->FrameList)
    {
        Irp = CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);
        Entry = Entry->Flink;
        if (FRAME_STATE(Irp)->Cancel != FRAME_CANCEL_REQUESTED)
            continue;

        /* The frame has to stay while the lock is released */
        FRAME_STATE(Irp)->Cancel = FRAME_CANCEL_DONE;
        FRAME_STATE(Irp)->Clones++;
        Clone = This->ClonedStreamPointer;
        while (Clone)
        {
            if (Clone->Irp != Irp || !Clone->CancelCallback || Clone->Canceled)
            {
                Clone = Clone->Next;
                continue;
            }

            /* This normally deletes the clone */
            Clone->Canceled = TRUE;
            KeReleaseSpinLock(&This->FrameLock, OldIrql);
            Clone->CancelCallback(&Clone->StreamPointer);
            KeAcquireSpinLock(&This->FrameLock, &OldIrql);
            Clone = This->ClonedStreamPointer;
        }

        if (This->LeadingEdgeStreamPointer.Irp == Irp)
            KspLeaveFrame(This, &This->LeadingEdgeStreamPointer);
        FRAME_STATE(Irp)->Leading = FALSE;
        FRAME_STATE(Irp)->Clones--;
        KspCheckFrame(This, Irp);

        /* The list can be another one now */
        Entry = This->FrameList.Flink;
    }

    InitializeListHead(&Finished);
    while (!IsListEmpty(&This->FinishedList))
        InsertTailList(&Finished, RemoveHeadList(&This->FinishedList));
    KeReleaseSpinLock(&This->FrameLock, OldIrql);

    while (!IsListEmpty(&Finished))
    {
        Irp = CONTAINING_RECORD(RemoveHeadList(&Finished), IRP, Tail.Overlay.ListEntry);
        Irp->IoStatus.Information = NT_SUCCESS(Irp->IoStatus.Status) ? KspGetStreamHeader(Irp)->Size : 0;
        CompleteRequest(Irp, IO_NO_INCREMENT);
    }
}

/* Go on in the frame, and leave it at its end */
static
NTSTATUS
KspAdvanceOffsets(
    _In_ IKsPinImpl *This,
    _Inout_ PKSISTREAM_POINTER Pointer,
    _In_ ULONG InUsed,
    _In_ ULONG OutUsed,
    _In_ BOOLEAN Eject)
{
    PKSSTREAM_POINTER_OFFSET Offset = Pointer->StreamPointer.Offset;
    BOOLEAN Output = Offset == &Pointer->StreamPointer.OffsetOut;
    ULONG Used = Output ? OutUsed : InUsed;

    if (!Pointer->Locked)
        return STATUS_DEVICE_NOT_READY;
    if (Used > Offset->Remaining || (Output ? InUsed : OutUsed))
        return STATUS_INVALID_BUFFER_SIZE;

    Pointer->Offset += Used;
    Offset->Remaining -= Used;
    Offset->Data = (PUCHAR)Pointer->Data + Pointer->Offset;
    if (Output && Used)
        Pointer->StreamPointer.StreamHeader->DataUsed = Pointer->Offset;
    if (Eject || !Offset->Remaining)
        KspLeaveFrame(This, Pointer);
    return STATUS_SUCCESS;
}


/*
    @implemented
*/
KSDDKAPI
PKSSTREAM_POINTER
NTAPI
KsPinGetLeadingEdgeStreamPointer(
    IN PKSPIN Pin,
    IN KSSTREAM_POINTER_STATE State)
{
    IKsPinImpl *This = CONTAINING_RECORD(Pin, IKsPinImpl, Pin);
    PKSSTREAM_POINTER StreamPointer = &This->LeadingEdgeStreamPointer.StreamPointer;
    KIRQL OldIrql;

    if (State == KSSTREAM_POINTER_STATE_LOCKED)
    {
        KeAcquireSpinLock(&This->FrameLock, &OldIrql);
        if (!KspLockPointer(This, &This->LeadingEdgeStreamPointer))
            StreamPointer = NULL;
        KspReleaseFrameLock(This, OldIrql);
    }
    return StreamPointer;
}

/*
    @unimplemented
*/
KSDDKAPI
PKSSTREAM_POINTER
NTAPI
KsPinGetTrailingEdgeStreamPointer(
    IN PKSPIN Pin,
    IN KSSTREAM_POINTER_STATE State)
{
    UNIMPLEMENTED;
    return NULL;
}

/*
    @implemented
*/
KSDDKAPI
NTSTATUS
NTAPI
KsStreamPointerSetStatusCode(
    IN PKSSTREAM_POINTER StreamPointer,
    IN NTSTATUS Status)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);
    IKsPinImpl *This = CONTAINING_RECORD(Pointer->Pin, IKsPinImpl, Pin);
    NTSTATUS Result = STATUS_DEVICE_NOT_READY;
    KIRQL OldIrql;

    /* The request is completed with it when the frame is */
    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    if (Pointer->Irp && FRAME_STATE(Pointer->Irp)->Cancel == FRAME_CANCEL_NONE)
    {
        Pointer->Irp->IoStatus.Status = Status;
        Result = STATUS_SUCCESS;
    }
    KspReleaseFrameLock(This, OldIrql);
    return Result;
}

/*
    @implemented
*/
KSDDKAPI
NTSTATUS
NTAPI
KsStreamPointerLock(
    IN PKSSTREAM_POINTER StreamPointer)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);
    IKsPinImpl *This = CONTAINING_RECORD(Pointer->Pin, IKsPinImpl, Pin);
    BOOLEAN Locked;
    KIRQL OldIrql;

    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    Locked = KspLockPointer(This, Pointer);
    KspReleaseFrameLock(This, OldIrql);
    return Locked ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
}

/* Take the frames away from the driver. Only a clone that is locked keeps its
 * frame, until the driver deletes it. */
static VOID
KspFailFrames(IKsPinImpl *This, NTSTATUS Status)
{
    PLIST_ENTRY Entry;
    PIRP Irp;
    KIRQL OldIrql;

    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    for (Entry = This->FrameList.Flink; Entry != &This->FrameList; Entry = Entry->Flink)
    {
        Irp = CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);
        if (FRAME_STATE(Irp)->Cancel != FRAME_CANCEL_NONE)
            continue;

        if (This->LeadingEdgeStreamPointer.Irp == Irp)
            KspUnlockPointer(&This->LeadingEdgeStreamPointer);
        if (FRAME_STATE(Irp)->Cancel != FRAME_CANCEL_NONE)
            continue;

        if (FRAME_LOCKS(Irp) == 0)
        {
            if (!IoSetCancelRoutine(Irp, NULL))
            {
                FRAME_STATE(Irp)->Cancel = FRAME_CANCEL_ROUTINE;
                continue;
            }
            FRAME_STATE(Irp)->Cancel = FRAME_CANCEL_REQUESTED;
        }
        else
        {
            if (This->LeadingEdgeStreamPointer.Irp == Irp)
                KspLeaveFrame(This, &This->LeadingEdgeStreamPointer);
            FRAME_STATE(Irp)->Leading = FALSE;
        }
        Irp->IoStatus.Status = Status;
    }
    KspReleaseFrameLock(This, OldIrql);
}

/* Complete everything the client has queued to a pin. The driver does not get
 * these buffers any more. */
static VOID
KspFailStreamIrps(IKsPinImpl *This, NTSTATUS Status)
{
    PIRP Irp;

    KsPinAcquireProcessingMutex(&This->Pin);
    KspFailFrames(This, Status);

    while ((Irp = KsRemoveIrpFromCancelableQueue(&This->IrpList, &This->IrpListLock,
                                                 KsListEntryHead, KsAcquireAndRemove)) != NULL)
    {
        Irp->IoStatus.Status = Status;
        Irp->IoStatus.Information = 0;
        CompleteRequest(Irp, IO_NO_INCREMENT);
    }
    KsPinReleaseProcessingMutex(&This->Pin);
}

/* The hardware of a device is gone, but its pins stay until their handles are
 * closed: fail the requests that wait on them, and those still to come. */
VOID
KspRemoveDevicePins(PKSIDEVICE_HEADER DeviceHeader)
{
    PLIST_ENTRY Entry;
    IKsPinImpl *This;

    KeWaitForSingleObject(&DeviceHeader->PinListMutex, Executive, KernelMode, FALSE, NULL);
    DeviceHeader->Removed = TRUE;
    for (Entry = DeviceHeader->PinList.Flink; Entry != &DeviceHeader->PinList; Entry = Entry->Flink)
    {
        This = CONTAINING_RECORD(Entry, IKsPinImpl, Entry);

        /* IKsPin_DispatchKsStream reads this after it has queued its request */
        InterlockedExchange(&This->DeviceRemoved, TRUE);
        KspFailStreamIrps(This, STATUS_DEVICE_REMOVED);
    }
    KeReleaseMutex(&DeviceHeader->PinListMutex, FALSE);
}

static VOID
KspAddDevicePin(IKsPinImpl *This)
{
    PKSIDEVICE_HEADER DeviceHeader = CONTAINING_RECORD(This->BasicHeader.KsDevice, KSIDEVICE_HEADER, KsDevice);

    KeWaitForSingleObject(&DeviceHeader->PinListMutex, Executive, KernelMode, FALSE, NULL);
    This->DeviceRemoved = DeviceHeader->Removed;
    InsertTailList(&DeviceHeader->PinList, &This->Entry);
    KeReleaseMutex(&DeviceHeader->PinListMutex, FALSE);
}

static VOID
KspRemoveDevicePin(IKsPinImpl *This)
{
    PKSIDEVICE_HEADER DeviceHeader = CONTAINING_RECORD(This->BasicHeader.KsDevice, KSIDEVICE_HEADER, KsDevice);

    KeWaitForSingleObject(&DeviceHeader->PinListMutex, Executive, KernelMode, FALSE, NULL);
    RemoveEntryList(&This->Entry);
    KeReleaseMutex(&DeviceHeader->PinListMutex, FALSE);
}

/*
    @implemented
*/
KSDDKAPI
VOID
NTAPI
KsStreamPointerUnlock(
    IN PKSSTREAM_POINTER StreamPointer,
    IN BOOLEAN Eject)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);
    IKsPinImpl *This = CONTAINING_RECORD(Pointer->Pin, IKsPinImpl, Pin);
    KIRQL OldIrql;

    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    if (Eject)
        KspLeaveFrame(This, Pointer);
    else
        KspUnlockPointer(Pointer);
    KspReleaseFrameLock(This, OldIrql);
}

/*
    @implemented
*/
KSDDKAPI
VOID
NTAPI
KsStreamPointerAdvanceOffsetsAndUnlock(
    IN PKSSTREAM_POINTER StreamPointer,
    IN ULONG InUsed,
    IN ULONG OutUsed,
    IN BOOLEAN Eject)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);
    IKsPinImpl *This = CONTAINING_RECORD(Pointer->Pin, IKsPinImpl, Pin);
    KIRQL OldIrql;

    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    if (KspAdvanceOffsets(This, Pointer, InUsed, OutUsed, Eject) == STATUS_INVALID_BUFFER_SIZE)
    {
        Pointer->Irp->IoStatus.Status = STATUS_INVALID_BUFFER_SIZE;
        KspLeaveFrame(This, Pointer);
    }
    KspUnlockPointer(Pointer);
    KspReleaseFrameLock(This, OldIrql);
}

/*
    @implemented
*/
KSDDKAPI
VOID
NTAPI
KsStreamPointerDelete(
    IN PKSSTREAM_POINTER StreamPointer)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);
    IKsPinImpl *This = CONTAINING_RECORD(Pointer->Pin, IKsPinImpl, Pin);
    PKSISTREAM_POINTER *Link;
    KIRQL OldIrql;

    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    for (Link = &This->ClonedStreamPointer; *Link && *Link != Pointer; Link = &(*Link)->Next)
        NOTHING;
    if (!*Link)
    {
        /* Only clones can be deleted */
        KspReleaseFrameLock(This, OldIrql);
        return;
    }
    *Link = Pointer->Next;
    Pointer->Deleted = TRUE;
    KspLeaveFrame(This, Pointer);
    KspReleaseFrameLock(This, OldIrql);

    KsStreamPointerCancelTimeout(StreamPointer);
    KspReleasePointer(Pointer);
}

/*
    @implemented
*/
KSDDKAPI
NTSTATUS
NTAPI
KsStreamPointerClone(
    IN PKSSTREAM_POINTER StreamPointer,
    IN PFNKSSTREAMPOINTER CancelCallback OPTIONAL,
    IN ULONG ContextSize,
    OUT PKSSTREAM_POINTER* CloneStreamPointer)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);
    IKsPinImpl *This = CONTAINING_RECORD(Pointer->Pin, IKsPinImpl, Pin);
    PKSISTREAM_POINTER Clone, *Link;
    KIRQL OldIrql;

    if (ContextSize > MAXLONG)
        return STATUS_INSUFFICIENT_RESOURCES;
    Clone = AllocateItem(NonPagedPool, sizeof(*Clone) + ContextSize);
    if (!Clone)
        return STATUS_INSUFFICIENT_RESOURCES;
    KspInitializePointer(This, Clone);
    Clone->CancelCallback = CancelCallback;
    if (ContextSize)
        Clone->StreamPointer.Context = Clone + 1;

    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    if (!Pointer->Irp || FRAME_STATE(Pointer->Irp)->Cancel != FRAME_CANCEL_NONE)
    {
        KspReleaseFrameLock(This, OldIrql);
        FreeItem(Clone);
        return STATUS_DEVICE_NOT_READY;
    }

    /* The same place in the same frame, and locked if the original is */
    KspEnterFrame(This, Clone, Pointer->Irp);
    Clone->Offset = Pointer->Offset;
    Clone->Length = Pointer->Length;
    *Clone->StreamPointer.Offset = *Pointer->StreamPointer.Offset;
    if (Pointer->Locked)
    {
        FRAME_LOCKS(Clone->Irp)++;
        Clone->Locked = TRUE;
    }

    /* The oldest clone is the first */
    for (Link = &This->ClonedStreamPointer; *Link; Link = &(*Link)->Next)
        NOTHING;
    *Link = Clone;
    *CloneStreamPointer = &Clone->StreamPointer;
    KspReleaseFrameLock(This, OldIrql);
    return STATUS_SUCCESS;
}

/*
    @implemented
*/
KSDDKAPI
NTSTATUS
NTAPI
KsStreamPointerAdvanceOffsets(
    IN PKSSTREAM_POINTER StreamPointer,
    IN ULONG InUsed,
    IN ULONG OutUsed,
    IN BOOLEAN Eject)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);
    IKsPinImpl *This = CONTAINING_RECORD(Pointer->Pin, IKsPinImpl, Pin);
    NTSTATUS Status;
    KIRQL OldIrql;

    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    Status = KspAdvanceOffsets(This, Pointer, InUsed, OutUsed, Eject);
    if (NT_SUCCESS(Status) && !KspLockPointer(This, Pointer))
        Status = STATUS_DEVICE_NOT_READY;
    KspReleaseFrameLock(This, OldIrql);
    return Status;
}

/*
    @implemented
*/
KSDDKAPI
NTSTATUS
NTAPI
KsStreamPointerAdvance(
    IN PKSSTREAM_POINTER StreamPointer)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);
    IKsPinImpl *This = CONTAINING_RECORD(Pointer->Pin, IKsPinImpl, Pin);
    NTSTATUS Status = STATUS_SUCCESS;
    BOOLEAN Locked;
    KIRQL OldIrql;

    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    Locked = Pointer->Locked;
    KspLeaveFrame(This, Pointer);
    if (Locked)
    {
        if (!KspLockPointer(This, Pointer))
            Status = STATUS_DEVICE_NOT_READY;
    }
    else
    {
        /* Without a lock it can wait for a frame that does not exist yet */
        KspFindFrame(This, Pointer);
    }
    KspReleaseFrameLock(This, OldIrql);
    return Status;
}

/*
    @implemented
*/
KSDDKAPI
PMDL
NTAPI
KsStreamPointerGetMdl(
    IN PKSSTREAM_POINTER StreamPointer)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);

    return Pointer->Locked ? Pointer->Irp->MdlAddress : NULL;
}

/*
    @implemented
*/
KSDDKAPI
PIRP
NTAPI
KsStreamPointerGetIrp(
    IN PKSSTREAM_POINTER StreamPointer,
    OUT PBOOLEAN FirstFrameInIrp OPTIONAL,
    OUT PBOOLEAN LastFrameInIrp OPTIONAL)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);

    /* A request has exactly one frame */
    if (FirstFrameInIrp)
        *FirstFrameInIrp = Pointer->Irp != NULL;
    if (LastFrameInIrp)
        *LastFrameInIrp = Pointer->Irp != NULL;
    return Pointer->Irp;
}

/*
    @implemented
*/
KSDDKAPI
VOID
NTAPI
KsStreamPointerScheduleTimeout(
    IN PKSSTREAM_POINTER StreamPointer,
    IN PFNKSSTREAMPOINTER Callback,
    IN ULONGLONG Interval)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);
    LARGE_INTEGER DueTime;

    Pointer->TimeoutCallback = Callback;
    DueTime.QuadPart = -(LONGLONG)Interval;

    /* The timer keeps the stream pointer */
    KspAddPointerReference(Pointer);
    if (KeSetTimer(&Pointer->Timer, DueTime, &Pointer->TimerDpc))
        KspReleasePointer(Pointer);
}

/*
    @implemented
*/
KSDDKAPI
VOID
NTAPI
KsStreamPointerCancelTimeout(
    IN PKSSTREAM_POINTER StreamPointer)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);

    if (KeCancelTimer(&Pointer->Timer))
        KspReleasePointer(Pointer);
}

/*
    @implemented
*/
KSDDKAPI
PKSSTREAM_POINTER
NTAPI
KsPinGetFirstCloneStreamPointer(
    IN PKSPIN Pin)
{
    IKsPinImpl *This = CONTAINING_RECORD(Pin, IKsPinImpl, Pin);
    PKSISTREAM_POINTER Clone;
    KIRQL OldIrql;

    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    Clone = This->ClonedStreamPointer;
    KspReleaseFrameLock(This, OldIrql);
    return Clone ? &Clone->StreamPointer : NULL;
}

/*
    @implemented
*/
KSDDKAPI
PKSSTREAM_POINTER
NTAPI
KsStreamPointerGetNextClone(
    IN PKSSTREAM_POINTER StreamPointer)
{
    PKSISTREAM_POINTER Pointer = CONTAINING_RECORD(StreamPointer, KSISTREAM_POINTER, StreamPointer);
    IKsPinImpl *This = CONTAINING_RECORD(Pointer->Pin, IKsPinImpl, Pin);
    PKSISTREAM_POINTER Clone;
    KIRQL OldIrql;

    KeAcquireSpinLock(&This->FrameLock, &OldIrql);
    Clone = Pointer->Next;
    KspReleaseFrameLock(This, OldIrql);
    return Clone ? &Clone->StreamPointer : NULL;
}

VOID
NTAPI
IKsPin_PinCentricWorker(
    IN PVOID Parameter)
{
    IKsPinImpl *This = Parameter;

    do
    {
        KspProcessPin(This);
    } while (KsDecrementCountedWorker(This->PinWorker));
}


NTSTATUS
NTAPI
IKsPin_DispatchKsStream(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp,
    IKsPinImpl * This)
{
    PKSPROCESSPIN_INDEXENTRY ProcessPinIndex;
    PKSSTREAM_HEADER Header;
    PKSFILTER Filter;
    PIO_STACK_LOCATION IoStack;
    NTSTATUS Status = STATUS_SUCCESS;

    DPRINT("IKsPin_DispatchKsStream\n");

    /* FIXME handle reset states */
    ASSERT(This->Pin.ResetState == KSRESET_END);

    /* get current stack location */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* probe stream pointer */
    if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_WRITE_STREAM)
        Status = KsProbeStreamIrp(Irp, KSSTREAM_WRITE | KSPROBE_ALLOCATEMDL | KSPROBE_PROBEANDLOCK | KSPROBE_SYSTEMADDRESS, This->Pin.StreamHeaderSize);
    else
        Status = KsProbeStreamIrp(Irp, KSSTREAM_READ  | KSPROBE_ALLOCATEMDL | KSPROBE_PROBEANDLOCK | KSPROBE_SYSTEMADDRESS, This->Pin.StreamHeaderSize);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("KsProbeStreamIrp failed with %x\n", Status);

        Irp->IoStatus.Status = Status;
        CompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    if (Irp->RequestorMode == UserMode)
        Header = (PKSSTREAM_HEADER)Irp->AssociatedIrp.SystemBuffer;
    else
        Header = (PKSSTREAM_HEADER)Irp->UserBuffer;

    if (!Header)
    {
        DPRINT("NoHeader Canceling Irp %p\n", Irp);
        Irp->IoStatus.Status = STATUS_INSUFFICIENT_RESOURCES;
        CompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    /* A pin-centric request currently carries exactly one stream header. */
    if (Header->Size < sizeof(*Header) ||
        Header->Size != IoStack->Parameters.DeviceIoControl.OutputBufferLength ||
        !Header->FrameExtent || Header->DataUsed > Header->FrameExtent)
    {
        Irp->IoStatus.Status = STATUS_INVALID_BUFFER_SIZE;
        Irp->IoStatus.Information = 0;
        CompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_BUFFER_SIZE;
    }

    if (Irp->RequestorMode == UserMode)
    {
        PVOID Data = Irp->MdlAddress ? MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority) : NULL;
        if (!Data)
        {
            Irp->IoStatus.Status = STATUS_INSUFFICIENT_RESOURCES;
            Irp->IoStatus.Information = 0;
            CompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (!This->PinWorker)
            Header->Data = Data;
    }

    if (This->PinWorker)
    {
        IoMarkIrpPending(Irp);
        KsAddIrpToCancelableQueue(&This->IrpList, &This->IrpListLock, Irp, KsListEntryTail, NULL);

        /* sanity checks */
        ASSERT(!(This->Pin.Descriptor->Flags & KSPIN_FLAG_DISPATCH_LEVEL_PROCESSING));
        ASSERT(This->PinWorker);

        if (This->DeviceRemoved)
            KspFailStreamIrps(This, STATUS_DEVICE_REMOVED);
        else
            KsPinAttemptProcessing(&This->Pin, TRUE);
        Status = STATUS_PENDING;
    }
    else
    {
        /* filter-centric avstream */
        ASSERT(This->Filter);

        ProcessPinIndex = This->Filter->lpVtbl->GetProcessDispatch(This->Filter);
        Filter = This->Filter->lpVtbl->GetStruct(This->Filter);

        ASSERT(ProcessPinIndex);
        ASSERT(Filter);
        ASSERT(Filter->Descriptor);
        ASSERT(Filter->Descriptor->Dispatch);

        if (!Filter->Descriptor->Dispatch->Process)
        {
            /* invalid device request */
            DPRINT("Filter Centric Processing No Process Routine\n");
            Irp->IoStatus.Status = STATUS_UNSUCCESSFUL;
            CompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_UNSUCCESSFUL;
        }

        /* mark irp as pending */
        IoMarkIrpPending(Irp);

        /* add irp to cancelable queue */
        KsAddIrpToCancelableQueue(&This->IrpList, &This->IrpListLock, Irp, KsListEntryTail, NULL /* FIXME */);

        if (This->DeviceRemoved)
        {
            KspFailStreamIrps(This, STATUS_DEVICE_REMOVED);
            return STATUS_PENDING;
        }

        Status = Filter->Descriptor->Dispatch->Process(Filter, ProcessPinIndex);

        DPRINT("IKsPin_DispatchKsStream FilterCentric: Status %lx \n", Status);

    }

    return Status;
}

NTSTATUS
NTAPI
IKsPin_DispatchDeviceIoControl(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;
    PKSIOBJECT_HEADER ObjectHeader;
    IKsPinImpl * This;
    NTSTATUS Status;
    ULONG SetCount = 0;

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* sanity check */
    ASSERT(IoStack->FileObject);
    ASSERT(IoStack->FileObject->FsContext2);

    /* get the object header */
    ObjectHeader = (PKSIOBJECT_HEADER)IoStack->FileObject->FsContext2;

    /* locate ks pin implementation from KSPIN offset */
    This = (IKsPinImpl*)CONTAINING_RECORD(ObjectHeader->ObjectType, IKsPinImpl, Pin);

    /* current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_READ_STREAM ||
        IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_WRITE_STREAM)
    {
        /* handle ks stream packets */
        return IKsPin_DispatchKsStream(DeviceObject, Irp, This);
    }

    /* sanity check */
    ASSERT(This->Pin.Descriptor->AutomationTable);

    if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_METHOD)
    {
        const KSMETHOD_SET *MethodSet = NULL;
        ULONG MethodItemSize = 0;

        /* check if the driver supports method sets */
        if (This->Pin.Descriptor->AutomationTable->MethodSetsCount)
        {
            SetCount = This->Pin.Descriptor->AutomationTable->MethodSetsCount;
            MethodSet = This->Pin.Descriptor->AutomationTable->MethodSets;
            MethodItemSize = This->Pin.Descriptor->AutomationTable->MethodItemSize;
        }

        /* call method set handler */
        Status = KspMethodHandlerWithAllocator(Irp, SetCount, MethodSet, NULL, MethodItemSize);
    }
    else if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_PROPERTY)
    {
        const KSPROPERTY_SET *PropertySet = NULL;
        ULONG PropertyItemSize = 0;

        /* check if the driver supports method sets */
        if (This->Pin.Descriptor->AutomationTable->PropertySetsCount)
        {
            SetCount = This->Pin.Descriptor->AutomationTable->PropertySetsCount;
            PropertySet = This->Pin.Descriptor->AutomationTable->PropertySets;
            PropertyItemSize = This->Pin.Descriptor->AutomationTable->PropertyItemSize;
        }

        /* needed for our property handlers */
        KSPROPERTY_ITEM_IRP_STORAGE(Irp) = (KSPROPERTY_ITEM*)This;

        /* call property handler */
        Status = KspPropertyHandler(Irp, SetCount, PropertySet, NULL, PropertyItemSize);
    }
    else if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_ENABLE_EVENT)
    {
        /* call enable event handlers */
        Status = KspEnableEvent(Irp,
                                This->Pin.Descriptor->AutomationTable->EventSetsCount,
                                (PKSEVENT_SET)This->Pin.Descriptor->AutomationTable->EventSets,
                                &This->BasicHeader.EventList,
                                KSEVENTS_SPINLOCK,
                                (PVOID)&This->BasicHeader.EventListLock,
                                NULL,
                                This->Pin.Descriptor->AutomationTable->EventItemSize);
    }
    else if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_DISABLE_EVENT)
    {
        /* disable event handler */
        Status = KsDisableEvent(Irp, &This->BasicHeader.EventList, KSEVENTS_SPINLOCK, &This->BasicHeader.EventListLock);
    }
    else
    {
        Status = STATUS_INVALID_DEVICE_REQUEST;
    }

    DPRINT("IKsPin_DispatchDeviceIoControl Status %lx ResultLength %lu\n", Status, Irp->IoStatus.Information);

    if (Status != STATUS_PENDING)
    {
        Irp->IoStatus.Status = Status;
        CompleteRequest(Irp, IO_NO_INCREMENT);
    }

    /* done */
    return Status;
}

/* Frees a pin that has an object header, and is in no list any more */
static
VOID
KspFreePin(
    IN IKsPinImpl *This)
{
    PKSOBJECT_CREATE_ITEM CreateItems = This->CreateItems;
    PKSISTREAM_POINTER Clone;

    if (This->PinWorker)
        KsUnregisterWorker(This->PinWorker);

    /* Without frames, clones that the driver has forgotten are only memory */
    while ((Clone = This->ClonedStreamPointer) != NULL)
        KsStreamPointerDelete(&Clone->StreamPointer);
    KsStreamPointerCancelTimeout(&This->LeadingEdgeStreamPointer.StreamPointer);
    KeFlushQueuedDpcs();

    /* An open clock keeps it */
    if (This->DefaultClock)
        KsFreeDefaultClock(This->DefaultClock);

    KsFreeObjectBag((KSOBJECT_BAG)This->Pin.Bag);
    FreeItem(This->Descriptor);

    /* This releases the reference of the header, the last one, and with it
     * the pin */
    KsFreeObjectHeader(This->ObjectHeader);

    FreeItem(CreateItems);
}

NTSTATUS
NTAPI
IKsPin_Close(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;
    PKSIOBJECT_HEADER ObjectHeader;
    IKsPinImpl * This;
    PFILE_OBJECT FilterFileObject;
    NTSTATUS Status = STATUS_SUCCESS;

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* sanity check */
    ASSERT(IoStack->FileObject);
    ASSERT(IoStack->FileObject->FsContext2);

    /* get the object header */
    ObjectHeader = (PKSIOBJECT_HEADER)IoStack->FileObject->FsContext2;

    /* locate ks pin implementation fro KSPIN offset */
    This = (IKsPinImpl*)CONTAINING_RECORD(ObjectHeader->ObjectType, IKsPinImpl, Pin);

    /* Stop new processing and wait for any active callback. The driver's
     * close routine then quiesces its producers before worker teardown. */
    InterlockedExchange(&This->Closing, TRUE);
    KsPinAcquireProcessingMutex(&This->Pin);
    KsPinReleaseProcessingMutex(&This->Pin);

    /* the close routine is optional */
    if (This->Pin.Descriptor->Dispatch && This->Pin.Descriptor->Dispatch->Close)
    {
        Status = This->Pin.Descriptor->Dispatch->Close(&This->Pin, Irp);

        if (!NT_SUCCESS(Status))
        {
            InterlockedExchange(&This->Closing, FALSE);
            /* abort closing */
            Irp->IoStatus.Status = Status;
            CompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;
        }
    }

    /* a surprise removal does not look at this pin any more */
    KspRemoveDevicePin(This);

    if (Status != STATUS_PENDING && This->PinWorker)
    {
        KsUnregisterWorker(This->PinWorker);
        This->PinWorker = NULL;
        KspFailFrames(This, STATUS_CANCELLED);
        KsCancelIo(&This->IrpList, &This->IrpListLock);
    }

    /* the driver is done with the clock */
    IKsPin_ReleaseMasterClock(This);

    /* remove pin from filter pin list and decrement reference count */
    IKsFilter_RemovePin(This->Filter->lpVtbl->GetStruct(This->Filter), &This->Pin);

    if (Status != STATUS_PENDING)
    {
        if (!This->Pin.Descriptor->Dispatch || !This->Pin.Descriptor->Dispatch->Process)
            This->Filter->lpVtbl->RemoveProcessPin(This->Filter, &This->ProcessPin);

        FilterFileObject = This->FilterFileObject;
        KspFreePin(This);
        IoStack->FileObject->FsContext2 = NULL;

        /* This closes the filter if the program has done so already */
        ObDereferenceObject(FilterFileObject);

        Irp->IoStatus.Status = Status;
        CompleteRequest(Irp, IO_NO_INCREMENT);
    }

    return Status;
}

NTSTATUS
NTAPI
IKsPin_DispatchCreateAllocator(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    UNIMPLEMENTED;

    Irp->IoStatus.Status = STATUS_NOT_IMPLEMENTED;
    CompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
IKsPin_DispatchCreateClock(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PKSPIN Pin;
    NTSTATUS Status = STATUS_NOT_SUPPORTED;
    IKsPinImpl * This;
    KSRESOLUTION Resolution;
    PKSRESOLUTION pResolution = NULL;
    PKSOBJECT_CREATE_ITEM CreateItem;

    DPRINT("IKsPin_DispatchCreateClock\n");

    /* get the create item */
    CreateItem = KSCREATE_ITEM_IRP_STORAGE(Irp);

    /* sanity check */
    ASSERT(CreateItem);

    /* get the pin object */
    Pin = (PKSPIN)CreateItem->Context;

    /* sanity check */
    ASSERT(Pin);

    /* locate ks pin implementation fro KSPIN offset */
    This = (IKsPinImpl*)CONTAINING_RECORD(Pin, IKsPinImpl, Pin);

    /* sanity check */
    ASSERT(This->BasicHeader.Type == KsObjectTypePin);
    ASSERT(This->BasicHeader.ControlMutex);

    /* acquire control mutex */
    KsAcquireControl(Pin);

    /* Only pins that ask for it have a clock */
    if (This->Pin.Descriptor->Flags & KSPIN_FLAG_IMPLEMENT_CLOCK)
    {
        Status = STATUS_SUCCESS;

        if (!This->DefaultClock)
        {
            if (This->Pin.Descriptor->Dispatch && This->Pin.Descriptor->Dispatch->Clock)
            {
                if (This->Pin.Descriptor->Dispatch->Clock->Resolution)
                {
                   This->Pin.Descriptor->Dispatch->Clock->Resolution(&This->Pin, &Resolution);
                   pResolution = &Resolution;
                }

                Status = KsAllocateDefaultClockEx(&This->DefaultClock,
                                                  (PVOID)&This->Pin,
                                                  (PFNKSSETTIMER)This->Pin.Descriptor->Dispatch->Clock->SetTimer,
                                                  (PFNKSCANCELTIMER)This->Pin.Descriptor->Dispatch->Clock->CancelTimer,
                                                  (PFNKSCORRELATEDTIME)This->Pin.Descriptor->Dispatch->Clock->CorrelatedTime,
                                                  pResolution,
                                                  0);
            }
            else
            {
                Status = KsAllocateDefaultClockEx(&This->DefaultClock, (PVOID)&This->Pin, NULL, NULL, NULL, NULL, 0);
            }

            if (NT_SUCCESS(Status))
                KsSetDefaultClockState(This->DefaultClock, This->Pin.DeviceState);
        }

        if (NT_SUCCESS(Status))
        {
            Status = KsCreateDefaultClock(Irp, This->DefaultClock);
        }
    }

    DPRINT("IKsPin_DispatchCreateClock %lx\n", Status);

    /* release control mutex */
    KsReleaseControl(Pin);

    /* done */
    Irp->IoStatus.Status = Status;
    CompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

NTSTATUS
NTAPI
IKsPin_DispatchCreateNode(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    UNIMPLEMENTED;

    Irp->IoStatus.Status = STATUS_NOT_IMPLEMENTED;
    CompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_NOT_IMPLEMENTED;
}

static KSDISPATCH_TABLE PinDispatchTable =
{
    IKsPin_DispatchDeviceIoControl,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    IKsPin_Close,
    KsDispatchQuerySecurity,
    KsDispatchSetSecurity,
    KsDispatchFastIoDeviceControlFailure,
    KsDispatchFastReadFailure,
    KsDispatchFastReadFailure
};

NTSTATUS
KspCreatePin(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    IN PKSDEVICE KsDevice,
    IN IKsFilterFactory * FilterFactory,
    IN IKsFilter* Filter,
    IN PKSPIN_CONNECT Connect,
    IN KSPIN_DESCRIPTOR_EX* Descriptor)
{
    IKsPinImpl * This;
    PIO_STACK_LOCATION IoStack;
    IKsDevice * Device;
    PDEVICE_EXTENSION DeviceExtension;
    PKSOBJECT_CREATE_ITEM CreateItem;
    NTSTATUS Status;
    PKSDATAFORMAT DataFormat;
    PKSBASIC_HEADER BasicHeader;
    ULONG Index;
    ULONG FrameSize = 0;
    ULONG NumFrames = 0;
    KSAUTOMATION_TABLE AutomationTable;

    DPRINT("KspCreatePin PinId %lu Flags %x\n", Connect->PinId, Descriptor->Flags);

//Output Pin: KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY
//Input Pin: KSPIN_FLAG_FIXED_FORMAT|KSPIN_FLAG_DO_NOT_USE_STANDARD_TRANSPORT|KSPIN_FLAG_FRAMES_NOT_REQUIRED_FOR_PROCESSING

    DPRINT("KspCreatePin Dataflow %lu\n", Descriptor->PinDescriptor.DataFlow);
    DPRINT("KspCreatePin Communication %lu\n", Descriptor->PinDescriptor.Communication);
    if (Descriptor->AllocatorFraming)
    {
        DPRINT("KspCreatePin CountItems %lu\n", Descriptor->AllocatorFraming->CountItems);
        DPRINT("KspCreatePin PinFlags %lx\n", Descriptor->AllocatorFraming->PinFlags);
        DPRINT("KspCreatePin OutputCompression RatioNumerator %lu RatioDenominator  %lu RatioConstantMargin %lu\n", Descriptor->AllocatorFraming->OutputCompression.RatioNumerator,
               Descriptor->AllocatorFraming->OutputCompression.RatioDenominator, Descriptor->AllocatorFraming->OutputCompression.RatioConstantMargin);
        DPRINT("KspCreatePin PinWeight %lx\n", Descriptor->AllocatorFraming->PinWeight);

        for(Index = 0; Index < Descriptor->AllocatorFraming->CountItems; Index++)
        {
            DPRINT("KspCreatePin Index %lu MemoryFlags %lx\n", Index, Descriptor->AllocatorFraming->FramingItem[Index].MemoryFlags);
            DPRINT("KspCreatePin Index %lu BusFlags %lx\n", Index, Descriptor->AllocatorFraming->FramingItem[Index].BusFlags);
            DPRINT("KspCreatePin Index %lu Flags %lx\n", Index, Descriptor->AllocatorFraming->FramingItem[Index].Flags);
            DPRINT("KspCreatePin Index %lu Frames %lu\n", Index, Descriptor->AllocatorFraming->FramingItem[Index].Frames);
            DPRINT("KspCreatePin Index %lu FileAlignment %lx\n", Index, Descriptor->AllocatorFraming->FramingItem[Index].FileAlignment);
            DPRINT("KspCreatePin Index %lu MemoryTypeWeight %lx\n", Index, Descriptor->AllocatorFraming->FramingItem[Index].MemoryTypeWeight);
            DPRINT("KspCreatePin Index %lu PhysicalRange MinFrameSize %lu MaxFrameSize %lu Stepping %lu\n", Index, Descriptor->AllocatorFraming->FramingItem[Index].PhysicalRange.MinFrameSize,
                   Descriptor->AllocatorFraming->FramingItem[Index].PhysicalRange.MaxFrameSize,
                   Descriptor->AllocatorFraming->FramingItem[Index].PhysicalRange.Stepping);

            DPRINT("KspCreatePin Index %lu FramingRange  MinFrameSize %lu MaxFrameSize %lu Stepping %lu InPlaceWeight %lu NotInPlaceWeight %lu\n",
                   Index,
                   Descriptor->AllocatorFraming->FramingItem[Index].FramingRange.Range.MinFrameSize,
                   Descriptor->AllocatorFraming->FramingItem[Index].FramingRange.Range.MaxFrameSize,
                   Descriptor->AllocatorFraming->FramingItem[Index].FramingRange.Range.Stepping,
                   Descriptor->AllocatorFraming->FramingItem[Index].FramingRange.InPlaceWeight,
                   Descriptor->AllocatorFraming->FramingItem[Index].FramingRange.NotInPlaceWeight);

           FrameSize = Descriptor->AllocatorFraming->FramingItem[Index].FramingRange.Range.MaxFrameSize;
           NumFrames = Descriptor->AllocatorFraming->FramingItem[Index].Frames;
        }
    }

     for (Index = 0; Index < Descriptor->PinDescriptor.DataRangesCount; Index++)
     {
         UNICODE_STRING GuidString;
         /* convert the guid to string */
         RtlStringFromGUID(&Descriptor->PinDescriptor.DataRanges[Index]->MajorFormat, &GuidString);
         DPRINT("Index %lu MajorFormat %S\n", Index, GuidString.Buffer);
         RtlStringFromGUID(&Descriptor->PinDescriptor.DataRanges[Index]->SubFormat, &GuidString);
         DPRINT("Index %lu SubFormat %S\n", Index, GuidString.Buffer);
         RtlStringFromGUID(&Descriptor->PinDescriptor.DataRanges[Index]->Specifier, &GuidString);
         DPRINT("Index %lu Specifier %S\n", Index, GuidString.Buffer);
         RtlStringFromGUID(&Descriptor->PinDescriptor.DataRanges[Index]->Specifier, &GuidString);
         DPRINT("Index %lu FormatSize %lu Flags %lu SampleSize %lu Reserved %lu KSDATAFORMAT %lu\n", Index,
                Descriptor->PinDescriptor.DataRanges[Index]->FormatSize, Descriptor->PinDescriptor.DataRanges[Index]->Flags, Descriptor->PinDescriptor.DataRanges[Index]->SampleSize, Descriptor->PinDescriptor.DataRanges[Index]->Reserved, sizeof(KSDATAFORMAT));

         if (IsEqualGUIDAligned(&Descriptor->PinDescriptor.DataRanges[Index]->SubFormat, &KSDATAFORMAT_SUBTYPE_BDA_MPEG2_TRANSPORT))
         {
#if !defined(NDEBUG)
             PKS_DATARANGE_BDA_TRANSPORT Transport = (PKS_DATARANGE_BDA_TRANSPORT)&Descriptor->PinDescriptor.DataRanges[Index];
             DPRINT("KSDATAFORMAT_SUBTYPE_BDA_MPEG2_TRANSPORT AvgTimePerFrame %I64u ulcbPhyiscalFrame %lu ulcbPhyiscalFrameAlignment %lu ulcbPhyiscalPacket %lu\n", Transport->BdaTransportInfo.AvgTimePerFrame, Transport->BdaTransportInfo.ulcbPhyiscalFrame,
                    Transport->BdaTransportInfo.ulcbPhyiscalFrameAlignment, Transport->BdaTransportInfo.ulcbPhyiscalPacket);
#endif
         }
    }
    if (!FrameSize)
    {
        /* default to 50 * 188 (MPEG2 TS packet size) */
        FrameSize = 9400;
    }

    if (!NumFrames)
    {
        NumFrames = 8;
    }

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* get device extension */
    DeviceExtension = (PDEVICE_EXTENSION)DeviceObject->DeviceExtension;

    /* get ks device interface */
    Device = (IKsDevice*)&DeviceExtension->DeviceHeader->BasicHeader.OuterUnknown;

    /* first allocate pin ctx */
    This = AllocateItem(NonPagedPool, sizeof(IKsPinImpl));
    if (!This)
    {
        /* not enough memory */
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* allocate create item */
    CreateItem = AllocateItem(NonPagedPool, sizeof(KSOBJECT_CREATE_ITEM) * 3);
    if (!CreateItem)
    {
        /* not enough memory */
        FreeItem(This);
        DPRINT("KspCreatePin OutOfMemory\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* initialize basic header */
    This->BasicHeader.KsDevice = KsDevice;
    This->BasicHeader.Type = KsObjectTypePin;
    This->BasicHeader.Parent.KsFilter = Filter->lpVtbl->GetStruct(Filter);
    This->BasicHeader.OuterUnknown = (PUNKNOWN)&vt_IKsPin;
    InitializeListHead(&This->BasicHeader.EventList);
    KeInitializeSpinLock(&This->BasicHeader.EventListLock);

    ASSERT(This->BasicHeader.Parent.KsFilter);

    BasicHeader = (PKSBASIC_HEADER)((ULONG_PTR)This->BasicHeader.Parent.KsFilter - sizeof(KSBASIC_HEADER));

    This->BasicHeader.ControlMutex = BasicHeader->ControlMutex;
    ASSERT(This->BasicHeader.ControlMutex);

    InitializeListHead(&This->BasicHeader.EventList);
    KeInitializeSpinLock(&This->BasicHeader.EventListLock);

    /* initialize pin */
    This->FrameSize = FrameSize;
    This->NumFrames = NumFrames;
    This->lpVtblReferenceClock = &vt_ReferenceClock;
    This->ref = 1;
    This->FileObject = IoStack->FileObject;
    This->CreateItems = CreateItem;
    This->Filter = Filter;
    KeInitializeMutex(&This->ProcessingMutex, 0);
    InitializeListHead(&This->IrpList);
    KeInitializeSpinLock(&This->IrpListLock);
    KeInitializeSpinLock(&This->FrameLock);
    InitializeListHead(&This->FrameList);
    InitializeListHead(&This->FinishedList);

    /* allocate object bag */
    This->Pin.Bag = AllocateItem(NonPagedPool, sizeof(KSIOBJECT_BAG));
    if (!This->Pin.Bag)
    {
        /* not enough memory */
        FreeItem(This);
        FreeItem(CreateItem);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* initialize object bag */
    Device->lpVtbl->InitializeObjectBag(Device, This->Pin.Bag, NULL);

    /* allocate pin descriptor */
    This->Pin.Descriptor = AllocateItem(NonPagedPool, sizeof(KSPIN_DESCRIPTOR_EX));
    This->Descriptor = (PKSPIN_DESCRIPTOR_EX)This->Pin.Descriptor;
    if (!This->Pin.Descriptor)
    {
        /* not enough memory */
        KsFreeObjectBag(This->Pin.Bag);
        FreeItem(This);
        FreeItem(CreateItem);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* copy pin descriptor */
    RtlMoveMemory((PVOID)This->Pin.Descriptor, Descriptor, sizeof(KSPIN_DESCRIPTOR_EX));

    KspInitializePointer(This, &This->LeadingEdgeStreamPointer);

    /* initialize automation table */
    RtlZeroMemory(&AutomationTable, sizeof(KSAUTOMATION_TABLE));

    AutomationTable.PropertyItemSize = sizeof(KSPROPERTY_ITEM);
    AutomationTable.PropertySets = PinPropertySet;
    AutomationTable.PropertySetsCount = sizeof(PinPropertySet) / sizeof(KSPROPERTY_SET);

    /* merge in pin property sets */
    Status = KsMergeAutomationTables((PKSAUTOMATION_TABLE*)&This->Pin.Descriptor->AutomationTable, (PKSAUTOMATION_TABLE)Descriptor->AutomationTable, &AutomationTable, This->Pin.Bag);

    if (!NT_SUCCESS(Status))
    {
        /* not enough memory */
        KsFreeObjectBag(This->Pin.Bag);
        FreeItem(This->Descriptor);
        FreeItem(This);
        FreeItem(CreateItem);
        return Status;
    }

    /* get format */
    DataFormat = (PKSDATAFORMAT)(Connect + 1);

    /* initialize pin descriptor */
    This->Pin.Context = NULL;
    This->Pin.Id = Connect->PinId;
    This->Pin.Communication = Descriptor->PinDescriptor.Communication;
    This->Pin.ConnectionIsExternal = FALSE; //FIXME
    RtlMoveMemory(&This->Pin.ConnectionInterface, &Connect->Interface, sizeof(KSPIN_INTERFACE));
    RtlMoveMemory(&This->Pin.ConnectionMedium, &Connect->Medium, sizeof(KSPIN_MEDIUM));
    RtlMoveMemory(&This->Pin.ConnectionPriority, &Connect->Priority, sizeof(KSPRIORITY));

    /* allocate format */
    Status = _KsEdit(This->Pin.Bag, (PVOID*)&This->Pin.ConnectionFormat, DataFormat->FormatSize, DataFormat->FormatSize, 0);
    if (!NT_SUCCESS(Status))
    {
        /* failed to allocate format */
        KsFreeObjectBag((KSOBJECT_BAG)This->Pin.Bag);
        FreeItem(This->Descriptor);
        FreeItem(This);
        FreeItem(CreateItem);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* copy format */
    RtlMoveMemory((PVOID)This->Pin.ConnectionFormat, DataFormat, DataFormat->FormatSize);

    This->Pin.AttributeList = NULL; //FIXME
    This->Pin.StreamHeaderSize = sizeof(KSSTREAM_HEADER);
    This->Pin.DataFlow = Descriptor->PinDescriptor.DataFlow;
    This->Pin.DeviceState = KSSTATE_STOP;
    This->Pin.ResetState = KSRESET_END;
    This->Pin.ClientState = KSSTATE_STOP;

    /* initialize allocator create item */
    CreateItem[0].Context = (PVOID)&This->Pin;
    CreateItem[0].Create = IKsPin_DispatchCreateAllocator;
    CreateItem[0].Flags = KSCREATE_ITEM_FREEONSTOP;
    RtlInitUnicodeString(&CreateItem[0].ObjectClass, KSSTRING_Allocator);

    /* initialize clock create item */
    CreateItem[1].Context = (PVOID)&This->Pin;
    CreateItem[1].Create = IKsPin_DispatchCreateClock;
    CreateItem[1].Flags = KSCREATE_ITEM_FREEONSTOP;
    RtlInitUnicodeString(&CreateItem[1].ObjectClass, KSSTRING_Clock);

    /* initialize topology node create item */
    CreateItem[2].Context = (PVOID)&This->Pin;
    CreateItem[2].Create = IKsPin_DispatchCreateNode;
    CreateItem[2].Flags = KSCREATE_ITEM_FREEONSTOP;
    RtlInitUnicodeString(&CreateItem[2].ObjectClass, KSSTRING_TopologyNode);

    /* now allocate object header */
    Status = KsAllocateObjectHeader((KSOBJECT_HEADER*)&This->ObjectHeader, 3, CreateItem, Irp, &PinDispatchTable);
    if (!NT_SUCCESS(Status))
    {
        /* failed to create object header */
        DPRINT("KspCreatePin KsAllocateObjectHeader failed %lx\n", Status);
        KsFreeObjectBag((KSOBJECT_BAG)This->Pin.Bag);
        FreeItem(This->Descriptor);
        FreeItem(This);
        FreeItem(CreateItem);

        /* return failure code */
        return Status;
    }

     /* add extra info to object header */
    This->ObjectHeader->Type = KsObjectTypePin;
    This->ObjectHeader->Unknown = (PUNKNOWN)&This->BasicHeader.OuterUnknown;
    This->ObjectHeader->ObjectType = (PVOID)&This->Pin;

    if (!Descriptor->Dispatch || !Descriptor->Dispatch->Process)
    {
        /* the pin is part of filter-centric processing filter
         * add process pin to filter
         */
        This->ProcessPin.BytesAvailable = 0;
        This->ProcessPin.BytesUsed = 0;
        This->ProcessPin.CopySource = NULL;
        This->ProcessPin.Data = NULL;
        This->ProcessPin.DelegateBranch = NULL;
        This->ProcessPin.Flags = 0;
        This->ProcessPin.InPlaceCounterpart = NULL;
        This->ProcessPin.Pin = &This->Pin;
        This->ProcessPin.StreamPointer = (PKSSTREAM_POINTER)&This->LeadingEdgeStreamPointer.StreamPointer;
        This->ProcessPin.Terminate = FALSE;

        Status = Filter->lpVtbl->AddProcessPin(Filter, &This->ProcessPin);
        DPRINT("KspCreatePin AddProcessPin %lx\n", Status);

        if (!NT_SUCCESS(Status))
        {
            /* failed to add process pin */
            KspFreePin(This);
            return Status;
        }
    }
    else if (Descriptor->Dispatch && Descriptor->Dispatch->Process)
    {
        /* pin centric processing filter */

        /* initialize work item */
        ExInitializeWorkItem(&This->PinWorkQueueItem, IKsPin_PinCentricWorker, (PVOID)This);

        /* allocate counted work item */
        Status = KsRegisterCountedWorker(HyperCriticalWorkQueue, &This->PinWorkQueueItem, &This->PinWorker);

        if (!NT_SUCCESS(Status))
        {
            DPRINT("Failed to register Worker %lx\n", Status);
            KspFreePin(This);
            return Status;
        }
        KeInitializeEvent(&This->FrameComplete, NotificationEvent, FALSE);

    }

    /* FIXME add pin instance to filter instance */
    IKsFilter_AddPin(Filter->lpVtbl->GetStruct(Filter), &This->Pin);

    if (Descriptor->Dispatch && Descriptor->Dispatch->SetDataFormat)
    {
        Status = Descriptor->Dispatch->SetDataFormat(&This->Pin, NULL, NULL, This->Pin.ConnectionFormat, NULL);
        DPRINT("KspCreatePin SetDataFormat %lx\n", Status);
    }


    /* does the driver have a pin dispatch */
    if (Descriptor->Dispatch && Descriptor->Dispatch->Create)
    {
        /*  now inform the driver to create a new pin */
        Status = Descriptor->Dispatch->Create(&This->Pin, Irp);
        DPRINT("KspCreatePin DispatchCreate %lx\n", Status);
    }


    DPRINT("KspCreatePin Status %lx KsDevice %p\n", Status, KsDevice);

    if (!NT_SUCCESS(Status) && Status != STATUS_PENDING)
    {
        /* failed to create pin, release resources */
        IKsFilter_RemovePin(Filter->lpVtbl->GetStruct(Filter), &This->Pin);
        if (!This->PinWorker)
            Filter->lpVtbl->RemoveProcessPin(Filter, &This->ProcessPin);
        KspFreePin(This);

        /* return failure code */
        return Status;
    }

    KspAddDevicePin(This);

    /* The program can close its handle of the filter before the one of the pin */
    This->FilterFileObject = IoStack->FileObject->RelatedFileObject;
    ObReferenceObject(This->FilterFileObject);

    return Status;
}
