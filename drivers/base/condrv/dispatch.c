/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Console Driver
 * FILE:            drivers/base/condrv/dispatch.c
 * PURPOSE:         Console Driver - Dispatching interface
 * PROGRAMMERS:     Hermes Belusca-Maito (hermes.belusca@sfr.fr)
 */

/* INCLUDES *******************************************************************/

#if DLL_EXPORT_VERSION >= 0x0A00
#include <ntddk.h>
#endif
#include "condrv.h"

#define NDEBUG
#include <debug.h>

/* FUNCTIONS ******************************************************************/

NTSTATUS NTAPI
CompleteRequest(IN PIRP      Irp,
                IN NTSTATUS  Status,
                IN ULONG_PTR Information)
{
    Irp->IoStatus.Status      = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

#if DLL_EXPORT_VERSION >= 0x0A00
#include <condrv/pty.h>

/* A server and its relative Reference opens share this session. A file
 * object owns one reference, regardless of how many handles point to it. */
typedef struct _PTY_SESSION
{
    LONG RefCount;
    LONG HostPid;
} PTY_SESSION;

static NTSTATUS
OpenPty(PDEVICE_OBJECT Device, PFILE_OBJECT File)
{
    static const UNICODE_STRING Server = RTL_CONSTANT_STRING(L"\\Server");
    static const UNICODE_STRING Reference = RTL_CONSTANT_STRING(L"\\Reference");
    static const UNICODE_STRING Relative = RTL_CONSTANT_STRING(L"Reference");
    PFILE_OBJECT Parent = File->RelatedFileObject;
    PTY_SESSION *Session;

    if (!Parent)
    {
        if (!RtlEqualUnicodeString(&File->FileName, &Server, TRUE))
            return STATUS_OBJECT_NAME_NOT_FOUND;
        Session = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Session), CONDRV_CONS_TAG);
        if (!Session) return STATUS_INSUFFICIENT_RESOURCES;
        Session->RefCount = 1;
        Session->HostPid = 0;
        File->FsContext2 = File; /* Only a server may register the host. */
    }
    else
    {
        if (Parent->DeviceObject != Device || Parent->FsContext2 != Parent ||
            (!RtlEqualUnicodeString(&File->FileName, &Reference, TRUE) &&
             !RtlEqualUnicodeString(&File->FileName, &Relative, TRUE)))
            return STATUS_OBJECT_NAME_NOT_FOUND;
        Session = Parent->FsContext;
        InterlockedIncrement(&Session->RefCount);
    }
    File->FsContext = Session;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
ConDrvDispatch(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT File = Stack->FileObject;
    PTY_SESSION *Session = File ? File->FsContext : NULL;
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR Information = 0;

    switch (Stack->MajorFunction)
    {
        case IRP_MJ_CREATE:
            Status = OpenPty(Device, File);
            if (NT_SUCCESS(Status)) Information = FILE_OPENED;
            break;
        case IRP_MJ_CLEANUP:
            if (Session && File->FsContext2 == File)
                InterlockedExchange(&Session->HostPid, -1);
            Status = STATUS_SUCCESS;
            break;
        case IRP_MJ_CLOSE:
            if (Session && !InterlockedDecrement(&Session->RefCount))
                ExFreePoolWithTag(Session, CONDRV_CONS_TAG);
            Status = STATUS_SUCCESS;
            break;
        case IRP_MJ_DEVICE_CONTROL:
            if (!Session) break;
            switch (Stack->Parameters.DeviceIoControl.IoControlCode)
            {
                case IOCTL_CONDRV_BIND_HOST:
                    if (File->FsContext2 != File) break;
                    Status = InterlockedCompareExchange(&Session->HostPid,
                                                        HandleToLong(PsGetCurrentProcessId()), 0)
                             ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
                    break;
                case IOCTL_CONDRV_GET_HOST:
                case IOCTL_CONDRV_HAS_REFERENCE:
                    if ((File->FsContext2 == File) !=
                        (Stack->Parameters.DeviceIoControl.IoControlCode == IOCTL_CONDRV_HAS_REFERENCE))
                        break;
                    if (Stack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(ULONG))
                    {
                        Status = STATUS_BUFFER_TOO_SMALL;
                        break;
                    }
                    if (File->FsContext2 == File)
                        *(PULONG)Irp->AssociatedIrp.SystemBuffer =
                            InterlockedCompareExchange(&Session->RefCount, 0, 0) > 1;
                    else
                        *(PULONG)Irp->AssociatedIrp.SystemBuffer =
                            InterlockedCompareExchange(&Session->HostPid, 0, 0);
                    Information = sizeof(ULONG);
                    Status = STATUS_SUCCESS;
                    break;
            }
            break;
    }
    return CompleteRequest(Irp, Status, Information);
}
#else
NTSTATUS NTAPI
ConDrvDispatch(IN PDEVICE_OBJECT DeviceObject, IN PIRP Irp)
{
#define HANDLE_CTRL_CODE(Code)  \
    case Code :                 \
    {                           \
        DPRINT1("ConDrv: " #Code ", stack->FileObject = 0x%p\n", stack->FileObject);        \
        if (stack->FileObject)                                                              \
        {                                                                                   \
            DPRINT1("stack->FileObject->FileName = %wZ\n", &stack->FileObject->FileName);   \
        }                                                                                   \
        break;                                                                              \
    }

    PIO_STACK_LOCATION stack    = IoGetCurrentIrpStackLocation(Irp);
    // ULONG              ctrlCode = stack->Parameters.DeviceIoControl.IoControlCode;
    ULONG MajorFunction         = stack->MajorFunction;

    /* Just display all the IRP codes for now... */
    switch (MajorFunction)
    {
        HANDLE_CTRL_CODE(IRP_MJ_CREATE);
        HANDLE_CTRL_CODE(IRP_MJ_CREATE_NAMED_PIPE);
        HANDLE_CTRL_CODE(IRP_MJ_CLOSE);
        HANDLE_CTRL_CODE(IRP_MJ_READ);
        HANDLE_CTRL_CODE(IRP_MJ_WRITE);
        HANDLE_CTRL_CODE(IRP_MJ_QUERY_INFORMATION);
        HANDLE_CTRL_CODE(IRP_MJ_SET_INFORMATION);
        HANDLE_CTRL_CODE(IRP_MJ_QUERY_EA);
        HANDLE_CTRL_CODE(IRP_MJ_SET_EA);
        HANDLE_CTRL_CODE(IRP_MJ_FLUSH_BUFFERS);
        HANDLE_CTRL_CODE(IRP_MJ_QUERY_VOLUME_INFORMATION);
        HANDLE_CTRL_CODE(IRP_MJ_SET_VOLUME_INFORMATION);
        HANDLE_CTRL_CODE(IRP_MJ_DIRECTORY_CONTROL);
        HANDLE_CTRL_CODE(IRP_MJ_FILE_SYSTEM_CONTROL);
        HANDLE_CTRL_CODE(IRP_MJ_DEVICE_CONTROL);
        HANDLE_CTRL_CODE(IRP_MJ_INTERNAL_DEVICE_CONTROL);
        HANDLE_CTRL_CODE(IRP_MJ_SHUTDOWN);
        HANDLE_CTRL_CODE(IRP_MJ_LOCK_CONTROL);
        HANDLE_CTRL_CODE(IRP_MJ_CLEANUP);
        HANDLE_CTRL_CODE(IRP_MJ_CREATE_MAILSLOT);
        HANDLE_CTRL_CODE(IRP_MJ_QUERY_SECURITY);
        HANDLE_CTRL_CODE(IRP_MJ_SET_SECURITY);
        HANDLE_CTRL_CODE(IRP_MJ_POWER);
        HANDLE_CTRL_CODE(IRP_MJ_SYSTEM_CONTROL);
        HANDLE_CTRL_CODE(IRP_MJ_DEVICE_CHANGE);
        HANDLE_CTRL_CODE(IRP_MJ_QUERY_QUOTA);
        HANDLE_CTRL_CODE(IRP_MJ_SET_QUOTA);
        HANDLE_CTRL_CODE(IRP_MJ_PNP);
        // case IRP_MJ_PNP_POWER:
        // case IRP_MJ_MAXIMUM_FUNCTION:

        default:
        {
            DPRINT1("Unknown Major %lu\n", MajorFunction);
            break;
        }
    }

    return CompleteRequest(Irp, STATUS_SUCCESS, 0);
}

#endif

/* EOF */
