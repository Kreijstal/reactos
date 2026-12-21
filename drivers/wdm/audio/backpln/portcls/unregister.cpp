/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/wdm/audio/backpln/portcls/unregister.cpp
 * PURPOSE:         Unregisters a subdevice
 * PROGRAMMER:      Johannes Anderwald
 */

#include "private.hpp"

#define NDEBUG
#include <debug.h>

class CUnregisterSubdevice : public CUnknownImpl<IUnregisterSubdevice>
{
public:
    STDMETHODIMP QueryInterface( REFIID InterfaceId, PVOID* Interface);

    IMP_IUnregisterSubdevice;

    CUnregisterSubdevice(IUnknown * OuterUnknown) {}
    virtual ~CUnregisterSubdevice(){}

};

NTSTATUS
NTAPI
CUnregisterSubdevice::QueryInterface(
    IN  REFIID refiid,
    OUT PVOID* Output)
{
    UNICODE_STRING GuidString;

    if (IsEqualGUIDAligned(refiid, IID_IUnregisterSubdevice) ||
        IsEqualGUIDAligned(refiid, IID_IUnknown))
    {
        *Output = PVOID(PUNREGISTERSUBDEVICE(this));
        PUNKNOWN(*Output)->AddRef();
        return STATUS_SUCCESS;
    }

    if (RtlStringFromGUID(refiid, &GuidString) == STATUS_SUCCESS)
    {
        DPRINT1("IPortWaveCyclic_fnQueryInterface no interface!!! iface %S\n", GuidString.Buffer);
        RtlFreeUnicodeString(&GuidString);
    }

    return STATUS_UNSUCCESSFUL;
}

NTSTATUS
NTAPI
CUnregisterSubdevice::UnregisterSubdevice(
    IN PDEVICE_OBJECT  DeviceObject,
    IN PUNKNOWN  Unknown)
{
    ISubdevice *SubDevice;
    NTSTATUS Status;

    PC_ASSERT_IRQL_EQUAL(PASSIVE_LEVEL);
    if (!DeviceObject || !Unknown)
        return STATUS_INVALID_PARAMETER;

    Status = Unknown->QueryInterface(IID_ISubdevice, (LPVOID*)&SubDevice);
    if (!NT_SUCCESS(Status))
        return STATUS_INVALID_PARAMETER;

    Status = PcDetachSubdevices(DeviceObject, SubDevice);
    SubDevice->Release();
    return Status;
}

// An explicit unregister matches the port by identity. Stop and failed
// starts detach all ports, including a partially registered adapter.
NTSTATUS
PcDetachSubdevices(PDEVICE_OBJECT DeviceObject, ISubdevice *Match)
{
    PPCLASS_DEVICE_EXTENSION Ext = (PPCLASS_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    NTSTATUS Status = Match ? STATUS_NOT_FOUND : STATUS_SUCCESS;

    for (ULONG Index = 0; Index < Ext->MaxSubDevices; ++Index)
    {
        PKSOBJECT_CREATE_ITEM Item = &Ext->CreateItems[Index];
        PSUBDEVICE_DESCRIPTOR Descriptor;
        ISubdevice *Port;

        KeWaitForSingleObject(&Ext->CreateLock, Executive, KernelMode, FALSE, NULL);
        Port = (ISubdevice*)Item->Context;
        if (Item->Create != PcCreateItemDispatch || !Port || (Match && Port != Match))
        {
            KeReleaseMutex(&Ext->CreateLock, FALSE);
            continue;
        }
        Item->Create = NULL;
        Item->Context = NULL;
        RtlInitUnicodeString(&Item->ObjectClass, NULL);
        KeReleaseMutex(&Ext->CreateLock, FALSE);

        // Disable the links outside the lock. A notification can open an
        // interface synchronously, including another port on this adapter.
        Status = Port->GetDescriptor(&Descriptor);
        if (NT_SUCCESS(Status))
        {
            while (!IsListEmpty(&Descriptor->SymbolicLinkList))
            {
                PLIST_ENTRY Entry = RemoveHeadList(&Descriptor->SymbolicLinkList);
                PSYMBOLICLINK_ENTRY Link = CONTAINING_RECORD(Entry, SYMBOLICLINK_ENTRY, Entry);

                IoSetDeviceInterfaceState(&Link->SymbolicLink, FALSE);
                RtlFreeUnicodeString(&Link->SymbolicLink);
                FreeItem(Link, TAG_PORTCLASS);
            }
        }
        Port->Release();
        if (Match)
            break;
    }
    return Status;
}

NTSTATUS
NTAPI
NewIUnregisterSubdevice(
    OUT PUNREGISTERSUBDEVICE *OutDevice)
{
    NTSTATUS Status;
    CUnregisterSubdevice * This = new(NonPagedPool, TAG_PORTCLASS) CUnregisterSubdevice(NULL);
    if (!This)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = This->QueryInterface(IID_IUnregisterSubdevice, (PVOID*)OutDevice);
    if (!NT_SUCCESS(Status))
    {
        delete This;
        return Status;
    }

    *OutDevice = (PUNREGISTERSUBDEVICE)This;
    return Status;
}
