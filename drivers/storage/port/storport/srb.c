/*
 * PROJECT:     ReactOS Storport Driver
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     Storport SRB I/O code
 * COPYRIGHT:   Copyright 2017 Eric Kohl (eric.kohl@reactos.org)
 */

/* INCLUDES *******************************************************************/

#include "precomp.h"
#include "inline.h"

#define NDEBUG
#include <debug/driverdbg.h>
#include <debug.h>


/* FUNCTIONS ******************************************************************/

/**
 * @brief How often PortRequestTimerDpc may see a request with the miniport before it is late.
 * The first time can come right after the request was issued.
 */
static
ULONG
StorpRequestTimeout(
    _In_ PSCSI_REQUEST_BLOCK Srb)
{
    if (Srb->TimeOutValue == 0 || Srb->TimeOutValue == MAXULONG)
        return 0;

    return Srb->TimeOutValue + 1;
}

/**
 * @brief Initializes a request reference and sets the SRB => ReqRef link.
 */
static
VOID
StorpSrbInitRequestReference(
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference,
    _In_ PSCSI_REQUEST_BLOCK Srb,
    _In_ PIRP Irp,
    _In_ PPDO_DEVICE_EXTENSION PdoExtension)
{
    /* Both the lookaside entries and the reserve are recycled, so they need zeroing */
    RtlZeroMemory(RequestReference, FIELD_OFFSET(QUEUED_REQUEST_REFERENCE, Ex));

    Srb->OriginalRequest = (PVOID)RequestReference;
    RequestReference->Irp = Irp;
    RequestReference->Srb = Srb;
    RequestReference->TimeoutCounter = StorpRequestTimeout(Srb);

    RequestReference->PdoExtension = PdoExtension;

    if (PdoExtension->FdoExtension->Miniport.PortConfig.SrbType == SRB_TYPE_STORAGE_REQUEST_BLOCK)
    {
        RequestReference->ExtendedRequest = &RequestReference->Ex;
        RtlZeroMemory(RequestReference->ExtendedRequest, sizeof(*RequestReference->ExtendedRequest));
    }
}

/**
 * @brief Allocates QUEUED_REQUEST_REFERENCE for an SRB that is going to be processed.
 *
 * @param Srb
 * @param Irp
 * @return PQUEUED_REQUEST_REFERENCE RequestReference structure allocated, or NULL on failure.
 */
static
PQUEUED_REQUEST_REFERENCE
StorpSrbAllocateRequestReference(
    _In_ PSCSI_REQUEST_BLOCK Srb,
    _In_ PIRP Irp,
    _In_ PPDO_DEVICE_EXTENSION PdoExtension)
{
    PQUEUED_REQUEST_REFERENCE RequestReference;

    RequestReference =
        ExAllocateFromNPagedLookasideList(&PdoExtension->FdoExtension->RequestReferenceLookaside);
    if (RequestReference == NULL)
    {
        return NULL;
    }

    StorpSrbInitRequestReference(RequestReference, Srb, Irp, PdoExtension);

    return RequestReference;
}

/**
 * @brief Takes the adapter reserve, if it is there and nobody else holds it.
 *
 * @return PQUEUED_REQUEST_REFERENCE The reserved reference, or NULL if unavailable.
 */
static
PQUEUED_REQUEST_REFERENCE
StorpSrbAcquireReservedRequestReference(
    _In_ PSCSI_REQUEST_BLOCK Srb,
    _In_ PIRP Irp,
    _In_ PPDO_DEVICE_EXTENSION PdoExtension)
{
    PFDO_DEVICE_EXTENSION FdoExtension = PdoExtension->FdoExtension;
    PQUEUED_REQUEST_REFERENCE RequestReference;

    if (FdoExtension->ReservedRequestReference == NULL ||
        InterlockedCompareExchange(&FdoExtension->ReserveInUse, 1, 0) != 0)
    {
        return NULL;
    }

    RequestReference = FdoExtension->ReservedRequestReference;
    StorpSrbInitRequestReference(RequestReference, Srb, Irp, PdoExtension);
    RequestReference->FromReserve = TRUE;

    return RequestReference;
}

/**
 * @brief Frees an SRB's Request Reference and restore Srb->OriginalRequest field to IRP.
 * This function does not check if Srb->OriginalRequest is actually an request reference, and you
 * must determine it by other means.
 *
 * @param Srb
 */
VOID
StorpSrbFreeRequestReference(
    _In_ PSCSI_REQUEST_BLOCK Srb)
{
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PFDO_DEVICE_EXTENSION FdoExtension;

    RequestReference = (PQUEUED_REQUEST_REFERENCE)Srb->OriginalRequest;
    Srb->OriginalRequest = RequestReference->Irp;
    FdoExtension = RequestReference->PdoExtension->FdoExtension;

    if (RequestReference->LowBuffer != NULL)
    {
        PortFreeLowBuffer(FdoExtension, RequestReference->LowBuffer);
    }

    if (RequestReference->FromReserve)
    {
        InterlockedExchange(&FdoExtension->ReserveInUse, 0);
    }
    else
    {
        ExFreeToNPagedLookasideList(&FdoExtension->RequestReferenceLookaside, RequestReference);
    }
}


/**
 * @brief Assigns a queue tag to a request if it stated it supports one.
 *
 * @param PdoExtension PDO Device extension
 * @param Srb SRB that represents this request
 * @return BOOLEAN Whether the request was assigned a tag at last.
 */
FORCEINLINE
BOOLEAN
StorpAssignTagToSrb(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PSCSI_REQUEST_BLOCK Srb
)
{
    ULONG NewTag;

    /* Bail out if the request is untagged */
    if (!TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_QUEUE_ACTION_ENABLE))
    {
        return FALSE;
    }

    /* FIXME: What if the counter overflows? */
    NewTag = InterlockedIncrement(&PdoExtension->TagCounter);

    /*
     * We use ULONG for tag counter, and here seems to do a stupid truncation by casting to UCHAR;
     * But since Storport has a default maximum 254 requests/LUN limitation, this is actually OK for
     * our use case. If a miniport needs to support more than 254 tags it must use
     * STORAGE_REQUEST_BLOCK which we don't support yet :D
     */
    Srb->QueueTag = (UCHAR)(NewTag % PdoExtension->OutstandingRequestMax);

    DPRINT("StorpAssignTagToSrb: Assigned Tag %x, TagCounter was %x\n", Srb->QueueTag, NewTag);

    return TRUE;
}


VOID
NTAPI
PortPdoAfterBuildingScatterGatherList(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PSCATTER_GATHER_LIST ScatterGatherList,
    _In_ PVOID Context)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PVOID MiniportExtension;
    PHW_INITIALIZATION_DATA HwInitData;
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PSCSI_REQUEST_BLOCK MiniportSrb;
    BOOLEAN CanStartIo = TRUE;
    KIRQL OldIrql;

    RequestReference = (PQUEUED_REQUEST_REFERENCE)Context;
    FdoExtension = (PFDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    MiniportExtension = &FdoExtension->Miniport.MiniportExtension->HwDeviceExtension;
    HwInitData = FdoExtension->HwInitData;

    /* Save our SG List */
    RequestReference->ScatterGatherList = (PSTOR_SCATTER_GATHER_LIST)ScatterGatherList;

    /* Translate last, once the tag and SRB extension are final */
    if (RequestReference->ExtendedRequest != NULL)
    {
        StorpBuildExtendedSrb(RequestReference->Srb, RequestReference->ExtendedRequest);
        MiniportSrb = (PSCSI_REQUEST_BLOCK)RequestReference->ExtendedRequest;
    }
    else
    {
        MiniportSrb = RequestReference->Srb;
    }

    /* BuildIo and StartIo are called on DISPATCH_LEVEL */
    OldIrql = KfRaiseIrql(DISPATCH_LEVEL);

    do {
        /* Call BuildIo, if one is provided */
        if (HwInitData->HwBuildIo)
        {
            CanStartIo = HwInitData->HwBuildIo(MiniportExtension, MiniportSrb);
        }

        /* If BuildIo says the request processing shall stop here, no more processing is needed */
        if (!CanStartIo)
        {
            break;
        }

        HwInitData->HwStartIo(MiniportExtension, MiniportSrb);
    }
    while (0);

    /* Restore IRQL */
    KeLowerIrql(OldIrql);
}


/**
 * @brief Parks a request that is out of memory, or fails it if there is no reserve to wait for.
 * Either way the IRP is no longer ours, hence STATUS_PENDING.
 */
static
NTSTATUS
PortPdoStarveRequest(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PSCSI_REQUEST_BLOCK Srb,
    _In_ PIRP Irp)
{
    /* Without a reserve nothing guarantees a completion that would retry the request */
    if (FdoExtension->ReservedRequestReference == NULL)
    {
        Srb->InternalStatus = STATUS_INSUFFICIENT_RESOURCES;
        StorpCompleteRequest(Irp, SRB_STATUS_INTERNAL_ERROR, STATUS_INSUFFICIENT_RESOURCES);
    }
    else
    {
        PortQueueStarvedRequest(FdoExtension, Irp);
    }

    return STATUS_PENDING;
}

NTSTATUS
PortPdoSrbAllocatePrivateContexts(
    _In_ PSCSI_REQUEST_BLOCK Srb,
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    PQUEUED_REQUEST_REFERENCE RequestReference;
    ULONG SrbExtensionSize = FdoExtension->Miniport.PortConfig.SrbExtensionSize;
    PIRP Irp;

    Irp = (PIRP)Srb->OriginalRequest;

    /* Allocate our private data area, falling back on the reserve when pool is exhausted */
    RequestReference = StorpSrbAllocateRequestReference(Srb, Irp, PdoExtension);
    if (RequestReference == NULL)
    {
        RequestReference = StorpSrbAcquireReservedRequestReference(Srb, Irp, PdoExtension);
        if (RequestReference == NULL)
        {
            return PortPdoStarveRequest(FdoExtension, Srb, Irp);
        }
    }

    if (PortNeedsLowBuffer(FdoExtension, Srb, Irp))
    {
        RequestReference->LowBuffer = PortAllocateLowBuffer(FdoExtension);
        if (RequestReference->LowBuffer == NULL)
        {
            NTSTATUS Status;

            StorpSrbFreeRequestReference(Srb);
            Status = PortPdoStarveRequest(FdoExtension, Srb, Irp);

            /* The request that would retry this one may have completed in between */
            if (FdoExtension->LowBuffersInUse == 0)
                PortRetryStarvedRequest(FdoExtension);

            return Status;
        }
    }

    /* Allocate SRB extension */
    if (SrbExtensionSize == 0)
    {
        Srb->SrbExtension = NULL;
        return STATUS_SUCCESS;
    }

    if (RequestReference->FromReserve)
    {
        NT_ASSERT(FdoExtension->ReservedSrbExtension != NULL);
        Srb->SrbExtension = FdoExtension->ReservedSrbExtension;
        RtlZeroMemory(Srb->SrbExtension, SrbExtensionSize);
        return STATUS_SUCCESS;
    }

    Srb->SrbExtension = ExAllocatePoolWithTag(NonPagedPool,
                                              SrbExtensionSize,
                                              TAG_SRB_EXTENSION);
    if (Srb->SrbExtension == NULL)
    {
        StorpSrbFreeRequestReference(Srb);
        return PortPdoStarveRequest(FdoExtension, Srb, Irp);
    }

    RtlZeroMemory(Srb->SrbExtension, SrbExtensionSize);

    return STATUS_SUCCESS;
}


/**
 * @brief Completes a request whose buffer can't be mapped, which the miniport never sees.
 * The caller may hold the flow control lock, so this goes the way of the miniport's completions.
 */
static
VOID
PortPdoFailUnmappedRequest(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference,
    _In_ NTSTATUS Status)
{
    PSCSI_REQUEST_BLOCK Srb = RequestReference->Srb;

    DPRINT1("Can't map a transfer of 0x%lx bytes (Status 0x%lx)\n", Srb->DataTransferLength, Status);
    Srb->SrbStatus = SRB_STATUS_INTERNAL_ERROR;
    Srb->InternalStatus = Status;
    Srb->DataTransferLength = 0;
    InterlockedPushEntrySList(&FdoExtension->CompletionList, &RequestReference->CompletionEntry);
    KeInsertQueueDpc(&FdoExtension->Device->Dpc, NULL, NULL);
}


NTSTATUS
PortPdoIssueRequest(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    PIRP Irp;
    NTSTATUS Status;
    PFDO_DEVICE_EXTENSION FdoExtension;
    PHW_INITIALIZATION_DATA HwInitData;
    KIRQL OldIrql;

    Irp = RequestReference->Irp;
    FdoExtension = PdoExtension->FdoExtension;
    HwInitData = FdoExtension->Miniport.InitData;

    NT_ASSERT(HwInitData);

    /* Fill in SCSI address data */
    /* FIXME: Not sure if this is the best place for it. */
    RequestReference->Srb->PathId = PdoExtension->Bus;
    RequestReference->Srb->TargetId = PdoExtension->Target;
    RequestReference->Srb->Lun = PdoExtension->Lun;

    /* FIXME: Delete after debug */
    // PSCSI_REQUEST_BLOCK Srb = RequestReference->Srb;
    // if (Srb->Function == SRB_FUNCTION_EXECUTE_SCSI &&
    //     (Srb->Cdb[0] == SCSIOP_GET_EVENT_STATUS || Srb->Cdb[0] == SCSIOP_TEST_UNIT_READY))
    // {
    //     RequestReference->DumpSpecialRequest = TRUE;
    //     StorpDumpRequest(RequestReference);
    // }

    /* Start an DMA if IO subsystem allocated an MDL for us */
    /* FIXME: Does this strategy work? */
    if (RequestReference->Irp->MdlAddress)
    {
        /*
         * Lock the buffer so that it stays in physical memory.
         * In the two cases avoided here the memory has already been locked
         */
        if (!TEST_FLAG(Irp->MdlAddress->MdlFlags, MDL_SOURCE_IS_NONPAGED_POOL) &&
            !TEST_FLAG(Irp->MdlAddress->MdlFlags, MDL_MAPPED_TO_SYSTEM_VA) &&
            !TEST_FLAG(Irp->MdlAddress->MdlFlags, MDL_PAGES_LOCKED) &&
            !TEST_FLAG(Irp->MdlAddress->MdlFlags, MDL_PARTIAL))
        {
            RequestReference->MappedSystemVa = (PVOID)1; /* FIXME: CHANGE ITS NAME */
            MmProbeAndLockPages(Irp->MdlAddress, KernelMode, IoModifyAccess);
        }

        RequestReference->WriteToDevice =
            TEST_FLAG(RequestReference->Srb->SrbFlags, SRB_FLAGS_DATA_OUT);

        /*
         * The miniport may access this buffer from its interrupt, in any process:
         * the address must be one of system space, not the one of the caller
         */
        if (RequestReference->LowBuffer == NULL &&
            RequestReference->Srb->DataTransferLength != 0 &&
            PortMiniportUsesBuffer(FdoExtension, RequestReference->Srb))
        {
            PVOID SystemBuffer = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);

            if (SystemBuffer == NULL)
            {
                PortPdoFailUnmappedRequest(FdoExtension,
                                           RequestReference,
                                           STATUS_INSUFFICIENT_RESOURCES);
                return STATUS_PENDING;
            }

            RequestReference->CallerDataBuffer = RequestReference->Srb->DataBuffer;
            RequestReference->BufferMapped = TRUE;
            RequestReference->Srb->DataBuffer = SystemBuffer;
        }

        /* A virtual miniport has no DMA adapter and moves the buffer itself through the MDL */
        if (FdoExtension->Miniport.IsVirtual)
        {
            PortPdoAfterBuildingScatterGatherList(FdoExtension->Device,
                                                  RequestReference->Irp,
                                                  NULL,
                                                  RequestReference);
            return STATUS_PENDING;
        }

        if (RequestReference->LowBuffer != NULL)
        {
            RequestReference->CallerSystemVa = MmGetSystemAddressForMdlSafe(Irp->MdlAddress,
                                                                            NormalPagePriority);
            if (RequestReference->CallerSystemVa == NULL)
            {
                PortPdoFailUnmappedRequest(FdoExtension,
                                           RequestReference,
                                           STATUS_INSUFFICIENT_RESOURCES);
                return STATUS_PENDING;
            }

            /* What the miniport does not write to stays as it is */
            RequestReference->LowBufferLength = RequestReference->Srb->DataTransferLength;
            RtlCopyMemory(RequestReference->LowBuffer,
                          RequestReference->CallerSystemVa,
                          RequestReference->LowBufferLength);
            RequestReference->CallerDataBuffer = RequestReference->Srb->DataBuffer;
            RequestReference->Srb->DataBuffer = RequestReference->LowBuffer;

            PortPdoAfterBuildingScatterGatherList(FdoExtension->Device,
                                                  RequestReference->Irp,
                                                  PortBuildLowBufferList(FdoExtension,
                                                                         RequestReference->LowBuffer,
                                                                         RequestReference->LowBufferLength),
                                                  RequestReference);
            return STATUS_PENDING;
        }

        /* Following call requires DISPATCH_LEVEL. */
        OldIrql = KfRaiseIrql(DISPATCH_LEVEL);

        /* Make up the scatter gather list */
        /* FIXME: I don't know if we actually hit it */
        NT_ASSERT((RequestReference->Srb->SrbFlags & SRB_FLAGS_UNSPECIFIED_DIRECTION) !=
                  SRB_FLAGS_UNSPECIFIED_DIRECTION);

        Status = FdoExtension->DmaAdapter->DmaOperations->
            GetScatterGatherList(FdoExtension->DmaAdapter,
                                 FdoExtension->Device,
                                 RequestReference->Irp->MdlAddress,
                                 MmGetMdlVirtualAddress(RequestReference->Irp->MdlAddress),
                                 RequestReference->Srb->DataTransferLength,
                                 PortPdoAfterBuildingScatterGatherList,
                                 (PVOID)RequestReference,
                                 RequestReference->WriteToDevice);
        if (!NT_SUCCESS(Status))
        {
            PortPdoFailUnmappedRequest(FdoExtension, RequestReference, Status);
        }

        /* Restore IRQL */
        KeLowerIrql(OldIrql);
    } else {
        /* Otherwise just start the IO with a NULL scatter gather list */
        PortPdoAfterBuildingScatterGatherList(FdoExtension->Device,
                                              RequestReference->Irp,
                                              NULL,
                                              RequestReference);
    }

    /* FIXME: Is this correct? */
    Status = STATUS_PENDING;

    return Status;
}


VOID
PortPdoScheduleRequestNoFlowControl(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    /* Ensure outstanding flag is unset */
    RequestReference->IsOutstanding = FALSE;
}


/**
 * @brief Whether the first waiting request of a LUN can go to the miniport now, as far as the LUN
 * is concerned.
 */
static
BOOLEAN
PortPdoCanIssueRequest(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    PPDO_IO_FLOW_CONTROL FlowControl = &PdoExtension->FlowControl;
    PSCSI_REQUEST_BLOCK Srb = RequestReference->Srb;

    if (FlowControl->RemainingBusyRequests != 0 || FlowControl->RemainingPauseTime != 0 ||
        (FlowControl->IsFrozen && !TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_BYPASS_FROZEN_QUEUE)) ||
        (FlowControl->IsLocked && !TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_BYPASS_LOCKED_QUEUE)) ||
        FlowControl->OutstandingRequestCount >= PdoExtension->OutstandingRequestMax)
    {
        return FALSE;
    }

    /* A strong ordered request runs alone */
    if (FlowControl->StrongOrderedCount != 0)
    {
        return FALSE;
    }
    return !RequestReference->StrongOrdered || IsListEmpty(&FlowControl->ActiveRequestsListHead);
}


/**
 * @brief Whether the adapter can take another request now.
 */
static
BOOLEAN
PortFdoCanIssueRequest(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    PFDO_IO_FLOW_CONTROL FlowControl = &FdoExtension->FlowControl;

    return !FlowControl->IsResetting &&
           FlowControl->RemainingBusyRequests == 0 && FlowControl->RemainingPauseTime == 0 &&
           FlowControl->OutstandingRequestCount < FdoExtension->OutstandingRequestMax;
}


/**
 * @brief Takes the waiting requests of a LUN that can go to the miniport now, in their order.
 * If only the adapter is in the way, the LUN waits in the list of the adapter for its turn.
 *
 * @param Limit At most this many requests.
 * @param IssueListHead Gets the requests, linked by FdoEntry. The caller must hand them to
 *                      PortIssueRequestList after it released the flow control lock.
 */
static
VOID
PortPdoTakeWaitingRequests(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ ULONG Limit,
    _Inout_ PLIST_ENTRY IssueListHead)
{
    PPDO_IO_FLOW_CONTROL FlowControl = &PdoExtension->FlowControl;
    PQUEUED_REQUEST_REFERENCE RequestReference;

    while (!IsListEmpty(&FlowControl->AwaitingRequestsListHead))
    {
        RequestReference = CONTAINING_RECORD(FlowControl->AwaitingRequestsListHead.Flink,
                                             QUEUED_REQUEST_REFERENCE,
                                             PdoEntry);

        if (!PortPdoCanIssueRequest(PdoExtension, RequestReference))
        {
            /* A completion of this LUN changes that, or PortRestartQueuesDpc */
            break;
        }

        if (Limit == 0 || !PortFdoCanIssueRequest(FdoExtension))
        {
            /* A completion of any LUN changes that, or PortRestartQueuesDpc */
            if (!FlowControl->IsWaitingForFdo)
            {
                FlowControl->IsWaitingForFdo = TRUE;
                InsertTailList(&FdoExtension->FlowControl.WaitingPdoListHead,
                               &FlowControl->WaitingPdoEntry);
            }
            break;
        }

        RemoveEntryList(&RequestReference->PdoEntry);
        InsertTailList(&FlowControl->ActiveRequestsListHead, &RequestReference->PdoEntry);
        if (RequestReference->StrongOrdered)
        {
            ++FlowControl->StrongOrderedCount;
        }

        /* The FDO and the PDO always count the same requests */
        ++FlowControl->OutstandingRequestCount;
        ++FdoExtension->FlowControl.OutstandingRequestCount;

        InsertTailList(IssueListHead, &RequestReference->FdoEntry);
        --Limit;
    }
}


/**
 * @brief Issues the requests that PortPdoTakeWaitingRequests chose.
 */
static
VOID
PortIssueRequestList(
    _Inout_ PLIST_ENTRY IssueListHead)
{
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PLIST_ENTRY Entry;

    while (!IsListEmpty(IssueListHead))
    {
        Entry = RemoveHeadList(IssueListHead);
        RequestReference = CONTAINING_RECORD(Entry, QUEUED_REQUEST_REFERENCE, FdoEntry);

        /* It can complete at any time from here on */
        PortPdoIssueRequest(RequestReference->PdoExtension, RequestReference);
    }
}


/**
 * @brief Queues a request that counts as outstanding, and issues it if its turn has come.
 * Otherwise a completion will do so.
 *
 * @param PdoExtension PDO device extension.
 * @param FdoExtension FDO device extension.
 * @param RequestReference RequestReference must be allocated beforehand.
 */
VOID
PortPdoScheduleRequestFlowControlled(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    KLOCK_QUEUE_HANDLE LockHandle;
    PSCSI_REQUEST_BLOCK Srb = RequestReference->Srb;
    LIST_ENTRY IssueListHead;

    InitializeListHead(&IssueListHead);

    /* Set outstanding flag */
    RequestReference->IsOutstanding = TRUE;

    /* Untagged and ordered requests */
    RequestReference->StrongOrdered = !TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_QUEUE_ACTION_ENABLE) ||
                                      (Srb->QueueAction == SRB_ORDERED_QUEUE_TAG_REQUEST);

    // FIXME: The port driver indicates that an LU-specific queue has been frozen by
    // returning a request with SRB_STATUS_QUEUE_FROZEN in the SrbStatus member. New
    // requests from the class driver can be inserted into the queue, but only autosense
    // requests are sent to the logical unit as long as its queue is frozen.
    // https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/storage-class-driver-s-releasequeue-routine

    KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &LockHandle);
    StorpCheckFlowControl(FdoExtension);

    InsertTailList(&PdoExtension->FlowControl.AwaitingRequestsListHead, &RequestReference->PdoEntry);

    /* Do not get ahead of the LUNs that already wait for the adapter */
    if (!PdoExtension->FlowControl.IsWaitingForFdo)
    {
        PortPdoTakeWaitingRequests(PdoExtension, FdoExtension, MAXULONG, &IssueListHead);
    }

    StorpCheckFlowControl(FdoExtension);
    KeReleaseInStackQueuedSpinLock(&LockHandle);

    PortIssueRequestList(&IssueListHead);
}


NTSTATUS
NTAPI
PortPdoScsi(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    NTSTATUS Status;
    PIO_STACK_LOCATION Stack;
    PSCSI_REQUEST_BLOCK Srb;
    PPDO_DEVICE_EXTENSION PdoExtension;
    PFDO_DEVICE_EXTENSION FdoExtension;
    PMINIPORT Miniport;

    DPRINT("PortPdoScsi(%p %p)\n", DeviceObject, Irp);

    Stack = IoGetCurrentIrpStackLocation(Irp);
    Srb = Stack->Parameters.Scsi.Srb;

    if (Srb == NULL) {
        DPRINT1("Srb is NULL!");
        DbgBreakPoint();
        Status = STATUS_UNSUCCESSFUL;

        Irp->IoStatus.Information = 0;
        Irp->IoStatus.Status = Status;

        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    PdoExtension = (PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    NT_ASSERT(PdoExtension);
    FdoExtension = PdoExtension->FdoExtension;
    NT_ASSERT(FdoExtension);
    Miniport = &FdoExtension->Miniport;

    switch (Srb->Function) {
        /* Both of these should be sent to device and let themselves process this */
        case SRB_FUNCTION_IO_CONTROL:
        case SRB_FUNCTION_EXECUTE_SCSI:
        {
            PQUEUED_REQUEST_REFERENCE RequestReference;

            /* Mark IRP as pending */
            IoMarkIrpPending(Irp);

            /* Allocate private contexts */
            Status = PortPdoSrbAllocatePrivateContexts(Srb, PdoExtension, FdoExtension);
            if (Status != STATUS_SUCCESS)
            {
                break;
            }
            RequestReference = (PQUEUED_REQUEST_REFERENCE)Srb->OriginalRequest;

            /* Assign a tag to the SRB if it supports tagging */
            StorpAssignTagToSrb(PdoExtension, Srb);

            DPRINT("New request (%d:%d:%d) ReqRef %p Srb %p Irp %p Tag %x SrbExt %p(%d)\n",
                    Srb->PathId, Srb->TargetId, Srb->Lun,
                    RequestReference, Srb, Irp, Srb->QueueTag,
                    Srb->SrbExtension, Miniport->PortConfig.SrbExtensionSize);

            /* Issue it, or keep it until a completion makes room */
            PortPdoScheduleRequestFlowControlled(PdoExtension, FdoExtension, RequestReference);
            Status = STATUS_PENDING;

            break;
        }

        /*
         * These requests are actually sent to adapters and are not outstanding requests for devices
         * so we simply pass them down to miniport
         */
        case SRB_FUNCTION_FLUSH:
        case SRB_FUNCTION_SHUTDOWN:
        {
            PQUEUED_REQUEST_REFERENCE RequestReference;

            /* Mark IRP as pending */
            IoMarkIrpPending(Irp);

            /* Allocate private contexts */
            Status = PortPdoSrbAllocatePrivateContexts(Srb, PdoExtension, FdoExtension);
            if (Status != STATUS_SUCCESS)
            {
                break;
            }
            RequestReference = (PQUEUED_REQUEST_REFERENCE)Srb->OriginalRequest;

            /*
             * Call the non-flow-controlled scheduling function (it does nothing but the model is
             * preserved for consistency)
             */
            PortPdoScheduleRequestNoFlowControl(FdoExtension, RequestReference);

            /* Fire up the request immediately */
            Status = PortPdoIssueRequest(PdoExtension, RequestReference);

            break;
        }

        case SRB_FUNCTION_CLAIM_DEVICE:
        {
            if (InterlockedCompareExchange(&PdoExtension->IsClaimed, 1, 0))
            {
                Status = STATUS_DEVICE_BUSY;
                StorpCompleteRequest(Irp, SRB_STATUS_BUSY, Status);
                break;
            }

            /* The claimed device object is handed back to the class driver here */
            Srb->DataBuffer = PdoExtension->Device;
            Status = STATUS_SUCCESS;
            StorpCompleteRequest(Irp, SRB_STATUS_SUCCESS, Status);
            break;
        }

        case SRB_FUNCTION_RELEASE_DEVICE:
        {
            InterlockedExchange(&PdoExtension->IsClaimed, 0);

            Status = STATUS_SUCCESS;
            StorpCompleteRequest(Irp, SRB_STATUS_SUCCESS, Status);
            break;
        }

        default:
            DPRINT1("Unsupported Srb Function %02X!", Srb->Function);
            // DbgBreakPoint();
            Status = STATUS_NOT_IMPLEMENTED;
            StorpCompleteRequest(Irp, SRB_STATUS_INVALID_REQUEST, Status);
            break;
    }

    return Status;
}


/**
 * @brief Takes the requests that can be issued after one of PdoExtension has completed.
 */
static
VOID
PortTakeRequestsOnCompletion(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _Inout_ PLIST_ENTRY IssueListHead)
{
    PFDO_IO_FLOW_CONTROL FlowControl = &FdoExtension->FlowControl;
    PPDO_DEVICE_EXTENSION WaitingPdo;
    PLIST_ENTRY Entry;

    /* The LUNs that wait for the adapter take turns, with one request each */
    while (!IsListEmpty(&FlowControl->WaitingPdoListHead) && PortFdoCanIssueRequest(FdoExtension))
    {
        Entry = RemoveHeadList(&FlowControl->WaitingPdoListHead);
        WaitingPdo = CONTAINING_RECORD(Entry, PDO_DEVICE_EXTENSION, FlowControl.WaitingPdoEntry);
        WaitingPdo->FlowControl.IsWaitingForFdo = FALSE;
        PortPdoTakeWaitingRequests(WaitingPdo, FdoExtension, 1, IssueListHead);
    }

    if (!PdoExtension->FlowControl.IsWaitingForFdo)
    {
        PortPdoTakeWaitingRequests(PdoExtension, FdoExtension, MAXULONG, IssueListHead);
    }
}


/**
 * @brief Counts a completion for the busy state of the adapter or of a LUN.
 *
 * @param Outstanding The requests that are left. With none nothing else could end the busy state.
 */
static
VOID
PortCountBusyRequest(
    _Inout_ volatile LONG *RemainingBusyRequests,
    _In_ ULONG Outstanding)
{
    LONG Remaining;

    do
    {
        Remaining = *RemainingBusyRequests;
        if (Remaining == 0)
            return;
    }
    while (InterlockedCompareExchange(RemainingBusyRequests,
                                      Outstanding == 0 ? 0 : Remaining - 1,
                                      Remaining) != Remaining);
}


/**
 * @brief Takes the requests of all LUNs that can be issued now.
 * Must be called with the flow control lock held.
 */
static
VOID
PortTakeRequestsOfAllLuns(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _Inout_ PLIST_ENTRY IssueListHead)
{
    PPDO_DEVICE_EXTENSION PdoExtension;
    KLOCK_QUEUE_HANDLE LockHandle;
    PLIST_ENTRY Entry;

    /* The miniport may have said that it is busy after its last request had completed */
    if (FdoExtension->FlowControl.OutstandingRequestCount == 0)
        InterlockedExchange(&FdoExtension->FlowControl.RemainingBusyRequests, 0);

    KeAcquireInStackQueuedSpinLock(&FdoExtension->PdoListLock, &LockHandle);
    for (Entry = FdoExtension->PdoListHead.Flink;
         Entry != &FdoExtension->PdoListHead;
         Entry = Entry->Flink)
    {
        PdoExtension = CONTAINING_RECORD(Entry, PDO_DEVICE_EXTENSION, PdoListEntry);

        if (PdoExtension->FlowControl.OutstandingRequestCount == 0)
            InterlockedExchange(&PdoExtension->FlowControl.RemainingBusyRequests, 0);

        PortTakeRequestsOnCompletion(PdoExtension, FdoExtension, IssueListHead);
    }
    KeReleaseInStackQueuedSpinLock(&LockHandle);
}


VOID
NTAPI
PortRestartQueuesDpc(
    _In_ PKDPC Dpc,
    _In_ PVOID Context,
    _In_ PVOID SystemArgument1,
    _In_ PVOID SystemArgument2)
{
    PFDO_DEVICE_EXTENSION FdoExtension = Context;
    KLOCK_QUEUE_HANDLE LockHandle;
    LIST_ENTRY IssueListHead;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    InitializeListHead(&IssueListHead);

    KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &LockHandle);
    PortTakeRequestsOfAllLuns(FdoExtension, &IssueListHead);
    KeReleaseInStackQueuedSpinLock(&LockHandle);

    PortIssueRequestList(&IssueListHead);
}


/**
 * @brief Counts down a pause, which the miniport may end at the same time.
 *
 * @return TRUE if the pause is over.
 */
static
BOOLEAN
PortCountPauseTime(
    _Inout_ volatile LONG *RemainingPauseTime)
{
    LONG Remaining = *RemainingPauseTime;

    return Remaining != 0 &&
           InterlockedCompareExchange(RemainingPauseTime, Remaining - 1, Remaining) == Remaining &&
           Remaining == 1;
}


/**
 * @brief Gives the requests of a LUN that are with the miniport one second less.
 *
 * @return TRUE if one of them has run out of time.
 */
static
BOOLEAN
PortCountRequestTime(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension)
{
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PLIST_ENTRY Entry;
    BOOLEAN Expired = FALSE;

    for (Entry = PdoExtension->FlowControl.ActiveRequestsListHead.Flink;
         Entry != &PdoExtension->FlowControl.ActiveRequestsListHead;
         Entry = Entry->Flink)
    {
        RequestReference = CONTAINING_RECORD(Entry, QUEUED_REQUEST_REFERENCE, PdoEntry);

        if (RequestReference->TimeoutCounter == 0 || --RequestReference->TimeoutCounter != 0)
            continue;

        /* Often many of them are late at once */
        if (!Expired)
        {
            DPRINT1("Request %p (%lu:%lu:%lu) CDB %02x did not complete in %lu seconds\n",
                    RequestReference, PdoExtension->Bus, PdoExtension->Target, PdoExtension->Lun,
                    RequestReference->Srb->Cdb[0], RequestReference->Srb->TimeOutValue);
        }

        /* If the reset does not complete it, this leads to the next reset */
        RequestReference->TimeoutCounter = StorpRequestTimeout(RequestReference->Srb);
        Expired = TRUE;
    }

    return Expired;
}


/**
 * @brief Enforces the time limits once per second. A request that the miniport does not complete in
 * time would never complete at all, so its bus is reset, which makes the miniport complete every
 * request of that bus. The class driver then tries them again.
 */
VOID
NTAPI
PortRequestTimerDpc(
    _In_ PKDPC Dpc,
    _In_ PVOID Context,
    _In_ PVOID SystemArgument1,
    _In_ PVOID SystemArgument2)
{
    PFDO_DEVICE_EXTENSION FdoExtension = Context;
    PPDO_DEVICE_EXTENSION PdoExtension;
    KLOCK_QUEUE_HANDLE LockHandle, ListLockHandle;
    LIST_ENTRY IssueListHead;
    PLIST_ENTRY Entry;
    BOOLEAN Resumed, Paused, Reset;
    ULONG Bus = 0;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    InitializeListHead(&IssueListHead);
    Reset = FALSE;

    KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &LockHandle);

    /* A reset can take longer than the period of the timer */
    if (FdoExtension->FlowControl.IsResetting)
    {
        KeReleaseInStackQueuedSpinLock(&LockHandle);
        return;
    }

    Resumed = PortCountPauseTime(&FdoExtension->FlowControl.RemainingPauseTime);
    Paused = (FdoExtension->FlowControl.RemainingPauseTime != 0);

    KeAcquireInStackQueuedSpinLock(&FdoExtension->PdoListLock, &ListLockHandle);
    for (Entry = FdoExtension->PdoListHead.Flink;
         Entry != &FdoExtension->PdoListHead;
         Entry = Entry->Flink)
    {
        PdoExtension = CONTAINING_RECORD(Entry, PDO_DEVICE_EXTENSION, PdoListEntry);

        if (PortCountPauseTime(&PdoExtension->FlowControl.RemainingPauseTime))
            Resumed = TRUE;

        /* One bus at a time, the requests of the others have their turn in the next second */
        if (!Paused && (!Reset || PdoExtension->Bus == Bus) && PortCountRequestTime(PdoExtension))
        {
            Reset = TRUE;
            Bus = PdoExtension->Bus;
        }
    }
    KeReleaseInStackQueuedSpinLock(&ListLockHandle);

    if (Reset)
    {
        FdoExtension->FlowControl.IsResetting = TRUE;
        KeReleaseInStackQueuedSpinLock(&LockHandle);

        DPRINT1("Resetting bus %lu of adapter %p\n", Bus, FdoExtension->Device);
        if (!FdoExtension->HwInitData->HwResetBus(&FdoExtension->Miniport.MiniportExtension->HwDeviceExtension,
                                                  Bus))
        {
            DPRINT1("The miniport could not reset bus %lu\n", Bus);
        }

        KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &LockHandle);
        FdoExtension->FlowControl.IsResetting = FALSE;
    }

    if (Reset || Resumed)
        PortTakeRequestsOfAllLuns(FdoExtension, &IssueListHead);

    KeReleaseInStackQueuedSpinLock(&LockHandle);

    PortIssueRequestList(&IssueListHead);
}


VOID
PortStartRequestTimer(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    LARGE_INTEGER DueTime;

    DueTime.QuadPart = -10000000LL;
    KeSetTimerEx(&FdoExtension->RequestTimer, DueTime, 1000, &FdoExtension->RequestTimerDpc);
}


/**
 * @brief Ends the time limits before the miniport loses its hardware. Waits for a running reset.
 */
VOID
PortStopRequestTimer(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    KeCancelTimer(&FdoExtension->RequestTimer);
    KeRemoveQueueDpc(&FdoExtension->RequestTimerDpc);
    KeFlushQueuedDpcs();
}


static
VOID
PortCompleteRequest(
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    PSCSI_REQUEST_BLOCK Srb;
    PIRP Irp;
    PFDO_DEVICE_EXTENSION FdoExtension;
    PPDO_DEVICE_EXTENSION PdoExtension;
    KLOCK_QUEUE_HANDLE LockHandle;
    NTSTATUS IoStatus;
    BOOLEAN FromReserve;
    LIST_ENTRY IssueListHead;

    InitializeListHead(&IssueListHead);

    /* Take out our information */
    Srb = RequestReference->Srb;
    Irp = RequestReference->Irp;
    PdoExtension = RequestReference->PdoExtension;
    FdoExtension = PdoExtension->FdoExtension;

    /* The reference is released further down, so remember this while it is still valid */
    FromReserve = RequestReference->FromReserve;

    /* FIXME: DELETE AFTER DEBUG */
    // if (RequestReference->DumpSpecialRequest)
    // {
    //     StorpDumpRequestResponse(RequestReference);
    // }

    DPRINT("Completing request: (%d:%d:%d) ReqRef %p Srb %p Irp %p Tag %x\n",
            Srb->PathId, Srb->TargetId, Srb->Lun, RequestReference, Srb, RequestReference->Irp, Srb->QueueTag);

    if (RequestReference->BufferMapped)
    {
        Srb->DataBuffer = RequestReference->CallerDataBuffer;
        RequestReference->BufferMapped = FALSE;
    }

    /* Return SG list resources back to system */
    if (RequestReference->CallerSystemVa)
    {
        RtlCopyMemory(RequestReference->CallerSystemVa,
                      RequestReference->LowBuffer,
                      RequestReference->LowBufferLength);
        Srb->DataBuffer = RequestReference->CallerDataBuffer;
        RequestReference->ScatterGatherList = NULL;
        PortFreeLowBuffer(FdoExtension, RequestReference->LowBuffer);
        RequestReference->LowBuffer = NULL;
        RequestReference->CallerSystemVa = NULL;
    }
    else if (RequestReference->ScatterGatherList)
    {
        FdoExtension->DmaAdapter->DmaOperations->
            PutScatterGatherList(FdoExtension->DmaAdapter,
                                 (PSCATTER_GATHER_LIST)RequestReference->ScatterGatherList,
                                 RequestReference->WriteToDevice);
        RequestReference->ScatterGatherList = NULL;
    }

    /* A virtual miniport never built a list, so this cannot hang off one */
    if (RequestReference->MappedSystemVa)
    {
        MmUnlockPages(RequestReference->Irp->MdlAddress);
        RequestReference->MappedSystemVa = NULL;
    }

    /* Check if we need to interact with flow control. */
    if (RequestReference->IsOutstanding)
    {
        /* Take the request out of FDO and PDO structures, and update flow control data */
        KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &LockHandle);
        StorpCheckFlowControl(FdoExtension);

        FdoExtension->FlowControl.OutstandingRequestCount--;
        PortCountBusyRequest(&FdoExtension->FlowControl.RemainingBusyRequests,
                             FdoExtension->FlowControl.OutstandingRequestCount);

        RemoveEntryList(&RequestReference->PdoEntry);
        --PdoExtension->FlowControl.OutstandingRequestCount;
        PortCountBusyRequest(&PdoExtension->FlowControl.RemainingBusyRequests,
                             PdoExtension->FlowControl.OutstandingRequestCount);

        /* Decrement strong ordered request count if needed */
        if (RequestReference->StrongOrdered)
        {
            --PdoExtension->FlowControl.StrongOrderedCount;
        }

        /* Free the private data structure. No one should use it anymore */
        StorpSrbFreeRequestReference(Srb);
        RequestReference = NULL;

        /* Choose the next IOs before we release flow control lock */
        PortTakeRequestsOnCompletion(PdoExtension, FdoExtension, &IssueListHead);

        /* We're done, release flow control lock */
        StorpCheckFlowControl(FdoExtension);
        KeReleaseInStackQueuedSpinLock(&LockHandle);

        PortIssueRequestList(&IssueListHead);
    }

    /*
     * Free SRB extension as this request will never go back to miniport again. Must free it before
     * IoCompleteRequest because class driver's completion routine may issue another request. If we
     * free it after IoCompleteRequest we may zero out the newly-issued SRB's extension, since one
     * single SRB can be reused between requests, and the SRB issued in completion routine could be
     * the same one we operating here.
     */
    if (Srb->SrbExtension)
    {
        /* The reserved one is handed back along with its packet, not freed */
        if (!FromReserve)
        {
            ExFreePoolWithTag(Srb->SrbExtension, TAG_SRB_EXTENSION);
        }
        Srb->SrbExtension = NULL;
    }

    /*
     * After done with internal accountings, we can finally complete this IO.
     *
     * This happens without the flow control lock, as the class driver's completion routine may
     * issue another request.
     */
    switch (SRB_STATUS(Srb->SrbStatus))
    {
        case SRB_STATUS_SUCCESS:
            IoStatus = STATUS_SUCCESS;
            break;

        case SRB_STATUS_BUSY:
            IoStatus = STATUS_DEVICE_BUSY;
            break;

        default:
            IoStatus = STATUS_UNSUCCESSFUL; // FIXME:
            break;
    }
    Irp->IoStatus.Status = IoStatus;
    Irp->IoStatus.Information = Srb->DataTransferLength; /* FIXME: hopefully this is correct */

    /* We just gave memory back, so let one request that ran out of it through */
    PortRetryStarvedRequest(FdoExtension);

    DPRINT("Calling IoCompleteRequest\n");
    IoCompleteRequest(Irp, IO_DISK_INCREMENT);
}


VOID
NTAPI
PortCompletionDpc(
    _In_ PKDPC Dpc,
    _In_ PVOID Context,
    _In_ PVOID SystemArgument1,
    _In_ PVOID SystemArgument2)
{
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PFDO_DEVICE_EXTENSION FdoExtension;
    PSLIST_ENTRY Entry;
    PSLIST_ENTRY Next;
    ULONG Count = 0;

    DPRINT("PortCompletionDpc(%p %p %p %p)\n", Dpc, Context, SystemArgument1, SystemArgument2);

    /* Take context pointer as FDO extension */
    FdoExtension = (PFDO_DEVICE_EXTENSION)Context;

    /* Flush all entries in the list and complete all requests */
    Entry = InterlockedFlushSList(&FdoExtension->CompletionList);
    while (Entry)
    {
        /* Prepare Next pointer first (Completion routine will free the memory that contains it) */
        Next = Entry->Next;

        /* Get original request */
        RequestReference = CONTAINING_RECORD(Entry, QUEUED_REQUEST_REFERENCE, CompletionEntry);

        /* Call real completion routine */
        PortCompleteRequest(RequestReference);

        /* Move on to next one */
        Entry = Next;
        ++Count;
    }

    DPRINT("Completed %d requests\n", Count);
}


/* EOF */
