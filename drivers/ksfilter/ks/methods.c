/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/ksfilter/ks/methods.c
 * PURPOSE:         KS Allocator functions
 * PROGRAMMER:      Johannes Anderwald
 */

#include "precomp.h"

#define NDEBUG
#include <debug.h>

static
const KSMETHOD_ITEM *
KspFindMethodItem(
    IN const KSMETHOD_SET *MethodSet,
    IN ULONG MethodSetCount,
    IN const KSMETHOD *Method,
    OUT const KSMETHOD_SET **Set)
{
    ULONG Index, ItemIndex;

    *Set = NULL;
    for (Index = 0; Index < MethodSetCount; Index++)
    {
        ASSERT(MethodSet[Index].Set);

        if (!IsEqualGUIDAligned(&Method->Set, MethodSet[Index].Set))
            continue;

        *Set = &MethodSet[Index];
        for (ItemIndex = 0; ItemIndex < MethodSet[Index].MethodsCount; ItemIndex++)
        {
            if (MethodSet[Index].MethodItem[ItemIndex].MethodId == Method->Id)
                return &MethodSet[Index].MethodItem[ItemIndex];
        }
    }
    return NULL;
}

/* A method with KSMETHOD_TYPE_SOURCE works on the buffer of the caller itself, locked when it says for what */
static
NTSTATUS
KspLockMethodBuffer(
    IN PIRP Irp,
    IN ULONG Flags)
{
    ULONG Length = IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.OutputBufferLength;
    LOCK_OPERATION Operation;
    NTSTATUS Status = STATUS_SUCCESS;
    PMDL Mdl;

    if (!Length || !(Flags & KSMETHOD_TYPE_MODIFY) || Irp->MdlAddress)
        return STATUS_SUCCESS;

    if ((Flags & KSMETHOD_TYPE_MODIFY) == KSMETHOD_TYPE_MODIFY)
        Operation = IoModifyAccess;
    else
        Operation = (Flags & KSMETHOD_TYPE_WRITE) ? IoWriteAccess : IoReadAccess;

    Mdl = IoAllocateMdl(Irp->UserBuffer, Length, FALSE, TRUE, Irp);
    if (!Mdl)
        return STATUS_INSUFFICIENT_RESOURCES;

    _SEH2_TRY
    {
        MmProbeAndLockPages(Mdl, Irp->RequestorMode, Operation);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    if (!NT_SUCCESS(Status))
    {
        /* completion would unlock the pages */
        Irp->MdlAddress = NULL;
        IoFreeMdl(Mdl);
        return Status;
    }

    /* freed by the completion */
    return MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority) ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

static
PVOID
KspGetMethodData(
    IN PIRP Irp,
    IN ULONG Flags)
{
    if (!IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.OutputBufferLength)
        return NULL;
    return (Flags & KSMETHOD_TYPE_SOURCE) ? Irp->UserBuffer : Irp->AssociatedIrp.SystemBuffer;
}

NTSTATUS
NTAPI
KspMethodHandlerWithAllocator(
    IN  PIRP Irp,
    IN  ULONG MethodSetsCount,
    IN  const KSMETHOD_SET *MethodSet,
    IN  PFNKSALLOCATOR Allocator OPTIONAL,
    IN  ULONG MethodItemSize OPTIONAL)
{
    KSMETHOD Identifier;
    PKSMETHOD Method;
    const KSMETHOD_SET *Set;
    const KSMETHOD_ITEM *Item;
    PIO_STACK_LOCATION IoStack;
    NTSTATUS Status;
    PFNKSHANDLER MethodHandler;
    ULONG ItemFlags;
    BOOLEAN Support, Read, Write;

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* check if inputbuffer at least holds KSMETHOD item */
    if (IoStack->Parameters.DeviceIoControl.InputBufferLength < sizeof(KSMETHOD))
        return STATUS_INVALID_BUFFER_SIZE;

    /* sanity check */
    ASSERT(MethodItemSize == 0 || MethodItemSize == sizeof(KSMETHOD_ITEM));

    if (Irp->AssociatedIrp.SystemBuffer)
    {
        /* captured by an earlier call */
        Identifier = *KspGetCapturedRequest(Irp);
    }
    else
    {
        Status = KspCaptureIdentifier(Irp, &Identifier);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    Support = (Identifier.Flags & (KSMETHOD_TYPE_BASICSUPPORT | KSMETHOD_TYPE_SETSUPPORT)) != 0;
    Item = KspFindMethodItem(MethodSet, MethodSetsCount, &Identifier, &Set);
    if (Identifier.Flags & KSMETHOD_TYPE_SETSUPPORT)
    {
        if (!Set && !(IsEqualGUIDAligned(&Identifier.Set, &GUID_NULL) && Identifier.Id == 0))
            return STATUS_NOT_FOUND;
    }
    else if (!Item)
    {
        return STATUS_NOT_FOUND;
    }

    /* what the method does with the value */
    ItemFlags = Support ? KSMETHOD_TYPE_WRITE : Item->Flags;
    if (!Support &&
        (Item->MinMethod > IoStack->Parameters.DeviceIoControl.InputBufferLength ||
         Item->MinData > IoStack->Parameters.DeviceIoControl.OutputBufferLength))
    {
        return STATUS_BUFFER_TOO_SMALL;
    }

    if (!Irp->AssociatedIrp.SystemBuffer)
    {
        Read = (ItemFlags & (KSMETHOD_TYPE_READ | KSMETHOD_TYPE_SOURCE)) == KSMETHOD_TYPE_READ;
        Write = (ItemFlags & (KSMETHOD_TYPE_WRITE | KSMETHOD_TYPE_SOURCE)) == KSMETHOD_TYPE_WRITE;
        Status = KspCaptureRequest(Irp, &Identifier, Read, Write, Support ? NULL : Allocator, Write);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    Method = KspGetCapturedRequest(Irp);

    if (Identifier.Flags & KSMETHOD_TYPE_SETSUPPORT)
    {
        /* one set, which we have, or all of them */
        if (Set)
            return STATUS_SUCCESS;
        return KspReturnSetList(Irp, Irp->AssociatedIrp.SystemBuffer, MethodSet, MethodSetsCount, sizeof(KSMETHOD_SET));
    }

    KSMETHOD_SET_IRP_STORAGE(Irp) = Set;
    KSMETHOD_TYPE_IRP_STORAGE(Irp) = ItemFlags;
    if (MethodItemSize)
        KSMETHOD_ITEM_IRP_STORAGE(Irp) = Item;

    if (Support)
    {
        if (IoStack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(ULONG))
            return STATUS_BUFFER_TOO_SMALL;

        if (!Item->SupportHandler)
        {
            *(PULONG)Irp->AssociatedIrp.SystemBuffer = Item->Flags;
            Irp->IoStatus.Information = sizeof(ULONG);
            return STATUS_SUCCESS;
        }
        MethodHandler = Item->SupportHandler;
    }
    else
    {
        MethodHandler = Item->MethodHandler;
        if (!MethodHandler)
            return STATUS_NOT_FOUND;

        if (ItemFlags & KSMETHOD_TYPE_SOURCE)
        {
            Status = KspLockMethodBuffer(Irp, ItemFlags);
            if (!NT_SUCCESS(Status))
                return Status;
        }
    }

    _SEH2_TRY
    {
        /* call method handler */
        Status = MethodHandler(Irp, Method, KspGetMethodData(Irp, ItemFlags));

        /* output buffer is too small */
        if (Status == STATUS_BUFFER_TOO_SMALL && Allocator && !Support)
        {
            /* allocate the requested amount */
            Status = Allocator(Irp, (ULONG)Irp->IoStatus.Information, FALSE);

            /* re-call method handler */
            if (NT_SUCCESS(Status))
                Status = MethodHandler(Irp, Method, KspGetMethodData(Irp, ItemFlags));
            else
                Status = STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    /* done */
    return KspLimitInformation(Irp, Status);
}

/*
    @implemented
*/
_IRQL_requires_max_(PASSIVE_LEVEL)
KSDDKAPI
NTSTATUS
NTAPI
KsMethodHandler(
    _In_ PIRP Irp,
    _In_ ULONG MethodSetsCount,
    _In_reads_(MethodSetsCount) const KSMETHOD_SET* MethodSet)
{
    return KspMethodHandlerWithAllocator(Irp, MethodSetsCount, MethodSet, NULL, 0);
}

/*
    @implemented
*/
_IRQL_requires_max_(PASSIVE_LEVEL)
KSDDKAPI
NTSTATUS
NTAPI
KsMethodHandlerWithAllocator(
    _In_ PIRP Irp,
    _In_ ULONG MethodSetsCount,
    _In_reads_(MethodSetsCount) const KSMETHOD_SET* MethodSet,
    _In_opt_ PFNKSALLOCATOR Allocator,
    _In_opt_ ULONG MethodItemSize)
{
    return KspMethodHandlerWithAllocator(Irp, MethodSetsCount, MethodSet, Allocator, MethodItemSize);
}


NTSTATUS
FindFastMethodHandler(
    IN ULONG FastIoCount,
    IN const KSFASTMETHOD_ITEM * FastIoTable,
    IN PKSMETHOD MethodId,
    OUT PFNKSFASTHANDLER * FastPropertyHandler)
{
    ULONG Index;

    /* iterate through all items */
    for(Index = 0; Index < FastIoCount; Index++)
    {
        if (MethodId->Id == FastIoTable[Index].MethodId)
        {
            if (FastIoTable[Index].MethodSupported)
            {
                *FastPropertyHandler = FastIoTable[Index].MethodHandler;
                return STATUS_SUCCESS;
            }
        }

    }
    /* no fast property handler found */
    return STATUS_NOT_FOUND;
}


/*
    @implemented
*/
KSDDKAPI
BOOLEAN
NTAPI
KsFastMethodHandler(
    IN  PFILE_OBJECT FileObject,
    IN  PKSMETHOD UNALIGNED Method,
    IN  ULONG MethodLength,
    IN  OUT PVOID UNALIGNED Data,
    IN  ULONG DataLength,
    OUT PIO_STATUS_BLOCK IoStatus,
    IN  ULONG MethodSetsCount,
    IN  const KSMETHOD_SET* MethodSet)
{
    KSMETHOD MethodRequest;
    const KSMETHOD_SET *Set;
    const KSMETHOD_ITEM *Item;
    ULONG Index;
    PFNKSFASTHANDLER FastMethodHandler;

    if (MethodLength < sizeof(KSMETHOD))
    {
        /* invalid request */
        return FALSE;
    }

    if (!KspCaptureFastRequest(Method, MethodLength, &MethodRequest))
        return FALSE;

    /* iterate through all method sets */
    for (Index = 0; Index < MethodSetsCount; Index++)
    {
        /* does the method id match */
        if (IsEqualGUIDAligned(MethodSet[Index].Set, &MethodRequest.Set) &&
            NT_SUCCESS(FindFastMethodHandler(MethodSet[Index].FastIoCount, MethodSet[Index].FastIoTable, &MethodRequest, &FastMethodHandler)))
        {
            /* the item knows what the method does with the value */
            Item = KspFindMethodItem(&MethodSet[Index], 1, &MethodRequest, &Set);
            if (!KspProbeFastValue(Data, DataLength, !Item || (Item->Flags & KSMETHOD_TYPE_WRITE)))
                return FALSE;

            /* call fast method handler */
            return FastMethodHandler(FileObject, Method, MethodLength, Data, DataLength, IoStatus);
        }
    }
    return FALSE;
}
