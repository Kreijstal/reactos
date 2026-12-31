/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * FILE:             drivers/net/afd/afd/main.c
 * PURPOSE:          Ancillary functions driver
 * PROGRAMMER:       Art Yerkes (ayerkes@speakeasy.net)
 * UPDATE HISTORY:
 * 20040630 Created
 *
 * Suggestions: Uniform naming (AfdXxx)
 */

/* INCLUDES */

#include "afd.h"
#include "wdm.h"

#if DBG

/* See debug.h for debug/trace constants */
//DWORD DebugTraceLevel = DEBUG_ULTRA;
DWORD DebugTraceLevel = MIN_TRACE;

#endif /* DBG */

/* FIXME: should depend on SystemSize */
ULONG AfdReceiveWindowSize = 0x2000;
ULONG AfdSendWindowSize = 0x2000;

void OskitDumpBuffer( PCHAR Data, UINT Len ) {
    unsigned int i;

    for( i = 0; i < Len; i++ ) {
        if( i && !(i & 0xf) ) DbgPrint( "\n" );
        if( !(i & 0xf) ) DbgPrint( "%p: ", (Data + i) );
        DbgPrint( " %02x", Data[i] & 0xff );
    }
    DbgPrint("\n");
}

/* FUNCTIONS */

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath);

NTSTATUS NTAPI
AfdGetDisconnectOptions(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                        PIO_STACK_LOCATION IrpSp)
{
    NTSTATUS Status;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (FCB->DisconnectOptionsSize == 0)
    {
        AFD_DbgPrint(MIN_TRACE,("Invalid parameter\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_INVALID_PARAMETER, Irp, 0);
    }

    ASSERT(FCB->DisconnectOptions);

    if (FCB->FilledDisconnectOptions < BufferSize) BufferSize = FCB->FilledDisconnectOptions;

    Status = AfdCopyToCaller(Irp,
                             Irp->UserBuffer,
                             FCB->DisconnectOptions,
                             BufferSize);

    return UnlockAndMaybeComplete(FCB, Status, Irp, NT_SUCCESS(Status) ? BufferSize : 0);
}

NTSTATUS
NTAPI
AfdSetDisconnectOptions(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                        PIO_STACK_LOCATION IrpSp)
{
    NTSTATUS LockStatus;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PVOID DisconnectOptions = LockRequest(Irp, IrpSp, FALSE, NULL, &LockStatus);
    UINT DisconnectOptionsSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!DisconnectOptions)
        return UnlockAndMaybeComplete(FCB, LockStatus, Irp, 0);

    if (FCB->DisconnectOptions)
    {
        ExFreePoolWithTag(FCB->DisconnectOptions, TAG_AFD_DISCONNECT_OPTIONS);
        FCB->DisconnectOptions = NULL;
        FCB->DisconnectOptionsSize = 0;
        FCB->FilledDisconnectOptions = 0;
    }

    FCB->DisconnectOptions = ExAllocatePoolWithTag(PagedPool,
                                                   DisconnectOptionsSize,
                                                   TAG_AFD_DISCONNECT_OPTIONS);

    if (!FCB->DisconnectOptions)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    RtlCopyMemory(FCB->DisconnectOptions,
                  DisconnectOptions,
                  DisconnectOptionsSize);

    FCB->DisconnectOptionsSize = DisconnectOptionsSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}

NTSTATUS
NTAPI
AfdSetDisconnectOptionsSize(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                      PIO_STACK_LOCATION IrpSp)
{
    NTSTATUS LockStatus;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PUINT DisconnectOptionsSize;
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (BufferSize < sizeof(UINT))
    {
        AFD_DbgPrint(MIN_TRACE,("Buffer too small\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_BUFFER_TOO_SMALL, Irp, 0);
    }

    if (!(DisconnectOptionsSize = LockRequest(Irp, IrpSp, FALSE, NULL, &LockStatus)))
        return UnlockAndMaybeComplete(FCB, LockStatus, Irp, 0);

    if (FCB->DisconnectOptions)
    {
        ExFreePoolWithTag(FCB->DisconnectOptions, TAG_AFD_DISCONNECT_OPTIONS);
        FCB->DisconnectOptionsSize = 0;
        FCB->FilledDisconnectOptions = 0;
    }

    FCB->DisconnectOptions = ExAllocatePoolWithTag(PagedPool,
                                                   *DisconnectOptionsSize,
                                                   TAG_AFD_DISCONNECT_OPTIONS);

    if (!FCB->DisconnectOptions) return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    FCB->DisconnectOptionsSize = *DisconnectOptionsSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}

NTSTATUS NTAPI
AfdGetDisconnectData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                  PIO_STACK_LOCATION IrpSp)
{
    NTSTATUS Status;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (FCB->DisconnectDataSize == 0)
    {
        AFD_DbgPrint(MIN_TRACE,("Invalid parameter\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_INVALID_PARAMETER, Irp, 0);
    }

    ASSERT(FCB->DisconnectData);

    if (FCB->FilledDisconnectData < BufferSize)
        BufferSize = FCB->FilledDisconnectData;

    Status = AfdCopyToCaller(Irp,
                             Irp->UserBuffer,
                             FCB->DisconnectData,
                             BufferSize);

    return UnlockAndMaybeComplete(FCB, Status, Irp, NT_SUCCESS(Status) ? BufferSize : 0);
}

NTSTATUS
NTAPI
AfdSetDisconnectData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                     PIO_STACK_LOCATION IrpSp)
{
    NTSTATUS LockStatus;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PVOID DisconnectData = LockRequest(Irp, IrpSp, FALSE, NULL, &LockStatus);
    UINT DisconnectDataSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!DisconnectData)
        return UnlockAndMaybeComplete(FCB, LockStatus, Irp, 0);

    if (FCB->DisconnectData)
    {
        ExFreePoolWithTag(FCB->DisconnectData, TAG_AFD_DISCONNECT_DATA);
        FCB->DisconnectData = NULL;
        FCB->DisconnectDataSize = 0;
        FCB->FilledDisconnectData = 0;
    }

    FCB->DisconnectData = ExAllocatePoolWithTag(PagedPool,
                                                DisconnectDataSize,
                                                TAG_AFD_DISCONNECT_DATA);

    if (!FCB->DisconnectData)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    RtlCopyMemory(FCB->DisconnectData,
                  DisconnectData,
                  DisconnectDataSize);

    FCB->DisconnectDataSize = DisconnectDataSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}

NTSTATUS
NTAPI
AfdSetDisconnectDataSize(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                      PIO_STACK_LOCATION IrpSp)
{
    NTSTATUS LockStatus;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PUINT DisconnectDataSize;
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (BufferSize < sizeof(UINT))
    {
        AFD_DbgPrint(MIN_TRACE,("Buffer too small\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_BUFFER_TOO_SMALL, Irp, 0);
    }

    if (!(DisconnectDataSize = LockRequest(Irp, IrpSp, FALSE, NULL, &LockStatus)))
        return UnlockAndMaybeComplete(FCB, LockStatus, Irp, 0);

    if (FCB->DisconnectData)
    {
        ExFreePoolWithTag(FCB->DisconnectData, TAG_AFD_DISCONNECT_DATA);
        FCB->DisconnectDataSize = 0;
        FCB->FilledDisconnectData = 0;
    }

    FCB->DisconnectData = ExAllocatePoolWithTag(PagedPool,
                                                *DisconnectDataSize,
                                                TAG_AFD_DISCONNECT_DATA);

    if (!FCB->DisconnectData)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    FCB->DisconnectDataSize = *DisconnectDataSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}

/* Opens Object, one of the socket's TDI objects, for the caller: the handles
 * AFD keeps are its own kernel handles, of no use to the caller.  A socket
 * without the object (one not bound, not connected) gives no handle. */
static
NTSTATUS
AfdOpenTdiHandle(PIRP Irp, PFILE_OBJECT Object, PHANDLE Handle)
{
    *Handle = NULL;

    if (!Object)
        return STATUS_SUCCESS;

    return ObOpenObjectByPointer(Object,
                                 Irp->RequestorMode == KernelMode ? OBJ_KERNEL_HANDLE : 0,
                                 NULL,
                                 MAXIMUM_ALLOWED,
                                 *IoFileObjectType,
                                 Irp->RequestorMode,
                                 Handle);
}

static NTSTATUS NTAPI
AfdGetTdiHandles(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                PIO_STACK_LOCATION IrpSp)
{
    NTSTATUS LockStatus;
    NTSTATUS Status;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PULONG HandleFlags;
    PAFD_TDI_HANDLE_DATA HandleData = Irp->UserBuffer;
    HANDLE AddressHandle = NULL, ConnectionHandle = NULL;
    PVOID AddressField = &HandleData->TdiAddressHandle;
    PVOID ConnectionField = &HandleData->TdiConnectionHandle;
    ULONG HandleSize = sizeof(HANDLE), DataSize = sizeof(*HandleData);

    UNREFERENCED_PARAMETER(DeviceObject);

#ifdef _WIN64
    if (IoIs32bitProcess(Irp))
    {
        PAFD_TDI_HANDLE_DATA32 HandleData32 = Irp->UserBuffer;

        /* The low half of a handle comes first, and is all there is to it */
        AddressField = &HandleData32->TdiAddressHandle;
        ConnectionField = &HandleData32->TdiConnectionHandle;
        HandleSize = sizeof(HandleData32->TdiAddressHandle);
        DataSize = sizeof(*HandleData32);
    }
#endif

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (IrpSp->Parameters.DeviceIoControl.InputBufferLength < sizeof(ULONG) ||
        IrpSp->Parameters.DeviceIoControl.OutputBufferLength < DataSize)
    {
        AFD_DbgPrint(MIN_TRACE,("Buffer too small\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_BUFFER_TOO_SMALL, Irp, 0);
    }

    if (!(HandleFlags = LockRequest(Irp, IrpSp, TRUE, NULL, &LockStatus)))
        return UnlockAndMaybeComplete(FCB, LockStatus, Irp, 0);

    Status = STATUS_SUCCESS;

    if ((*HandleFlags) & AFD_ADDRESS_HANDLE)
        Status = AfdOpenTdiHandle(Irp, FCB->AddressFile.Object, &AddressHandle);

    /* A listening socket has no connection: the one it keeps is the next
     * one it accepts, which becomes the accepting socket's */
    if (NT_SUCCESS(Status) && ((*HandleFlags) & AFD_CONNECTION_HANDLE) &&
        FCB->SharedData.State != SOCKET_STATE_LISTENING)
    {
        Status = AfdOpenTdiHandle(Irp, FCB->Connection.Object, &ConnectionHandle);
    }

    if (NT_SUCCESS(Status) && ((*HandleFlags) & AFD_ADDRESS_HANDLE))
    {
        Status = AfdCopyToCaller(Irp,
                                 AddressField,
                                 &AddressHandle,
                                 HandleSize);
    }

    if (NT_SUCCESS(Status) && ((*HandleFlags) & AFD_CONNECTION_HANDLE))
    {
        Status = AfdCopyToCaller(Irp,
                                 ConnectionField,
                                 &ConnectionHandle,
                                 HandleSize);
    }

    /* The caller has the handles only if it has the answer.  This is its
     * process: ZwClose() closes them there. */
    if (!NT_SUCCESS(Status))
    {
        if (AddressHandle)
            ZwClose(AddressHandle);
        if (ConnectionHandle)
            ZwClose(ConnectionHandle);
    }

    return UnlockAndMaybeComplete(FCB, Status, Irp, 0);
}

static NTSTATUS NTAPI
AfdCreateSocket(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                PIO_STACK_LOCATION IrpSp) {
    PAFD_FCB FCB;
    PFILE_OBJECT FileObject;
    PAFD_DEVICE_EXTENSION DeviceExt;
    PFILE_FULL_EA_INFORMATION EaInfo;
    PAFD_CREATE_PACKET ConnectInfo = NULL;
    //ULONG EaLength;
    PWCHAR EaInfoValue = NULL;
    //UINT Disposition;
    UINT i;
    NTSTATUS Status = STATUS_SUCCESS;

    AFD_DbgPrint(MID_TRACE,("AfdCreate(DeviceObject %p Irp %p)\n",
                            DeviceObject, Irp));

    DeviceExt = DeviceObject->DeviceExtension;
    FileObject = IrpSp->FileObject;
    FileObject->Flags |= FO_NAMED_PIPE;
    //Disposition = (IrpSp->Parameters.Create.Options >> 24) & 0xff;

    Irp->IoStatus.Information = 0;

    EaInfo = Irp->AssociatedIrp.SystemBuffer;

    if( EaInfo ) {
        ConnectInfo = (PAFD_CREATE_PACKET)(EaInfo->EaName + EaInfo->EaNameLength + 1);
        EaInfoValue = (PWCHAR)(((PCHAR)ConnectInfo) + sizeof(AFD_CREATE_PACKET));

        /* The packet and the transport name it carries come from user mode */
        if (EaInfo->EaValueLength < FIELD_OFFSET(AFD_CREATE_PACKET, TransportName) ||
            EaInfo->EaValueLength - FIELD_OFFSET(AFD_CREATE_PACKET, TransportName) <
                ConnectInfo->SizeOfTransportName)
        {
            Irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_INVALID_PARAMETER;
        }

        //EaLength = sizeof(FILE_FULL_EA_INFORMATION) + EaInfo->EaNameLength + EaInfo->EaValueLength;

        AFD_DbgPrint(MID_TRACE,("EaInfo: %p, EaInfoValue: %p\n",
                                EaInfo, EaInfoValue));
    }

    AFD_DbgPrint(MID_TRACE,("About to allocate the new FCB\n"));

    FCB = ExAllocatePoolWithTag(NonPagedPool, sizeof(AFD_FCB), TAG_AFD_FCB);
    if( FCB == NULL ) {
        Irp->IoStatus.Status = STATUS_NO_MEMORY;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_NO_MEMORY;
    }

    AFD_DbgPrint(MID_TRACE,("Initializing the new FCB @ %p (FileObject %p Flags %x)\n",
                            FCB, FileObject, ConnectInfo ? ConnectInfo->EndpointFlags : 0));

    RtlZeroMemory( FCB, sizeof( *FCB ) );

    FCB->Flags = ConnectInfo ? ConnectInfo->EndpointFlags : 0;
    FCB->GroupID = ConnectInfo ? ConnectInfo->GroupID : 0;
    FCB->GroupType = 0; /* FIXME */
    FCB->SharedData.State = SOCKET_STATE_CREATED;
    FCB->FileObject = FileObject;
    FCB->DeviceExt = DeviceExt;
    FCB->AddressFile.Handle = INVALID_HANDLE_VALUE;
    FCB->Connection.Handle = INVALID_HANDLE_VALUE;
    FCB->Recv.Size = AfdReceiveWindowSize;
    FCB->Send.Size = AfdSendWindowSize;

    KeInitializeMutex( &FCB->Mutex, 0 );

    for( i = 0; i < MAX_FUNCTIONS; i++ ) {
        InitializeListHead( &FCB->PendingIrpList[i] );
    }

    InitializeListHead( &FCB->DatagramList );
    FCB->DatagramQueueLimit = FCB->Recv.Size;
    FCB->DatagramQueueBytes = 0;
    InitializeListHead( &FCB->PendingConnections );

    AFD_DbgPrint(MID_TRACE,("%p: Checking command channel\n", FCB));

    if( ConnectInfo ) {
        FCB->TdiDeviceName.Length = ConnectInfo->SizeOfTransportName;
        FCB->TdiDeviceName.MaximumLength = FCB->TdiDeviceName.Length;
        FCB->TdiDeviceName.Buffer = ExAllocatePoolWithTag(NonPagedPool,
                                                          FCB->TdiDeviceName.Length,
                                                          TAG_AFD_TRANSPORT_ADDRESS);

        if( !FCB->TdiDeviceName.Buffer ) {
            ExFreePoolWithTag(FCB, TAG_AFD_FCB);
            AFD_DbgPrint(MID_TRACE,("Could not copy target string\n"));
            Irp->IoStatus.Status = STATUS_NO_MEMORY;
            IoCompleteRequest( Irp, IO_NETWORK_INCREMENT );
            return STATUS_NO_MEMORY;
        }

        RtlCopyMemory( FCB->TdiDeviceName.Buffer,
                       ConnectInfo->TransportName,
                       FCB->TdiDeviceName.Length );

        AFD_DbgPrint(MID_TRACE,("Success: %s %wZ\n",
                                EaInfo->EaName, &FCB->TdiDeviceName));
    } else {
        AFD_DbgPrint(MID_TRACE,("Success: Control connection\n"));
    }

    FileObject->FsContext = FCB;

    /* It seems that UDP sockets are writable from inception */
    if( FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS ) {
        AFD_DbgPrint(MID_TRACE,("Packet oriented socket\n"));

        /* A datagram socket is always sendable */
        FCB->PollState |= AFD_EVENT_SEND;
        FCB->PollStatus[FD_WRITE_BIT] = STATUS_SUCCESS;
        PollReeval( FCB->DeviceExt, FCB->FileObject );
    }

    if( !NT_SUCCESS(Status) ) {
        if (FCB->TdiDeviceName.Buffer)
        {
            ExFreePoolWithTag(FCB->TdiDeviceName.Buffer, TAG_AFD_TRANSPORT_ADDRESS);
        }
        ExFreePoolWithTag(FCB, TAG_AFD_FCB);
        FileObject->FsContext = NULL;
    }

    Irp->IoStatus.Status = Status;
    IoCompleteRequest( Irp, IO_NETWORK_INCREMENT );

    return Status;
}

/*
 * A socket's transport objects: its address and its connection.  They are
 * taken off the FCB under the socket lock and closed once it is dropped:
 * closing them ends our requests still in the transport, whose completion
 * routines take the lock.
 */
typedef struct _AFD_TRANSPORT
{
    AFD_TDI_OBJECT AddressFile;
    AFD_TDI_OBJECT Connection;
} AFD_TRANSPORT, *PAFD_TRANSPORT;

static
VOID
AfdDetachTransport(PAFD_FCB FCB, PAFD_TRANSPORT Transport)
{
    Transport->AddressFile = FCB->AddressFile;
    Transport->Connection = FCB->Connection;

    FCB->AddressFile.Object = NULL;
    FCB->AddressFile.Handle = INVALID_HANDLE_VALUE;
    FCB->Connection.Object = NULL;
    FCB->Connection.Handle = INVALID_HANDLE_VALUE;
}

static
VOID
AfdCloseTransport(PAFD_TRANSPORT Transport)
{
    if( Transport->Connection.Object )
    {
        TdiDisassociateAddressFile(Transport->Connection.Object);
        ObDereferenceObject(Transport->Connection.Object);
    }

    if( Transport->AddressFile.Object )
        ObDereferenceObject(Transport->AddressFile.Object);

    if( Transport->AddressFile.Handle != INVALID_HANDLE_VALUE )
    {
        if (ZwClose(Transport->AddressFile.Handle) == STATUS_INVALID_HANDLE)
        {
            DbgPrint("INVALID ADDRESS FILE HANDLE VALUE: %p %p\n",
                     Transport->AddressFile.Handle, Transport->AddressFile.Object);
        }
    }

    if( Transport->Connection.Handle != INVALID_HANDLE_VALUE )
    {
        if (ZwClose(Transport->Connection.Handle) == STATUS_INVALID_HANDLE)
        {
            DbgPrint("INVALID CONNECTION HANDLE VALUE: %p %p\n",
                     Transport->Connection.Handle, Transport->Connection.Object);
        }
    }
}

/*
 * Ends everything a socket has going in the transport and takes its transport
 * objects off it, for the caller to close once it has dropped the socket lock.
 * From here on the socket is SOCKET_STATE_CLOSED: the completion routines of
 * the requests cancelled here see that and stop.
 */
static
VOID
AfdShutdownTransport(PAFD_FCB FCB, PAFD_TRANSPORT Transport)
{
    PAFD_IN_FLIGHT_REQUEST InFlightRequest[IN_FLIGHT_REQUESTS];
    PAFD_TDI_OBJECT_QELT Qelt;
    PLIST_ENTRY QeltEntry;
    UINT i;

    FCB->SharedData.State = SOCKET_STATE_CLOSED;

    InFlightRequest[0] = &FCB->ListenIrp;
    InFlightRequest[1] = &FCB->ReceiveIrp;
    InFlightRequest[2] = &FCB->SendIrp;
    InFlightRequest[3] = &FCB->ConnectIrp;
    InFlightRequest[4] = &FCB->DisconnectIrp;

    /* Cancel our pending requests */
    for( i = 0; i < IN_FLIGHT_REQUESTS; i++ ) {
        if( InFlightRequest[i]->InFlightRequest ) {
            AFD_DbgPrint(MID_TRACE,("Cancelling in flight irp %u (%p)\n",
                                    i, InFlightRequest[i]->InFlightRequest));
            IoCancelIrp(InFlightRequest[i]->InFlightRequest);
        }
    }

    while (!IsListEmpty(&FCB->PendingConnections))
    {
        QeltEntry = RemoveHeadList(&FCB->PendingConnections);
        Qelt = CONTAINING_RECORD(QeltEntry, AFD_TDI_OBJECT_QELT, ListEntry);

        /* We have to close all pending connections or the listen won't get closed */
        TdiDisassociateAddressFile(Qelt->Object.Object);
        ObDereferenceObject(Qelt->Object.Object);
        ZwClose(Qelt->Object.Handle);

        AfdFreeQueuedConnection(Qelt);
    }

    AfdDetachTransport(FCB, Transport);
}

/*
 * Frees everything a socket owns, the FCB last.  Nothing may still reference
 * the FCB: no IRP of ours in flight, no caller holding its lock.
 */
static
VOID
AfdDestroyFcb(PAFD_FCB FCB)
{
    AFD_TRANSPORT Transport;

    if( FCB->EventSelect )
        ObDereferenceObject( FCB->EventSelect );

    if (FCB->Context)
        ExFreePoolWithTag(FCB->Context, TAG_AFD_SOCKET_CONTEXT);

    if (FCB->Recv.Window)
        ExFreePoolWithTag(FCB->Recv.Window, TAG_AFD_DATA_BUFFER);

    if (FCB->Send.Window)
        ExFreePoolWithTag(FCB->Send.Window, TAG_AFD_DATA_BUFFER);

    if (FCB->AddressFrom)
        ExFreePoolWithTag(FCB->AddressFrom, TAG_AFD_TDI_CONNECTION_INFORMATION);

    if (FCB->ConnectCallInfo)
        ExFreePoolWithTag(FCB->ConnectCallInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);

    if (FCB->ConnectReturnInfo)
        ExFreePoolWithTag(FCB->ConnectReturnInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);

    if (FCB->ConnectData)
        ExFreePoolWithTag(FCB->ConnectData, TAG_AFD_CONNECT_DATA);

    if (FCB->DisconnectData)
        ExFreePoolWithTag(FCB->DisconnectData, TAG_AFD_DISCONNECT_DATA);

    if (FCB->ConnectOptions)
        ExFreePoolWithTag(FCB->ConnectOptions, TAG_AFD_CONNECT_OPTIONS);

    if (FCB->DisconnectOptions)
        ExFreePoolWithTag(FCB->DisconnectOptions, TAG_AFD_DISCONNECT_OPTIONS);

    if (FCB->LocalAddress)
        ExFreePoolWithTag(FCB->LocalAddress, TAG_AFD_TRANSPORT_ADDRESS);

    if (FCB->RemoteAddress)
        ExFreePoolWithTag(FCB->RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);

    if (FCB->OnConnectSendBuffer)
        ExFreePoolWithTag(FCB->OnConnectSendBuffer, TAG_AFD_SUPER_CONNECT_BUFFER);

    /* Normally gone with the handle already (AfdCleanupSocket()), but an
     * accept may have handed a connection to a socket whose handle was being
     * closed meanwhile */
    AfdDetachTransport(FCB, &Transport);
    AfdCloseTransport(&Transport);

    if (FCB->TdiDeviceName.Buffer)
    {
        ExFreePoolWithTag(FCB->TdiDeviceName.Buffer, TAG_AFD_TRANSPORT_ADDRESS);
    }

    ExFreePoolWithTag(FCB, TAG_AFD_FCB);
}

/*
 * Whether the socket is done with, its FCB to be freed: its file object is
 * gone (IRP_MJ_CLOSE), no graceful close goes on, and no request AFD sent the
 * transport is still in flight -- the completion routine of such a request
 * gets the FCB as its context, and a cancelled one can still complete after
 * IRP_MJ_CLOSE.  TRUE to the one caller that is to free it.  Called with the
 * socket lock held.
 */
static
BOOLEAN
AfdIsFcbDone(PAFD_FCB FCB)
{
    if (FCB->Freeing ||
        FCB->FileObject ||
        FCB->CloseLingering ||
        FCB->ListenIrp.InFlightRequest ||
        FCB->ReceiveIrp.InFlightRequest ||
        FCB->SendIrp.InFlightRequest ||
        FCB->ConnectIrp.InFlightRequest ||
        FCB->DisconnectIrp.InFlightRequest)
    {
        return FALSE;
    }

    FCB->Freeing = TRUE;
    return TRUE;
}

static WORKER_THREAD_ROUTINE AfdFreeFcbWorker;
static
VOID
NTAPI
AfdFreeFcbWorker(PVOID Context)
{
    PAFD_FCB FCB = Context;

    /* Whoever queued us may still hold the socket lock (a request cancelled
     * under it completed at once): wait for them to drop it */
    if (SocketAcquireStateLock(FCB))
        SocketStateUnlock(FCB);

    AfdDestroyFcb(FCB);
}

/*
 * Drops the socket lock in the completion routine of a request AFD sent the
 * transport, once the routine has taken the request off the FCB.  The last
 * request to complete on a socket whose file object is gone frees the FCB --
 * from a work item: the routine may run in the IoCancelIrp() of a thread that
 * holds the lock and goes on using the FCB.
 */
VOID
AfdUnlockFromCompletion(PAFD_FCB FCB)
{
    BOOLEAN Done = AfdIsFcbDone(FCB);

    SocketStateUnlock(FCB);

    if (Done)
    {
        ExInitializeWorkItem(&FCB->FreeWorkItem, AfdFreeFcbWorker, FCB);
        ExQueueWorkItem(&FCB->FreeWorkItem, DelayedWorkQueue);
    }
}

static WORKER_THREAD_ROUTINE AfdLingeringCloseWorker;
static
VOID
NTAPI
AfdLingeringCloseWorker(PVOID Context)
{
    PAFD_FCB FCB = Context;
    AFD_TRANSPORT Transport;
    BOOLEAN Done;

    /* Whoever queued us still held the socket lock; wait for them to drop it.
     * The send side is finished by now.  The receive side was cancelled when
     * the handle closed, but its completion may still be on its way; cancel
     * whatever is left, as AfdCleanupSocket() does. */
    if (!SocketAcquireStateLock(FCB))
    {
        ASSERT(FALSE);
        return;
    }

    ASSERT(FCB->CloseLingering);
    ASSERT(!FCB->SendIrp.InFlightRequest);
    ASSERT(!FCB->DisconnectIrp.InFlightRequest);

    FCB->CloseLingering = FALSE;

    AfdShutdownTransport(FCB, &Transport);

    /* The file object may outlive the handle -- a request still completing
     * holds it -- and then IRP_MJ_CLOSE frees the FCB; so may a request
     * cancelled above that has yet to complete, and then its completion
     * routine does */
    Done = AfdIsFcbDone(FCB);

    SocketStateUnlock(FCB);

    AfdCloseTransport(&Transport);

    AFD_DbgPrint(MID_TRACE,("Lingering close of %p finished\n", FCB));

    if (Done)
        AfdDestroyFcb(FCB);
}

/*
 * The graceful close of a socket whose handle is already gone has finished, or
 * cannot go on.  Must be called with the socket lock held; the socket lets go
 * of its connection and address once the caller drops it.
 */
static
VOID
AfdFinishLingeringClose(PAFD_FCB FCB)
{
    ASSERT(FCB->CloseLingering);

    ExInitializeWorkItem(&FCB->CloseWorkItem, AfdLingeringCloseWorker, FCB);
    ExQueueWorkItem(&FCB->CloseWorkItem, DelayedWorkQueue);
}

/*
 * Whether a connected stream socket whose last handle is closing still owes
 * its peer a graceful close.  Such a socket keeps its connection for now: with
 * SO_LINGER off, closesocket() returns at once and the graceful close -- the
 * data still queued, then the FIN -- carries on in the background (MSDN,
 * closesocket).  With SO_LINGER on, msafd has already waited for the sends or
 * aborted the connection before it closes the handle; if the sends finished,
 * only the FIN is left, and it goes the same way.  Not for a socket whose
 * connection was aborted, nor for one whose send side is already shut down.
 */
static
BOOLEAN
AfdShouldLingerOnClose(PAFD_FCB FCB)
{
    if ((FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS) ||
        FCB->SharedData.State != SOCKET_STATE_CONNECTED ||
        FCB->Connection.Object == NULL ||
        FCB->ConnectCallInfo == NULL ||
        FCB->DisconnectIrp.InFlightRequest != NULL ||
        (FCB->PollState & AFD_EVENT_ABORT))
    {
        return FALSE;
    }

    /* shutdown(SD_SEND) or a disconnect that already went out */
    if (FCB->SendClosed && !FCB->DisconnectPending)
        return FALSE;

    /* An abortive disconnect does not wait for anything */
    if (FCB->DisconnectPending && (FCB->DisconnectFlags & TDI_DISCONNECT_ABORT))
        return FALSE;

    return TRUE;
}

/*
 * IRP_MJ_CLEANUP: the last handle to the socket is closed, which is
 * closesocket().  Windows releases the socket there, not when the file object
 * goes: its address is free for a new bind once closesocket() returns, even if
 * another thread's select, accept or receive still holds the file object while
 * it completes.  So the socket ends everything here -- its pending requests
 * and its transport objects -- except the graceful close of a connected stream
 * socket, which keeps its connection (and so its address) until the data
 * still queued and the FIN are out.  The FCB stays until IRP_MJ_CLOSE, and
 * every request that reaches it from now on fails (see AfdDispatch()).
 */
static NTSTATUS NTAPI
AfdCleanupSocket(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                 PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PLIST_ENTRY CurrentEntry, NextEntry;
    UINT Function;
    PIRP CurrentIrp;
    AFD_TRANSPORT Transport;

    UNREFERENCED_PARAMETER(DeviceObject);

    if( !SocketAcquireStateLock( FCB ) ) return LostSocket(Irp);

    /* The handle is gone.  A request already on its way in -- a call on
     * another thread racing the close -- fails once it gets the socket lock;
     * see AfdDispatch(). */
    FileObject->Flags |= FO_CLEANUP_COMPLETE;

    for (Function = 0; Function < MAX_FUNCTIONS; Function++)
    {
        CurrentEntry = FCB->PendingIrpList[Function].Flink;
        while (CurrentEntry != &FCB->PendingIrpList[Function])
        {
           NextEntry = CurrentEntry->Flink;
           CurrentIrp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);

           /* The cancel routine will remove the IRP from the list.  It may
            * not do so yet: if another thread is already cancelling the IRP,
            * its cancel routine is waiting for the socket lock we hold, and
            * completes the IRP once we drop it.  So the lists need not be
            * empty until IRP_MJ_CLOSE. */
           IoCancelIrp(CurrentIrp);

           CurrentEntry = NextEntry;
        }
    }

    KillSelectsForFCB( FCB->DeviceExt, FileObject, FALSE );

    /* Nothing is reported to the application any more */
    if (FCB->EventSelect)
    {
        ObDereferenceObject(FCB->EventSelect);
        FCB->EventSelect = NULL;
    }

    if (AfdShouldLingerOnClose(FCB))
    {
        /* Keep the connection and the send window; once the disconnect that
         * ends the graceful close is done, AfdLingeringCloseWorker() releases
         * them (see DisconnectComplete()). */
        AFD_DbgPrint(MID_TRACE,("Closing %p with %u bytes unsent\n",
                                FCB, FCB->Send.BytesUsed));

        FCB->SharedData.State = SOCKET_STATE_CLOSED;
        FCB->CloseLingering = TRUE;

        if (FCB->ReceiveIrp.InFlightRequest)
            IoCancelIrp(FCB->ReceiveIrp.InFlightRequest);

        if (!FCB->DisconnectPending)
        {
            FCB->DisconnectFlags = TDI_DISCONNECT_RELEASE;
            FCB->DisconnectTimeout.QuadPart = 0;
            FCB->DisconnectPending = TRUE;
        }
        FCB->SendClosed = TRUE;
        FCB->PollState &= ~AFD_EVENT_SEND;

        /* With nothing left to send this sends the FIN right away; otherwise
         * SendComplete() does once the window has drained, or the cancel
         * routine of a send still on its way out does. */
        RetryDisconnectCompletion(FCB);

        return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
    }

    AfdShutdownTransport(FCB, &Transport);

    SocketStateUnlock( FCB );

    /* The address is free once closesocket() returns */
    AfdCloseTransport(&Transport);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    return STATUS_SUCCESS;
}

/*
 * IRP_MJ_CLOSE: the last reference to the file object is gone; the socket was
 * shut down at IRP_MJ_CLEANUP.  A graceful close still going on keeps the FCB
 * and frees it when it is done, and so does a request the cleanup cancelled
 * that has yet to complete (see AfdUnlockFromCompletion()).
 */
static NTSTATUS NTAPI
AfdCloseSocket(PDEVICE_OBJECT DeviceObject, PIRP Irp,
               PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    BOOLEAN Done;

    AFD_DbgPrint(MID_TRACE,("AfdClose(DeviceObject %p Irp %p)\n",
                            DeviceObject, Irp));

    if( !SocketAcquireStateLock( FCB ) ) return STATUS_FILE_CLOSED;

    ASSERT(FileObject->Flags & FO_CLEANUP_COMPLETE);
    ASSERT(FCB->SharedData.State == SOCKET_STATE_CLOSED);

    /* Every request from user mode holds the file object; they are all gone */
    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_CONNECT]));
    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_CONNECTEX]));
    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]));
    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_RECV]));
    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_PREACCEPT]));
    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_DISCONNECT]));

    /* The file object goes away when we return, so nothing may signal it
     * from now on */
    FCB->FileObject = NULL;
    FileObject->FsContext = NULL;

    /* Unless a graceful close goes on, or a request the cleanup cancelled has
     * yet to complete: then they free it */
    Done = AfdIsFcbDone(FCB);

    SocketStateUnlock( FCB );

    if (Done)
        AfdDestroyFcb(FCB);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    AFD_DbgPrint(MID_TRACE, ("Returning success.\n"));

    return STATUS_SUCCESS;
}

static IO_COMPLETION_ROUTINE DisconnectComplete;
static
NTSTATUS
NTAPI
DisconnectComplete(PDEVICE_OBJECT DeviceObject,
                   PIRP Irp,
                   PVOID Context)
{
    PAFD_FCB FCB = Context;
    PIRP CurrentIrp;
    PLIST_ENTRY CurrentEntry;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB))
        return STATUS_FILE_CLOSED;

    ASSERT(FCB->DisconnectIrp.InFlightRequest == Irp);
    FCB->DisconnectIrp.InFlightRequest = NULL;

    ASSERT(FCB->DisconnectPending);
    ASSERT((IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]) && !FCB->SendIrp.InFlightRequest) ||
           (FCB->DisconnectFlags & TDI_DISCONNECT_ABORT));

    if (NT_SUCCESS(Irp->IoStatus.Status) && (FCB->DisconnectFlags & TDI_DISCONNECT_RELEASE))
    {
        FCB->FilledDisconnectData = MIN(FCB->DisconnectDataSize, FCB->ConnectReturnInfo->UserDataLength);
        if (FCB->FilledDisconnectData)
        {
            RtlCopyMemory(FCB->DisconnectData,
                          FCB->ConnectReturnInfo->UserData,
                          FCB->FilledDisconnectData);
        }

        FCB->FilledDisconnectOptions = MIN(FCB->DisconnectOptionsSize, FCB->ConnectReturnInfo->OptionsLength);
        if (FCB->FilledDisconnectOptions)
        {
            RtlCopyMemory(FCB->DisconnectOptions,
                          FCB->ConnectReturnInfo->Options,
                          FCB->FilledDisconnectOptions);
        }
    }

    FCB->DisconnectPending = FALSE;

    while (!IsListEmpty(&FCB->PendingIrpList[FUNCTION_DISCONNECT]))
    {
        CurrentEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_DISCONNECT]);
        CurrentIrp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);
        CurrentIrp->IoStatus.Status = Irp->IoStatus.Status;
        CurrentIrp->IoStatus.Information = 0;
        UnlockRequest(CurrentIrp, IoGetCurrentIrpStackLocation(CurrentIrp));
        (void)IoSetCancelRoutine(CurrentIrp, NULL);
        IoCompleteRequest(CurrentIrp, IO_NETWORK_INCREMENT );
    }

    if (!(FCB->DisconnectFlags & TDI_DISCONNECT_RELEASE))
    {
        /* Signal complete connection closure immediately */
        FCB->PollState |= AFD_EVENT_ABORT;
        FCB->PollStatus[FD_CLOSE_BIT] = Irp->IoStatus.Status;
        FCB->LastReceiveStatus = STATUS_FILE_CLOSED;
        PollReeval(FCB->DeviceExt, FCB->FileObject);
    }

    /* The FIN that ends a background close is out: nothing is left to do */
    if (FCB->CloseLingering)
        AfdFinishLingeringClose(FCB);

    AfdUnlockFromCompletion(FCB);

    return Irp->IoStatus.Status;
}

static
NTSTATUS
DoDisconnect(PAFD_FCB FCB)
{
    NTSTATUS Status;

    ASSERT(FCB->DisconnectPending);
    ASSERT((IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]) && !FCB->SendIrp.InFlightRequest) ||
           (FCB->DisconnectFlags & TDI_DISCONNECT_ABORT));

    if (FCB->DisconnectIrp.InFlightRequest)
    {
        return STATUS_PENDING;
    }

    FCB->ConnectCallInfo->UserData = FCB->DisconnectData;
    FCB->ConnectCallInfo->UserDataLength = FCB->DisconnectDataSize;
    FCB->ConnectCallInfo->Options = FCB->DisconnectOptions;
    FCB->ConnectCallInfo->OptionsLength = FCB->DisconnectOptionsSize;

    Status = TdiDisconnect(&FCB->DisconnectIrp.InFlightRequest,
                           FCB->Connection.Object,
                           &FCB->DisconnectTimeout,
                           FCB->DisconnectFlags,
                           DisconnectComplete,
                           FCB,
                           FCB->ConnectCallInfo,
                           FCB->ConnectReturnInfo);
    if (Status != STATUS_PENDING)
    {
        FCB->DisconnectPending = FALSE;
    }

    return Status;
}

VOID
RetryDisconnectCompletion(PAFD_FCB FCB)
{
    ASSERT(FCB->RemoteAddress);

    if (IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]) && !FCB->SendIrp.InFlightRequest && FCB->DisconnectPending)
    {
        /* Sends are done; fire off a TDI_DISCONNECT request.  If it could not
         * even be issued, DisconnectComplete() will never run, so a background
         * close ends here. */
        if (DoDisconnect(FCB) != STATUS_PENDING && FCB->CloseLingering)
            AfdFinishLingeringClose(FCB);
    }
}

static NTSTATUS NTAPI
AfdDisconnect(PDEVICE_OBJECT DeviceObject, PIRP Irp,
              PIO_STACK_LOCATION IrpSp) {
    NTSTATUS LockStatus;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PAFD_DISCONNECT_INFO DisReq;
    NTSTATUS Status = STATUS_SUCCESS;
    USHORT Flags;
    PLIST_ENTRY CurrentEntry;
    PIRP CurrentIrp;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!(DisReq = LockRequest(Irp, IrpSp, FALSE, NULL, &LockStatus)))
        return UnlockAndMaybeComplete( FCB, LockStatus,
                                       Irp, 0 );

    /* Only AFD_DISCONNECT_ABORT resets the connection.  shutdown(SD_BOTH)
     * (AFD_DISCONNECT_SEND | AFD_DISCONNECT_RECV) closes the send direction
     * gracefully, with a FIN after whatever is still queued, exactly as
     * shutdown(SD_SEND) does; treating it as an abort made the peer lose data
     * it had been sent (a server that answers, shuts down both directions and
     * closes the socket). */
    if (DisReq->DisconnectType & (AFD_DISCONNECT_RECV | AFD_DISCONNECT_ABORT))
    {
        /* Mark that we can't issue another receive request */
        FCB->TdiReceiveClosed = TRUE;

        /* Try to cancel a pending TDI receive IRP if there was one in progress */
        if (FCB->ReceiveIrp.InFlightRequest)
            IoCancelIrp(FCB->ReceiveIrp.InFlightRequest);

        /* Discard any pending data */
        FCB->Recv.Content = 0;
        FCB->Recv.BytesUsed = 0;

        /* Set a successful receive status to indicate a shutdown on overread */
        FCB->LastReceiveStatus = STATUS_SUCCESS;

        /* Clear the receive event */
        FCB->PollState &= ~AFD_EVENT_RECEIVE;
    }

    if (DisReq->DisconnectType & AFD_DISCONNECT_ABORT)
    {
        /* Perform an abortive disconnect */
        Flags = TDI_DISCONNECT_ABORT;
    }
    else if (DisReq->DisconnectType & AFD_DISCONNECT_SEND)
    {
        /* Perform a controlled disconnect */
        Flags = TDI_DISCONNECT_RELEASE;
    }
    else
    {
        /* No need to tell the transport driver for receive direction only */
        return UnlockAndMaybeComplete( FCB, STATUS_SUCCESS, Irp, 0 );
    }

    if (!(FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS))
    {
        if (!FCB->ConnectCallInfo)
        {
            AFD_DbgPrint(MIN_TRACE,("Invalid parameter\n"));
            return UnlockAndMaybeComplete( FCB, STATUS_INVALID_PARAMETER,
                                           Irp, 0 );
        }

        if (FCB->DisconnectPending)
        {
            if (FCB->DisconnectIrp.InFlightRequest)
            {
                IoCancelIrp(FCB->DisconnectIrp.InFlightRequest);
                ASSERT(!FCB->DisconnectIrp.InFlightRequest);
            }
            else
            {
                while (!IsListEmpty(&FCB->PendingIrpList[FUNCTION_DISCONNECT]))
                {
                    CurrentEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_DISCONNECT]);
                    CurrentIrp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);
                    CurrentIrp->IoStatus.Status = STATUS_CANCELLED;
                    CurrentIrp->IoStatus.Information = 0;
                    UnlockRequest(CurrentIrp, IoGetCurrentIrpStackLocation(CurrentIrp));
                    (void)IoSetCancelRoutine(CurrentIrp, NULL);
                    IoCompleteRequest(CurrentIrp, IO_NETWORK_INCREMENT );
                }
            }
        }

        FCB->DisconnectFlags = Flags;
        FCB->DisconnectTimeout = DisReq->Timeout;
        FCB->DisconnectPending = TRUE;
        FCB->SendClosed = TRUE;
        FCB->PollState &= ~AFD_EVENT_SEND;

        if (Flags & TDI_DISCONNECT_RELEASE)
        {
            /* shutdown() does not wait for the data that is still to be sent.
             * If there is some, SendComplete() disconnects after it. */
            if (IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]) && !FCB->SendIrp.InFlightRequest)
                Status = DoDisconnect(FCB);

            if (Status == STATUS_PENDING)
                Status = STATUS_SUCCESS;

            return UnlockAndMaybeComplete(FCB, Status, Irp, 0);
        }

        Status = QueueUserModeIrp(FCB, Irp, FUNCTION_DISCONNECT);
        if (Status == STATUS_PENDING)
        {
            /* This does not wait for the sends */
            Status = DoDisconnect(FCB);

            if (Status != STATUS_PENDING)
                RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
        }

        if (Status == STATUS_PENDING)
        {
            SocketStateUnlock(FCB);

            return Status;
        }
    }
    else
    {
        if (!(Flags & TDI_DISCONNECT_RELEASE))
        {
            if (!FCB->RemoteAddress)
            {
                AFD_DbgPrint(MIN_TRACE,("Invalid parameter\n"));
                return UnlockAndMaybeComplete(FCB, STATUS_INVALID_PARAMETER, Irp, 0);
            }

            ExFreePoolWithTag(FCB->RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);

            FCB->RemoteAddress = NULL;
        }

        FCB->PollState &= ~AFD_EVENT_SEND;
        FCB->SendClosed = TRUE;
    }

    return UnlockAndMaybeComplete( FCB, Status, Irp, 0 );
}

NTSTATUS
AfdQueryFsDeviceInfo(PDEVICE_OBJECT DeviceObject, PFILE_FS_DEVICE_INFORMATION Buffer, PULONG Length)
{
    if (*Length >= sizeof(FILE_FS_DEVICE_INFORMATION))
    {
        Buffer->Characteristics = 0;
        Buffer->DeviceType = FILE_DEVICE_NAMED_PIPE;

        *Length -= sizeof(FILE_FS_DEVICE_INFORMATION);

        return STATUS_SUCCESS;
    }
    else
    {
        ASSERT(*Length >= sizeof(FILE_FS_DEVICE_INFORMATION));
        return STATUS_INFO_LENGTH_MISMATCH;
    }
}

static NTSTATUS NTAPI
AfdQueryVolumeInformation(PDEVICE_OBJECT DeviceObject, PIRP Irp, PIO_STACK_LOCATION IrpSp)
{
    FS_INFORMATION_CLASS InfoClass;
    PVOID Buffer;
    ULONG Length;
    NTSTATUS Status = STATUS_INVALID_INFO_CLASS;

    Buffer = Irp->AssociatedIrp.SystemBuffer;
    Length = IrpSp->Parameters.QueryVolume.Length;
    InfoClass = IrpSp->Parameters.QueryVolume.FsInformationClass;

    switch (InfoClass)
    {
    case FileFsDeviceInformation:
        Status = AfdQueryFsDeviceInfo(DeviceObject, Buffer, &Length);
        break;
    default:
        break;
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = IrpSp->Parameters.QueryVolume.Length - Length;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    return Status;
}

static DRIVER_DISPATCH AfdDispatch;

/* The least the input of a request must hold: the structure its handler
 * reads, or the fixed part of one that ends in a variable part, which the
 * handler checks against the rest of the input.  A request with less fails
 * before its handler reads it.  A 32-bit caller's structure with a handle or
 * a pointer in it is shorter.  The *_SIZE requests and
 * IOCTL_AFD_GET_TDI_HANDLES check their input themselves. */
static
ULONG
AfdRequestInputLength(PIRP Irp, ULONG IoControlCode)
{
#ifdef _WIN64
    BOOLEAN Is32Bit = IoIs32bitProcess(Irp);
#define AFD_CALLER_SIZEOF(Type) (Is32Bit ? sizeof(Type##32) : sizeof(Type))
#define AFD_CALLER_OFFSET(Type, Field) (Is32Bit ? FIELD_OFFSET(Type##32, Field) : FIELD_OFFSET(Type, Field))
#else
#define AFD_CALLER_SIZEOF(Type) sizeof(Type)
#define AFD_CALLER_OFFSET(Type, Field) FIELD_OFFSET(Type, Field)
    UNREFERENCED_PARAMETER(Irp);
#endif

    switch (IoControlCode)
    {
    case IOCTL_AFD_BIND:
        return FIELD_OFFSET(AFD_BIND_DATA, Address.Address[0].Address);

    case IOCTL_AFD_CONNECT:
        return FIELD_OFFSET(AFD_CONNECT_INFO, RemoteAddress.Address[0].Address);

    case IOCTL_AFD_SUPER_CONNECT:
        return FIELD_OFFSET(AFD_SUPER_CONNECT_INFO, RemoteAddress.Address[0].Address);

    case IOCTL_AFD_START_LISTEN:
        return sizeof(AFD_LISTEN_DATA);

    case IOCTL_AFD_ACCEPT:
        return AFD_CALLER_SIZEOF(AFD_ACCEPT_DATA);

    case IOCTL_AFD_SUPER_ACCEPT:
        return AFD_CALLER_SIZEOF(AFD_SUPER_ACCEPT_INFO);

    case IOCTL_AFD_DEFER_ACCEPT:
        return sizeof(AFD_DEFER_ACCEPT_DATA);

    case IOCTL_AFD_RECV:
        return AFD_CALLER_SIZEOF(AFD_RECV_INFO);

    case IOCTL_AFD_RECV_DATAGRAM:
        return AFD_CALLER_SIZEOF(AFD_RECV_INFO_UDP);

    case IOCTL_AFD_SEND:
        return AFD_CALLER_SIZEOF(AFD_SEND_INFO);

    case IOCTL_AFD_SEND_DATAGRAM:
        return AFD_CALLER_SIZEOF(AFD_SEND_INFO_UDP);

    case IOCTL_AFD_SELECT:
        return AFD_CALLER_OFFSET(AFD_POLL_INFO, Handles);

    case IOCTL_AFD_DISCONNECT:
        return sizeof(AFD_DISCONNECT_INFO);

    case IOCTL_AFD_GET_INFO:
    case IOCTL_AFD_SET_INFO:
        return sizeof(AFD_INFO);

    case IOCTL_AFD_COMPLETE:
        return sizeof(ULONG);

    case IOCTL_AFD_EVENT_SELECT:
        return AFD_CALLER_SIZEOF(AFD_EVENT_SELECT_INFO);

    case IOCTL_AFD_ENUM_NETWORK_EVENTS:
        return AFD_CALLER_SIZEOF(AFD_ENUM_NETWORK_EVENTS_INFO);

    /* The context, data or options themselves: any length but none */
    case IOCTL_AFD_SET_CONTEXT:
    case IOCTL_AFD_SET_CONNECT_DATA:
    case IOCTL_AFD_SET_CONNECT_OPTIONS:
    case IOCTL_AFD_SET_DISCONNECT_DATA:
    case IOCTL_AFD_SET_DISCONNECT_OPTIONS:
        return 1;

    default:
        return 0;
    }

#undef AFD_CALLER_SIZEOF
#undef AFD_CALLER_OFFSET
}

static NTSTATUS
AfdDispatchRequest(PDEVICE_OBJECT DeviceObject, PIRP Irp, PIO_STACK_LOCATION IrpSp)
{
    NTSTATUS Status = STATUS_NOT_IMPLEMENTED;

    switch(IrpSp->MajorFunction)
    {
    /* write data */
    case IRP_MJ_WRITE:
        return AfdConnectedSocketWriteData( DeviceObject, Irp, IrpSp, TRUE );

    /* read data */
    case IRP_MJ_READ:
        return AfdConnectedSocketReadData( DeviceObject, Irp, IrpSp, TRUE );

    /* query volume info */
    case IRP_MJ_QUERY_VOLUME_INFORMATION:
        return AfdQueryVolumeInformation(DeviceObject, Irp, IrpSp);

    case IRP_MJ_DEVICE_CONTROL:
    {
        if (IrpSp->Parameters.DeviceIoControl.InputBufferLength <
            AfdRequestInputLength(Irp, IrpSp->Parameters.DeviceIoControl.IoControlCode))
        {
            AFD_DbgPrint(MIN_TRACE, ("IOCTL 0x%x: input of %lu bytes is too short\n",
                                     IrpSp->Parameters.DeviceIoControl.IoControlCode,
                                     IrpSp->Parameters.DeviceIoControl.InputBufferLength));
            Status = STATUS_INVALID_PARAMETER;
            break;
        }

        switch( IrpSp->Parameters.DeviceIoControl.IoControlCode ) {
        case IOCTL_AFD_BIND:
            return AfdBindSocket( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_CONNECT:
            return AfdStreamSocketConnect( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_SUPER_CONNECT:
            return AfdStreamSocketSuperConnect(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_START_LISTEN:
            return AfdListenSocket( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_RECV:
            return AfdConnectedSocketReadData( DeviceObject, Irp, IrpSp,
                                               FALSE );

        case IOCTL_AFD_SELECT:
            return AfdSelect( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_EVENT_SELECT:
            return AfdEventSelect( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_ENUM_NETWORK_EVENTS:
            return AfdEnumEvents( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_RECV_DATAGRAM:
            return AfdPacketSocketReadData( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_SEND:
            return AfdConnectedSocketWriteData( DeviceObject, Irp, IrpSp,
                                                FALSE );

        case IOCTL_AFD_SEND_DATAGRAM:
            return AfdPacketSocketWriteData( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_GET_INFO:
            return AfdGetInfo( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_SET_INFO:
            return AfdSetInfo( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_COMPLETE:
            return AfdComplete(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_GET_CONTEXT_SIZE:
            return AfdGetContextSize( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_GET_CONTEXT:
            return AfdGetContext( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_SET_CONTEXT:
            return AfdSetContext( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_WAIT_FOR_LISTEN:
            return AfdWaitForListen( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_ACCEPT:
            return AfdAccept( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_SUPER_ACCEPT:
            return AfdSuperAccept( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_DISCONNECT:
            return AfdDisconnect( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_GET_SOCK_NAME:
            return AfdGetSockName( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_GET_PEER_NAME:
            return AfdGetPeerName( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_GET_CONNECT_DATA:
            return AfdGetConnectData(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_CONNECT_DATA:
            return AfdSetConnectData(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_DISCONNECT_DATA:
            return AfdSetDisconnectData(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_GET_DISCONNECT_DATA:
            return AfdGetDisconnectData(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_CONNECT_DATA_SIZE:
            return AfdSetConnectDataSize(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_DISCONNECT_DATA_SIZE:
            return AfdSetDisconnectDataSize(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_CONNECT_OPTIONS:
            return AfdSetConnectOptions(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_DISCONNECT_OPTIONS:
            return AfdSetDisconnectOptions(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_GET_CONNECT_OPTIONS:
            return AfdGetConnectOptions(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_GET_DISCONNECT_OPTIONS:
            return AfdGetDisconnectOptions(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_CONNECT_OPTIONS_SIZE:
            return AfdSetConnectOptionsSize(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_DISCONNECT_OPTIONS_SIZE:
            return AfdSetDisconnectOptionsSize(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_GET_TDI_HANDLES:
            return AfdGetTdiHandles(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_DEFER_ACCEPT:
            return AfdDeferAccept(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_GET_PENDING_CONNECT_DATA:
            DbgPrint("IOCTL_AFD_GET_PENDING_CONNECT_DATA is UNIMPLEMENTED!\n");
            break;

        case IOCTL_AFD_VALIDATE_GROUP:
            DbgPrint("IOCTL_AFD_VALIDATE_GROUP is UNIMPLEMENTED!\n");
            break;

        default:
            Status = STATUS_NOT_SUPPORTED;
            DbgPrint("Unknown IOCTL (0x%x)\n",
                     IrpSp->Parameters.DeviceIoControl.IoControlCode);
            break;
        }
        break;
    }

/* unsupported operations */
    default:
    {
        Status = STATUS_NOT_IMPLEMENTED;
        AFD_DbgPrint(MIN_TRACE,
                     ("Irp: Unknown Major code was %x\n",
                      IrpSp->MajorFunction));
        break;
    }
    }

    AFD_DbgPrint(MID_TRACE, ("Returning %x\n", Status));
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

static NTSTATUS NTAPI
AfdDispatch(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB;
    NTSTATUS Status;

    AFD_DbgPrint(MID_TRACE,("AfdDispatch: %u\n", IrpSp->MajorFunction));

    Irp->IoStatus.Information = 0;
    RtlZeroMemory(Irp->Tail.Overlay.DriverContext,
                  sizeof(Irp->Tail.Overlay.DriverContext));

    switch(IrpSp->MajorFunction)
    {
        /* opening and closing handles to the device */
    case IRP_MJ_CREATE:
        /* Mostly borrowed from the named pipe file system */
        return AfdCreateSocket(DeviceObject, Irp, IrpSp);

    case IRP_MJ_CLOSE:
        /* Ditto the borrowing */
        return AfdCloseSocket(DeviceObject, Irp, IrpSp);

    case IRP_MJ_CLEANUP:
        return AfdCleanupSocket(DeviceObject, Irp, IrpSp);
    }

    /* Any other request needs a socket whose handle is still open.  One may
     * still reach us after closesocket() -- a call on another thread racing
     * it holds the file object -- but AfdCleanupSocket() has taken the
     * socket's transport and requests apart by then; it fails as a call on a
     * closed socket does.  The socket lock is held across the request, so the
     * cleanup cannot run in the middle of it: the lock is recursive, and the
     * handler takes it again. */
    FCB = FileObject->FsContext;
    if (!SocketAcquireStateLock(FCB))
        return LostSocket(Irp);

    if (FileObject->Flags & FO_CLEANUP_COMPLETE)
        return UnlockAndMaybeComplete(FCB, STATUS_INVALID_HANDLE, Irp, 0);

    Status = AfdDispatchRequest(DeviceObject, Irp, IrpSp);

    SocketStateUnlock(FCB);

    return Status;
}

BOOLEAN CheckUnlockExtraBuffers(PAFD_FCB FCB, PIO_STACK_LOCATION IrpSp)
{
    if (FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS)
    {
        if (IrpSp->MajorFunction == IRP_MJ_READ || IrpSp->MajorFunction == IRP_MJ_WRITE)
        {
            /* read()/write() call - no extra buffers */
            return FALSE;
        }
        else if (IrpSp->MajorFunction == IRP_MJ_DEVICE_CONTROL)
        {
            if (IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_RECV_DATAGRAM)
            {
                /* recvfrom() call - extra buffers */
                return TRUE;
            }
            else if (IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_RECV)
            {
                /* recv() call - no extra buffers */
                return FALSE;
            }
            else if (IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_SEND ||
                     IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_SEND_DATAGRAM)
            {
                /* send()/sendto() call - no extra buffers */
                return FALSE;
            }
            else
            {
                /* Unknown IOCTL */
                ASSERT(FALSE);
                return FALSE;
            }
        }
        else
        {
            /* Unknown IRP_MJ code */
            ASSERT(FALSE);
            return FALSE;
        }
    }
    else
    {
        /* Connection-oriented never has extra buffers */
        return FALSE;
    }
}

VOID
CleanupPendingIrp(PAFD_FCB FCB, PIRP Irp, PIO_STACK_LOCATION IrpSp)
{
    PAFD_RECV_INFO RecvReq;
    PAFD_SEND_INFO SendReq;

    if (IrpSp->MajorFunction == IRP_MJ_READ)
    {
        RecvReq = GetLockedData(Irp, IrpSp);
        UnlockBuffers(RecvReq->BufferArray, RecvReq->BufferCount, CheckUnlockExtraBuffers(FCB, IrpSp));
    }
    else if (IrpSp->MajorFunction == IRP_MJ_WRITE)
    {
        SendReq = GetLockedData(Irp, IrpSp);
        UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, CheckUnlockExtraBuffers(FCB, IrpSp));
    }
    else
    {
        ASSERT(IrpSp->MajorFunction == IRP_MJ_DEVICE_CONTROL);

        if (IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_RECV)
        {
            RecvReq = GetLockedData(Irp, IrpSp);
            UnlockBuffers(RecvReq->BufferArray, RecvReq->BufferCount, CheckUnlockExtraBuffers(FCB, IrpSp));
        }
        else if (IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_SEND)
        {
            SendReq = GetLockedData(Irp, IrpSp);
            UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, CheckUnlockExtraBuffers(FCB, IrpSp));
        }
    }
}

VOID
NTAPI
AfdCancelHandler(PDEVICE_OBJECT DeviceObject,
                 PIRP Irp)
{
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    ULONG Function, IoctlCode;
    PIRP CurrentIrp;
    PLIST_ENTRY CurrentEntry;
    PAFD_DEVICE_EXTENSION DeviceExt = DeviceObject->DeviceExtension;

    /* Work out what we are cancelling while the cancel spin lock still
     * protects the IRP. Once it is dropped we have no claim on the IRP at
     * all: whoever owns the socket lock may complete it -- and the I/O
     * manager may then free it -- before SocketAcquireStateLock() below
     * returns. Reading IrpSp after that point is a use-after-free, and the
     * recycled memory reads back as an unrecognised IoControlCode, which
     * lands in the default case of the switch below.
     *
     * The same goes for the socket: the IRP's reference on the file object
     * is all that keeps the FCB from being freed, and that reference goes
     * once the IRP completes.  If that was the last one -- the handle is
     * already closed -- AfdCloseSocket() frees the FCB under us.  So the
     * cancel routine takes a reference of its own while the IRP still holds
     * one, and keeps it until it is done with the FCB. */
    switch (IrpSp->MajorFunction)
    {
        case IRP_MJ_DEVICE_CONTROL:
            IoctlCode = IrpSp->Parameters.DeviceIoControl.IoControlCode;
            break;

        case IRP_MJ_READ:
            IoctlCode = IOCTL_AFD_RECV;
            break;

        case IRP_MJ_WRITE:
            IoctlCode = IOCTL_AFD_SEND;
            break;

        default:
            ASSERT(FALSE);
            IoReleaseCancelSpinLock(Irp->CancelIrql);
            return;
    }

    /* A select waits on the device, not on the socket it was sent to; the
     * socket lock does not protect it */
    if (IoctlCode == IOCTL_AFD_SELECT)
    {
        IoReleaseCancelSpinLock(Irp->CancelIrql);
        AfdCancelSelect(DeviceExt, Irp);
        return;
    }

    ObReferenceObject(FileObject);
    IoReleaseCancelSpinLock(Irp->CancelIrql);

    if (!SocketAcquireStateLock(FCB))
    {
        ObDereferenceObject(FileObject);
        return;
    }

    switch (IoctlCode)
    {
        case IOCTL_AFD_RECV:
        case IOCTL_AFD_RECV_DATAGRAM:
            Function = FUNCTION_RECV;
            break;

        case IOCTL_AFD_SEND:
        case IOCTL_AFD_SEND_DATAGRAM:
            Function = FUNCTION_SEND;
            break;

        case IOCTL_AFD_CONNECT:
            Function = FUNCTION_CONNECT;
            break;

        case IOCTL_AFD_SUPER_CONNECT:
            Function = FUNCTION_CONNECTEX;
            break;

        case IOCTL_AFD_WAIT_FOR_LISTEN:
            Function = FUNCTION_PREACCEPT;
            break;

        case IOCTL_AFD_SUPER_ACCEPT:
            Function = FUNCTION_PREACCEPT;
            break;

        case IOCTL_AFD_DISCONNECT:
            Function = FUNCTION_DISCONNECT;
            break;

        default:
            /* We do not know which list this IRP is queued on, so we cannot
             * establish that it is still ours. Completing it unconditionally
             * is what every other case here is careful not to do: if the
             * owner of the socket lock already completed it while we waited
             * for that lock, this is a second completion and bugchecks with
             * MULTIPLE_IRP_COMPLETE_REQUESTS. Leave it alone and warn, as the
             * not-found path below does. */
            ASSERT(FALSE);
            SocketStateUnlock(FCB);
            ObDereferenceObject(FileObject);
            DbgPrint("WARNING!!! IRP cancellation race could lead to a process hang! (IoctlCode: 0x%x)\n",
                     IoctlCode);
            return;
    }

    CurrentEntry = FCB->PendingIrpList[Function].Flink;
    while (CurrentEntry != &FCB->PendingIrpList[Function])
    {
        CurrentIrp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);

        if (CurrentIrp == Irp)
        {
            RemoveEntryList(CurrentEntry);
            CleanupPendingIrp(FCB, Irp, IrpSp);
            /* Unlock the acceptor socket so that it can be reused */
            if (Function == FUNCTION_PREACCEPT)
                AfdReleasePreAcceptIrp(Irp);

            /* A disconnect -- shutdown(SD_SEND), or the graceful close of a
             * socket whose handle is gone -- may have been waiting behind
             * this send */
            if (Function == FUNCTION_SEND && FCB->DisconnectPending &&
                !(FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS))
            {
                RetryDisconnectCompletion(FCB);
            }

            UnlockAndMaybeComplete(FCB, STATUS_CANCELLED, Irp, 0);
            ObDereferenceObject(FileObject);
            return;
        }
        else
        {
            CurrentEntry = CurrentEntry->Flink;
        }
    }

    SocketStateUnlock(FCB);
    ObDereferenceObject(FileObject);

    DbgPrint("WARNING!!! IRP cancellation race could lead to a process hang! (Function: %u)\n", Function);
}

static DRIVER_UNLOAD AfdUnload;
static VOID NTAPI
AfdUnload(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    PDEVICE_OBJECT DeviceObject;
    UNICODE_STRING wstrDeviceName = RTL_CONSTANT_STRING(L"\\Device\\Afd");
    PAFD_DEVICE_EXTENSION DeviceExt;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(RegistryPath);
    /* register driver routines */
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_WRITE] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_READ] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_QUERY_VOLUME_INFORMATION] = AfdDispatch;
    DriverObject->DriverUnload = AfdUnload;

    Status = IoCreateDevice(DriverObject,
                            sizeof(AFD_DEVICE_EXTENSION),
                            &wstrDeviceName,
                            FILE_DEVICE_NAMED_PIPE,
                            0,
                            FALSE,
                            &DeviceObject);

    /* failure */
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    DeviceExt = DeviceObject->DeviceExtension;
    KeInitializeSpinLock( &DeviceExt->Lock );
    InitializeListHead( &DeviceExt->Polls );

    AFD_DbgPrint(MID_TRACE,("Device created: object %p ext %p\n",
                            DeviceObject, DeviceExt));

    return Status;
}

/* EOF */
