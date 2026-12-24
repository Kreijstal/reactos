/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/ksfilter/ks/wow64.c
 * PURPOSE:         Requests of 32-bit programs: convert the structures that hold handles and pointers
 * COPYRIGHT:       Copyright 2026 The ReactOS Project
 */

#include "precomp.h"

#define NDEBUG
#include <debug.h>

#ifdef _WIN64

typedef struct
{
    KSPIN_INTERFACE Interface;
    KSPIN_MEDIUM Medium;
    ULONG PinId;
    ULONG PinToHandle;
    KSPRIORITY Priority;
} KSPIN_CONNECT32;

typedef struct
{
    ULONG Size;
    ULONG TypeSpecificFlags;
    KSTIME PresentationTime;
    LONGLONG Duration;
    ULONG FrameExtent;
    ULONG DataUsed;
    ULONG Data;
    ULONG OptionsFlags;
} KSSTREAM_HEADER32, *PKSSTREAM_HEADER32;

typedef struct
{
    ULONG ExtendedHeaderSize;
    ULONG dwFrameFlags;
    LONGLONG PictureNumber;
    LONGLONG DropCount;
    ULONG hDirectDraw;
    ULONG hSurfaceHandle;
    RECT DirectDrawRect;
    LONG lSurfacePitch;
    ULONG Reserved2;
    ULONGLONG FrameCompletionNumber;
} KS_FRAME_INFO32, *PKS_FRAME_INFO32;

C_ASSERT(sizeof(KSPIN_CONNECT32) == 64);
C_ASSERT(sizeof(KSSTREAM_HEADER32) == 48);
C_ASSERT(sizeof(KS_FRAME_INFO32) == 64);

/* A stream request with 32-bit headers, and the one the driver gets instead */
typedef struct
{
    PIRP Parent;
    PIRP Child;
    LONG Finished;                  /* the completion and the cancel routine */
    ULONG HeadersSize;
    ULONGLONG Headers[ANYSIZE_ARRAY];
} KSSTREAM_THUNK, *PKSSTREAM_THUNK;

/* The name that opens a pin has a KSPIN_CONNECT behind the class of the object */
NTSTATUS
KspThunkCreateRequest(
    IN PIRP Irp)
{
    static const UNICODE_STRING PinClass = RTL_CONSTANT_STRING(KSSTRING_Pin L"\\");
    PFILE_OBJECT FileObject = IoGetCurrentIrpStackLocation(Irp)->FileObject;
    PUNICODE_STRING Name = &FileObject->FileName;
    const USHORT Growth = sizeof(KSPIN_CONNECT) - sizeof(KSPIN_CONNECT32);
    KSPIN_CONNECT32 Connect32;
    KSPIN_CONNECT Connect;
    UNICODE_STRING Class;
    PUCHAR Buffer, Source;
    USHORT Offset, FormatLength;

    /* The status block of a create request is one of the I/O manager's, which
     * is why IoIs32bitProcess takes such a request for one of the kernel */
    if (Irp->RequestorMode == KernelMode || !IoIs32bitProcess(NULL) || !FileObject->RelatedFileObject)
        return STATUS_SUCCESS;

    Offset = PinClass.Length;
    if (Name->Length < Offset + sizeof(KSPIN_CONNECT32))
        return STATUS_SUCCESS;
    Class.Buffer = Name->Buffer;
    Class.Length = Class.MaximumLength = Offset;
    if (!RtlEqualUnicodeString(&Class, &PinClass, TRUE))
        return STATUS_SUCCESS;

    if (Name->Length > UNICODE_STRING_MAX_BYTES - Growth)
        return STATUS_INVALID_PARAMETER;
    Buffer = ExAllocatePoolWithTag(PagedPool, Name->Length + Growth, TAG_KSOBJECT_TAG);
    if (!Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;

    Source = (PUCHAR)Name->Buffer;
    RtlCopyMemory(&Connect32, Source + Offset, sizeof(Connect32));
    RtlZeroMemory(&Connect, sizeof(Connect));
    Connect.Interface = Connect32.Interface;
    Connect.Medium = Connect32.Medium;
    Connect.PinId = Connect32.PinId;
    Connect.PinToHandle = ULongToHandle(Connect32.PinToHandle);
    Connect.Priority = Connect32.Priority;

    FormatLength = Name->Length - Offset - sizeof(Connect32);
    RtlCopyMemory(Buffer, Source, Offset);
    RtlCopyMemory(Buffer + Offset, &Connect, sizeof(Connect));
    RtlCopyMemory(Buffer + Offset + sizeof(Connect), Source + Offset + sizeof(Connect32), FormatLength);

    Name->Length += Growth;
    Name->MaximumLength = Name->Length;
    Name->Buffer = (PWSTR)Buffer;
    ExFreePool(Source);
    return STATUS_SUCCESS;
}

/* The size of a header, which can have a type specific part, for the driver */
static
ULONG
KspNativeHeaderSize(
    IN PKSSTREAM_HEADER32 Header32)
{
    PKS_FRAME_INFO32 Info32 = (PKS_FRAME_INFO32)(Header32 + 1);
    ULONG Size = sizeof(KSSTREAM_HEADER) + Header32->Size - sizeof(KSSTREAM_HEADER32);

    if (Header32->Size == sizeof(*Header32) + sizeof(*Info32) && Info32->ExtendedHeaderSize == sizeof(*Info32))
        Size += sizeof(KS_FRAME_INFO) - sizeof(KS_FRAME_INFO32);
    return Size;
}

static
VOID
KspThunkHeaderIn(
    OUT PKSSTREAM_HEADER Header,
    IN PKSSTREAM_HEADER32 Header32)
{
    PKS_FRAME_INFO Info = (PKS_FRAME_INFO)(Header + 1);
    PKS_FRAME_INFO32 Info32 = (PKS_FRAME_INFO32)(Header32 + 1);
    ULONG Extra = Header32->Size - sizeof(*Header32);

    Header->Size = KspNativeHeaderSize(Header32);
    Header->TypeSpecificFlags = Header32->TypeSpecificFlags;
    Header->PresentationTime = Header32->PresentationTime;
    Header->Duration = Header32->Duration;
    Header->FrameExtent = Header32->FrameExtent;
    Header->DataUsed = Header32->DataUsed;
    Header->Data = ULongToPtr(Header32->Data);
    Header->OptionsFlags = Header32->OptionsFlags;
    Header->Reserved = 0;

    if (Header->Size == sizeof(*Header) + Extra)
    {
        RtlCopyMemory(Info, Info32, Extra);
        return;
    }
    Info->ExtendedHeaderSize = sizeof(*Info);
    Info->dwFrameFlags = Info32->dwFrameFlags;
    Info->PictureNumber = Info32->PictureNumber;
    Info->DropCount = Info32->DropCount;
    Info->hDirectDraw = ULongToHandle(Info32->hDirectDraw);
    Info->hSurfaceHandle = ULongToHandle(Info32->hSurfaceHandle);
    Info->DirectDrawRect = Info32->DirectDrawRect;
    Info->lSurfacePitch = Info32->lSurfacePitch;
    Info->Reserved2 = Info32->Reserved2;
    Info->FrameCompletionNumber = Info32->FrameCompletionNumber;
}

/* What a driver reports; the sizes, the address and the handles are the program's */
static
VOID
KspThunkHeaderOut(
    IN PKSSTREAM_HEADER Header,
    IN OUT PKSSTREAM_HEADER32 Header32)
{
    PKS_FRAME_INFO Info = (PKS_FRAME_INFO)(Header + 1);
    PKS_FRAME_INFO32 Info32 = (PKS_FRAME_INFO32)(Header32 + 1);
    ULONG Extra = Header32->Size - sizeof(*Header32);

    Header32->TypeSpecificFlags = Header->TypeSpecificFlags;
    Header32->PresentationTime = Header->PresentationTime;
    Header32->Duration = Header->Duration;
    Header32->FrameExtent = Header->FrameExtent;
    Header32->DataUsed = Header->DataUsed;
    Header32->OptionsFlags = Header->OptionsFlags;

    if (KspNativeHeaderSize(Header32) == sizeof(*Header) + Extra)
    {
        RtlCopyMemory(Info32, Info, Extra);
        return;
    }
    Info32->dwFrameFlags = Info->dwFrameFlags;
    Info32->PictureNumber = Info->PictureNumber;
    Info32->DropCount = Info->DropCount;
    Info32->DirectDrawRect = Info->DirectDrawRect;
    Info32->lSurfacePitch = Info->lSurfacePitch;
    Info32->Reserved2 = Info->Reserved2;
    Info32->FrameCompletionNumber = Info->FrameCompletionNumber;
}

static
VOID
KspFinishStreamThunk(
    IN PKSSTREAM_THUNK Thunk)
{
    PIRP Parent = Thunk->Parent, Child = Thunk->Child;
    ULONG Offset = 0, Offset32 = 0;
    PKSSTREAM_HEADER32 Header32;
    PMDL Mdl;

    /* The I/O manager would do this for a request of its own */
    while ((Mdl = Child->MdlAddress) != NULL)
    {
        Child->MdlAddress = Mdl->Next;
        if (Mdl->MdlFlags & MDL_PAGES_LOCKED)
            MmUnlockPages(Mdl);
        IoFreeMdl(Mdl);
    }

    /* The driver counts whole headers */
    while (Offset < Thunk->HeadersSize && Offset < Child->IoStatus.Information)
    {
        Header32 = (PKSSTREAM_HEADER32)((PUCHAR)Parent->AssociatedIrp.SystemBuffer + Offset32);
        KspThunkHeaderOut((PKSSTREAM_HEADER)((PUCHAR)Thunk->Headers + Offset), Header32);
        Offset += KspNativeHeaderSize(Header32);
        Offset32 += Header32->Size;
    }

    Parent->IoStatus.Status = Child->IoStatus.Status;
    Parent->IoStatus.Information = Offset32;
    IoFreeIrp(Child);
    ExFreePoolWithTag(Thunk, TAG_KSOBJECT_TAG);
    IoCompleteRequest(Parent, IO_NO_INCREMENT);
}

static
NTSTATUS
NTAPI
KspStreamThunkCompletion(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    IN PVOID Context)
{
    PKSSTREAM_THUNK Thunk = Context;

    /* When the program cancels its request right now, the last one finishes it */
    if (IoSetCancelRoutine(Thunk->Parent, NULL) != NULL || InterlockedIncrement(&Thunk->Finished) == 2)
        KspFinishStreamThunk(Thunk);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static
VOID
NTAPI
KspStreamThunkCancel(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PKSSTREAM_THUNK Thunk = Irp->Tail.Overlay.DriverContext[0];

    IoReleaseCancelSpinLock(Irp->CancelIrql);
    IoCancelIrp(Thunk->Child);
    if (InterlockedIncrement(&Thunk->Finished) == 2)
        KspFinishStreamThunk(Thunk);
}

/* Give the driver a request of its own, with native headers */
static
NTSTATUS
KspThunkStream(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp), ChildStack;
    ULONG Length = IoStack->Parameters.DeviceIoControl.OutputBufferLength;
    BOOLEAN Read = IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_READ_STREAM;
    PKSSTREAM_HEADER32 Header32;
    PKSSTREAM_THUNK Thunk;
    ULONG Offset, Offset32;
    NTSTATUS Status;
    PIRP Child;

    if (Length < sizeof(KSSTREAM_HEADER32) || Length > MAXLONG)
        return STATUS_INVALID_BUFFER_SIZE;

    /* The I/O manager copies these headers back */
    Irp->AssociatedIrp.SystemBuffer = ExAllocatePoolWithTag(NonPagedPool, Length, TAG_KSOBJECT_TAG);
    if (!Irp->AssociatedIrp.SystemBuffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    Irp->Flags |= IRP_DEALLOCATE_BUFFER | IRP_BUFFERED_IO;

    Status = STATUS_SUCCESS;
    _SEH2_TRY
    {
        if (Read)
        {
            ProbeForWrite(Irp->UserBuffer, Length, sizeof(UCHAR));
            Irp->Flags |= IRP_INPUT_OPERATION;
        }
        else
        {
            ProbeForRead(Irp->UserBuffer, Length, sizeof(UCHAR));
        }
        RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, Irp->UserBuffer, Length);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status))
        return Status;

    for (Offset = Offset32 = 0; Offset32 < Length; Offset32 += Header32->Size)
    {
        Header32 = (PKSSTREAM_HEADER32)((PUCHAR)Irp->AssociatedIrp.SystemBuffer + Offset32);
        if (Length - Offset32 < sizeof(*Header32) || Header32->Size < sizeof(*Header32) ||
            Header32->Size > Length - Offset32 || (Header32->Size & 7))
        {
            return STATUS_INVALID_BUFFER_SIZE;
        }
        Offset += KspNativeHeaderSize(Header32);
    }

    Thunk = ExAllocatePoolWithTag(NonPagedPool, FIELD_OFFSET(KSSTREAM_THUNK, Headers) + (SIZE_T)Offset, TAG_KSOBJECT_TAG);
    if (!Thunk)
        return STATUS_INSUFFICIENT_RESOURCES;
    Child = IoAllocateIrp(DeviceObject->StackSize, FALSE);
    if (!Child)
    {
        ExFreePoolWithTag(Thunk, TAG_KSOBJECT_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Thunk->Parent = Irp;
    Thunk->Child = Child;
    Thunk->Finished = 0;
    Thunk->HeadersSize = Offset;
    for (Offset = Offset32 = 0; Offset32 < Length; Offset32 += Header32->Size)
    {
        Header32 = (PKSSTREAM_HEADER32)((PUCHAR)Irp->AssociatedIrp.SystemBuffer + Offset32);
        KspThunkHeaderIn((PKSSTREAM_HEADER)((PUCHAR)Thunk->Headers + Offset), Header32);
        Offset += KspNativeHeaderSize(Header32);
    }

    /* KsProbeStreamIrp takes headers in the system buffer as captured, and locks the data */
    Child->AssociatedIrp.SystemBuffer = Thunk->Headers;
    Child->RequestorMode = Irp->RequestorMode;
    Child->Tail.Overlay.Thread = Irp->Tail.Overlay.Thread;
    Child->Tail.Overlay.OriginalFileObject = Irp->Tail.Overlay.OriginalFileObject;
    Child->IoStatus.Status = STATUS_NOT_SUPPORTED;

    ChildStack = IoGetNextIrpStackLocation(Child);
    ChildStack->MajorFunction = IoStack->MajorFunction;
    ChildStack->Flags = IoStack->Flags;
    ChildStack->FileObject = IoStack->FileObject;
    ChildStack->Parameters = IoStack->Parameters;
    ChildStack->Parameters.DeviceIoControl.OutputBufferLength = Offset;
    IoSetCompletionRoutine(Child, KspStreamThunkCompletion, Thunk, TRUE, TRUE, TRUE);

    IoMarkIrpPending(Irp);
    Irp->Tail.Overlay.DriverContext[0] = Thunk;
    IoSetCancelRoutine(Irp, KspStreamThunkCancel);
    if (Irp->Cancel && IoSetCancelRoutine(Irp, NULL) != NULL)
    {
        IoFreeIrp(Child);
        ExFreePoolWithTag(Thunk, TAG_KSOBJECT_TAG);
        Irp->IoStatus.Status = STATUS_CANCELLED;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_PENDING;
    }

    IoCallDriver(DeviceObject, Child);
    return STATUS_PENDING;
}

/* Returns TRUE when the request is taken care of */
BOOLEAN
KspThunkDeviceControl(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    OUT PNTSTATUS Status)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    if (IoStack->MajorFunction != IRP_MJ_DEVICE_CONTROL ||
        (IoStack->Parameters.DeviceIoControl.IoControlCode != IOCTL_KS_READ_STREAM &&
         IoStack->Parameters.DeviceIoControl.IoControlCode != IOCTL_KS_WRITE_STREAM) ||
        Irp->AssociatedIrp.SystemBuffer ||
        !IoIs32bitProcess(Irp))
    {
        return FALSE;
    }

    *Status = KspThunkStream(DeviceObject, Irp);
    if (*Status != STATUS_PENDING)
    {
        Irp->IoStatus.Status = *Status;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }
    return TRUE;
}

#endif /* _WIN64 */
