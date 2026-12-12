/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included in the optional LiberNT bthmini connection module.
 */
#include <reactos/bthnotify.h>

#define AUTH_QUEUE_LENGTH 8
C_ASSERT(sizeof(BTHMINI_AUTH_REQUEST) <= BTH_AUTH_MAX_DATA);

typedef struct
{
    LIST_ENTRY Link;
    PKEVENT Event;
    ULONG Head;
    ULONG Count;
    BOOLEAN Closing;
    BTHMINI_AUTH_REQUEST Requests[AUTH_QUEUE_LENGTH];
} AUTH_FILE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AUTH_FILE, AuthGetFile)

static VOID
AuthDetach(PBTHMINI_AUTH_CONTEXT Owner, AUTH_FILE *File, BOOLEAN Closing)
{
    KIRQL Irql;
    PKEVENT Event;

    KeAcquireSpinLock(&Owner->Lock, &Irql);
    Event = File->Event;
    if (Closing)
        File->Closing = TRUE;
    if (Event)
    {
        RemoveEntryList(&File->Link);
        File->Event = NULL;
        File->Count = File->Head = 0;
        RtlZeroMemory(File->Requests, sizeof(File->Requests));
    }
    KeReleaseSpinLock(&Owner->Lock, Irql);
    if (Event)
        ObDereferenceObject(Event);
}

static VOID NTAPI
AuthCleanup(WDFFILEOBJECT File)
{
    AuthDetach(BthAuthGetContext(WdfFileObjectGetDevice(File)), AuthGetFile(File), TRUE);
}

static VOID
AuthPublish(WDFDEVICE Child, const BTHMINI_AUTH_REQUEST *Request)
{
    PBTHMINI_AUTH_CONTEXT Owner = BthAuthGetContext(Child);
    PLIST_ENTRY Link;
    KIRQL Irql;

    KeAcquireSpinLock(&Owner->Lock, &Irql);
    for (Link = Owner->Clients.Flink; Link != &Owner->Clients; Link = Link->Flink)
    {
        AUTH_FILE *File = CONTAINING_RECORD(Link, AUTH_FILE, Link);
        /* Bound slow readers and retain the most recent pairing prompts. */
        if (File->Count == AUTH_QUEUE_LENGTH)
        {
            File->Head = (File->Head + 1) % AUTH_QUEUE_LENGTH;
            File->Count--;
        }
        File->Requests[(File->Head + File->Count++) % AUTH_QUEUE_LENGTH] = *Request;
        KeSetEvent(File->Event, IO_NO_INCREMENT, FALSE);
    }
    KeReleaseSpinLock(&Owner->Lock, Irql);
}

static NTSTATUS
AuthSubscribe(PBTHMINI_AUTH_CONTEXT Owner, AUTH_FILE *File, WDFREQUEST Request)
{
    ULONGLONG *Value;
    PKEVENT Event;
    NTSTATUS Status;
    KIRQL Irql;

    Status = WdfRequestRetrieveInputBuffer(Request, sizeof(*Value), (PVOID *)&Value, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if (!*Value)
    {
        AuthDetach(Owner, File, FALSE);
        return STATUS_SUCCESS;
    }
    /* Resolve the supplied event only in the originating process. */
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    Status = ObReferenceObjectByHandle((HANDLE)(ULONG_PTR)*Value, EVENT_MODIFY_STATE,
                                       *ExEventObjectType, UserMode, (PVOID *)&Event, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    KeAcquireSpinLock(&Owner->Lock, &Irql);
    if (File->Closing || File->Event)
        Status = STATUS_INVALID_DEVICE_STATE;
    else
    {
        File->Event = Event;
        InsertTailList(&Owner->Clients, &File->Link);
    }
    KeReleaseSpinLock(&Owner->Lock, Irql);
    if (!NT_SUCCESS(Status))
        ObDereferenceObject(Event);
    return Status;
}

static VOID NTAPI
AuthInCallerContext(WDFDEVICE Device, WDFREQUEST Request)
{
    WDF_REQUEST_PARAMETERS Params;
    PBTHMINI_AUTH_CONTEXT Owner = BthAuthGetContext(Device);
    NTSTATUS Status;
    ULONG Code;
    WDFFILEOBJECT Object;
    AUTH_FILE *File;
    ULONG Bytes = 0;

    WDF_REQUEST_PARAMETERS_INIT(&Params);
    WdfRequestGetParameters(Request, &Params);
    Code = Params.Type == WdfRequestTypeDeviceControl ? Params.Parameters.DeviceIoControl.IoControlCode : 0;
    if (Code != IOCTL_BTH_AUTH_EVENT && Code != IOCTL_BTH_AUTH_NEXT)
    {
        Status = WdfDeviceEnqueueRequest(Device, Request);
        if (!NT_SUCCESS(Status))
            WdfRequestComplete(Request, Status);
        return;
    }
    Object = WdfRequestGetFileObject(Request);
    if (!Object)
    {
        WdfRequestComplete(Request, STATUS_INVALID_HANDLE);
        return;
    }
    File = AuthGetFile(Object);
    if (Code == IOCTL_BTH_AUTH_EVENT)
        Status = AuthSubscribe(Owner, File, Request);
    else
    {
        BTH_AUTH_EVENT *Result;
        KIRQL Irql;

        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*Result), (PVOID *)&Result, NULL);
        if (NT_SUCCESS(Status))
        {
            KeAcquireSpinLock(&Owner->Lock, &Irql);
            if (File->Event && File->Count)
            {
                Result->EventGuid = GUID_WINEBTH_AUTHENTICATION_REQUEST;
                Result->DataSize = sizeof(BTHMINI_AUTH_REQUEST);
                RtlCopyMemory(Result->Data, &File->Requests[File->Head], Result->DataSize);
                Bytes = FIELD_OFFSET(BTH_AUTH_EVENT, Data) + Result->DataSize;
                File->Head = (File->Head + 1) % AUTH_QUEUE_LENGTH;
                if (--File->Count)
                    KeSetEvent(File->Event, IO_NO_INCREMENT, FALSE);
            }
            KeReleaseSpinLock(&Owner->Lock, Irql);
        }
    }
    WdfRequestCompleteWithInformation(Request, Status, Bytes);
}

static VOID
AuthConfigure(PWDFDEVICE_INIT Init)
{
    WDF_FILEOBJECT_CONFIG Config;
    WDF_OBJECT_ATTRIBUTES Attributes;

    WDF_FILEOBJECT_CONFIG_INIT(&Config, NULL, NULL, AuthCleanup);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, AUTH_FILE);
    WdfDeviceInitSetFileObjectConfig(Init, &Config, &Attributes);
    WdfDeviceInitSetIoInCallerContextCallback(Init, AuthInCallerContext);
}
