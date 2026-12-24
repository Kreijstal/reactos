/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/ksfilter/ks/misc.c
 * PURPOSE:         KS Allocator functions
 * PROGRAMMER:      Johannes Anderwald
 */

#include "precomp.h"

#define NDEBUG
#include <debug.h>

#define TAG_KS 'ssKK'

VOID
CompleteRequest(
    PIRP Irp,
    CCHAR PriorityBoost)
{
    DPRINT("Completing IRP %p Status %x\n", Irp, Irp->IoStatus.Status);

    ASSERT(Irp->IoStatus.Status != STATUS_PENDING);

    IoCompleteRequest(Irp, PriorityBoost);
}

PVOID
AllocateItem(
    IN POOL_TYPE PoolType,
    IN SIZE_T NumberOfBytes)
{
    return ExAllocatePoolZero(PoolType, NumberOfBytes, TAG_KS);
}

VOID
FreeItem(
    IN PVOID Item)
{
    ExFreePoolWithTag(Item, TAG_KS);
}

/*
 * KS requests are METHOD_NEITHER: both buffers belong to the program, which can
 * pass any address and change the contents while we work on them. So copy the
 * head of the request once, decide by the copy, and let the handlers see only
 * the system buffer. It has the value first and the request behind it, aligned.
 */
NTSTATUS
KspCaptureIdentifier(
    IN PIRP Irp,
    OUT PKSIDENTIFIER Identifier)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PVOID Request = IoStack->Parameters.DeviceIoControl.Type3InputBuffer;
    NTSTATUS Status = STATUS_SUCCESS;

    if (IoStack->Parameters.DeviceIoControl.InputBufferLength < sizeof(KSIDENTIFIER))
        return STATUS_INVALID_BUFFER_SIZE;

    _SEH2_TRY
    {
        if (Irp->RequestorMode != KernelMode)
            ProbeForRead(Request, sizeof(KSIDENTIFIER), sizeof(UCHAR));
        RtlCopyMemory(Identifier, Request, sizeof(KSIDENTIFIER));
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}

PKSIDENTIFIER
KspGetCapturedRequest(
    IN PIRP Irp)
{
    ULONG ValueLength = IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.OutputBufferLength;

    return (PKSIDENTIFIER)((PUCHAR)Irp->AssociatedIrp.SystemBuffer + ALIGN_UP_BY((ULONG_PTR)ValueLength, FILE_QUAD_ALIGNMENT + 1));
}

/* CopyIn: the handler reads the value; CopyOut: the I/O manager gives it back to the program */
NTSTATUS
KspCaptureRequest(
    IN PIRP Irp,
    IN const KSIDENTIFIER *Identifier,
    IN BOOLEAN CopyIn,
    IN BOOLEAN CopyOut,
    IN PFNKSALLOCATOR Allocator OPTIONAL,
    IN BOOLEAN InputOperation)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    ULONG ValueLength = IoStack->Parameters.DeviceIoControl.OutputBufferLength;
    ULONG RequestLength = IoStack->Parameters.DeviceIoControl.InputBufferLength;
    PVOID UserRequest = IoStack->Parameters.DeviceIoControl.Type3InputBuffer;
    ULONG Offset = ALIGN_UP_BY(ValueLength, FILE_QUAD_ALIGNMENT + 1);
    PKSIDENTIFIER Request;
    NTSTATUS Status;

    if (Offset < ValueLength || Offset + RequestLength < Offset)
        return STATUS_INVALID_BUFFER_SIZE;

    if (Allocator)
    {
        Status = Allocator(Irp, Offset + RequestLength, InputOperation);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    else
    {
        Irp->AssociatedIrp.SystemBuffer = AllocateItem(NonPagedPool, Offset + RequestLength);
        if (!Irp->AssociatedIrp.SystemBuffer)
            return STATUS_INSUFFICIENT_RESOURCES;
        Irp->Flags |= IRP_DEALLOCATE_BUFFER | IRP_BUFFERED_IO;
    }
    Request = KspGetCapturedRequest(Irp);

    Status = STATUS_SUCCESS;
    _SEH2_TRY
    {
        if (Irp->RequestorMode != KernelMode)
        {
            ProbeForRead(UserRequest, RequestLength, sizeof(UCHAR));
            if (ValueLength && CopyIn)
                ProbeForRead(Irp->UserBuffer, ValueLength, sizeof(UCHAR));
            if (ValueLength && CopyOut)
                ProbeForWrite(Irp->UserBuffer, ValueLength, sizeof(UCHAR));
        }

        RtlCopyMemory(Request, UserRequest, RequestLength);
        if (CopyIn)
        {
            RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, Irp->UserBuffer, ValueLength);

            /* a handler can read the whole aligned value: a handle of a 32-bit program is half of ours */
            RtlZeroMemory((PUCHAR)Irp->AssociatedIrp.SystemBuffer + ValueLength, Offset - ValueLength);
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status))
        return Status;

    /* what we decided by, whatever the program made of it meanwhile */
    *Request = *Identifier;

    if (ValueLength && CopyOut && (!Allocator || !InputOperation))
        Irp->Flags |= IRP_INPUT_OPERATION;
    return STATUS_SUCCESS;
}

/* Fast I/O has no request to copy to: the handler gets the buffers of the program, but not before we probe them */
BOOLEAN
KspCaptureFastRequest(
    IN const VOID *Request,
    IN ULONG Length,
    OUT PKSIDENTIFIER Identifier)
{
    BOOLEAN Result = TRUE;

    _SEH2_TRY
    {
        if (ExGetPreviousMode() != KernelMode)
            ProbeForRead(Request, Length, sizeof(ULONG));
        RtlCopyMemory(Identifier, Request, sizeof(KSIDENTIFIER));
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Result = FALSE;
    }
    _SEH2_END;

    return Result;
}

BOOLEAN
KspProbeFastValue(
    IN PVOID Data,
    IN ULONG Length,
    IN BOOLEAN Write)
{
    BOOLEAN Result = TRUE;

    if (!Length || ExGetPreviousMode() == KernelMode)
        return TRUE;

    _SEH2_TRY
    {
        if (Write)
            ProbeForWrite(Data, Length, sizeof(UCHAR));
        else
            ProbeForRead(Data, Length, sizeof(UCHAR));
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Result = FALSE;
    }
    _SEH2_END;

    return Result;
}

/*
 * The I/O manager copies as many bytes to the caller as we report, unless
 * the request fails. Only a query without a buffer is told the size.
 */
NTSTATUS
KspLimitInformation(
    IN PIRP Irp,
    IN NTSTATUS Status)
{
    ULONG Length = IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.OutputBufferLength;

    /* a pending request can be gone already */
    if (Status == STATUS_PENDING || NT_ERROR(Status) || !Length || Irp->IoStatus.Information <= Length)
        return Status;

    if (Status != STATUS_SUCCESS)
        return STATUS_BUFFER_TOO_SMALL;

    Irp->IoStatus.Information = Length;
    return Status;
}

/* The identifiers of all property, method or event sets. They all start with the identifier */
NTSTATUS
KspReturnSetList(
    IN PIRP Irp,
    OUT PVOID Buffer,
    IN const VOID *Sets,
    IN ULONG SetsCount,
    IN ULONG SetSize)
{
    ULONG Length = IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.OutputBufferLength;
    ULONG Size = SetsCount * sizeof(GUID), Index;
    NTSTATUS Status = STATUS_SUCCESS;

    if (!Length)
    {
        /* the caller wants to know the size */
        Irp->IoStatus.Information = Size;
        return STATUS_BUFFER_OVERFLOW;
    }
    if (Length < Size && Length != sizeof(ULONG))
        return STATUS_BUFFER_TOO_SMALL;

    _SEH2_TRY
    {
        if (Irp->RequestorMode != KernelMode && Buffer == Irp->UserBuffer)
            ProbeForWrite(Buffer, Length, sizeof(UCHAR));

        if (Length == sizeof(ULONG))
        {
            RtlCopyMemory(Buffer, &Size, sizeof(Size));
            Size = sizeof(Size);
        }
        else
        {
            for (Index = 0; Index < SetsCount; Index++)
                RtlCopyMemory((LPGUID)Buffer + Index, *(const GUID **)((PUCHAR)Sets + Index * SetSize), sizeof(GUID));
        }
        Irp->IoStatus.Information = Size;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}

NTSTATUS
KspCopyCreateRequest(
    IN PIRP Irp,
    IN LPWSTR ObjectClass,
    IN OUT PULONG Size,
    OUT PVOID * Result)
{
    PIO_STACK_LOCATION IoStack;
    SIZE_T ObjectLength, ParametersLength;
    PVOID Buffer;

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* get object class length */
    ObjectLength = (wcslen(ObjectClass) + 1) * sizeof(WCHAR);

    /* check for minium length requirement */
    if (ObjectLength  + *Size > IoStack->FileObject->FileName.MaximumLength)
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
    *Result = Buffer;
    *Size = (ULONG)ParametersLength;

    return STATUS_SUCCESS;
}

/*
    @implemented
*/
KSDDKAPI
PVOID
NTAPI
KsGetObjectFromFileObject(
    IN PFILE_OBJECT FileObject)
{
    PKSIOBJECT_HEADER ObjectHeader;

    /* get object header */
    ObjectHeader = (PKSIOBJECT_HEADER)FileObject->FsContext2;

    /* return associated object */
    return ObjectHeader->ObjectType;
}

/*
    @implemented
*/
KSDDKAPI
KSOBJECTTYPE
NTAPI
KsGetObjectTypeFromFileObject(
    IN PFILE_OBJECT FileObject)
{
    PKSIOBJECT_HEADER ObjectHeader;

    /* get object header */
    ObjectHeader = (PKSIOBJECT_HEADER)FileObject->FsContext2;
    /* return type */
    return ObjectHeader->Type;
}

/*
    @implemented
*/
KSOBJECTTYPE
NTAPI
KsGetObjectTypeFromIrp(
    IN PIRP  Irp)
{
    PKSIOBJECT_HEADER ObjectHeader;
    PIO_STACK_LOCATION IoStack;

    /* get current irp stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);
    /* get object header */
    ObjectHeader = (PKSIOBJECT_HEADER)IoStack->FileObject->FsContext2;
    /* return type */
    return ObjectHeader->Type;
}

/*
    @implemented
*/
PUNKNOWN
NTAPI
KsGetOuterUnknown(
    IN PVOID  Object)
{
    PKSBASIC_HEADER BasicHeader = (PKSBASIC_HEADER)((ULONG_PTR)Object - sizeof(KSBASIC_HEADER));

    /* sanity check */
    ASSERT(BasicHeader->Type == KsObjectTypeDevice || BasicHeader->Type == KsObjectTypeFilterFactory ||
           BasicHeader->Type == KsObjectTypeFilter || BasicHeader->Type == KsObjectTypePin);

    /* return objects outer unknown */
    return BasicHeader->OuterUnknown;
}

/*
    @implemented
*/
KSDDKAPI
PVOID
NTAPI
KsGetParent(
    IN PVOID Object)
{
    PKSBASIC_HEADER BasicHeader = (PKSBASIC_HEADER)((ULONG_PTR)Object - sizeof(KSBASIC_HEADER));
    /* sanity check */
    ASSERT(BasicHeader->Parent.KsDevice != NULL);
    /* return object type */
    return (PVOID)BasicHeader->Parent.KsDevice;
}
