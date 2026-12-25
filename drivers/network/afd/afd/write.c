/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * FILE:             drivers/net/afd/afd/write.c
 * PURPOSE:          Ancillary functions driver
 * PROGRAMMER:       Art Yerkes (ayerkes@speakeasy.net)
 * UPDATE HISTORY:
 * 20040708 Created
 */

#include "afd.h"

/*
 * How a stream send moves through FCB->Send.Window
 *
 * A send is done when all of it has been copied into the window: the caller does
 * not wait for the peer to take the data.  From then on the bytes belong to the
 * socket, and only the transport's report of what it sent removes them.  If that
 * fails, there may be nobody left to tell, so FCB->SendStatus keeps the error for
 * the next send.
 *
 * A send that does not fit stays on PendingIrpList[FUNCTION_SEND], and its
 * IoStatus.Information is how much of it has been copied so far.  A caller that
 * may wait -- a blocking or an overlapped one -- is not limited by the size of
 * the window: the send is copied in as room appears, in as many pieces as it
 * takes.  A send that must not wait (non-blocking, not overlapped) is done with
 * whatever fit.  So the first send on the list may be partly in the window, the
 * others are not at all.
 */

/* The length of the payload a send request describes */
static
UINT
AfdSendRequestLength(PAFD_SEND_INFO SendReq)
{
    UINT i, Length = 0;

    for (i = 0; i < SendReq->BufferCount; i++)
        Length += SendReq->BufferArray[i].len;

    return Length;
}

/* Whether the caller of this send can wait for it to go out in full.  A
 * non-blocking socket's flag was already folded into AfdFlags when the request
 * was queued, so this does not change while it waits. */
static
BOOLEAN
AfdSendMayWait(PAFD_SEND_INFO SendReq)
{
    return (SendReq->AfdFlags & AFD_OVERLAPPED) ||
           !(SendReq->AfdFlags & AFD_IMMEDIATE);
}

/* Whether part of a queued stream send has still to be copied into the window */
static
BOOLEAN
AfdSendIsBuffering(PIRP Irp)
{
    PAFD_SEND_INFO SendReq = GetLockedData(Irp, IoGetCurrentIrpStackLocation(Irp));

    return AfdSendMayWait(SendReq) &&
           Irp->IoStatus.Information < AfdSendRequestLength(SendReq);
}

/* The datagram a send of Count locked buffers sends: all of them, which
 * AfdGatherLockedBuffers() gathered into the first, or the empty datagram for
 * a send of none */
static
VOID
AfdDatagramToSend(PAFD_WSABUF BufferArray, UINT Count, PCHAR *Buffer, PUINT Length)
{
    if (Count == 0)
    {
        *Buffer = NULL;
        *Length = 0;
        return;
    }

    *Buffer = BufferArray[0].buf;
    *Length = BufferArray[0].len;
}

/*
 * Appends as much of the not yet buffered part of a stream send as fits to the
 * window and returns how many bytes that was.  LockBuffers() has already
 * pointed every buffer at a kernel copy of the caller's data, so this works in
 * any thread context.
 */
static
UINT
AfdBufferSendData(PAFD_FCB FCB, PIRP Irp, PAFD_SEND_INFO SendReq)
{
    ULONG_PTR Skip = Irp->IoStatus.Information;
    UINT SpaceAvail = FCB->Send.Size - FCB->Send.BytesUsed;
    UINT Copied = 0, BytesCopied, Length, i;

    for (i = 0; i < SendReq->BufferCount && SpaceAvail > 0; i++)
    {
        Length = SendReq->BufferArray[i].len;
        if (Skip >= Length)
        {
            Skip -= Length;
            continue;
        }

        BytesCopied = MIN(Length - (UINT)Skip, SpaceAvail);

        RtlCopyMemory(FCB->Send.Window + FCB->Send.BytesUsed,
                      SendReq->BufferArray[i].buf + Skip,
                      BytesCopied);

        Skip = 0;
        Copied += BytesCopied;
        SpaceAvail -= BytesCopied;
        FCB->Send.BytesUsed += BytesCopied;
    }

    Irp->IoStatus.Information += Copied;

    return Copied;
}

/* Completes a stream send that was taken off PendingIrpList[FUNCTION_SEND] */
static
VOID
AfdCompletePendingSend(PIRP Irp, NTSTATUS Status, ULONG_PTR Information)
{
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    PAFD_SEND_INFO SendReq = GetLockedData(Irp, IrpSp);

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, FALSE);
    if (Irp->MdlAddress)
        UnlockRequest(Irp, IrpSp);
    (void)IoSetCancelRoutine(Irp, NULL);
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
}

/* Fails all stream sends that wait, and drops what is in the window */
static
VOID
AfdFailPendingSends(PAFD_FCB FCB, NTSTATUS Status)
{
    PLIST_ENTRY Entry;

    while (!IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]))
    {
        Entry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_SEND]);
        AfdCompletePendingSend(CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry), Status, 0);
    }
    FCB->Send.BytesUsed = 0;
}

static IO_COMPLETION_ROUTINE SendComplete;

/*
 * Hands the send window to the transport.  The transport often completes the
 * send before TdiSend() returns, which runs SendComplete() on this same stack,
 * and SendComplete() then sends what is left.  A send larger than the window
 * goes out one window at a time, so letting each completion issue the next
 * send itself would nest one SendComplete() per window -- 8192 deep for a
 * 64 MB send -- and overflow the kernel stack.  Only the outermost caller
 * issues sends; a nested one just asks it to send again.  Must be called with
 * the socket lock held.
 */
static
VOID
AfdIssueSend(PAFD_FCB FCB)
{
    if (FCB->SendIssuing)
    {
        FCB->SendReissue = TRUE;
        return;
    }

    FCB->SendIssuing = TRUE;
    do
    {
        FCB->SendReissue = FALSE;

        if (!FCB->Send.BytesUsed || FCB->SendIrp.InFlightRequest)
            break;

        TdiSend(&FCB->SendIrp.InFlightRequest,
                FCB->Connection.Object,
                0,
                FCB->Send.Window,
                FCB->Send.BytesUsed,
                SendComplete,
                FCB);
    } while (FCB->SendReissue);
    FCB->SendIssuing = FALSE;
}
static NTSTATUS NTAPI SendComplete
( PDEVICE_OBJECT DeviceObject,
  PIRP Irp,
  PVOID Context ) {
    NTSTATUS Status = Irp->IoStatus.Status;
    PAFD_FCB FCB = (PAFD_FCB)Context;
    PIRP NextIrp;
    UINT Sent;

    UNREFERENCED_PARAMETER(DeviceObject);

    /*
     * The Irp parameter passed in is the IRP of the stream between AFD and
     * TDI driver.  Those between usermode and AFD that still wait for room in
     * the window are on FCB->PendingIrpList[FUNCTION_SEND].
     */

    AFD_DbgPrint(MID_TRACE,("Called, status %x, %u bytes used\n",
                            Irp->IoStatus.Status,
                            Irp->IoStatus.Information));

    if( !SocketAcquireStateLock( FCB ) )
        return STATUS_FILE_CLOSED;

    ASSERT(FCB->SendIrp.InFlightRequest == Irp);
    FCB->SendIrp.InFlightRequest = NULL;
    /* Request is not in flight any longer */

    /* A socket whose handle closed while it still had data to send keeps
     * going until that data is out; see AfdCleanupSocket().  Only one that is
     * being torn down for good stops here. */
    if( FCB->SharedData.State == SOCKET_STATE_CLOSED && !FCB->CloseLingering ) {
        AfdFailPendingSends(FCB, STATUS_FILE_CLOSED);
        RetryDisconnectCompletion(FCB);
        AfdUnlockFromCompletion(FCB);
        return STATUS_FILE_CLOSED;
    }

    if( !NT_SUCCESS(Status) ) {
        /* Data whose send was successful is lost, so the connection can't go on */
        FCB->SendStatus = Status;
        AfdFailPendingSends(FCB, Status);
        RetryDisconnectCompletion(FCB);
        AfdUnlockFromCompletion(FCB);
        return STATUS_SUCCESS;
    }

    Sent = (UINT)Irp->IoStatus.Information;
    ASSERT(Sent <= FCB->Send.BytesUsed);
    FCB->Send.BytesUsed -= Sent;
    RtlMoveMemory(FCB->Send.Window, FCB->Send.Window + Sent, FCB->Send.BytesUsed);

    /* Give the room the transport just freed to the sends that wait for it,
     * oldest first */
    while (!IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]) &&
           FCB->Send.BytesUsed < FCB->Send.Size)
    {
        NextIrp = CONTAINING_RECORD(FCB->PendingIrpList[FUNCTION_SEND].Flink,
                                    IRP, Tail.Overlay.ListEntry);

        AfdBufferSendData(FCB, NextIrp, GetLockedData(NextIrp, IoGetCurrentIrpStackLocation(NextIrp)));

        /* Still not all in: the window is full again */
        if (AfdSendIsBuffering(NextIrp))
            break;

        RemoveEntryList(&NextIrp->Tail.Overlay.ListEntry);
        AfdCompletePendingSend(NextIrp, STATUS_SUCCESS, NextIrp->IoStatus.Information);
    }

    if (FCB->Send.Size - FCB->Send.BytesUsed != 0 && !FCB->SendClosed &&
        IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]))
    {
        FCB->PollState |= AFD_EVENT_SEND;
        FCB->PollStatus[FD_WRITE_BIT] = STATUS_SUCCESS;
        PollReeval( FCB->DeviceExt, FCB->FileObject );
    }
    else
    {
        FCB->PollState &= ~AFD_EVENT_SEND;
    }

    /* Some data is still waiting */
    if( FCB->Send.BytesUsed )
    {
        AfdIssueSend(FCB);
    }
    else
    {
        /* Nothing is waiting so try to complete a pending disconnect */
        RetryDisconnectCompletion(FCB);
    }

    AfdUnlockFromCompletion(FCB);

    return STATUS_SUCCESS;
}

static IO_COMPLETION_ROUTINE PacketSocketSendComplete;
static NTSTATUS NTAPI PacketSocketSendComplete
( PDEVICE_OBJECT DeviceObject,
  PIRP Irp,
  PVOID Context ) {
    PAFD_FCB FCB = (PAFD_FCB)Context;
    PLIST_ENTRY NextIrpEntry;
    PIRP NextIrp;
    PAFD_SEND_INFO SendReq;

    UNREFERENCED_PARAMETER(DeviceObject);

    AFD_DbgPrint(MID_TRACE,("Called, status %x, %u bytes used\n",
                            Irp->IoStatus.Status,
                            Irp->IoStatus.Information));

    if( !SocketAcquireStateLock( FCB ) )
        return STATUS_FILE_CLOSED;

    ASSERT(FCB->SendIrp.InFlightRequest == Irp);
    FCB->SendIrp.InFlightRequest = NULL;
    /* Request is not in flight any longer */

    if( FCB->SharedData.State == SOCKET_STATE_CLOSED ) {
        /* Cleanup our IRP queue because the FCB is being destroyed */
        while( !IsListEmpty( &FCB->PendingIrpList[FUNCTION_SEND] ) ) {
            NextIrpEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_SEND]);
            NextIrp = CONTAINING_RECORD(NextIrpEntry, IRP, Tail.Overlay.ListEntry);
            SendReq = GetLockedData(NextIrp, IoGetCurrentIrpStackLocation(NextIrp));
            NextIrp->IoStatus.Status = STATUS_FILE_CLOSED;
            NextIrp->IoStatus.Information = 0;
            (void)IoSetCancelRoutine(NextIrp, NULL);
            UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, FALSE);
            UnlockRequest( NextIrp, IoGetCurrentIrpStackLocation( NextIrp ) );
            IoCompleteRequest( NextIrp, IO_NETWORK_INCREMENT );
        }
        AfdUnlockFromCompletion(FCB);
        return STATUS_FILE_CLOSED;
    }

    ASSERT(!IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]));

    /* TDI spec guarantees FIFO ordering on IRPs */
    NextIrpEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_SEND]);
    NextIrp = CONTAINING_RECORD(NextIrpEntry, IRP, Tail.Overlay.ListEntry);

    SendReq = GetLockedData(NextIrp, IoGetCurrentIrpStackLocation(NextIrp));

    NextIrp->IoStatus.Status = Irp->IoStatus.Status;
    NextIrp->IoStatus.Information = Irp->IoStatus.Information;

    (void)IoSetCancelRoutine(NextIrp, NULL);

    UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, FALSE);

    UnlockRequest(NextIrp, IoGetCurrentIrpStackLocation(NextIrp));

    IoCompleteRequest(NextIrp, IO_NETWORK_INCREMENT);

    FCB->PollState |= AFD_EVENT_SEND;
    FCB->PollStatus[FD_WRITE_BIT] = STATUS_SUCCESS;
    PollReeval(FCB->DeviceExt, FCB->FileObject);

    AfdUnlockFromCompletion(FCB);

    return STATUS_SUCCESS;
}

#ifdef _WIN64
static
NTSTATUS
AfdConvert32BitUdpWrite(PIRP Irp,
                        PAFD_SEND_INFO_UDP32 SendReq32,
                        PAFD_SEND_INFO_UDP* pOutSendReq)
{
    PAFD_SEND_INFO_UDP SendReq;
    
    SendReq = ExAllocatePoolWithTag(NonPagedPool,
                                    sizeof(*SendReq),
                                    TAG_AFD_DATA_BUFFER);
    if (!SendReq)
    {
        return STATUS_NO_MEMORY;
    }

    SendReq->BufferCount    = SendReq32->BufferCount;
    SendReq->BufferArray    = UlongToPtr(SendReq32->BufferArray);
    SendReq->AfdFlags       = SendReq32->AfdFlags;
    
    SendReq->TdiRequest.SendDatagramInformation = 
        UlongToPtr(SendReq32->TdiRequest.SendDatagramInformation);
        
    SendReq->TdiRequest.Request.Handle.AddressHandle = 
        UlongToPtr(SendReq32->TdiRequest.Request.Handle.AddressHandle);
    
    SendReq->TdiRequest.Request.RequestNotifyObject = 
        UlongToPtr(SendReq32->TdiRequest.Request.RequestNotifyObject);
        
    SendReq->TdiRequest.Request.RequestContext = 
        UlongToPtr(SendReq32->TdiRequest.Request.RequestContext);
        
    SendReq->TdiRequest.Request.TdiStatus = SendReq32->TdiRequest.Request.TdiStatus;
    
    SendReq->TdiConnection.UserDataLength = SendReq32->TdiConnection.UserDataLength;
    SendReq->TdiConnection.UserData = UlongToPtr(SendReq32->TdiConnection.UserData);
    
    SendReq->TdiConnection.OptionsLength = SendReq32->TdiConnection.OptionsLength;
    SendReq->TdiConnection.Options = UlongToPtr(SendReq32->TdiConnection.Options);
    
    SendReq->TdiConnection.RemoteAddressLength = SendReq32->TdiConnection.RemoteAddressLength;
    SendReq->TdiConnection.RemoteAddress = UlongToPtr(SendReq32->TdiConnection.RemoteAddress);
    
    Irp->Tail.Overlay.DriverContext[0] = SendReq;
    *pOutSendReq = SendReq;
    
    ExFreePoolWithTag(SendReq32, TAG_AFD_DATA_BUFFER);
    return STATUS_SUCCESS;
}
#endif

static
NTSTATUS
AfdConnectedSocketWriteDataUdp(PAFD_FCB FCB,
                               PDEVICE_OBJECT DeviceObject, PIRP Irp,
                               PIO_STACK_LOCATION IrpSp, BOOLEAN Short)
{
    NTSTATUS LockStatus;
    PAFD_SEND_INFO_UDP SendReq;
    PTDI_CONNECTION_INFORMATION TargetAddress;
    KPROCESSOR_MODE LockMode;
    NTSTATUS Status;
    PCHAR Datagram;
    UINT DatagramLength;

    /* Check that the socket is bound */
    if (FCB->SharedData.State != SOCKET_STATE_BOUND || !FCB->RemoteAddress)
    {
        AFD_DbgPrint(MIN_TRACE,("Invalid parameter\n"));
        return UnlockAndMaybeComplete(FCB, 
                                      STATUS_INVALID_PARAMETER, 
                                      Irp,
                                      0);
    }

    if (!(SendReq = LockRequest(Irp, IrpSp, FALSE, &LockMode, &LockStatus)))
    {
        return UnlockAndMaybeComplete(FCB, LockStatus, Irp, 0);
    }
    
#ifdef _WIN64
    if ((IrpSp->MajorFunction == IRP_MJ_DEVICE_CONTROL ||
         IrpSp->MajorFunction == IRP_MJ_INTERNAL_DEVICE_CONTROL) &&
        IoIs32bitProcess(Irp))
    {
        Status = AfdConvert32BitUdpWrite(Irp, (PAFD_SEND_INFO_UDP32)SendReq, &SendReq);
        if (!NT_SUCCESS(Status))
        {
            return UnlockAndMaybeComplete(FCB, Status, Irp, 0);
        }
        
        SendReq->BufferArray = LockBuffers(SendReq->BufferArray,
                                           SendReq->BufferCount,
                                           NULL, NULL,
                                           FALSE, FALSE, LockMode,
                                           TRUE);
    }
    else
#endif
    {
        /* Must lock buffers before handing off user data */
        SendReq->BufferArray = LockBuffers(SendReq->BufferArray,
                                              SendReq->BufferCount,
                                              NULL, NULL,
                                              FALSE, FALSE, LockMode,
                                              FALSE);
    }
    
    if(!SendReq->BufferArray)
    {
        return UnlockAndMaybeComplete(FCB,
                                      STATUS_ACCESS_VIOLATION,
                                      Irp,
                                      0);
    }

    /* The datagram is all of the buffers */
    Status = AfdGatherLockedBuffers(SendReq->BufferArray, SendReq->BufferCount);
    if (!NT_SUCCESS(Status))
    {
        UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, FALSE);
        return UnlockAndMaybeComplete(FCB, Status, Irp, 0);
    }

    Status = TdiBuildConnectionInfo(&TargetAddress, FCB->RemoteAddress);

    if (!NT_SUCCESS(Status))
    {
        UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, FALSE);
        return UnlockAndMaybeComplete(FCB, Status, Irp, 0);
    }
    
    FCB->PollState &= ~AFD_EVENT_SEND;

    Status = QueueUserModeIrp(FCB, Irp, FUNCTION_SEND);
    if (Status == STATUS_PENDING)
    {
        AfdDatagramToSend(SendReq->BufferArray, SendReq->BufferCount, &Datagram, &DatagramLength);
        Status = TdiSendDatagram(&FCB->SendIrp.InFlightRequest,
                                 FCB->AddressFile.Object,
                                 Datagram,
                                 DatagramLength,
                                 TargetAddress,
                                 PacketSocketSendComplete,
                                 FCB);
                                 
        if (Status != STATUS_PENDING)
        {
            NT_VERIFY(RemoveHeadList(&FCB->PendingIrpList[FUNCTION_SEND]) == &Irp->Tail.Overlay.ListEntry);
            Irp->IoStatus.Status = Status;
            Irp->IoStatus.Information = 0;
            (void)IoSetCancelRoutine(Irp, NULL);
            UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, FALSE);
            UnlockRequest(Irp, IoGetCurrentIrpStackLocation(Irp));
            IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
        }
    }

    ExFreePoolWithTag(TargetAddress, TAG_AFD_TDI_CONNECTION_INFORMATION);

    SocketStateUnlock(FCB);

    return STATUS_PENDING;
}

NTSTATUS NTAPI
AfdConnectedSocketWriteData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                            PIO_STACK_LOCATION IrpSp, BOOLEAN Short) {
    NTSTATUS LockStatus;
    NTSTATUS Status = STATUS_SUCCESS;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PAFD_SEND_INFO SendReq;
#ifdef _WIN64
    PAFD_SEND_INFO32 SendReq32 = NULL;
#endif
    UINT TotalBytesCopied = 0, SendLength;
    BOOLEAN Behind, Buffering;
    KPROCESSOR_MODE LockMode;

    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Short);

    AFD_DbgPrint(MID_TRACE,("Called on %p\n", FCB));

    if( !SocketAcquireStateLock( FCB ) ) return LostSocket( Irp );

    FCB->EventSelectDisabled &= ~AFD_EVENT_SEND;

    /* None of this request is in the send window yet */
    Irp->IoStatus.Information = 0;

    if(FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS)
    {
        return AfdConnectedSocketWriteDataUdp(FCB, DeviceObject, Irp, IrpSp, Short);
    }

    if (FCB->PollState & AFD_EVENT_CLOSE)
    {
        AFD_DbgPrint(MIN_TRACE,("Connection reset by remote peer\n"));

        /* This is an unexpected remote disconnect */
        return UnlockAndMaybeComplete(FCB, FCB->PollStatus[FD_CLOSE_BIT], Irp, 0);
    }

    if (FCB->PollState & AFD_EVENT_ABORT)
    {
        AFD_DbgPrint(MIN_TRACE,("Connection aborted\n"));

        /* This is an abortive socket closure on our side */
        return UnlockAndMaybeComplete(FCB, FCB->PollStatus[FD_CLOSE_BIT], Irp, 0);
    }

    if (FCB->SendClosed)
    {
        AFD_DbgPrint(MIN_TRACE,("No more sends\n"));

        /* This is a graceful send closure */
        return UnlockAndMaybeComplete(FCB, STATUS_FILE_CLOSED, Irp, 0);
    }

    if (!NT_SUCCESS(FCB->SendStatus))
    {
        AFD_DbgPrint(MIN_TRACE,("An earlier send failed\n"));
        return UnlockAndMaybeComplete(FCB, FCB->SendStatus, Irp, 0);
    }

    if( !(SendReq = LockRequest( Irp, IrpSp, FALSE, &LockMode, &LockStatus )) )
        return UnlockAndMaybeComplete
            ( FCB, LockStatus, Irp, 0 );
            
#ifdef _WIN64
    if ((IrpSp->MajorFunction == IRP_MJ_DEVICE_CONTROL ||
         IrpSp->MajorFunction == IRP_MJ_INTERNAL_DEVICE_CONTROL) &&
        IoIs32bitProcess(Irp))
    {
        SendReq32 = (PAFD_SEND_INFO32)SendReq;
        SendReq = ExAllocatePoolWithTag(NonPagedPool,
                                        sizeof(*SendReq),
                                        TAG_AFD_DATA_BUFFER);

        if (!SendReq)
        {
            return UnlockAndMaybeComplete(FCB, 
                                          STATUS_NO_MEMORY,
                                          Irp, 0);
        }

        SendReq->BufferCount     = SendReq32->BufferCount;
        SendReq->BufferArray     = UlongToPtr(SendReq32->BufferArray);
        SendReq->AfdFlags        = SendReq32->AfdFlags;
        SendReq->TdiFlags        = SendReq32->TdiFlags;
        
        Irp->Tail.Overlay.DriverContext[0] = SendReq;
        
        ExFreePoolWithTag(SendReq32, TAG_AFD_DATA_BUFFER);
        
        SendReq->BufferArray = LockBuffers(SendReq->BufferArray,
                                           SendReq->BufferCount,
                                           NULL, NULL,
                                           FALSE, FALSE, LockMode,
                                           TRUE);
    }
    else
#endif
    {
        SendReq->BufferArray = LockBuffers(SendReq->BufferArray,
                                           SendReq->BufferCount,
                                           NULL, NULL,
                                           FALSE, FALSE, LockMode,
                                           FALSE);
    }
    
    if( !SendReq->BufferArray ) {
        return UnlockAndMaybeComplete( FCB, STATUS_ACCESS_VIOLATION,
                                       Irp, 0 );
    }

    AFD_DbgPrint(MID_TRACE,("Socket state %u\n", FCB->SharedData.State));

    if( FCB->SharedData.State != SOCKET_STATE_CONNECTED ) {
        AFD_DbgPrint(MID_TRACE,("Socket not connected\n"));
        UnlockBuffers( SendReq->BufferArray, SendReq->BufferCount, FALSE );
        return UnlockAndMaybeComplete( FCB, STATUS_INVALID_CONNECTION, Irp, 0 );
    }

    AFD_DbgPrint(MID_TRACE,("FCB->Send.BytesUsed = %u\n",
                            FCB->Send.BytesUsed));

    /* Whether this request may wait is settled now, in the request itself, so
     * that a later change of the socket's blocking mode does not change it
     * while it is queued */
    if (FCB->NonBlocking)
        SendReq->AfdFlags |= AFD_IMMEDIATE;

    SendLength = AfdSendRequestLength(SendReq);

    /* Sends have to reach the connection in the order they were issued.  If an
     * earlier send is still waiting for window space, letting this one take
     * space now would put its bytes into the window -- and so onto the wire --
     * ahead of the older request's.  Treat the window as full instead, so the
     * checks below apply the caller's own blocking/overlapped policy exactly as
     * they do for a genuinely full window. */
    Behind = !IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]);

    AFD_DbgPrint(MID_TRACE,("We can accept %u bytes\n",
                            Behind ? 0 : FCB->Send.Size - FCB->Send.BytesUsed));

    /* A send whose caller cannot wait takes whatever fits now and completes
     * with that; if nothing fits it fails rather than blocks */
    if (SendLength != 0 && !AfdSendMayWait(SendReq) &&
        (Behind || FCB->Send.BytesUsed == FCB->Send.Size))
    {
        FCB->PollState &= ~AFD_EVENT_SEND;
        UnlockBuffers( SendReq->BufferArray, SendReq->BufferCount, FALSE );
        return UnlockAndMaybeComplete( FCB, STATUS_CANT_WAIT, Irp, 0 );
    }

    if (!Behind)
        TotalBytesCopied = AfdBufferSendData(FCB, Irp, SendReq);

    if (SendLength == 0)
    {
        AFD_DbgPrint(MID_TRACE,("Empty send\n"));
        UnlockBuffers( SendReq->BufferArray, SendReq->BufferCount, FALSE );
        return UnlockAndMaybeComplete
        ( FCB, STATUS_SUCCESS, Irp, 0 );
    }

    Buffering = AfdSendIsBuffering(Irp);

    if (FCB->Send.Size - FCB->Send.BytesUsed != 0 && !Buffering)
    {
        FCB->PollState |= AFD_EVENT_SEND;
        FCB->PollStatus[FD_WRITE_BIT] = STATUS_SUCCESS;
        PollReeval( FCB->DeviceExt, FCB->FileObject );
    }
    else
    {
        FCB->PollState &= ~AFD_EVENT_SEND;
    }

    AFD_DbgPrint(MID_TRACE,("Buffered %u of %u bytes\n", TotalBytesCopied, SendLength));

    /* Whatever does not fit now -- all of it, if nothing does -- is buffered
     * by SendComplete() as the transport frees window space.  The window is
     * full or another send is waiting ahead of this one, so a transmission is
     * in flight that will get there. */
    if (Buffering)
        Status = QueueUserModeIrp(FCB, Irp, FUNCTION_SEND);

    /* Even a request cancelled before it was queued has left its bytes in the
     * window, and they still have to go out */
    if (FCB->Send.BytesUsed && !FCB->SendIrp.InFlightRequest)
    {
        AfdIssueSend(FCB);
    }

    if (!Buffering)
    {
        UnlockBuffers( SendReq->BufferArray, SendReq->BufferCount, FALSE );
        return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, TotalBytesCopied);
    }

    SocketStateUnlock(FCB);

    return Status;
}

NTSTATUS NTAPI
AfdPacketSocketWriteData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                         PIO_STACK_LOCATION IrpSp) {
    NTSTATUS LockStatus;
    NTSTATUS Status = STATUS_SUCCESS;
    PTDI_CONNECTION_INFORMATION TargetAddress;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PAFD_SEND_INFO_UDP SendReq;
    PTRANSPORT_ADDRESS RemoteAddress;
    KPROCESSOR_MODE LockMode;
    BOOLEAN Convert32Bit = FALSE;
    PCHAR Datagram;
    UINT DatagramLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    AFD_DbgPrint(MID_TRACE,("Called on %p\n", FCB));

    if( !SocketAcquireStateLock( FCB ) ) return LostSocket( Irp );

    FCB->EventSelectDisabled &= ~AFD_EVENT_SEND;

    /* Check that the socket is bound */
    if( FCB->SharedData.State != SOCKET_STATE_BOUND &&
        FCB->SharedData.State != SOCKET_STATE_CREATED)
    {
        AFD_DbgPrint(MIN_TRACE,("Invalid socket state\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_INVALID_PARAMETER, Irp, 0);
    }

    if (FCB->SendClosed)
    {
        AFD_DbgPrint(MIN_TRACE,("No more sends\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_FILE_CLOSED, Irp, 0);
    }

    if( !(SendReq = LockRequest( Irp, IrpSp, FALSE, &LockMode, &LockStatus )) )
        return UnlockAndMaybeComplete(FCB, LockStatus, Irp, 0);

#ifdef _WIN64
    if ((IrpSp->MajorFunction == IRP_MJ_DEVICE_CONTROL ||
         IrpSp->MajorFunction == IRP_MJ_INTERNAL_DEVICE_CONTROL) &&
        IoIs32bitProcess(Irp))
    {
        Status = AfdConvert32BitUdpWrite(Irp, (PAFD_SEND_INFO_UDP32)SendReq, &SendReq);
        Convert32Bit = TRUE;

        if (!NT_SUCCESS(Status))
        {
            return UnlockAndMaybeComplete(FCB, Status, Irp, 0);
        }
    }
#endif

    /* The remote address is not in the request: it is where the caller says,
     * and its to give.  Our copy is what we send to. */
    Status = AfdCaptureTransportAddress(Irp,
                                        (PTRANSPORT_ADDRESS)SendReq->TdiConnection.RemoteAddress,
                                        &RemoteAddress);
    if (!NT_SUCCESS(Status))
        return UnlockAndMaybeComplete(FCB, Status, Irp, 0);

    if (FCB->SharedData.State == SOCKET_STATE_CREATED)
    {
        if (FCB->LocalAddress)
        {
            ExFreePoolWithTag(FCB->LocalAddress, TAG_AFD_TRANSPORT_ADDRESS);
        }

        FCB->LocalAddress =
        TaBuildNullTransportAddress( RemoteAddress->Address[0].AddressType );

        if( FCB->LocalAddress ) {
            Status = WarmSocketForBind( FCB, AFD_SHARE_WILDCARD );

            if( NT_SUCCESS(Status) )
                FCB->SharedData.State = SOCKET_STATE_BOUND;
            else
            {
                ExFreePoolWithTag(RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);
                return UnlockAndMaybeComplete( FCB, Status, Irp, 0 );
            }
        } else
        {
            ExFreePoolWithTag(RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);
            return UnlockAndMaybeComplete
            ( FCB, STATUS_NO_MEMORY, Irp, 0 );
        }
    }

    SendReq->BufferArray = LockBuffers( SendReq->BufferArray,
                                        SendReq->BufferCount,
                                        NULL, NULL,
                                        FALSE, FALSE, LockMode,
                                        Convert32Bit );

    if( !SendReq->BufferArray )
    {
        ExFreePoolWithTag(RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);
        return UnlockAndMaybeComplete( FCB, STATUS_ACCESS_VIOLATION,
                                       Irp, 0 );
    }

    /* The datagram is all of the buffers */
    Status = AfdGatherLockedBuffers(SendReq->BufferArray, SendReq->BufferCount);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);
        UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, FALSE);
        return UnlockAndMaybeComplete(FCB, Status, Irp, 0);
    }

    AFD_DbgPrint
        (MID_TRACE,("RemoteAddress #%d Type %u\n",
                    RemoteAddress->TAAddressCount,
                    RemoteAddress->Address[0].AddressType));

    Status = TdiBuildConnectionInfo( &TargetAddress, RemoteAddress );

    ExFreePoolWithTag(RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);

    /* Check the size of the Address given ... */

    if( NT_SUCCESS(Status) ) {
        FCB->PollState &= ~AFD_EVENT_SEND;

        Status = QueueUserModeIrp(FCB, Irp, FUNCTION_SEND);
        if (Status == STATUS_PENDING)
        {
            AfdDatagramToSend(SendReq->BufferArray, SendReq->BufferCount, &Datagram, &DatagramLength);
            Status = TdiSendDatagram(&FCB->SendIrp.InFlightRequest,
                                     FCB->AddressFile.Object,
                                     Datagram,
                                     DatagramLength,
                                     TargetAddress,
                                     PacketSocketSendComplete,
                                     FCB);
            if (Status != STATUS_PENDING)
            {
                NT_VERIFY(RemoveHeadList(&FCB->PendingIrpList[FUNCTION_SEND]) == &Irp->Tail.Overlay.ListEntry);
                Irp->IoStatus.Status = Status;
                Irp->IoStatus.Information = ((Status == STATUS_SUCCESS) ? DatagramLength : 0);
                (void)IoSetCancelRoutine(Irp, NULL);
                UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, FALSE);
                UnlockRequest(Irp, IoGetCurrentIrpStackLocation(Irp));
                IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
            }
        }

        ExFreePoolWithTag(TargetAddress, TAG_AFD_TDI_CONNECTION_INFORMATION);

        SocketStateUnlock(FCB);

        return STATUS_PENDING;
    }
    else
    {
        UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, FALSE);
        return UnlockAndMaybeComplete( FCB, Status, Irp, 0 );
    }
}
