/*
* PROJECT:     ReactOS Universal Audio Class Driver
* LICENSE:     GPL - See COPYING in the top level directory
* FILE:        drivers/usb/usbaudio/usbaudio.c
* PURPOSE:     USB Audio device driver.
* PROGRAMMERS:
*              Johannes Anderwald (johannes.anderwald@reactos.org)
*/

#include "usbaudio.h"

static KSDEVICE_DISPATCH KsDeviceDispatch = {
    USBAudioAddDevice,
    USBAudioPnPStart,
    NULL,
    USBAudioPnPQueryStop,
    USBAudioPnPCancelStop,
    USBAudioPnPStop,
    USBAudioPnPQueryRemove,
    USBAudioPnPCancelRemove,
    USBAudioPnPRemove,
    USBAudioPnPQueryCapabilities,
    USBAudioPnPSurpriseRemoval,
    USBAudioPnPQueryPower,
    USBAudioPnPSetPower
};

static KSDEVICE_DESCRIPTOR KsDeviceDescriptor = {
    &KsDeviceDispatch,
    0,
    NULL,
    0x100, //KSDEVICE_DESCRIPTOR_VERSION,
    0
};

NTSTATUS
SubmitUrbSync(
    IN PDEVICE_OBJECT DeviceObject,
    IN PURB Urb)
{
    PIRP Irp;
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    PIO_STACK_LOCATION IoStack;
    NTSTATUS Status;

    // init event
    KeInitializeEvent(&Event, NotificationEvent, FALSE);

    // build irp
    Irp = IoBuildDeviceIoControlRequest(IOCTL_INTERNAL_USB_SUBMIT_URB,
        DeviceObject,
        NULL,
        0,
        NULL,
        0,
        TRUE,
        &Event,
        &IoStatus);

    if (!Irp)
    {
        //
        // no memory
        //
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // get next stack location
    IoStack = IoGetNextIrpStackLocation(Irp);

    // store urb
    IoStack->Parameters.Others.Argument1 = Urb;

    // call driver
    Status = IoCallDriver(DeviceObject, Irp);

    // wait for the request to finish
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    // done
    return Status;
}

static
NTSTATUS
USBAudioSelectConfiguration(
    IN PKSDEVICE Device,
    IN PUSB_CONFIGURATION_DESCRIPTOR ConfigurationDescriptor)
{
    PDEVICE_EXTENSION DeviceExtension = Device->Context;
    PUSB_INTERFACE_DESCRIPTOR InterfaceDescriptor;
    PUSBD_INTERFACE_LIST_ENTRY InterfaceList;
    PURB Urb;
    NTSTATUS Status;
    ULONG Count = 0;
    UCHAR SubClass;

    /* alloc item for configuration request, the last entry stays empty */
    InterfaceList = AllocFunction(sizeof(USBD_INTERFACE_LIST_ENTRY) * (ConfigurationDescriptor->bNumInterfaces + 1));
    if (!InterfaceList)
    {
        /* insufficient resources*/
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* the first setting of a streaming interface has no bandwidth */
    for (SubClass = USB_AUDIO_SUBCLASS_CONTROL; SubClass <= USB_AUDIO_SUBCLASS_MIDI; SubClass++)
    {
        for (InterfaceDescriptor = UsbAudioNextInterface(ConfigurationDescriptor, ConfigurationDescriptor, SubClass);
             InterfaceDescriptor != NULL && Count < ConfigurationDescriptor->bNumInterfaces;
             InterfaceDescriptor = UsbAudioNextInterface(ConfigurationDescriptor, InterfaceDescriptor, SubClass))
        {
            if (InterfaceDescriptor->bAlternateSetting == 0)
                InterfaceList[Count++].InterfaceDescriptor = InterfaceDescriptor;
        }
    }

    /* build urb */
    Urb = USBD_CreateConfigurationRequestEx(ConfigurationDescriptor, InterfaceList);
    FreeFunction(InterfaceList);
    if (!Urb)
    {
        /* no memory */
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* submit configuration urb */
    Status = SubmitUrbSync(DeviceExtension->LowerDevice, Urb);
    if (NT_SUCCESS(Status))
    {
        /* store configuration handle */
        DeviceExtension->ConfigurationHandle = Urb->UrbSelectConfiguration.ConfigurationHandle;
    }

    ExFreePool(Urb);
    return Status;
}

/* Reads a descriptor that exists as long as the device */
static
NTSTATUS
USBAudioReadDescriptor(
    IN PKSDEVICE Device,
    IN UCHAR DescriptorType,
    IN ULONG Length,
    OUT PVOID *OutDescriptor)
{
    PDEVICE_EXTENSION DeviceExtension = Device->Context;
    PVOID Descriptor;
    NTSTATUS Status;
    PURB Urb;

    Descriptor = AllocDeviceItem(Device, Length);
    if (!Descriptor)
    {
        /* no memory */
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Urb = AllocFunction(sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST));
    if (!Urb)
    {
        /* no memory */
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* build descriptor request */
    UsbBuildGetDescriptorRequest(Urb, sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST), DescriptorType, 0, 0, Descriptor, NULL, Length, NULL);

    /* submit urb */
    Status = SubmitUrbSync(DeviceExtension->LowerDevice, Urb);
    if (NT_SUCCESS(Status) && Urb->UrbControlDescriptorRequest.TransferBufferLength < Length)
        Status = STATUS_DEVICE_DATA_ERROR;

    FreeFunction(Urb);
    *OutDescriptor = Descriptor;
    return Status;
}

NTSTATUS
NTAPI
USBAudioStartDevice(
    IN PKSDEVICE Device)
{
    PDEVICE_EXTENSION DeviceExtension = Device->Context;
    PUSB_CONFIGURATION_DESCRIPTOR ConfigurationDescriptor;
    NTSTATUS Status;
    ULONG Length;

    Status = USBAudioReadDescriptor(Device, USB_DEVICE_DESCRIPTOR_TYPE, sizeof(USB_DEVICE_DESCRIPTOR), (PVOID*)&DeviceExtension->DeviceDescriptor);
    if (!NT_SUCCESS(Status))
        return Status;

    /* The first part of the configuration has the length of all of it */
    Status = USBAudioReadDescriptor(Device, USB_CONFIGURATION_DESCRIPTOR_TYPE, sizeof(USB_CONFIGURATION_DESCRIPTOR), (PVOID*)&ConfigurationDescriptor);
    if (!NT_SUCCESS(Status))
        return Status;

    Length = ConfigurationDescriptor->wTotalLength;
    if (Length < sizeof(USB_CONFIGURATION_DESCRIPTOR))
        return STATUS_DEVICE_DATA_ERROR;

    Status = USBAudioReadDescriptor(Device, USB_CONFIGURATION_DESCRIPTOR_TYPE, Length, (PVOID*)&ConfigurationDescriptor);
    if (!NT_SUCCESS(Status))
        return Status;

    if (!UsbAudioCheckConfiguration(ConfigurationDescriptor, Length))
    {
        DPRINT1("The descriptors of the device are not those of a USB audio 1.0 device\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    DeviceExtension->ConfigurationDescriptor = ConfigurationDescriptor;
    return USBAudioSelectConfiguration(Device, ConfigurationDescriptor);
}


NTSTATUS
NTAPI
USBAudioAddDevice(
  _In_ PKSDEVICE Device)
{
    /* no op */
    DPRINT1("USBAudioAddDevice\n");
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
USBAudioPnPStart(
  _In_     PKSDEVICE         Device,
  _In_     PIRP              Irp,
  _In_opt_ PCM_RESOURCE_LIST TranslatedResourceList,
  _In_opt_ PCM_RESOURCE_LIST UntranslatedResourceList)
{
    NTSTATUS Status = STATUS_SUCCESS;
    PDEVICE_EXTENSION DeviceExtension;

    if (!Device->Started)
    {
        /* alloc context  */
        DeviceExtension = AllocDeviceItem(Device, sizeof(DEVICE_EXTENSION));
        if (DeviceExtension == NULL)
        {
             /* insufficient resources */
             return STATUS_INSUFFICIENT_RESOURCES;
        }

        /* init context */
        Device->Context = DeviceExtension;
        DeviceExtension->LowerDevice = Device->NextDeviceObject;

        InitializeListHead(&DeviceExtension->PinList);
        KeInitializeMutex(&DeviceExtension->PinListMutex, 0);

        /* init device*/
        Status = USBAudioStartDevice(Device);
        if (NT_SUCCESS(Status))
        {
            /* TODO retrieve interface */
            Status = USBAudioCreateFilterContext(Device);
        }
    }

    return Status;
}

NTSTATUS
NTAPI
USBAudioPnPQueryStop(
  _In_ PKSDEVICE Device,
  _In_ PIRP      Irp)
{
    /* no op */
    return STATUS_SUCCESS;
}

VOID
NTAPI
USBAudioPnPCancelStop(
  _In_ PKSDEVICE Device,
  _In_ PIRP      Irp)
{
    /* no op */
}

VOID
NTAPI
USBAudioPnPStop(
  _In_ PKSDEVICE Device,
  _In_ PIRP      Irp)
{
    /* this ends the transfers of a pin whose client did not stop it */
    if (Device->Context)
        USBAudioStopPins(Device->Context);
}

NTSTATUS
NTAPI
USBAudioPnPQueryRemove(
  _In_ PKSDEVICE Device,
  _In_ PIRP      Irp)
{
    /* no op */
    return STATUS_SUCCESS;
}


VOID
NTAPI
USBAudioPnPCancelRemove(
  _In_ PKSDEVICE Device,
  _In_ PIRP      Irp)
{
    /* no op */
}

VOID
NTAPI
USBAudioPnPRemove(
  _In_ PKSDEVICE Device,
  _In_ PIRP      Irp)
{
    /* this ends the transfers of a pin whose client did not stop it */
    if (Device->Context)
        USBAudioStopPins(Device->Context);
}

NTSTATUS
NTAPI
USBAudioPnPQueryCapabilities(
  _In_    PKSDEVICE            Device,
  _In_    PIRP                 Irp,
  _Inout_ PDEVICE_CAPABILITIES Capabilities)
{
    /* there is nothing to write back before the device is unplugged */
    Capabilities->SurpriseRemovalOK = TRUE;
    return STATUS_SUCCESS;
}

VOID
NTAPI
USBAudioPnPSurpriseRemoval(
  _In_ PKSDEVICE Device,
  _In_ PIRP      Irp)
{
    PDEVICE_EXTENSION DeviceExtension = Device->Context;

    if (DeviceExtension)
    {
        DeviceExtension->Removed = TRUE;
        USBAudioStopPins(DeviceExtension);
    }
}

NTSTATUS
NTAPI
USBAudioPnPQueryPower(
  _In_ PKSDEVICE          Device,
  _In_ PIRP               Irp,
  _In_ DEVICE_POWER_STATE DeviceTo,
  _In_ DEVICE_POWER_STATE DeviceFrom,
  _In_ SYSTEM_POWER_STATE SystemTo,
  _In_ SYSTEM_POWER_STATE SystemFrom,
  _In_ POWER_ACTION       Action)
{
    /* no op */
    return STATUS_SUCCESS;
}

VOID
NTAPI
USBAudioPnPSetPower(
  _In_ PKSDEVICE          Device,
  _In_ PIRP               Irp,
  _In_ DEVICE_POWER_STATE To,
  _In_ DEVICE_POWER_STATE From)
{
    /* TODO: select the interfaces of the open pins again when power returns */
}

NTSTATUS
NTAPI
DriverEntry(
    IN PDRIVER_OBJECT DriverObject,
    IN PUNICODE_STRING RegistryPath)
{
    NTSTATUS Status;

    // initialize driver
    Status = KsInitializeDriver(DriverObject, RegistryPath, &KsDeviceDescriptor);
    if (!NT_SUCCESS(Status))
    {
        // failed to initialize driver
        DPRINT1("Failed to initialize driver with %x\n", Status);
        return Status;
    }
    return Status;
}
