/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Queries of devices that are being removed, kernel-mode part
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>

/* Set by the user-mode part, see IoRemoveQuery_user.c */
#define HARDWARE_ID L"KmtRemoveQueryHeld"

NTSYSAPI
NTSTATUS
NTAPI
ObReferenceObjectByName(
    _In_ PUNICODE_STRING ObjectName,
    _In_ ULONG Attributes,
    _In_opt_ PACCESS_STATE PassedAccessState,
    _In_opt_ ACCESS_MASK DesiredAccess,
    _In_ POBJECT_TYPE ObjectType,
    _In_ KPROCESSOR_MODE AccessMode,
    _Inout_opt_ PVOID ParseContext,
    _Out_ PVOID *Object);

extern POBJECT_TYPE NTSYSAPI IoDriverObjectType;

static PDEVICE_OBJECT HeldPdo;

/* Takes a reference on the PDO of the test device, a device of the root bus */
START_TEST(IoRemoveQueryHold)
{
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\PnpManager");
    PDEVICE_OBJECT *Devices;
    PDRIVER_OBJECT DriverObject;
    WCHAR HardwareId[64];
    ULONG Count = 0, Length, i;
    NTSTATUS Status;

    Status = ObReferenceObjectByName(&DriverName, OBJ_CASE_INSENSITIVE, NULL, 0,
                                     IoDriverObjectType, KernelMode, NULL, (PVOID *)&DriverObject);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    IoEnumerateDeviceObjectList(DriverObject, NULL, 0, &Count);
    /* Others may come meanwhile */
    Count += 16;
    Devices = ExAllocatePoolWithTag(NonPagedPool, Count * sizeof(*Devices), 'QRmK');
    ok(Devices != NULL, "No memory\n");
    if (Devices != NULL)
    {
        Status = IoEnumerateDeviceObjectList(DriverObject, Devices, Count * sizeof(*Devices), &Count);
        ok_eq_hex(Status, STATUS_SUCCESS);
        for (i = 0; NT_SUCCESS(Status) && i < Count; i++)
        {
            if (HeldPdo == NULL &&
                (Devices[i]->Flags & DO_BUS_ENUMERATED_DEVICE) &&
                NT_SUCCESS(IoGetDeviceProperty(Devices[i], DevicePropertyHardwareID,
                                               sizeof(HardwareId), HardwareId, &Length)) &&
                !_wcsicmp(HardwareId, HARDWARE_ID))
            {
                HeldPdo = Devices[i];
            }
            else
            {
                ObDereferenceObject(Devices[i]);
            }
        }
        ExFreePoolWithTag(Devices, 'QRmK');
    }
    ok(HeldPdo != NULL, "The test device was not found\n");
    ObDereferenceObject(DriverObject);
}

START_TEST(IoRemoveQueryRelease)
{
    if (skip(HeldPdo != NULL, "No device\n"))
        return;
    ObDereferenceObject(HeldPdo);
    HeldPdo = NULL;
}
