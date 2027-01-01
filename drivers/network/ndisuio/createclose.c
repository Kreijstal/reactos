/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS NDIS User I/O driver
 * FILE:        createclose.c
 * PURPOSE:     IRP_MJ_CREATE, IRP_MJ_CLEANUP and IRP_MJ_CLOSE handling
 * PROGRAMMERS: Cameron Gutman (cameron.gutman@reactos.org)
 */

#include "ndisuio.h"

//#define NDEBUG
#include <debug.h>

NTSTATUS
NTAPI
NduDispatchCreate(PDEVICE_OBJECT DeviceObject,
                  PIRP Irp)
{
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    PNDISUIO_OPEN_ENTRY OpenEntry;
    NTSTATUS Status;

    ASSERT(DeviceObject == GlobalDeviceObject);

    DPRINT("Created file object 0x%p\n", IrpSp->FileObject);

    /* It gets its adapter during IOCTL_NDISUIO_OPEN_DEVICE */
    OpenEntry = ExAllocatePool(NonPagedPool, sizeof(*OpenEntry));
    if (OpenEntry)
    {
        OpenEntry->AdapterContext = NULL;
        IrpSp->FileObject->FsContext = OpenEntry;
        IrpSp->FileObject->FsContext2 = NULL;

        Irp->IoStatus.Information = FILE_OPENED;
        Status = STATUS_SUCCESS;
    }
    else
    {
        Irp->IoStatus.Information = 0;
        Status = STATUS_INSUFFICIENT_RESOURCES;
    }

    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

NTSTATUS
NTAPI
NduDispatchCleanup(PDEVICE_OBJECT DeviceObject,
                   PIRP Irp)
{
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);

    ASSERT(DeviceObject == GlobalDeviceObject);

    /* The last handle is closed: give the adapter back and end the reads,
     * which would keep the file object otherwise */
    CloseAdapterContext(IrpSp->FileObject->FsContext);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NduDispatchClose(PDEVICE_OBJECT DeviceObject,
                 PIRP Irp)
{
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    PNDISUIO_OPEN_ENTRY OpenEntry = IrpSp->FileObject->FsContext;

    ASSERT(DeviceObject == GlobalDeviceObject);

    DPRINT("Closing file object 0x%p\n", IrpSp->FileObject);

    /* A request that was on its way during the cleanup may have opened an
     * adapter after it */
    CloseAdapterContext(OpenEntry);

    IrpSp->FileObject->FsContext = NULL;
    ExFreePool(OpenEntry);

    /* Completed */
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    /* Return success */
    return STATUS_SUCCESS;
}
