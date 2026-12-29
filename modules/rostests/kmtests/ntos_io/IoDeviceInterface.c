/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for Device Interface functions
 * COPYRIGHT:   Copyright 2011 Filip Navara <xnavara@volny.cz>
 *              Copyright 2011-2015 Thomas Faber <thomas.faber@reactos.org>
 *              Copyright 2021 Mark Jansen <mark.jansen@reactos.org>
 *              Copyright 2021-2024 Oleg Dubinskiy <oleg.dubinskiy@reactos.org>
 */

/* TODO: Add IoRegisterDeviceInterface testcase */

#include <kmt_test.h>
#include <poclass.h>

#define NDEBUG
#include <debug.h>

/* Predefined GUIDs are required for IoGetDeviceInterfaceAlias and IoOpenDeviceInterfaceRegistryKey.
 * Only they can provide the aliases and the needed subkeys, unlike manually declared test GUIDs.
 * Since IoRegisterDeviceInterface testcase is missing, it is not possible to register the new device interface
 * and get an alias/key handle of it using this test. */
/* Invalid GUID */
static const GUID GUID_NULL = {0x00000000L, 0x0000, 0x0000, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
/* From our ks.h */
static const GUID KSCATEGORY_BRIDGE = {0x085AFF00L, 0x62CE, 0x11CF, {0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00}};
static const GUID KSCATEGORY_CAPTURE = {0x65E8773DL, 0x8F56, 0x11D0, {0xA3, 0xB9, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96}};
static const GUID KSCATEGORY_COMMUNICATIONSTRANSFORM = {0xCF1DDA2CL, 0x9743, 0x11D0, {0xA3, 0xEE, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96}};
static const GUID KSCATEGORY_DATACOMPRESSOR = {0x1E84C900L, 0x7E70, 0x11D0, {0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00}};
static const GUID KSCATEGORY_DATADECOMPRESSOR = {0x2721AE20L, 0x7E70, 0x11D0, {0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00}};
static const GUID KSCATEGORY_DATATRANSFORM = {0x2EB07EA0L, 0x7E70, 0x11D0, {0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00}};
static const GUID KSCATEGORY_FILESYSTEM = {0x760FED5EL, 0x9357, 0x11D0, {0xA3, 0xCC, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96}};
static const GUID KSCATEGORY_INTERFACETRANSFORM = {0xCF1DDA2DL, 0x9743, 0x11D0, {0xA3, 0xEE, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96}};
static const GUID KSCATEGORY_MEDIUMTRANSFORM = {0xCF1DDA2EL, 0x9743, 0x11D0, {0xA3, 0xEE, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96}};
static const GUID KSCATEGORY_MIXER = {0xAD809C00L, 0x7B88, 0x11D0, {0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00}};
static const GUID KSCATEGORY_RENDER = {0x65E8773EL, 0x8F56, 0x11D0, {0xA3, 0xB9, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96}};
static const GUID KSCATEGORY_SPLITTER = {0x0A4252A0L, 0x7E70, 0x11D0, {0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00}};

static const GUID* Types[] =
{
    &GUID_NULL,
    &KSCATEGORY_BRIDGE,
    &KSCATEGORY_CAPTURE,
    &KSCATEGORY_COMMUNICATIONSTRANSFORM,
    &KSCATEGORY_DATACOMPRESSOR,
    &KSCATEGORY_DATADECOMPRESSOR,
    &KSCATEGORY_DATATRANSFORM,
    &KSCATEGORY_FILESYSTEM,
    &KSCATEGORY_INTERFACETRANSFORM,
    &KSCATEGORY_MEDIUMTRANSFORM,
    &KSCATEGORY_MIXER,
    &KSCATEGORY_RENDER,
    &KSCATEGORY_SPLITTER,
};

static
VOID
Test_IoOpenDeviceInterfaceRegistryKey(
    _In_opt_ PCWSTR SymbolicLink)
{
    UNICODE_STRING KeyName, SymbolicLinkName;
    HANDLE DeviceInterfaceKey;
    NTSTATUS Status;
    size_t n;

    RtlInitUnicodeString(&SymbolicLinkName, SymbolicLink);
    RtlInitUnicodeString(&KeyName, L"ReactOS_kmtest");

    /* It's okay to call this from a user process's thread */
    Status = IoOpenDeviceInterfaceRegistryKey(&SymbolicLinkName, KEY_CREATE_SUB_KEY, &DeviceInterfaceKey);

    if (skip(NT_SUCCESS(Status), "IoOpenDeviceInterfaceRegistryKey() failed: 0x%lx\n", Status))
        return;

    DPRINT("IoOpenDeviceInterfaceRegistryKey() success: 0x%p\n", DeviceInterfaceKey);

    for (n = 0; n < RTL_NUMBER_OF(Types); ++n)
    {
        HANDLE DeviceInterfaceSubKey;
        OBJECT_ATTRIBUTES ObjectAttributes;

        /* Try to create the non-volatile subkey to check whether the parent key is volatile */
        InitializeObjectAttributes(&ObjectAttributes,
                                   &KeyName,
                                   OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                                   DeviceInterfaceKey,
                                   NULL);
        Status = ZwCreateKey(&DeviceInterfaceSubKey,
                             KEY_WRITE,
                             &ObjectAttributes,
                             0,
                             NULL,
                             REG_OPTION_NON_VOLATILE,
                             NULL);

        if (skip(NT_SUCCESS(Status), "ZwCreateKey() failed to create a subkey: %d 0x%lx\n", n, Status))
            continue;

        DPRINT("ZwCreateKey(): successfully created subkey: %d 0x%p\n", n, DeviceInterfaceSubKey);

        ZwDeleteKey(DeviceInterfaceSubKey);
        ZwClose(DeviceInterfaceSubKey);
    }

    ZwClose(DeviceInterfaceKey);
}

static
VOID
Test_IoGetDeviceInterfaceAlias(
    _In_opt_ PCWSTR SymbolicLink)
{
    UNICODE_STRING SymbolicLinkName;
    size_t n;

    RtlInitUnicodeString(&SymbolicLinkName, SymbolicLink);

    for (n = 0; n < RTL_NUMBER_OF(Types); ++n)
    {
        UNICODE_STRING AliasSymbolicLinkName;
        NTSTATUS Status = IoGetDeviceInterfaceAlias(&SymbolicLinkName, Types[n], &AliasSymbolicLinkName);

        if (skip(NT_SUCCESS(Status), "IoGetDeviceInterfaceAlias(): fail: %d 0x%x\n", n, Status))
            continue;

        DPRINT("IoGetDeviceInterfaceAlias(): success: %d %wZ\n", n, &AliasSymbolicLinkName);

        /* Test IoOpenDeviceInterfaceRegistryKey with alias symbolic link too */
        Test_IoOpenDeviceInterfaceRegistryKey(AliasSymbolicLinkName.Buffer);

        RtlFreeUnicodeString(&AliasSymbolicLinkName);
    }
}

static
VOID
Test_IoSetDeviceInterfaceState(
    _In_opt_ PCWSTR SymbolicLink)
{
    UNICODE_STRING SymbolicLinkName;
    size_t n;

    RtlInitUnicodeString(&SymbolicLinkName, SymbolicLink);

    for (n = 0; n < RTL_NUMBER_OF(Types); ++n)
    {
        NTSTATUS Status = IoSetDeviceInterfaceState(&SymbolicLinkName, TRUE);

        if (skip(NT_SUCCESS(Status), "IoSetDeviceInterfaceState(): failed to enable interface: %d 0x%x\n", n, Status))
            continue;

        DPRINT("IoSetDeviceInterfaceState(): successfully enabled interface: %d %wZ\n", n, &SymbolicLinkName);
    }
}

static
VOID
Test_IoGetDeviceInterfaces(
    _In_ const GUID* Guid)
{
    NTSTATUS Status;
    PZZWSTR SymbolicLinkList;
    PWSTR SymbolicLink;
    UNICODE_STRING GuidString;

    Status = IoGetDeviceInterfaces(Guid, NULL, DEVICE_INTERFACE_INCLUDE_NONACTIVE, &SymbolicLinkList);

    RtlStringFromGUID(Guid, &GuidString);
    if (skip(NT_SUCCESS(Status), "IoGetDeviceInterfaces failed with status 0x%x for '%wZ'\n", Status, &GuidString))
    {
        RtlFreeUnicodeString(&GuidString);
        return;
    }

    DPRINT("IoGetDeviceInterfaces '%wZ' results:\n", &GuidString);
    RtlFreeUnicodeString(&GuidString);

    for (SymbolicLink = SymbolicLinkList;
         SymbolicLink[0] != UNICODE_NULL;
         SymbolicLink += wcslen(SymbolicLink) + 1)
    {
        DPRINT("Symbolic Link: %S\n", SymbolicLink);
        Test_IoGetDeviceInterfaceAlias(SymbolicLink);
        Test_IoOpenDeviceInterfaceRegistryKey(SymbolicLink);
        Test_IoSetDeviceInterfaceState(SymbolicLink);
    }

    ExFreePool(SymbolicLinkList);
}

static UCHAR NotificationContext;

static DRIVER_NOTIFICATION_CALLBACK_ROUTINE NotificationCallback;
static
NTSTATUS
NTAPI
NotificationCallback(
    _In_ PVOID NotificationStructure,
    _Inout_opt_ PVOID Context)
{
    PDEVICE_INTERFACE_CHANGE_NOTIFICATION Notification = NotificationStructure;
    NTSTATUS Status;
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE Handle;

    ok_irql(PASSIVE_LEVEL);
    ok_eq_pointer(Context, &NotificationContext);
    ok_eq_uint(Notification->Version, 1);
    ok_eq_uint(Notification->Size, sizeof(*Notification));

    /* symbolic link must exist */
    DPRINT("Interface change: %wZ\n", Notification->SymbolicLinkName);
    InitializeObjectAttributes(&ObjectAttributes,
                               Notification->SymbolicLinkName,
                               OBJ_KERNEL_HANDLE,
                               NULL,
                               NULL);
    Status = ZwOpenSymbolicLinkObject(&Handle, GENERIC_READ, &ObjectAttributes);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!skip(NT_SUCCESS(Status), "No symbolic link\n"))
    {
        Status = ObCloseHandle(Handle, KernelMode);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }
    return STATUS_SUCCESS;
}

static
VOID
Test_IoRegisterPlugPlayNotification(VOID)
{
    NTSTATUS Status;
    PVOID NotificationEntry;

    Status = IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
                                            PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
                                            (PVOID)&GUID_DEVICE_SYS_BUTTON,
                                            KmtDriverObject,
                                            NotificationCallback,
                                            &NotificationContext,
                                            &NotificationEntry);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!skip(NT_SUCCESS(Status), "PlugPlayNotification not registered\n"))
    {
        Status = IoUnregisterPlugPlayNotification(NotificationEntry);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }
}

/* Device interface change notifications are delivered asynchronously,
 * as Windows queues them to the PnP event queue (PnpSetDeviceClassChange):
 * never from inside IoSetDeviceInterfaceState, whose caller may hold locks
 * the notification callbacks need. */
static const GUID GUID_KMTEST_ASYNC_INTERFACE = {0x5c2a8e1bL, 0x7d4f, 0x4c3e, {0x9a, 0x51, 0x6e, 0x0b, 0x1d, 0x2f, 0x83, 0x47}};
static const GUID GUID_DISK_INTERFACE = {0x53f56307L, 0xb6bf, 0x11d0, {0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b}};
static const GUID GUID_INTERFACE_ARRIVAL = {0xcb3a4004L, 0x46f0, 0x11d0, {0xb0, 0x8f, 0x00, 0x60, 0x97, 0x13, 0x05, 0x3f}};
static const GUID GUID_INTERFACE_REMOVAL = {0xcb3a4005L, 0x46f0, 0x11d0, {0xb0, 0x8f, 0x00, 0x60, 0x97, 0x13, 0x05, 0x3f}};

static KEVENT AsyncNotificationEvent;
static PETHREAD AsyncNotificationThread;
static GUID AsyncNotificationGuid;

static DRIVER_NOTIFICATION_CALLBACK_ROUTINE AsyncNotificationCallback;
static
NTSTATUS
NTAPI
AsyncNotificationCallback(
    _In_ PVOID NotificationStructure,
    _Inout_opt_ PVOID Context)
{
    PDEVICE_INTERFACE_CHANGE_NOTIFICATION Notification = NotificationStructure;

    UNREFERENCED_PARAMETER(Context);

    if (IsEqualGUID(&Notification->InterfaceClassGuid, &GUID_KMTEST_ASYNC_INTERFACE))
    {
        AsyncNotificationThread = PsGetCurrentThread();
        AsyncNotificationGuid = Notification->Event;
        KeSetEvent(&AsyncNotificationEvent, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_SUCCESS;
}

static KEVENT HoldEntered, HoldRelease, CountedRemoval, CountedArrival;
static LONG Arrivals, Removals;

/* Keeps the changes behind the first one in the queue */
static DRIVER_NOTIFICATION_CALLBACK_ROUTINE HoldCallback;
static
NTSTATUS
NTAPI
HoldCallback(
    _In_ PVOID NotificationStructure,
    _Inout_opt_ PVOID Context)
{
    KeSetEvent(&HoldEntered, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(&HoldRelease, Executive, KernelMode, FALSE, NULL);
    return STATUS_SUCCESS;
}

static DRIVER_NOTIFICATION_CALLBACK_ROUTINE CountCallback;
static
NTSTATUS
NTAPI
CountCallback(
    _In_ PVOID NotificationStructure,
    _Inout_opt_ PVOID Context)
{
    PDEVICE_INTERFACE_CHANGE_NOTIFICATION Notification = NotificationStructure;

    if (IsEqualGUID(&Notification->Event, &GUID_INTERFACE_ARRIVAL))
    {
        InterlockedIncrement(&Arrivals);
        KeSetEvent(&CountedArrival, IO_NO_INCREMENT, FALSE);
    }
    else
    {
        InterlockedIncrement(&Removals);
        KeSetEvent(&CountedRemoval, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_SUCCESS;
}

/* A driver that registers between the arrival of an interface and its notification
 * hears of the interface once, whether it exists or is already gone again */
static
VOID
Test_RegisterDuringChange(
    _In_ PUNICODE_STRING InterfaceName)
{
    LARGE_INTEGER Timeout;
    PVOID HoldEntry, CountEntry;
    ULONG Gone;
    NTSTATUS Status;

    Timeout.QuadPart = -5 * 1000 * 1000 * 10LL;
    for (Gone = 0; Gone < 2; Gone++)
    {
        KeInitializeEvent(&HoldEntered, NotificationEvent, FALSE);
        KeInitializeEvent(&HoldRelease, NotificationEvent, FALSE);
        KeInitializeEvent(&CountedArrival, SynchronizationEvent, FALSE);
        KeInitializeEvent(&CountedRemoval, SynchronizationEvent, FALSE);
        Arrivals = Removals = 0;

        Status = IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange, 0,
                                                (PVOID)&GUID_KMTEST_ASYNC_INTERFACE, KmtDriverObject,
                                                HoldCallback, NULL, &HoldEntry);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (skip(NT_SUCCESS(Status), "PlugPlayNotification not registered\n"))
            return;

        Status = IoSetDeviceInterfaceState(InterfaceName, TRUE);
        ok_eq_hex(Status, STATUS_SUCCESS);
        Status = KeWaitForSingleObject(&HoldEntered, Executive, KernelMode, FALSE, &Timeout);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (Gone)
        {
            Status = IoSetDeviceInterfaceState(InterfaceName, FALSE);
            ok_eq_hex(Status, STATUS_SUCCESS);
        }

        Status = IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
                                                PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
                                                (PVOID)&GUID_KMTEST_ASYNC_INTERFACE, KmtDriverObject,
                                                CountCallback, NULL, &CountEntry);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok_eq_long(Arrivals, Gone ? 0L : 1L);
        KeSetEvent(&HoldRelease, IO_NO_INCREMENT, FALSE);
        if (!skip(NT_SUCCESS(Status), "PlugPlayNotification not registered\n"))
        {
            /* Later changes still arrive. They are behind the held ones in the queue */
            if (Gone)
            {
                Status = IoSetDeviceInterfaceState(InterfaceName, TRUE);
                ok_eq_hex(Status, STATUS_SUCCESS);
                Status = KeWaitForSingleObject(&CountedArrival, Executive, KernelMode, FALSE, &Timeout);
                ok_eq_hex(Status, STATUS_SUCCESS);
            }
            Status = IoSetDeviceInterfaceState(InterfaceName, FALSE);
            ok_eq_hex(Status, STATUS_SUCCESS);
            Status = KeWaitForSingleObject(&CountedRemoval, Executive, KernelMode, FALSE, &Timeout);
            ok_eq_hex(Status, STATUS_SUCCESS);
            Timeout.QuadPart = -500 * 1000 * 10LL;
            KeDelayExecutionThread(KernelMode, FALSE, &Timeout);
            Timeout.QuadPart = -5 * 1000 * 1000 * 10LL;
            ok_eq_long(Arrivals, 1L);
            ok_eq_long(Removals, 1L);
            Status = IoUnregisterPlugPlayNotification(CountEntry);
            ok_eq_hex(Status, STATUS_SUCCESS);
        }
        else
        {
            IoSetDeviceInterfaceState(InterfaceName, FALSE);
        }
        Status = IoUnregisterPlugPlayNotification(HoldEntry);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }
}

static
VOID
Test_InterfaceChangeIsAsynchronous(VOID)
{
    NTSTATUS Status;
    PZZWSTR SymbolicLinkList;
    UNICODE_STRING DiskName, InterfaceName;
    PFILE_OBJECT FileObject;
    PDEVICE_OBJECT DeviceObject, Pdo;
    PVOID NotificationEntry;
    LARGE_INTEGER Timeout;

    Status = IoGetDeviceInterfaces(&GUID_DISK_INTERFACE, NULL, 0, &SymbolicLinkList);
    if (skip(NT_SUCCESS(Status) && SymbolicLinkList[0] != UNICODE_NULL, "No disk interface: 0x%lx\n", Status))
    {
        if (NT_SUCCESS(Status))
            ExFreePool(SymbolicLinkList);
        return;
    }

    /* Register a test interface on the first disk's PDO */
    RtlInitUnicodeString(&DiskName, SymbolicLinkList);
    Status = IoGetDeviceObjectPointer(&DiskName, FILE_READ_ATTRIBUTES, &FileObject, &DeviceObject);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ExFreePool(SymbolicLinkList);
    if (skip(NT_SUCCESS(Status), "Cannot open the disk\n"))
        return;
    Pdo = IoGetDeviceAttachmentBaseRef(DeviceObject);
    ObDereferenceObject(FileObject);

    /* It is there already when the test runs again */
    Status = IoRegisterDeviceInterface(Pdo, &GUID_KMTEST_ASYNC_INTERFACE, NULL, &InterfaceName);
    ok(Status == STATUS_SUCCESS || Status == STATUS_OBJECT_NAME_EXISTS, "Status = 0x%08lx\n", Status);
    if (skip(NT_SUCCESS(Status), "Cannot register the interface\n"))
    {
        ObDereferenceObject(Pdo);
        return;
    }

    KeInitializeEvent(&AsyncNotificationEvent, NotificationEvent, FALSE);
    Status = IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
                                            0,
                                            (PVOID)&GUID_KMTEST_ASYNC_INTERFACE,
                                            KmtDriverObject,
                                            AsyncNotificationCallback,
                                            NULL,
                                            &NotificationEntry);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!skip(NT_SUCCESS(Status), "PlugPlayNotification not registered\n"))
    {
        Timeout.QuadPart = -5 * 1000 * 1000 * 10LL;

        AsyncNotificationThread = NULL;
        Status = IoSetDeviceInterfaceState(&InterfaceName, TRUE);
        ok_eq_hex(Status, STATUS_SUCCESS);
        Status = KeWaitForSingleObject(&AsyncNotificationEvent, Executive, KernelMode, FALSE, &Timeout);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok(AsyncNotificationThread != NULL && AsyncNotificationThread != PsGetCurrentThread(),
           "Arrival delivered in the thread that enabled the interface\n");
        ok(IsEqualGUID(&AsyncNotificationGuid, &GUID_INTERFACE_ARRIVAL), "Not an arrival\n");

        KeClearEvent(&AsyncNotificationEvent);
        AsyncNotificationThread = NULL;
        Status = IoSetDeviceInterfaceState(&InterfaceName, FALSE);
        ok_eq_hex(Status, STATUS_SUCCESS);
        Status = KeWaitForSingleObject(&AsyncNotificationEvent, Executive, KernelMode, FALSE, &Timeout);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok(AsyncNotificationThread != NULL && AsyncNotificationThread != PsGetCurrentThread(),
           "Removal delivered in the thread that disabled the interface\n");
        ok(IsEqualGUID(&AsyncNotificationGuid, &GUID_INTERFACE_REMOVAL), "Not a removal\n");

        Status = IoUnregisterPlugPlayNotification(NotificationEntry);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }

    Test_RegisterDuringChange(&InterfaceName);

    RtlFreeUnicodeString(&InterfaceName);
    ObDereferenceObject(Pdo);
}

/* A class that never had an interface has an empty list, as one whose interfaces are all gone */
static
VOID
Test_IoGetDeviceInterfacesNoClass(VOID)
{
    static const GUID NeverRegistered =
        { 0x9a3c5e1b, 0x27d4, 0x4f60, { 0x8b, 0x1e, 0x6c, 0x0d, 0x52, 0xa9, 0x3f, 0x77 } };
    PWSTR SymbolicLinkList = NULL;
    NTSTATUS Status;

    Status = IoGetDeviceInterfaces(&NeverRegistered, NULL, 0, &SymbolicLinkList);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!skip(NT_SUCCESS(Status) && SymbolicLinkList != NULL, "No list\n"))
    {
        ok(SymbolicLinkList[0] == UNICODE_NULL, "List is not empty: '%ls'\n", SymbolicLinkList);
        ExFreePool(SymbolicLinkList);
    }

    SymbolicLinkList = NULL;
    Status = IoGetDeviceInterfaces(&NeverRegistered, NULL, DEVICE_INTERFACE_INCLUDE_NONACTIVE, &SymbolicLinkList);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!skip(NT_SUCCESS(Status) && SymbolicLinkList != NULL, "No list\n"))
    {
        ok(SymbolicLinkList[0] == UNICODE_NULL, "List is not empty: '%ls'\n", SymbolicLinkList);
        ExFreePool(SymbolicLinkList);
    }
}

START_TEST(IoDeviceInterface)
{
    Test_IoGetDeviceInterfacesNoClass();
    size_t n;
    for (n = 0; n < RTL_NUMBER_OF(Types); ++n)
    {
        Test_IoGetDeviceInterfaces(Types[n]);
    }
    /* Test the invalid case behaviour */
    Test_IoGetDeviceInterfaceAlias(NULL);
    Test_IoOpenDeviceInterfaceRegistryKey(NULL);
    Test_IoSetDeviceInterfaceState(NULL);
    Test_IoRegisterPlugPlayNotification();
    Test_InterfaceChangeIsAsynchronous();
}
