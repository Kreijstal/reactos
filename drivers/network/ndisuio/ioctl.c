/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS NDIS User I/O driver
 * FILE:        ioctl.c
 * PURPOSE:     IOCTL handling
 * PROGRAMMERS: Cameron Gutman (cameron.gutman@reactos.org)
 */

#include "ndisuio.h"

//#define NDEBUG
#include <debug.h>

static
NTSTATUS
WaitForBind(PIRP Irp, PIO_STACK_LOCATION IrpSp)
{
    /* I've seen several code samples that use this IOCTL but there's
     * no official documentation on it. I'm just implementing it as a no-op
     * right now because I don't see any reason we need it. We handle an open
     * and bind just fine with IRP_MJ_CREATE and IOCTL_NDISUIO_OPEN_DEVICE */
    DPRINT("Wait for bind complete\n");

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;

    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return STATUS_SUCCESS;
}

static
NTSTATUS
QueryBinding(PIRP Irp, PIO_STACK_LOCATION IrpSp)
{
    PNDISUIO_ADAPTER_CONTEXT AdapterContext = NULL;
    PNDISUIO_QUERY_BINDING QueryBinding = Irp->AssociatedIrp.SystemBuffer;
    ULONG InputLength = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG OutputLength = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS Status;
    PLIST_ENTRY CurrentEntry;
    ULONG i;
    ULONG BytesCopied = 0;

    if (QueryBinding &&
        InputLength >= sizeof(NDISUIO_QUERY_BINDING) &&
        OutputLength >= sizeof(NDISUIO_QUERY_BINDING))
    {
        ExAcquireFastMutex(&GlobalAdapterListLock);
        i = 0;
        CurrentEntry = GlobalAdapterList.Flink;
        while (CurrentEntry != &GlobalAdapterList)
        {
            if (i == QueryBinding->BindingIndex)
            {
                AdapterContext = CONTAINING_RECORD(CurrentEntry, NDISUIO_ADAPTER_CONTEXT, ListEntry);
                /* Cannot fail, an adapter in the list is not being unbound yet */
                ExAcquireRundownProtection(&AdapterContext->Rundown);
                break;
            }
            i++;
            CurrentEntry = CurrentEntry->Flink;
        }
        ExReleaseFastMutex(&GlobalAdapterListLock);
        if (AdapterContext)
        {
            ULONG NameLength = AdapterContext->DeviceName.Length;
            ULONG DescrLength = AdapterContext->DeviceDesc.Length;
            ULONG Available = OutputLength - sizeof(NDISUIO_QUERY_BINDING);

            DPRINT("Query binding for index %d is adapter %wZ\n", i, &AdapterContext->DeviceName);

            /* Both strings are NUL-terminated in the output buffer so that
             * callers can treat them as C strings; the reported lengths do
             * not include the terminators. */
            if (NameLength + sizeof(WCHAR) + DescrLength + sizeof(WCHAR) <= Available)
            {
                PUCHAR StringArea = (PUCHAR)QueryBinding + sizeof(NDISUIO_QUERY_BINDING);

                /* Zero the string area so the terminators are already in place */
                RtlZeroMemory(StringArea,
                              NameLength + sizeof(WCHAR) + DescrLength + sizeof(WCHAR));

                QueryBinding->DeviceNameOffset = sizeof(NDISUIO_QUERY_BINDING);
                QueryBinding->DeviceNameLength = NameLength;
                RtlCopyMemory(StringArea,
                              AdapterContext->DeviceName.Buffer,
                              NameLength);

                QueryBinding->DeviceDescrOffset = QueryBinding->DeviceNameOffset +
                                                  NameLength + sizeof(WCHAR);
                QueryBinding->DeviceDescrLength = DescrLength;
                if (DescrLength != 0)
                {
                    RtlCopyMemory((PUCHAR)QueryBinding + QueryBinding->DeviceDescrOffset,
                                  AdapterContext->DeviceDesc.Buffer,
                                  DescrLength);
                }

                BytesCopied = sizeof(NDISUIO_QUERY_BINDING) +
                              NameLength + sizeof(WCHAR) + DescrLength + sizeof(WCHAR);

                /* Successful */
                Status = STATUS_SUCCESS;
            }
            else
            {
                /* Not enough buffer space */
                Status = STATUS_BUFFER_TOO_SMALL;
            }

            ReleaseAdapterContext(AdapterContext);
        }
        else
        {
            /* Invalid index */
            Status = STATUS_NO_MORE_ENTRIES;
        }
    }
    else
    {
        /* Invalid parameters */
        Status = STATUS_INVALID_PARAMETER;
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = BytesCopied;

    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

static
NTSTATUS
SetAdapterOid(PNDISUIO_ADAPTER_CONTEXT AdapterContext, PIRP Irp, PIO_STACK_LOCATION IrpSp)
{
    PNDISUIO_SET_OID SetOidRequest;
    NDISUIO_REQUEST Request;
    ULONG RequestLength;
    NDIS_STATUS Status;

    Irp->IoStatus.Information = 0;

    SetOidRequest = Irp->AssociatedIrp.SystemBuffer;
    RequestLength = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    if (SetOidRequest && RequestLength >= sizeof(NDIS_OID))
    {
        /* Setup the NDIS request */
        Request.Request.RequestType = NdisRequestSetInformation;
        Request.Request.DATA.SET_INFORMATION.Oid = SetOidRequest->Oid;
        Request.Request.DATA.SET_INFORMATION.InformationBufferLength = RequestLength - sizeof(NDIS_OID);
        if (Request.Request.DATA.SET_INFORMATION.InformationBufferLength != 0)
        {
            Request.Request.DATA.SET_INFORMATION.InformationBuffer = SetOidRequest->Data;
        }
        else
        {
            Request.Request.DATA.SET_INFORMATION.InformationBuffer = NULL;
        }
        Request.Request.DATA.SET_INFORMATION.BytesRead = 0;

        DPRINT("Setting OID 0x%x on adapter %wZ\n", SetOidRequest->Oid, &AdapterContext->DeviceName);

        /* Dispatch the request and wait for it */
        Status = SendAdapterRequest(AdapterContext, &Request);

        /* Return the bytes read */
        if (Status == NDIS_STATUS_INVALID_LENGTH ||
            Status == NDIS_STATUS_BUFFER_TOO_SHORT)
        {
            Status = STATUS_BUFFER_TOO_SMALL;
        }
        else if (Status == NDIS_STATUS_SUCCESS)
        {
            Irp->IoStatus.Information = sizeof(NDIS_OID) + Request.Request.DATA.SET_INFORMATION.BytesRead;
        }

        DPRINT("Final request status: 0x%x (%d)\n", Status, Irp->IoStatus.Information);
    }
    else
    {
        /* Bad parameters */
        Status = STATUS_INVALID_PARAMETER;
    }

    Irp->IoStatus.Status = Status;

    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

static
NTSTATUS
QueryAdapterOid(PNDISUIO_ADAPTER_CONTEXT AdapterContext, PIRP Irp, PIO_STACK_LOCATION IrpSp)
{
    PNDISUIO_QUERY_OID QueryOidRequest;
    NDISUIO_REQUEST Request;
    ULONG RequestLength;
    NDIS_STATUS Status;

    Irp->IoStatus.Information = 0;

    QueryOidRequest = Irp->AssociatedIrp.SystemBuffer;
    RequestLength = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    if (QueryOidRequest && RequestLength >= sizeof(NDIS_OID))
    {
        /* Setup the NDIS request */
        Request.Request.RequestType = NdisRequestQueryInformation;
        Request.Request.DATA.QUERY_INFORMATION.Oid = QueryOidRequest->Oid;
        Request.Request.DATA.QUERY_INFORMATION.InformationBufferLength = RequestLength - sizeof(NDIS_OID);
        if (Request.Request.DATA.QUERY_INFORMATION.InformationBufferLength != 0)
        {
            Request.Request.DATA.QUERY_INFORMATION.InformationBuffer = QueryOidRequest->Data;
        }
        else
        {
            Request.Request.DATA.QUERY_INFORMATION.InformationBuffer = NULL;
        }
        Request.Request.DATA.QUERY_INFORMATION.BytesWritten = 0;

        DPRINT("Querying OID 0x%x on adapter %wZ\n", QueryOidRequest->Oid, &AdapterContext->DeviceName);

        /* Dispatch the request and wait for it */
        Status = SendAdapterRequest(AdapterContext, &Request);

        if (Status == NDIS_STATUS_INVALID_LENGTH ||
            Status == NDIS_STATUS_BUFFER_TOO_SHORT ||
            Status == NDIS_STATUS_BUFFER_OVERFLOW)
        {
            /* Return the partial OID header so wlansvc can size its BSS retry. */
            Status = STATUS_BUFFER_OVERFLOW;
        }
        if (Status == NDIS_STATUS_SUCCESS || Status == STATUS_BUFFER_OVERFLOW)
        {
            ULONG Written = Request.Request.DATA.QUERY_INFORMATION.BytesWritten;
            ULONG OutputLength = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;
            if (Written <= Request.Request.DATA.QUERY_INFORMATION.InformationBufferLength &&
                OutputLength >= sizeof(NDIS_OID) + Written)
                Irp->IoStatus.Information = sizeof(NDIS_OID) + Written;
            else
                Status = STATUS_BUFFER_TOO_SMALL;
        }

        DPRINT("Final request status: 0x%x (%d)\n", Status, Irp->IoStatus.Information);
    }
    else
    {
        /* Bad parameters */
        Status = STATUS_INVALID_PARAMETER;
    }

    Irp->IoStatus.Status = Status;

    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

static
NTSTATUS
OpenDeviceReadWrite(PIRP Irp, PIO_STACK_LOCATION IrpSp)
{
    UNICODE_STRING DeviceName;
    ULONG NameLength;
    NTSTATUS Status;

    NameLength = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    if (NameLength != 0 && NameLength <= UNICODE_STRING_MAX_BYTES && NameLength % sizeof(WCHAR) == 0)
    {
        DeviceName.MaximumLength = DeviceName.Length = (USHORT)NameLength;
        DeviceName.Buffer = Irp->AssociatedIrp.SystemBuffer;

        /* The bound name is a counted string with no terminator, so
         * drop one the caller may have included before matching */
        if (DeviceName.Buffer[DeviceName.Length / sizeof(WCHAR) - 1] == UNICODE_NULL)
            DeviceName.Length -= sizeof(WCHAR);

        Status = OpenAdapterContext(IrpSp->FileObject->FsContext, &DeviceName);
    }
    else
    {
        /* Invalid device name */
        Status = STATUS_INVALID_PARAMETER;
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = 0;

    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

NTSTATUS
NTAPI
NduDispatchDeviceControl(PDEVICE_OBJECT DeviceObject,
                         PIRP Irp)
{
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    PNDISUIO_ADAPTER_CONTEXT AdapterContext;
    NTSTATUS Status;

    ASSERT(DeviceObject == GlobalDeviceObject);

    /* Handle those that need no adapter first */
    switch (IrpSp->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_NDISUIO_OPEN_DEVICE:
            return OpenDeviceReadWrite(Irp, IrpSp);

        case IOCTL_NDISUIO_BIND_WAIT:
            return WaitForBind(Irp, IrpSp);

        case IOCTL_NDISUIO_QUERY_BINDING:
            return QueryBinding(Irp, IrpSp);

        case IOCTL_NDISUIO_READ_PACKET_TIMEOUT:
            return NduDispatchRead(DeviceObject, Irp);
    }

    /* Fail if this file object has no adapter associated */
    AdapterContext = AcquireAdapterContext(IrpSp->FileObject);
    if (AdapterContext == NULL)
    {
        Irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);

        return STATUS_INVALID_PARAMETER;
    }

    switch (IrpSp->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_NDISUIO_SET_OID_VALUE:
            Status = SetAdapterOid(AdapterContext, Irp, IrpSp);
            break;

        case IOCTL_NDISUIO_QUERY_OID_VALUE:
            Status = QueryAdapterOid(AdapterContext, Irp, IrpSp);
            break;

        default:
            DPRINT1("Unimplemented control code 0x%X\n",
                    IrpSp->Parameters.DeviceIoControl.IoControlCode);
            Status = STATUS_NOT_IMPLEMENTED;
            Irp->IoStatus.Status = Status;
            Irp->IoStatus.Information = 0;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            break;
    }

    ReleaseAdapterContext(AdapterContext);

    return Status;
}
