/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS TCP/IP protocol driver
 * FILE:        transport/tcp/event.c
 * PURPOSE:     Transmission Control Protocol
 * PROGRAMMERS: Cameron Gutman (cameron.gutman@reactos.org)
 */

#include "precomp.h"

#include "lwip/err.h"
#include "lwip/sys.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "lwip/api.h"

#include <lwip_glue/lwip_glue.h>

extern NPAGED_LOOKASIDE_LIST TdiBucketLookasideList;

static
VOID
BucketCompletionWorker(PVOID Context)
{
    PTDI_BUCKET Bucket = (PTDI_BUCKET)Context;
    PTCP_COMPLETION_ROUTINE Complete;

    Complete = (PTCP_COMPLETION_ROUTINE)Bucket->Request.RequestNotifyObject;

    Complete(Bucket->Request.RequestContext, Bucket->Status, Bucket->Information);

    DereferenceObject(Bucket->AssociatedEndpoint);

    ExFreeToNPagedLookasideList(&TdiBucketLookasideList, Bucket);
}

VOID
CompleteBucket(PCONNECTION_ENDPOINT Connection, PTDI_BUCKET Bucket, const BOOLEAN Synchronous)
{
    ReferenceObject(Connection);
    Bucket->AssociatedEndpoint = Connection;
    if (Synchronous)
    {
        BucketCompletionWorker(Bucket);
    }
    else
    {
        ChewCreate(BucketCompletionWorker, Bucket);
    }
}

/*
 * The work items of ChewCreate() run in any order. If both ends of a connection
 * are on this system, the accept must not be completed before the connect: who
 * gets the accepted socket can rely on the other end being connected. lwIP
 * reports the connect first, both in the tcpip thread. An accept whose connect
 * is still being completed waits for just that one, so that a completion which
 * blocks does not hold up other connections.
 *
 * Nothing else needs an order: AFD sends, receives and disconnects only after
 * its connect or accept is completed.
 */
static LIST_ENTRY CompletingConnects = { &CompletingConnects, &CompletingConnects };
static KSPIN_LOCK CompletingConnectsLock;

static
VOID
ConnectCompletionWorker(PVOID Context)
{
    PTDI_BUCKET Bucket = (PTDI_BUCKET)Context;
    PTDI_BUCKET Accept;
    PTCP_COMPLETION_ROUTINE Complete;
    KIRQL OldIrql;

    Complete = (PTCP_COMPLETION_ROUTINE)Bucket->Request.RequestNotifyObject;

    Complete(Bucket->Request.RequestContext, Bucket->Status, Bucket->Information);

    /* From now on, no accept finds this connect */
    KeAcquireSpinLock(&CompletingConnectsLock, &OldIrql);
    RemoveEntryList(&Bucket->ConnectEntry);
    KeReleaseSpinLock(&CompletingConnectsLock, OldIrql);

    while (!IsListEmpty(&Bucket->WaitingAccepts))
    {
        Accept = CONTAINING_RECORD(RemoveHeadList(&Bucket->WaitingAccepts), TDI_BUCKET, Entry);
        ChewCreate(BucketCompletionWorker, Accept);
    }

    DereferenceObject(Bucket->AssociatedEndpoint);

    ExFreeToNPagedLookasideList(&TdiBucketLookasideList, Bucket);
}

static
VOID
CompleteConnect(PCONNECTION_ENDPOINT Connection, PTDI_BUCKET Bucket)
{
    PTCP_PCB Pcb = Connection->SocketContext;
    KIRQL OldIrql;

    ReferenceObject(Connection);
    Bucket->AssociatedEndpoint = Connection;

    Bucket->Ends.LocalAddress = ip4_addr_get_u32(ip_2_ip4(&Pcb->local_ip));
    Bucket->Ends.RemoteAddress = ip4_addr_get_u32(ip_2_ip4(&Pcb->remote_ip));
    Bucket->Ends.LocalPort = Pcb->local_port;
    Bucket->Ends.RemotePort = Pcb->remote_port;
    InitializeListHead(&Bucket->WaitingAccepts);

    KeAcquireSpinLock(&CompletingConnectsLock, &OldIrql);
    InsertTailList(&CompletingConnects, &Bucket->ConnectEntry);
    KeReleaseSpinLock(&CompletingConnectsLock, OldIrql);

    if (!ChewCreate(ConnectCompletionWorker, Bucket))
    {
        /* As in CompleteBucket(), but nobody may wait for it */
        KeAcquireSpinLock(&CompletingConnectsLock, &OldIrql);
        RemoveEntryList(&Bucket->ConnectEntry);
        KeReleaseSpinLock(&CompletingConnectsLock, OldIrql);
    }
}

static
VOID
CompleteAccept(PCONNECTION_ENDPOINT Connection, PTDI_BUCKET Bucket, PTCP_PCB Pcb)
{
    PLIST_ENTRY Entry;
    PTDI_BUCKET Connect;
    BOOLEAN Waits = FALSE;
    KIRQL OldIrql;

    ReferenceObject(Connection);
    Bucket->AssociatedEndpoint = Connection;

    KeAcquireSpinLock(&CompletingConnectsLock, &OldIrql);
    for (Entry = CompletingConnects.Flink; Entry != &CompletingConnects; Entry = Entry->Flink)
    {
        Connect = CONTAINING_RECORD(Entry, TDI_BUCKET, ConnectEntry);

        /* Our local end is the remote end of the connect */
        if (Connect->Ends.LocalPort == Pcb->remote_port &&
            Connect->Ends.RemotePort == Pcb->local_port &&
            Connect->Ends.LocalAddress == ip4_addr_get_u32(ip_2_ip4(&Pcb->remote_ip)) &&
            Connect->Ends.RemoteAddress == ip4_addr_get_u32(ip_2_ip4(&Pcb->local_ip)))
        {
            InsertTailList(&Connect->WaitingAccepts, &Bucket->Entry);
            Waits = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&CompletingConnectsLock, OldIrql);

    if (!Waits)
        ChewCreate(BucketCompletionWorker, Bucket);
}

VOID
FlushReceiveQueue(PCONNECTION_ENDPOINT Connection, const NTSTATUS Status)
{
    PTDI_BUCKET Bucket;
    PLIST_ENTRY Entry;

    ASSERT_TCPIP_OBJECT_LOCKED(Connection);

    while (!IsListEmpty(&Connection->ReceiveRequest))
    {
        Entry = RemoveHeadList(&Connection->ReceiveRequest);

        Bucket = CONTAINING_RECORD(Entry, TDI_BUCKET, Entry);

        Bucket->Information = 0;
        Bucket->Status = Status;

        CompleteBucket(Connection, Bucket, FALSE);
    }
}

VOID
FlushSendQueue(PCONNECTION_ENDPOINT Connection, const NTSTATUS Status)
{
    PTDI_BUCKET Bucket;
    PLIST_ENTRY Entry;

    ASSERT_TCPIP_OBJECT_LOCKED(Connection);

    while (!IsListEmpty(&Connection->SendRequest))
    {
        Entry = RemoveHeadList(&Connection->SendRequest);

        Bucket = CONTAINING_RECORD(Entry, TDI_BUCKET, Entry);

        Bucket->Information = 0;
        Bucket->Status = Status;

        CompleteBucket(Connection, Bucket, FALSE);
    }
}

VOID
FlushShutdownQueue(PCONNECTION_ENDPOINT Connection, const NTSTATUS Status)
{
    PTDI_BUCKET Bucket;
    PLIST_ENTRY Entry;

    ASSERT_TCPIP_OBJECT_LOCKED(Connection);

    while (!IsListEmpty(&Connection->ShutdownRequest))
    {
        Entry = RemoveHeadList(&Connection->ShutdownRequest);

        Bucket = CONTAINING_RECORD(Entry, TDI_BUCKET, Entry);

        Bucket->Information = 0;
        Bucket->Status = Status;

        CompleteBucket(Connection, Bucket, FALSE);
    }
}

VOID
FlushConnectQueue(PCONNECTION_ENDPOINT Connection, const NTSTATUS Status)
{
    PTDI_BUCKET Bucket;
    PLIST_ENTRY Entry;

    ASSERT_TCPIP_OBJECT_LOCKED(Connection);

    while (!IsListEmpty(&Connection->ConnectRequest))
    {
        Entry = RemoveHeadList(&Connection->ConnectRequest);
        Bucket = CONTAINING_RECORD( Entry, TDI_BUCKET, Entry );

        Bucket->Status = Status;
        Bucket->Information = 0;

        CompleteBucket(Connection, Bucket, FALSE);
    }
}

VOID
FlushListenQueue(PCONNECTION_ENDPOINT Connection, const NTSTATUS Status)
{
    PTDI_BUCKET Bucket;
    PLIST_ENTRY Entry;

    ASSERT_TCPIP_OBJECT_LOCKED(Connection);

    while (!IsListEmpty(&Connection->ListenRequest))
    {
        Entry = RemoveHeadList(&Connection->ListenRequest);
        Bucket = CONTAINING_RECORD( Entry, TDI_BUCKET, Entry );

        Bucket->Status = Status;
        Bucket->Information = 0;

        DereferenceObject(Bucket->AssociatedEndpoint);
        CompleteBucket(Connection, Bucket, FALSE);
    }
}

VOID
FlushAllQueues(PCONNECTION_ENDPOINT Connection, NTSTATUS Status)
{
    // flush receive queue
    FlushReceiveQueue(Connection, Status);

    /* We completed the reads successfully but we need to return failure now */
    if (Status == STATUS_SUCCESS)
    {
        Status = STATUS_FILE_CLOSED;
    }

    // flush listen queue
    FlushListenQueue(Connection, Status);

    // flush send queue
    FlushSendQueue(Connection, Status);

    // flush connect queue
    FlushConnectQueue(Connection, Status);

    // flush shutdown queue
    FlushShutdownQueue(Connection, Status);
}

VOID
TCPFinEventHandler(void *arg, const err_t err)
{
   PCONNECTION_ENDPOINT Connection = (PCONNECTION_ENDPOINT)arg, LastConnection;
   const NTSTATUS Status = TCPTranslateError(err);

   ASSERT(Connection->SocketContext == NULL);
   ASSERT(err != ERR_OK);

   LockObject(Connection);

   /* A reset while connecting means nobody is listening there */
   if (err == ERR_RST)
       FlushConnectQueue(Connection, STATUS_CONNECTION_REFUSED);

   /* Only the timers of lwIP abort a connection that still has its error
    * handler: nobody answered the connect */
   if (err == ERR_ABRT)
       FlushConnectQueue(Connection, STATUS_IO_TIMEOUT);

   /* Complete all outstanding requests now */
   FlushAllQueues(Connection, Status);

   /* A connection endpoint that was never associated with an address
    * file (opened and closed again without connect or listen) still has
    * a PCB, so closing it gets here too: there is nothing to unlink. */
   if (!Connection->AddressFile)
   {
       UnlockObject(Connection);
       return;
   }

   LockObject(Connection->AddressFile);

   /* Unlink this connection from the address file */
   if (Connection->AddressFile->Connection == Connection)
   {
       Connection->AddressFile->Connection = Connection->Next;
       DereferenceObject(Connection);
   }
   else if (Connection->AddressFile->Listener == Connection)
   {
       Connection->AddressFile->Listener = NULL;
       DereferenceObject(Connection);
   }
   else
   {
       LastConnection = Connection->AddressFile->Connection;
       while (LastConnection && LastConnection->Next != Connection && LastConnection->Next != NULL)
           LastConnection = LastConnection->Next;
       if (LastConnection && LastConnection->Next == Connection)
       {
           LastConnection->Next = Connection->Next;
           DereferenceObject(Connection);
       }
   }

   UnlockObject(Connection->AddressFile);

   /* Remove the address file from this connection */
   DereferenceObject(Connection->AddressFile);
   Connection->AddressFile = NULL;

   UnlockObject(Connection);
}

VOID
TCPAcceptEventHandler(void *arg, PTCP_PCB newpcb)
{
    PCONNECTION_ENDPOINT Connection = (PCONNECTION_ENDPOINT)arg;
    PTDI_BUCKET Bucket;
    PLIST_ENTRY Entry;
    PIRP Irp;
    NTSTATUS Status;
    BOOLEAN Satisfied = FALSE;
    PPENDING_ACCEPT_PCB PendingEntry;

    LockObject(Connection);

    while (!IsListEmpty(&Connection->ListenRequest))
    {
        PIO_STACK_LOCATION IrpSp;

        Entry = RemoveHeadList(&Connection->ListenRequest);

        Bucket = CONTAINING_RECORD( Entry, TDI_BUCKET, Entry );

        Irp = Bucket->Request.RequestContext;
        IrpSp = IoGetCurrentIrpStackLocation( Irp );

        TI_DbgPrint(DEBUG_TCP,("[IP, TCPAcceptEventHandler] Getting the socket\n"));

        Status = TCPCheckPeerForAccept(newpcb,
                                       (PTDI_REQUEST_KERNEL)&IrpSp->Parameters);

        TI_DbgPrint(DEBUG_TCP,("Socket: Status: %x\n", Status));

        Bucket->Status = Status;
        Bucket->Information = 0;

        if (Status == STATUS_SUCCESS)
        {
            LockObject(Bucket->AssociatedEndpoint);

            /* sanity assert...this should never be in anything else but a CLOSED state */
            ASSERT( ((PTCP_PCB)Bucket->AssociatedEndpoint->SocketContext)->state == CLOSED );

            /*  free socket context created in FileOpenConnection, as we're using a new one */
            LibTCPClose(Bucket->AssociatedEndpoint, TRUE, FALSE);

            /* free previously created socket context (we don't use it, we use newpcb) */
            Bucket->AssociatedEndpoint->SocketContext = newpcb;

            /* Its segments go out with its address object options */
            TCPApplyAddressOptions(Bucket->AssociatedEndpoint);

            UnlockObject(Bucket->AssociatedEndpoint);

            LibTCPAccept(newpcb, (PTCP_PCB)Connection->SocketContext, Bucket->AssociatedEndpoint);
        }

        DereferenceObject(Bucket->AssociatedEndpoint);

        CompleteAccept(Connection, Bucket, newpcb);

        if (Status == STATUS_SUCCESS)
        {
            Satisfied = TRUE;
            break;
        }
    }

    if (!Satisfied && Connection->PendingAcceptCount < Connection->ListenBacklog)
    {
        /* AFD keeps a single TDI_LISTEN in flight and re-arms it only after
         * the previous completion has been processed, so a burst of inbound
         * connections can complete their handshakes while no listen bucket
         * is queued. Windows queues such connections up to the listen
         * backlog instead of resetting them: hold the new PCB until the
         * next TDI listen request arrives (see TCPAccept). */
        PendingEntry = ExAllocatePoolWithTag(NonPagedPool,
                                             sizeof(*PendingEntry),
                                             PENDING_ACCEPT_PCB_TAG);
        if (PendingEntry)
        {
            PendingEntry->NewPcb = newpcb;
            PendingEntry->Listener = Connection;
            PendingEntry->Dead = FALSE;

            ReferenceObject(Connection);
            InsertTailList(&Connection->PendingAcceptPcbs, &PendingEntry->Entry);
            Connection->PendingAcceptCount++;

            /* We're in the tcpip-thread context (lwIP accept event or
             * LibTCPDispatchPendingAccept callback), so the holding
             * callbacks can be installed directly */
            LibTCPHoldPendingAccept(newpcb, PendingEntry);
        }
        /* On allocation failure newpcb->callback_arg stays NULL and the
         * caller resets the connection, same as when the backlog bound is
         * reached */
    }

    UnlockObject(Connection);
}

VOID
TCPSendEventHandler(void *arg, const u16_t space)
{
    PCONNECTION_ENDPOINT Connection = (PCONNECTION_ENDPOINT)arg;
    PTDI_BUCKET Bucket;
    PLIST_ENTRY Entry;
    PIRP Irp;
    NTSTATUS Status;
    PMDL Mdl;
    ULONG BytesSent;

    ReferenceObject(Connection);
    LockObject(Connection);

    while (!IsListEmpty(&Connection->SendRequest))
    {
        PTDI_REQUEST_KERNEL_SEND SendInfo;
        ULONG SendLen;

        Entry = RemoveHeadList(&Connection->SendRequest);

        UnlockObject(Connection);

        Bucket = CONTAINING_RECORD( Entry, TDI_BUCKET, Entry );

        Irp = Bucket->Request.RequestContext;
        Mdl = Irp->MdlAddress;

        /* What DispTdiSend() sent: SendLength bytes of all of the chain */
        SendInfo = (PTDI_REQUEST_KERNEL_SEND)&IoGetCurrentIrpStackLocation(Irp)->Parameters;
        SendLen = MIN(SendInfo->SendLength, GetBufferChainLength(Mdl));

        TI_DbgPrint(DEBUG_TCP,
                    ("Writing %d bytes from %x\n", SendLen, Mdl));

        TI_DbgPrint(DEBUG_TCP, ("Connection: %x\n", Connection));
        TI_DbgPrint
        (DEBUG_TCP,
         ("Connection->SocketContext: %x\n",
          Connection->SocketContext));

        Status = TCPTranslateError(LibTCPSend(Connection,
                                              Mdl,
                                              SendLen, &BytesSent, TRUE));

        TI_DbgPrint(DEBUG_TCP,("TCP Bytes: %d\n", BytesSent));

        if( Status == STATUS_PENDING )
        {
            LockObject(Connection);
            InsertHeadList(&Connection->SendRequest, &Bucket->Entry);
            break;
        }
        else
        {
            TI_DbgPrint(DEBUG_TCP,
                        ("Completing Send request: %x %x\n",
                         Bucket->Request, Status));

            Bucket->Status = Status;
            Bucket->Information = (Bucket->Status == STATUS_SUCCESS) ? BytesSent : 0;

            CompleteBucket(Connection, Bucket, FALSE);
        }

        LockObject(Connection);
    }

    //  If we completed all outstanding send requests then finish all pending shutdown requests,
    //  cancel the timer and dereference the connection
    if (IsListEmpty(&Connection->SendRequest))
    {
        FlushShutdownQueue(Connection, STATUS_SUCCESS);

        if (KeCancelTimer(&Connection->DisconnectTimer))
        {
            DereferenceObject(Connection);
        }
    }

    UnlockObject(Connection);

    DereferenceObject(Connection);
}

VOID
TCPRecvEventHandler(void *arg)
{
    PCONNECTION_ENDPOINT Connection = (PCONNECTION_ENDPOINT)arg;
    PTDI_BUCKET Bucket;
    PLIST_ENTRY Entry;
    PIRP Irp;
    PMDL Mdl;
    UINT Received;
    NTSTATUS Status;

    LockObject(Connection);

    while(!IsListEmpty(&Connection->ReceiveRequest))
    {
        Entry = RemoveHeadList(&Connection->ReceiveRequest);
        Bucket = CONTAINING_RECORD( Entry, TDI_BUCKET, Entry );

        Irp = Bucket->Request.RequestContext;
        Mdl = Irp->MdlAddress;

        /* The data goes to all of the chain, as in TCPReceiveData() */
        Status = LibTCPGetDataFromConnectionQueue(Connection, Mdl, GetBufferChainLength(Mdl), &Received);
        if (Status == STATUS_PENDING)
        {
            InsertHeadList(&Connection->ReceiveRequest, &Bucket->Entry);
            break;
        }

        Bucket->Status = Status;
        Bucket->Information = Received;

        CompleteBucket(Connection, Bucket, FALSE);
    }
    UnlockObject(Connection);
}

VOID
TCPConnectEventHandler(void *arg, const err_t err)
{
    PCONNECTION_ENDPOINT Connection = (PCONNECTION_ENDPOINT)arg;
    PTDI_BUCKET Bucket;
    PLIST_ENTRY Entry;

    LockObject(Connection);

    while (!IsListEmpty(&Connection->ConnectRequest))
    {
        Entry = RemoveHeadList(&Connection->ConnectRequest);

        Bucket = CONTAINING_RECORD( Entry, TDI_BUCKET, Entry );

        Bucket->Status = TCPTranslateError(err);
        Bucket->Information = 0;

        CompleteConnect(Connection, Bucket);
    }

    UnlockObject(Connection);
}
