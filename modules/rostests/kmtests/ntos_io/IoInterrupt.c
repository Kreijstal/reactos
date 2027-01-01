/*
 * PROJECT:         ReactOS kernel-mode tests
 * LICENSE:         GPLv2+ - See COPYING in the top level directory
 * PURPOSE:         Kernel-Mode Test Suite Interrupt test
 * PROGRAMMER:      Thomas Faber <thomas.faber@reactos.org>
 */

#include <kmt_test.h>
#ifdef _M_ARM64
#include <ndk/halfuncs.h>
#endif

#define NDEBUG
#include <debug.h>

#define CheckSpinLock(Lock, Locked) do                  \
{                                                       \
    if (KmtIsMultiProcessorBuild)                       \
        ok_eq_ulongptr(*(Lock), (Locked) != 0);         \
    else if (KmtIsCheckedBuild)                         \
        ok_eq_bool(*(Lock) != 0, (Locked) != 0);        \
    else                                                \
        ok_eq_ulongptr(*(Lock), 0);                     \
} while (0)

typedef struct
{
    BOOLEAN ReturnValue;
    KIRQL ExpectedIrql;
    PKINTERRUPT Interrupt;
} TEST_CONTEXT, *PTEST_CONTEXT;

static KSYNCHRONIZE_ROUTINE SynchronizeRoutine;

static
BOOLEAN
NTAPI
SynchronizeRoutine(
    IN PVOID Context)
{
    PTEST_CONTEXT TestContext = Context;

    ok_irql(TestContext->ExpectedIrql);

    CheckSpinLock(TestContext->Interrupt->ActualLock, TRUE);

    return TestContext->ReturnValue;
}

static
VOID
TestSynchronizeExecution(VOID)
{
    KINTERRUPT Interrupt;
    TEST_CONTEXT TestContext;
    KIRQL SynchIrql;
    KIRQL OriginalIrql;
    KIRQL Irql;
    KSPIN_LOCK ActualLock;
    BOOLEAN Ret;

    if (skip(GetNTVersion() < _WIN32_WINNT_VISTA, "We can't create fake interrupts on Vista+.\n"))
        return;

    RtlFillMemory(&Interrupt, sizeof Interrupt, 0x55);
    Interrupt.ActualLock = &ActualLock;
    KeInitializeSpinLock(Interrupt.ActualLock);
    CheckSpinLock(Interrupt.ActualLock, FALSE);

    TestContext.Interrupt = &Interrupt;
    TestContext.ReturnValue = TRUE;

    for (TestContext.ReturnValue = 0; TestContext.ReturnValue <= 2; ++TestContext.ReturnValue)
    {
        for (OriginalIrql = PASSIVE_LEVEL; OriginalIrql <= HIGH_LEVEL; ++OriginalIrql)
        {
            /* TODO: don't hardcode this :| */
            if (OriginalIrql == 3 || (OriginalIrql >= 11 && OriginalIrql <= 26) || OriginalIrql == 30)
                continue;
            KeRaiseIrql(OriginalIrql, &Irql);
            for (SynchIrql = max(DISPATCH_LEVEL, OriginalIrql); SynchIrql <= HIGH_LEVEL; ++SynchIrql)
            {
                if (SynchIrql == 3 || (SynchIrql >= 11 && SynchIrql <= 26) || SynchIrql == 30)
                    continue;
                Interrupt.SynchronizeIrql = SynchIrql;
                ok_irql(OriginalIrql);
                CheckSpinLock(Interrupt.ActualLock, FALSE);
                TestContext.ExpectedIrql = SynchIrql;
                Ret = KeSynchronizeExecution(&Interrupt, SynchronizeRoutine, &TestContext);
                ok_eq_int(Ret, TestContext.ReturnValue);
                ok_irql(OriginalIrql);
                CheckSpinLock(Interrupt.ActualLock, FALSE);
                /* TODO: Check that all other fields of the interrupt are untouched */
            }
            KeLowerIrql(Irql);
        }
    }
}

static
VOID
TestConnectInterrupt(VOID)
{
    PKINTERRUPT InterruptObject;
    NTSTATUS Status;

    /* If the IoConnectInterrupt() fails, the interrupt object should be set to NULL */
    InterruptObject = KmtInvalidPointer;

    /* Test for invalid interrupt */
    Status = IoConnectInterrupt(&InterruptObject,
                                (PKSERVICE_ROUTINE)TestConnectInterrupt,
                                NULL,
                                NULL,
                                0,
                                0,
                                0,
                                LevelSensitive,
                                TRUE,
                                (KAFFINITY)-1,
                                FALSE);
    ok_eq_hex(Status, STATUS_INVALID_PARAMETER);
    ok_eq_pointer(InterruptObject, NULL);
}

static KSERVICE_ROUTINE DummyServiceRoutine;

static
BOOLEAN
NTAPI
DummyServiceRoutine(
    _In_ PKINTERRUPT Interrupt,
    _In_ PVOID ServiceContext)
{
    UNREFERENCED_PARAMETER(Interrupt);
    UNREFERENCED_PARAMETER(ServiceContext);
    return FALSE;
}

static KMESSAGE_SERVICE_ROUTINE DummyMessageServiceRoutine;

static
BOOLEAN
NTAPI
DummyMessageServiceRoutine(
    _In_ PKINTERRUPT Interrupt,
    _In_ PVOID ServiceContext,
    _In_ ULONG MessageId)
{
    UNREFERENCED_PARAMETER(Interrupt);
    UNREFERENCED_PARAMETER(ServiceContext);
    UNREFERENCED_PARAMETER(MessageId);
    return FALSE;
}

/* A disk's PDO, the port's unit: it has no interrupt of its own */
static
PDEVICE_OBJECT
ReferenceDiskPdo(VOID)
{
    static const GUID DiskInterface = { 0x53F56307, 0xB6BF, 0x11D0, { 0x94, 0xF2, 0x00, 0xA0, 0xC9, 0x1E, 0xFB, 0x8B } };
    PZZWSTR SymbolicLinkList;
    UNICODE_STRING Link;
    PFILE_OBJECT FileObject;
    PDEVICE_OBJECT TopDevice, Pdo = NULL;
    NTSTATUS Status;

    Status = IoGetDeviceInterfaces(&DiskInterface, NULL, 0, &SymbolicLinkList);
    if (!NT_SUCCESS(Status))
        return NULL;

    if (*SymbolicLinkList != UNICODE_NULL)
    {
        RtlInitUnicodeString(&Link, SymbolicLinkList);
        Status = IoGetDeviceObjectPointer(&Link, FILE_READ_ATTRIBUTES, &FileObject, &TopDevice);
        if (NT_SUCCESS(Status))
        {
            Pdo = IoGetDeviceAttachmentBaseRef(TopDevice);
            ObDereferenceObject(FileObject);
        }
    }

    ExFreePool(SymbolicLinkList);
    return Pdo;
}

typedef NTSTATUS (NTAPI *PIO_CONNECT_INTERRUPT_EX)(PIO_CONNECT_INTERRUPT_PARAMETERS);

static
VOID
TestConnectInterruptEx(VOID)
{
    static UNICODE_STRING RoutineName = RTL_CONSTANT_STRING(L"IoConnectInterruptEx");
    PIO_CONNECT_INTERRUPT_EX pIoConnectInterruptEx;
    IO_CONNECT_INTERRUPT_PARAMETERS Parameters;
    PDEVICE_OBJECT Pdo;
    PKINTERRUPT InterruptObject;
    NTSTATUS Status;

    pIoConnectInterruptEx = (PIO_CONNECT_INTERRUPT_EX)MmGetSystemRoutineAddress(&RoutineName);
    if (skip(pIoConnectInterruptEx != NULL, "IoConnectInterruptEx is missing\n"))
        return;

    /* Unknown version */
    RtlZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Version = 0x7F;
    Status = pIoConnectInterruptEx(&Parameters);
    ok_eq_hex(Status, STATUS_INVALID_PARAMETER_1);

    Pdo = ReferenceDiskPdo();
    if (skip(Pdo != NULL, "No disk PDO\n"))
        return;

    /* Line based: the unit has no interrupt */
    InterruptObject = KmtInvalidPointer;
    RtlZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Version = CONNECT_LINE_BASED;
    Parameters.LineBased.PhysicalDeviceObject = Pdo;
    Parameters.LineBased.InterruptObject = &InterruptObject;
    Parameters.LineBased.ServiceRoutine = DummyServiceRoutine;
    Status = pIoConnectInterruptEx(&Parameters);
    ok_eq_hex(Status, STATUS_NOT_FOUND);
    ok_eq_ulong(Parameters.Version, CONNECT_LINE_BASED);
    if (NT_SUCCESS(Status) && InterruptObject && InterruptObject != KmtInvalidPointer)
        IoDisconnectInterrupt(InterruptObject);

    /* Message based, neither messages nor a line to fall back to */
    RtlZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Version = CONNECT_MESSAGE_BASED;
    Parameters.MessageBased.PhysicalDeviceObject = Pdo;
    InterruptObject = KmtInvalidPointer;
    Parameters.MessageBased.ConnectionContext.InterruptObject = &InterruptObject;
    Parameters.MessageBased.MessageServiceRoutine = DummyMessageServiceRoutine;
    Parameters.MessageBased.FallBackServiceRoutine = DummyServiceRoutine;
    Status = pIoConnectInterruptEx(&Parameters);
    ok_eq_hex(Status, STATUS_NOT_FOUND);
    ok_eq_ulong(Parameters.Version, CONNECT_MESSAGE_BASED);
    ok_eq_pointer(Parameters.MessageBased.ConnectionContext.InterruptObject, &InterruptObject);

    ObDereferenceObject(Pdo);
}

/* Whether a started PCI function signals its line: it has a pin, and the line is not turned off for messages */
static
BOOLEAN
UsesInterruptLine(
    _In_ PDEVICE_OBJECT Pdo)
{
    PCI_COMMON_CONFIG Config;
    PCI_SLOT_NUMBER Slot;
    ULONG Bus, Address, Length;

    if (!NT_SUCCESS(IoGetDeviceProperty(Pdo, DevicePropertyBusNumber, sizeof(Bus), &Bus, &Length)) ||
        !NT_SUCCESS(IoGetDeviceProperty(Pdo, DevicePropertyAddress, sizeof(Address), &Address, &Length)))
    {
        return FALSE;
    }

    Slot.u.AsULONG = 0;
    Slot.u.bits.DeviceNumber = Address >> 16;
    Slot.u.bits.FunctionNumber = Address & 0xFFFF;
    Length = HalGetBusData(PCIConfiguration, Bus, Slot.u.AsULONG, &Config, PCI_COMMON_HDR_LENGTH);
    return Length == PCI_COMMON_HDR_LENGTH &&
           Config.u.type0.InterruptPin != 0 &&
           !(Config.Command & 0x0400);
}

typedef VOID (NTAPI *PIO_DISCONNECT_INTERRUPT_EX)(PIO_DISCONNECT_INTERRUPT_PARAMETERS);

/* A driver gets the line its device was assigned, without knowing its vector */
static
VOID
TestAssignedLine(
    _In_ PDEVICE_OBJECT Pdo,
    _In_ PIO_CONNECT_INTERRUPT_EX pIoConnectInterruptEx,
    _In_ PIO_DISCONNECT_INTERRUPT_EX pIoDisconnectInterruptEx)
{
    IO_CONNECT_INTERRUPT_PARAMETERS Parameters;
    IO_DISCONNECT_INTERRUPT_PARAMETERS Disconnect;
    PKINTERRUPT InterruptObject;
    NTSTATUS Status;

    InterruptObject = NULL;
    RtlZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Version = CONNECT_LINE_BASED;
    Parameters.LineBased.PhysicalDeviceObject = Pdo;
    Parameters.LineBased.InterruptObject = &InterruptObject;
    Parameters.LineBased.ServiceRoutine = DummyServiceRoutine;
    Status = pIoConnectInterruptEx(&Parameters);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        ok(InterruptObject != NULL, "No interrupt object\n");
        Disconnect.Version = Parameters.Version;
        Disconnect.ConnectionContext.InterruptObject = InterruptObject;
        pIoDisconnectInterruptEx(&Disconnect);
    }

    /* Without messages the line takes their place */
    InterruptObject = NULL;
    RtlZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Version = CONNECT_MESSAGE_BASED;
    Parameters.MessageBased.PhysicalDeviceObject = Pdo;
    Parameters.MessageBased.ConnectionContext.InterruptObject = &InterruptObject;
    Parameters.MessageBased.MessageServiceRoutine = DummyMessageServiceRoutine;
    Parameters.MessageBased.FallBackServiceRoutine = DummyServiceRoutine;
    Status = pIoConnectInterruptEx(&Parameters);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        ok_eq_ulong(Parameters.Version, CONNECT_LINE_BASED);
        ok(InterruptObject != NULL, "No interrupt object\n");
        Disconnect.Version = Parameters.Version;
        Disconnect.ConnectionContext.InterruptObject = InterruptObject;
        pIoDisconnectInterruptEx(&Disconnect);
    }
}

static
VOID
TestAssignedLines(VOID)
{
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\PCI");
    PIO_CONNECT_INTERRUPT_EX pIoConnectInterruptEx;
    PIO_DISCONNECT_INTERRUPT_EX pIoDisconnectInterruptEx;
    POBJECT_TYPE *pIoDriverObjectType;
    PDEVICE_OBJECT Devices[64];
    PDRIVER_OBJECT DriverObject;
    WCHAR Class[32];
    ULONG Count, Index, Length, Tested = 0;
    NTSTATUS Status;

    pIoConnectInterruptEx = KmtGetSystemRoutineAddress(L"IoConnectInterruptEx");
    pIoDisconnectInterruptEx = KmtGetSystemRoutineAddress(L"IoDisconnectInterruptEx");
    pIoDriverObjectType = KmtGetSystemRoutineAddress(L"IoDriverObjectType");
    if (skip(pIoConnectInterruptEx && pIoDisconnectInterruptEx && pIoDriverObjectType, "IoConnectInterruptEx is missing\n"))
        return;

    Status = ObReferenceObjectByName(&DriverName, OBJ_CASE_INSENSITIVE, NULL, 0,
                                     *pIoDriverObjectType, KernelMode, NULL, (PVOID *)&DriverObject);
    if (skip(NT_SUCCESS(Status), "No PCI driver\n"))
        return;

    Status = IoEnumerateDeviceObjectList(DriverObject, Devices, sizeof(Devices), &Count);
    if (Status == STATUS_BUFFER_TOO_SMALL)
        Count = RTL_NUMBER_OF(Devices);

    for (Index = 0; Index < Count; Index++)
    {
        /* Their drivers have connected the line, so nothing is left pending on it */
        if ((Devices[Index]->Flags & DO_BUS_ENUMERATED_DEVICE) &&
            Devices[Index]->AttachedDevice != NULL &&
            NT_SUCCESS(IoGetDeviceProperty(Devices[Index], DevicePropertyClassName,
                                           sizeof(Class), Class, &Length)) &&
            (!_wcsicmp(Class, L"hdc") || !_wcsicmp(Class, L"SCSIAdapter") || !_wcsicmp(Class, L"USB")) &&
            UsesInterruptLine(Devices[Index]))
        {
            TestAssignedLine(Devices[Index], pIoConnectInterruptEx, pIoDisconnectInterruptEx);
            Tested++;
        }

        ObDereferenceObject(Devices[Index]);
    }

    skip(Tested != 0, "No controller with an interrupt line\n");
    ObDereferenceObject(DriverObject);
}

#ifdef _M_ARM64
typedef struct _MESSAGE_TEST
{
    PKINTERRUPT Interrupt;
    PULONG Register;
    ULONG Spi;
    volatile LONG Isrs;
    volatile LONG Masked;
    volatile LONG IpiCalls;
} MESSAGE_TEST, *PMESSAGE_TEST;

static
BOOLEAN
NTAPI
MessageIsr(
    _In_ PKINTERRUPT Interrupt,
    _In_ PVOID Context)
{
    PMESSAGE_TEST Test = Context;

    UNREFERENCED_PARAMETER(Interrupt);

    if (!KmtAreInterruptsEnabled())
        InterlockedIncrement(&Test->Masked);
    InterlockedIncrement(&Test->Isrs);
    return TRUE;
}

static
ULONG_PTR
NTAPI
MessageIpiWorker(
    _In_ ULONG_PTR Argument)
{
    InterlockedIncrement(&((PMESSAGE_TEST)Argument)->IpiCalls);
    return 0;
}

/* Holds the lock of the interrupt while processor 0 tries to take it */
static
BOOLEAN
NTAPI
MessageSynchronize(
    _In_ PVOID Context)
{
    PMESSAGE_TEST Test = Context;

    WRITE_REGISTER_ULONG(Test->Register, Test->Spi);
    KeStallExecutionProcessor(1000);
    ok_eq_long(Test->Isrs, 1L);
    KeIpiGenericCall(MessageIpiWorker, (ULONG_PTR)Test);
    ok_eq_long(Test->IpiCalls, (LONG)KeNumberProcessors);
    return TRUE;
}

/* An ISR runs with interrupts enabled, and so does the wait for its lock */
static
VOID
TestMessageInterrupt(
    _In_ PHYSICAL_ADDRESS Address,
    _In_ ULONG Spi)
{
    MESSAGE_TEST Test;
    PVOID Base;
    NTSTATUS Status;
    ULONG i;

    RtlZeroMemory(&Test, sizeof(Test));
    Test.Spi = Spi;
    Base = MmMapIoSpace(Address, sizeof(ULONG), MmNonCached);
    if (skip(Base != NULL, "No mapping\n"))
        return;
    Test.Register = Base;

    Status = IoConnectInterrupt(&Test.Interrupt,
                                MessageIsr,
                                &Test,
                                NULL,
                                Spi,
                                DISPATCH_LEVEL + 3,
                                DISPATCH_LEVEL + 3,
                                Latched,
                                FALSE,
                                AFFINITY_MASK(0),
                                FALSE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        MmUnmapIoSpace(Base, sizeof(ULONG));
        return;
    }

    WRITE_REGISTER_ULONG(Test.Register, Spi);
    for (i = 0; i < 1000 && Test.Isrs == 0; i++)
        KeStallExecutionProcessor(100);
    ok_eq_long(Test.Isrs, 1L);
    ok_eq_long(Test.Masked, 0L);

    if (!skip(KeNumberProcessors >= 2 && Test.Isrs == 1, "Needs two processors\n"))
    {
        KeSetSystemAffinityThread(AFFINITY_MASK(1));
        ok_bool_true(KeSynchronizeExecution(Test.Interrupt, MessageSynchronize, &Test),
                     "KeSynchronizeExecution returned");
        for (i = 0; i < 1000 && Test.Isrs == 1; i++)
            KeStallExecutionProcessor(100);
        ok_eq_long(Test.Isrs, 2L);
        KeRevertToUserAffinityThread();
    }

    IoDisconnectInterrupt(Test.Interrupt);
    MmUnmapIoSpace(Base, sizeof(ULONG));
}

/* The HAL side of IoConnectInterruptEx, on an SPI that no device uses */
static
VOID
TestHalInterrupt(VOID)
{
    INTERRUPT_CONNECTION_DATA Data;
    HAL_MESSAGE_SIGNAL_TARGET_REQUEST Request;
    PINTERRUPT_VECTOR_DATA Vector = &Data.Vectors[0];
    PHYSICAL_ADDRESS Address;
    ULONG Spi;
    NTSTATUS Status = STATUS_UNSUCCESSFUL;

    RtlZeroMemory(&Data, sizeof(Data));
    Data.Count = 1;
    Vector->Type = InterruptTypeControllerInput;
    Vector->Vector = 250;
    Vector->Irql = DISPATCH_LEVEL + 1;
    Vector->Polarity = InterruptActiveHigh;
    Vector->Mode = LevelSensitive;
    Vector->ControllerInput.Gsiv = 250;
#if (NTDDI_VERSION >= NTDDI_WIN7)
    Vector->TargetProcessors.Mask = 1;
#else
    Vector->TargetProcessors = 1;
#endif
    ok_eq_hex(HalEnableInterrupt(&Data), STATUS_SUCCESS);
    ok_eq_hex(HalDisableInterrupt(&Data), STATUS_SUCCESS);

    /* A software generated interrupt is no controller input */
    Vector->Vector = 1;
    ok_eq_hex(HalEnableInterrupt(&Data), STATUS_INVALID_PARAMETER);
    Data.Count = 2;
    Vector->Vector = 250;
    ok_eq_hex(HalEnableInterrupt(&Data), STATUS_INVALID_PARAMETER);

    /* The first SPI that a GICv2m frame raises */
    RtlZeroMemory(&Request, sizeof(Request));
    Request.InterruptTargetType = TargetApic;
    Request.ApicTarget.ApicDestinationMode = ApicDestinationModePhysical;
#if (NTDDI_VERSION >= NTDDI_WIN7)
    Request.ApicTarget.TargetProcessors.Mask = 1;
#else
    Request.ApicTarget.TargetProcessors = 1;
#endif
    for (Spi = 32; Spi < 1020 && !NT_SUCCESS(Status); Spi++)
    {
        Request.ApicTarget.InterruptVector = Spi;
        Status = HalGetMessageRoutingInfo(&Request, &Data);
    }
    if (skip(NT_SUCCESS(Status), "No GICv2m frame\n"))
        return;
    Spi--;

    ok_eq_ulong(Data.Count, 1);
    ok_eq_int(Vector->Type, InterruptTypeXapicMessage);
    ok_eq_ulong(Vector->Vector, Spi);
    ok_eq_int(Vector->Mode, Latched);
    ok_eq_ulong(Vector->XapicMessage.DataPayload, Spi);
    /* The register MSI_SETSPI_NS of the frame */
    ok_eq_hex(Vector->XapicMessage.Address.LowPart & 0xFFF, 0x40);
    ok_eq_hex(HalEnableInterrupt(&Data), STATUS_SUCCESS);
    ok_eq_hex(HalDisableInterrupt(&Data), STATUS_SUCCESS);

    /* Devices get the first SPIs of the frame, so take the last one */
    do
    {
        Address = Vector->XapicMessage.Address;
        Request.ApicTarget.InterruptVector = ++Spi;
        Status = HalGetMessageRoutingInfo(&Request, &Data);
    } while (NT_SUCCESS(Status) && Spi < 1020);
    TestMessageInterrupt(Address, Spi - 1);
}
#endif

START_TEST(IoInterrupt)
{
    TestSynchronizeExecution();
    TestConnectInterrupt();
    TestConnectInterruptEx();
    TestAssignedLines();
#ifdef _M_ARM64
    TestHalInterrupt();
#endif
}
