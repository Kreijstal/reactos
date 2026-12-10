/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel-Mode Test Suite legacy resource claim and assignment test
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

/*
 * The tests claim I/O ports of the legacy GPIB range (0x2E0-0x2EF), which no
 * device of a PC or a virtual machine decodes.
 */
#define TEST_PORT_BASE      0x2E0
#define TEST_PORT_LENGTH    8

static UNICODE_STRING RegistryPath =
    RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\kmtest");

static
VOID
InitPortList(
    _Out_ PCM_RESOURCE_LIST List,
    _In_ ULONG Start,
    _In_ ULONG Length)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;

    RtlZeroMemory(List, sizeof(*List));
    List->Count = 1;
    List->List[0].InterfaceType = Isa;
    List->List[0].BusNumber = 0;
    List->List[0].PartialResourceList.Version = 1;
    List->List[0].PartialResourceList.Revision = 1;
    List->List[0].PartialResourceList.Count = 1;

    Descriptor = &List->List[0].PartialResourceList.PartialDescriptors[0];
    Descriptor->Type = CmResourceTypePort;
    Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
    Descriptor->Flags = CM_RESOURCE_PORT_IO | CM_RESOURCE_PORT_16_BIT_DECODE;
    Descriptor->u.Port.Start.QuadPart = Start;
    Descriptor->u.Port.Length = Length;
}

static
VOID
InitPortRequirement(
    _Out_ PIO_RESOURCE_DESCRIPTOR Descriptor,
    _In_ ULONG Minimum,
    _In_ ULONG Maximum,
    _In_ ULONG Length,
    _In_ ULONG Alignment)
{
    RtlZeroMemory(Descriptor, sizeof(*Descriptor));
    Descriptor->Option = 0;
    Descriptor->Type = CmResourceTypePort;
    Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
    Descriptor->Flags = CM_RESOURCE_PORT_IO | CM_RESOURCE_PORT_16_BIT_DECODE;
    Descriptor->u.Port.Length = Length;
    Descriptor->u.Port.Alignment = Alignment;
    Descriptor->u.Port.MinimumAddress.QuadPart = Minimum;
    Descriptor->u.Port.MaximumAddress.QuadPart = Maximum;
}

/* A requirements list of Count alternative lists of one port descriptor each */
static
PIO_RESOURCE_REQUIREMENTS_LIST
AllocatePortRequirements(
    _In_ ULONG Count)
{
    PIO_RESOURCE_REQUIREMENTS_LIST Requirements;
    PIO_RESOURCE_LIST List;
    ULONG Size;
    ULONG i;

    Size = FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List) + Count * sizeof(IO_RESOURCE_LIST);
    Requirements = ExAllocatePoolZero(PagedPool, Size, 'RseR');
    if (!Requirements)
        return NULL;

    Requirements->ListSize = Size;
    Requirements->InterfaceType = Isa;
    Requirements->BusNumber = 0;
    Requirements->AlternativeLists = Count;

    List = &Requirements->List[0];
    for (i = 0; i < Count; i++)
    {
        List[i].Version = 1;
        List[i].Revision = 1;
        List[i].Count = 1;
    }

    return Requirements;
}

/* Returns the start of the single port an assignment holds, or 0 */
static
ULONG
GetAssignedPort(
    _In_opt_ PCM_RESOURCE_LIST Assigned)
{
    PCM_PARTIAL_RESOURCE_LIST Partial;
    ULONG i;

    if (!Assigned || Assigned->Count != 1)
        return 0;

    Partial = &Assigned->List[0].PartialResourceList;
    for (i = 0; i < Partial->Count; i++)
    {
        if (Partial->PartialDescriptors[i].Type == CmResourceTypePort)
            return Partial->PartialDescriptors[i].u.Port.Start.LowPart;
    }

    return 0;
}

static
VOID
ReleaseDeviceClaim(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    BOOLEAN Conflict = TRUE;
    NTSTATUS Status;

    Status = IoReportResourceForDetection(KmtDriverObject, NULL, 0,
                                          DeviceObject, NULL, 0,
                                          &Conflict);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_bool(Conflict, FALSE);
}

static
VOID
ReleaseDriverClaim(VOID)
{
    BOOLEAN Conflict = TRUE;
    NTSTATUS Status;

    Status = IoReportResourceForDetection(KmtDriverObject, NULL, 0,
                                          NULL, NULL, 0,
                                          &Conflict);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_bool(Conflict, FALSE);
}

/*
 * Behaviour as documented for IoReportResourceForDetection and
 * IoAssignResources: a claim conflicts with the claim of another owner, and
 * IoAssignResources picks the first alternative, and the first place in a
 * flexible range, that does not conflict. Not verified on real Windows yet.
 */
static
VOID
TestLegacyClaims(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    CM_RESOURCE_LIST DriverList, DeviceList;
    PIO_RESOURCE_REQUIREMENTS_LIST Requirements;
    PCM_RESOURCE_LIST Assigned;
    BOOLEAN Conflict;
    NTSTATUS Status;

    /* The driver claims the first eight ports */
    InitPortList(&DriverList, TEST_PORT_BASE, TEST_PORT_LENGTH);
    Conflict = TRUE;
    Status = IoReportResourceForDetection(KmtDriverObject, &DriverList, sizeof(DriverList),
                                          NULL, NULL, 0,
                                          &Conflict);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_bool(Conflict, FALSE);
    if (!NT_SUCCESS(Status))
        return;

    /* Another owner, the device, cannot claim ports that overlap them */
    InitPortList(&DeviceList, TEST_PORT_BASE + 4, TEST_PORT_LENGTH);
    Conflict = FALSE;
    Status = IoReportResourceForDetection(KmtDriverObject, NULL, 0,
                                          DeviceObject, &DeviceList, sizeof(DeviceList),
                                          &Conflict);
    ok_eq_hex(Status, STATUS_CONFLICTING_ADDRESSES);
    ok_eq_bool(Conflict, TRUE);
    if (NT_SUCCESS(Status))
        ReleaseDeviceClaim(DeviceObject);

    /* But it can claim the eight that follow */
    InitPortList(&DeviceList, TEST_PORT_BASE + TEST_PORT_LENGTH, TEST_PORT_LENGTH);
    Conflict = TRUE;
    Status = IoReportResourceForDetection(KmtDriverObject, NULL, 0,
                                          DeviceObject, &DeviceList, sizeof(DeviceList),
                                          &Conflict);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_bool(Conflict, FALSE);
    if (NT_SUCCESS(Status))
        ReleaseDeviceClaim(DeviceObject);

    /* An alternative that conflicts is passed over for the next one */
    Requirements = AllocatePortRequirements(2);
    ok(Requirements != NULL, "No requirements list\n");
    if (Requirements)
    {
        InitPortRequirement(&Requirements->List[0].Descriptors[0],
                            TEST_PORT_BASE,
                            TEST_PORT_BASE + TEST_PORT_LENGTH - 1,
                            TEST_PORT_LENGTH,
                            1);
        InitPortRequirement(&Requirements->List[1].Descriptors[0],
                            TEST_PORT_BASE + TEST_PORT_LENGTH,
                            TEST_PORT_BASE + 2 * TEST_PORT_LENGTH - 1,
                            TEST_PORT_LENGTH,
                            1);

        Assigned = NULL;
        Status = IoAssignResources(&RegistryPath, NULL, KmtDriverObject, DeviceObject,
                                   Requirements, &Assigned);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok_eq_hex(GetAssignedPort(Assigned), TEST_PORT_BASE + TEST_PORT_LENGTH);
        if (Assigned)
            ExFreePool(Assigned);
        if (NT_SUCCESS(Status))
            ReleaseDeviceClaim(DeviceObject);

        ExFreePoolWithTag(Requirements, 'RseR');
    }

    /* A flexible range is assigned past the part another owner holds */
    Requirements = AllocatePortRequirements(1);
    ok(Requirements != NULL, "No requirements list\n");
    if (Requirements)
    {
        InitPortRequirement(&Requirements->List[0].Descriptors[0],
                            TEST_PORT_BASE,
                            TEST_PORT_BASE + 2 * TEST_PORT_LENGTH - 1,
                            TEST_PORT_LENGTH,
                            TEST_PORT_LENGTH);

        Assigned = NULL;
        Status = IoAssignResources(&RegistryPath, NULL, KmtDriverObject, DeviceObject,
                                   Requirements, &Assigned);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok_eq_hex(GetAssignedPort(Assigned), TEST_PORT_BASE + TEST_PORT_LENGTH);
        if (Assigned)
            ExFreePool(Assigned);
        if (NT_SUCCESS(Status))
            ReleaseDeviceClaim(DeviceObject);

        /* Only the part another owner holds is left: nothing fits */
        InitPortRequirement(&Requirements->List[0].Descriptors[0],
                            TEST_PORT_BASE,
                            TEST_PORT_BASE + TEST_PORT_LENGTH - 1,
                            TEST_PORT_LENGTH,
                            1);
        Assigned = (PCM_RESOURCE_LIST)(ULONG_PTR)0x55555555;
        Status = IoAssignResources(&RegistryPath, NULL, KmtDriverObject, DeviceObject,
                                   Requirements, &Assigned);
        ok(!NT_SUCCESS(Status), "IoAssignResources returned 0x%lx\n", Status);
        if (NT_SUCCESS(Status))
        {
            if (Assigned)
                ExFreePool(Assigned);
            ReleaseDeviceClaim(DeviceObject);
        }

        /* Once the driver lets its ports go, the device gets them */
        ReleaseDriverClaim();
        Assigned = NULL;
        Status = IoAssignResources(&RegistryPath, NULL, KmtDriverObject, DeviceObject,
                                   Requirements, &Assigned);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok_eq_hex(GetAssignedPort(Assigned), TEST_PORT_BASE);
        if (Assigned)
            ExFreePool(Assigned);
        if (NT_SUCCESS(Status))
            ReleaseDeviceClaim(DeviceObject);

        ExFreePoolWithTag(Requirements, 'RseR');
        return;
    }

    ReleaseDriverClaim();
}

START_TEST(IoResource)
{
    PDEVICE_OBJECT DeviceObject;
    NTSTATUS Status;

    Status = IoCreateDevice(KmtDriverObject, 0, NULL, FILE_DEVICE_UNKNOWN,
                            0, FALSE, &DeviceObject);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "No device object\n"))
        return;

    TestLegacyClaims(DeviceObject);

    IoDeleteDevice(DeviceObject);
}
