/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS NDIS User I/O driver
 * FILE:        ndisuio.h
 * PURPOSE:     NDISUIO definitions
 */

#ifndef __NDISUIO_H
#define __NDISUIO_H

#include <ndis.h>
#include <nuiouser.h>

extern PDEVICE_OBJECT GlobalDeviceObject;
extern NDIS_HANDLE GlobalProtocolHandle;

/* Protects the adapter list, and which handle has which adapter */
extern FAST_MUTEX GlobalAdapterListLock;
extern LIST_ENTRY GlobalAdapterList;

/* Received frames that wait for a read. The oldest one is dropped first */
#define NDISUIO_MAX_QUEUED_PACKETS  256

/* Size of an Ethernet header */
#define NDISUIO_HEADER_SIZE         14

/* The context of a handle, from its creation to its close */
typedef struct _NDISUIO_OPEN_ENTRY
{
    /* The adapter it is bound to, or NULL (GlobalAdapterListLock) */
    struct _NDISUIO_ADAPTER_CONTEXT *AdapterContext;
} NDISUIO_OPEN_ENTRY, *PNDISUIO_OPEN_ENTRY;

typedef struct _NDISUIO_ADAPTER_CONTEXT
{
    /* Held by everything that uses the adapter: requests, sends and
     * pending reads. The unbind waits for them */
    EX_RUNDOWN_REF Rundown;

    /* Asynchronous completion of the open and the close */
    NDIS_STATUS AsyncStatus;
    KEVENT AsyncEvent;

    /* NDIS binding information */
    NDIS_HANDLE BindingHandle;

    /* NDIS pools */
    NDIS_HANDLE PacketPoolHandle;
    NDIS_HANDLE BufferPoolHandle;

    /* Mac options */
    ULONG MacOptions;

    /* Largest frame, with its header */
    ULONG MaximumTotalSize;

    /* Device name */
    UNICODE_STRING DeviceName;

    /* Device description */
    UNICODE_STRING DeviceDesc;

    /* Global list entry */
    LIST_ENTRY ListEntry;

    /* Protects the fields below. OpenEntry only changes while
     * GlobalAdapterListLock is held as well */
    KSPIN_LOCK Spinlock;

    /* The one handle that has the adapter open */
    PNDISUIO_OPEN_ENTRY OpenEntry;

    /* Receive packet list */
    LIST_ENTRY PacketList;
    ULONG PacketCount;

    /* Pending read IRPs, and the timer for those that have a deadline */
    LIST_ENTRY ReadList;
    KTIMER ReadTimer;
    KDPC ReadTimerDpc;
} NDISUIO_ADAPTER_CONTEXT, *PNDISUIO_ADAPTER_CONTEXT;

typedef struct _NDISUIO_PACKET_ENTRY
{
    /* Entry on the packet list */
    LIST_ENTRY ListEntry;

    /* Length of the header at the start of the data */
    ULONG HeaderLength;

    /* Length of data at the end of the struct */
    ULONG PacketLength;

    /* Packet data */
    UCHAR PacketData[1];
} NDISUIO_PACKET_ENTRY, *PNDISUIO_PACKET_ENTRY;

/* A request or a send that somebody waits for */
typedef struct _NDISUIO_COMPLETION
{
    KEVENT Event;
    NDIS_STATUS Status;
} NDISUIO_COMPLETION, *PNDISUIO_COMPLETION;

typedef struct _NDISUIO_REQUEST
{
    NDIS_REQUEST Request;
    NDISUIO_COMPLETION Completion;
} NDISUIO_REQUEST, *PNDISUIO_REQUEST;

/* What a packet belongs to: the NDISUIO_COMPLETION of a send, or the
 * NDISUIO_PACKET_ENTRY of a transfer */
#define PACKET_CONTEXT(Packet)  (*(PVOID *)(Packet)->ProtocolReserved)

/* NDIS version info */
#define NDIS_MAJOR_VERSION 5
#define NDIS_MINOR_VERSION 0

/* createclose.c */
NTSTATUS
NTAPI
NduDispatchCreate(PDEVICE_OBJECT DeviceObject,
                  PIRP Irp);

NTSTATUS
NTAPI
NduDispatchCleanup(PDEVICE_OBJECT DeviceObject,
                   PIRP Irp);

NTSTATUS
NTAPI
NduDispatchClose(PDEVICE_OBJECT DeviceObject,
                 PIRP Irp);

/* ioctl.c */
NTSTATUS
NTAPI
NduDispatchDeviceControl(PDEVICE_OBJECT DeviceObject,
                         PIRP Irp);

/* misc.c */
PNDIS_PACKET
CreatePacketFromPoolBuffer(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
                           PVOID Buffer,
                           ULONG BufferSize);

VOID
CleanupAndFreePacket(PNDIS_PACKET Packet);

PNDISUIO_ADAPTER_CONTEXT
AcquireAdapterContext(PFILE_OBJECT FileObject);

VOID
ReleaseAdapterContext(PNDISUIO_ADAPTER_CONTEXT AdapterContext);

NTSTATUS
OpenAdapterContext(PNDISUIO_OPEN_ENTRY OpenEntry,
                   PUNICODE_STRING DeviceName);

VOID
CloseAdapterContext(PNDISUIO_OPEN_ENTRY OpenEntry);

NDIS_STATUS
SendAdapterRequest(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
                   PNDISUIO_REQUEST Request);

/* protocol.c */
VOID
NTAPI
NduOpenAdapterComplete(NDIS_HANDLE ProtocolBindingContext,
                       NDIS_STATUS Status,
                       NDIS_STATUS OpenStatus);

VOID
NTAPI
NduCloseAdapterComplete(NDIS_HANDLE ProtocolBindingContext,
                        NDIS_STATUS Status);

NDIS_STATUS
NTAPI
NduNetPnPEvent(NDIS_HANDLE ProtocolBindingContext,
               PNET_PNP_EVENT NetPnPEvent);

VOID
NTAPI
NduSendComplete(NDIS_HANDLE ProtocolBindingContext,
                PNDIS_PACKET Packet,
                NDIS_STATUS Status);

VOID
NTAPI
NduTransferDataComplete(NDIS_HANDLE ProtocolBindingContext,
                        PNDIS_PACKET Packet,
                        NDIS_STATUS Status,
                        UINT BytesTransferred);

VOID
NTAPI
NduResetComplete(NDIS_HANDLE ProtocolBindingContext,
                 NDIS_STATUS Status);

VOID
NTAPI
NduRequestComplete(NDIS_HANDLE ProtocolBindingContext,
                   PNDIS_REQUEST NdisRequest,
                   NDIS_STATUS Status);

NDIS_STATUS
NTAPI
NduReceive(NDIS_HANDLE ProtocolBindingContext,
           NDIS_HANDLE MacReceiveContext,
           PVOID HeaderBuffer,
           UINT HeaderBufferSize,
           PVOID LookAheadBuffer,
           UINT LookaheadBufferSize,
           UINT PacketSize);

VOID
NTAPI
NduReceiveComplete(NDIS_HANDLE ProtocolBindingContext);

VOID
NTAPI
NduStatus(NDIS_HANDLE ProtocolBindingContext,
          NDIS_STATUS GeneralStatus,
          PVOID StatusBuffer,
          UINT StatusBufferSize);

VOID
NTAPI
NduStatusComplete(NDIS_HANDLE ProtocolBindingContext);

VOID
NTAPI
NduBindAdapter(PNDIS_STATUS Status,
               NDIS_HANDLE BindContext,
               PNDIS_STRING DeviceName,
               PVOID SystemSpecific1,
               PVOID SystemSpecific2);

VOID
NTAPI
NduUnbindAdapter(PNDIS_STATUS Status,
                 NDIS_HANDLE ProtocolBindingContext,
                 NDIS_HANDLE UnbindContext);

VOID
UnbindAllAdapters(VOID);

/* readwrite.c */
VOID
InitializeReads(PNDISUIO_ADAPTER_CONTEXT AdapterContext);

VOID
QueueReceivedPacket(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
                    PNDISUIO_PACKET_ENTRY PacketEntry);

VOID
DetachOpenEntry(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
                PLIST_ENTRY Reads);

VOID
FailReads(PLIST_ENTRY Reads,
          NTSTATUS Status);

NTSTATUS
NTAPI
NduDispatchRead(PDEVICE_OBJECT DeviceObject,
                PIRP Irp);

NTSTATUS
NTAPI
NduDispatchWrite(PDEVICE_OBJECT DeviceObject,
                 PIRP Irp);

#endif /* __NDISUIO_H */
