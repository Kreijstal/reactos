/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/wdm/audio/legacy/wdmaud/wow64.c
 * PURPOSE:         Requests of 32-bit programs: convert WDMAUD_DEVICE_INFO
 * COPYRIGHT:       Copyright 2026 The ReactOS Project
 */

#include "wdmaud.h"

#define NDEBUG
#include <debug.h>

#ifdef _WIN64

/* The structures of mmsystem.h are packed */
#include <pshpack1.h>

typedef struct
{
    DWORD cbStruct;
    DWORD dwDestination;
    DWORD dwSource;
    DWORD dwLineID;
    DWORD fdwLine;
    ULONG dwUser;
    UCHAR Rest[sizeof(MIXERLINEW) - FIELD_OFFSET(MIXERLINEW, dwComponentType)];
} MIXERLINEW32;

typedef struct
{
    DWORD cbStruct;
    DWORD dwLineID;
    DWORD dwControlID;
    DWORD cControls;
    DWORD cbmxctrl;
    ULONG pamxctrl;
} MIXERLINECONTROLSW32;

typedef struct
{
    DWORD cbStruct;
    DWORD dwControlID;
    DWORD cChannels;
    ULONG hwndOwner;
    DWORD cbDetails;
    ULONG paDetails;
} MIXERCONTROLDETAILS32;

#include <poppack.h>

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
} KSSTREAM_HEADER32;

typedef struct
{
    KSSTREAM_HEADER32 Header;
    SOUND_DEVICE_TYPE DeviceType;
    ULONG DeviceIndex;

    LONG hDevice;
    ULONG DeviceCount;
    ULONG Flags;

    union
    {
        MIXERCAPSW MixCaps;
        MIXERCONTROLDETAILS32 MixDetails;
        MIXERLINECONTROLSW32 MixControls;
        MIXERLINEW32 MixLine;
        WAVEFORMATEX WaveFormatEx;
        WAVEOUTCAPSW WaveOutCaps;
        AUXCAPSW AuxCaps;
        WAVEINCAPSW WaveInCaps;
        MIDIINCAPSW MidiInCaps;
        MIDIOUTCAPSW MidiOutCaps;
        ULONGLONG Position;
        struct
        {
            ULONG DeviceInterfaceString;
            ULONG DeviceInterfaceStringSize;
        } Interface;
        struct
        {
            LONG hMixer;
            ULONG NotificationType;
            ULONG Value;
        } MixerEvent;
        LONG hNotifyEvent;
    } u;
} WDMAUD_DEVICE_INFO32, *PWDMAUD_DEVICE_INFO32;

C_ASSERT(sizeof(WDMAUD_DEVICE_INFO32) == WDMAUD_DEVICE_INFO32_SIZE);

/*
 * The handle of a mixer is the address of its data, which does not fit.  A
 * 32-bit program gets the number of the handle in the client's list instead.
 */
static
LONG
MixerHandleTo32(
    IN PWDMAUD_DEVICE_EXTENSION DeviceExtension,
    IN PWDMAUD_CLIENT ClientInfo,
    IN HANDLE hMixer)
{
    LONG Result = 0;
    ULONG Index;

    if (!hMixer)
        return 0;

    KeWaitForSingleObject(&DeviceExtension->PinLock, Executive, KernelMode, FALSE, NULL);
    for (Index = 0; Index < ClientInfo->NumPins; Index++)
    {
        if (ClientInfo->hPins[Index].Type == MIXER_DEVICE_TYPE && ClientInfo->hPins[Index].Handle == hMixer)
        {
            Result = Index + 1;
            break;
        }
    }
    KeReleaseMutex(&DeviceExtension->PinLock, FALSE);
    return Result;
}

static
HANDLE
MixerHandleTo64(
    IN PWDMAUD_DEVICE_EXTENSION DeviceExtension,
    IN PWDMAUD_CLIENT ClientInfo,
    IN LONG hMixer)
{
    HANDLE Result = NULL;

    KeWaitForSingleObject(&DeviceExtension->PinLock, Executive, KernelMode, FALSE, NULL);
    if (hMixer > 0 && (ULONG)hMixer <= ClientInfo->NumPins && ClientInfo->hPins[hMixer - 1].Type == MIXER_DEVICE_TYPE)
        Result = ClientInfo->hPins[hMixer - 1].Handle;
    KeReleaseMutex(&DeviceExtension->PinLock, FALSE);
    return Result;
}

/* Everything in front of the union, except for a mixer's handle */
static
VOID
ThunkCommonIn(
    OUT PWDMAUD_DEVICE_INFO Info,
    IN PWDMAUD_DEVICE_INFO32 Info32)
{
    RtlZeroMemory(Info, sizeof(*Info));
    Info->Header.Size = sizeof(*Info);
    Info->Header.TypeSpecificFlags = Info32->Header.TypeSpecificFlags;
    Info->Header.PresentationTime = Info32->Header.PresentationTime;
    Info->Header.Duration = Info32->Header.Duration;
    Info->Header.FrameExtent = Info32->Header.FrameExtent;
    Info->Header.DataUsed = Info32->Header.DataUsed;
    Info->Header.Data = ULongToPtr(Info32->Header.Data);
    Info->Header.OptionsFlags = Info32->Header.OptionsFlags;
    Info->DeviceType = Info32->DeviceType;
    Info->DeviceIndex = Info32->DeviceIndex;
    Info->hDevice = LongToHandle(Info32->hDevice);
    Info->DeviceCount = Info32->DeviceCount;
    Info->Flags = Info32->Flags;
}

/*
 * Gives a control request of a 32-bit program a system buffer in the layout of
 * the driver. SetIrpIoStatus converts it back with WdmAudThunkControlOut.
 */
NTSTATUS
WdmAudThunkControlIn(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PWDMAUD_DEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;
    PWDMAUD_DEVICE_INFO32 Info32 = Irp->AssociatedIrp.SystemBuffer;
    PWDMAUD_DEVICE_INFO Info;

    if (IoStack->Parameters.DeviceIoControl.InputBufferLength < sizeof(*Info32))
        return STATUS_INVALID_PARAMETER;
    if (!IoStack->FileObject || !IoStack->FileObject->FsContext)
        return STATUS_UNSUCCESSFUL;

    Info = AllocateItem(NonPagedPool, sizeof(*Info));
    if (!Info)
        return STATUS_INSUFFICIENT_RESOURCES;

    ThunkCommonIn(Info, Info32);
    if (Info32->DeviceType == MIXER_DEVICE_TYPE)
        Info->hDevice = MixerHandleTo64(DeviceExtension, IoStack->FileObject->FsContext, Info32->hDevice);

    switch (IoStack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_GETLINEINFO:
            RtlCopyMemory(&Info->u.MixLine, &Info32->u.MixLine, FIELD_OFFSET(MIXERLINEW, dwUser));
            RtlCopyMemory(&Info->u.MixLine.dwComponentType, Info32->u.MixLine.Rest, sizeof(Info32->u.MixLine.Rest));
            Info->u.MixLine.cbStruct = Info32->u.MixLine.cbStruct == sizeof(MIXERLINEW32) ? sizeof(MIXERLINEW) : 0;
            Info->u.MixLine.dwUser = Info32->u.MixLine.dwUser;
            break;

        case IOCTL_GETLINECONTROLS:
            RtlCopyMemory(&Info->u.MixControls, &Info32->u.MixControls, FIELD_OFFSET(MIXERLINECONTROLSW, pamxctrl));
            Info->u.MixControls.cbStruct = Info32->u.MixControls.cbStruct == sizeof(MIXERLINECONTROLSW32) ? sizeof(MIXERLINECONTROLSW) : 0;
            Info->u.MixControls.pamxctrl = ULongToPtr(Info32->u.MixControls.pamxctrl);
            break;

        case IOCTL_GETCONTROLDETAILS:
        case IOCTL_SETCONTROLDETAILS:
            Info->u.MixDetails.cbStruct = Info32->u.MixDetails.cbStruct == sizeof(MIXERCONTROLDETAILS32) ? sizeof(MIXERCONTROLDETAILS) : 0;
            Info->u.MixDetails.dwControlID = Info32->u.MixDetails.dwControlID;
            Info->u.MixDetails.cChannels = Info32->u.MixDetails.cChannels;
            Info->u.MixDetails.hwndOwner = ULongToHandle(Info32->u.MixDetails.hwndOwner);
            Info->u.MixDetails.cbDetails = Info32->u.MixDetails.cbDetails;
            Info->u.MixDetails.paDetails = ULongToPtr(Info32->u.MixDetails.paDetails);
            break;

        case IOCTL_QUERYDEVICEINTERFACESTRING:
            Info->u.Interface.DeviceInterfaceString = ULongToPtr(Info32->u.Interface.DeviceInterfaceString);
            Info->u.Interface.DeviceInterfaceStringSize = Info32->u.Interface.DeviceInterfaceStringSize;
            break;

        case IOCTL_OPEN_WDMAUD:
            if (Info32->DeviceType == MIXER_DEVICE_TYPE)
            {
                Info->u.hNotifyEvent = LongToHandle(Info32->u.hNotifyEvent);
                break;
            }
            /* fall through */

        default:
            RtlCopyMemory(&Info->u, &Info32->u, sizeof(Info32->u));
            break;
    }

    Irp->Tail.Overlay.DriverContext[0] = Info32;
    Irp->AssociatedIrp.SystemBuffer = Info;
    return STATUS_SUCCESS;
}

/* Returns the number of bytes for the program */
ULONG
WdmAudThunkControlOut(
    IN PIRP Irp,
    IN ULONG Length)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PWDMAUD_DEVICE_EXTENSION DeviceExtension;
    PWDMAUD_DEVICE_INFO Info = Irp->AssociatedIrp.SystemBuffer;
    PWDMAUD_DEVICE_INFO32 Info32;
    PWDMAUD_CLIENT ClientInfo;

    if (IoStack->MajorFunction != IRP_MJ_DEVICE_CONTROL || !IoIs32bitProcess(Irp) ||
        !Irp->Tail.Overlay.DriverContext[0])
    {
        return Length;
    }

    Info32 = Irp->Tail.Overlay.DriverContext[0];
    Irp->Tail.Overlay.DriverContext[0] = NULL;
    Irp->AssociatedIrp.SystemBuffer = Info32;

    DeviceExtension = IoStack->DeviceObject->DeviceExtension;
    ClientInfo = IoStack->FileObject->FsContext;

    if (Info->DeviceType == MIXER_DEVICE_TYPE)
        Info32->hDevice = MixerHandleTo32(DeviceExtension, ClientInfo, Info->hDevice);
    else
        Info32->hDevice = HandleToLong(Info->hDevice);
    Info32->DeviceCount = Info->DeviceCount;
    Info32->Flags = Info->Flags;

    switch (IoStack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_GETLINEINFO:
            RtlCopyMemory(&Info32->u.MixLine.dwDestination,
                          &Info->u.MixLine.dwDestination,
                          FIELD_OFFSET(MIXERLINEW, dwUser) - FIELD_OFFSET(MIXERLINEW, dwDestination));
            RtlCopyMemory(Info32->u.MixLine.Rest, &Info->u.MixLine.dwComponentType, sizeof(Info32->u.MixLine.Rest));
            Info32->u.MixLine.dwUser = (ULONG)Info->u.MixLine.dwUser;
            break;

        case IOCTL_GETLINECONTROLS:
            Info32->u.MixControls.dwLineID = Info->u.MixControls.dwLineID;
            Info32->u.MixControls.dwControlID = Info->u.MixControls.dwControlID;
            Info32->u.MixControls.cControls = Info->u.MixControls.cControls;
            break;

        case IOCTL_GETCONTROLDETAILS:
        case IOCTL_SETCONTROLDETAILS:
            /* The details are in the program's buffer, nothing else is output */
            break;

        case IOCTL_QUERYDEVICEINTERFACESTRING:
            Info32->u.Interface.DeviceInterfaceStringSize = Info->u.Interface.DeviceInterfaceStringSize;
            break;

        case IOCTL_GET_MIXER_EVENT:
            Info32->u.MixerEvent.hMixer = MixerHandleTo32(DeviceExtension, ClientInfo, Info->u.MixerEvent.hMixer);
            Info32->u.MixerEvent.NotificationType = Info->u.MixerEvent.NotificationType;
            Info32->u.MixerEvent.Value = Info->u.MixerEvent.Value;
            break;

        case IOCTL_OPEN_WDMAUD:
            if (Info->DeviceType == MIXER_DEVICE_TYPE)
                break;
            /* fall through */

        default:
            RtlCopyMemory(&Info32->u, &Info->u, sizeof(Info32->u));
            break;
    }

    FreeItem(Info);
    return min(Length, sizeof(*Info32));
}

/*
 * Gives a read or write of a 32-bit program a captured header in the layout of
 * the driver, as KsProbeStreamIrp would make it. *Result is where the program's
 * structure is in system space.
 */
NTSTATUS
WdmAudThunkStreamIn(
    IN PIRP Irp,
    IN ULONG Length,
    OUT PVOID *Result)
{
    PWDMAUD_DEVICE_INFO32 Info32;
    PWDMAUD_DEVICE_INFO Info;

    if (Length < sizeof(*Info32))
        return STATUS_INVALID_PARAMETER;

    Info32 = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
    if (!Info32)
        return STATUS_INSUFFICIENT_RESOURCES;

    Info = AllocateItem(NonPagedPool, sizeof(*Info));
    if (!Info)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* The union is not used for streaming */
    ThunkCommonIn(Info, Info32);

    /* The I/O manager frees the buffer, and does not copy it */
    Irp->AssociatedIrp.SystemBuffer = Info;
    Irp->Flags |= IRP_BUFFERED_IO | IRP_DEALLOCATE_BUFFER;
    *Result = Info32;
    return STATUS_SUCCESS;
}

/* Tells the program about the data it got. Can be called at DISPATCH_LEVEL. */
VOID
WdmAudThunkReadOut(
    IN PKSSTREAM_HEADER Header,
    IN PVOID ProgramInfo)
{
    PWDMAUD_DEVICE_INFO32 Info32 = ProgramInfo;

    Info32->Header.TypeSpecificFlags = Header->TypeSpecificFlags;
    Info32->Header.PresentationTime = Header->PresentationTime;
    Info32->Header.Duration = Header->Duration;
    Info32->Header.DataUsed = Header->DataUsed;
    Info32->Header.OptionsFlags = Header->OptionsFlags;
}

#endif /* _WIN64 */
