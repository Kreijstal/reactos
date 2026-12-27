/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/ksfilter/ks/clocks.c
 * PURPOSE:         KS Clocks functions
 * PROGRAMMER:      Johannes Anderwald
 */

#include "precomp.h"

#define NDEBUG
#include <debug.h>

typedef struct
{
    KSPIN_LOCK TimeLock;                /* protects all up to Events */
    LONGLONG Time;                      /* current time, at StartTime if the clock runs */
    LONGLONG StartTime;
    KSSTATE State;
    LIST_ENTRY Events;                  /* list of KSEVENT_ENTRY with a KSCLOCK_MARK */

    LONGLONG CreateTime;
    KTIMER Timer;
    KDPC Dpc;
    LONG ReferenceCount;

    /* The functions of the owner, until it frees the clock */
    EX_RUNDOWN_REF OwnerRundown;
    PVOID Context;
    PFNKSSETTIMER SetTimer;
    PFNKSCANCELTIMER CancelTimer;
    PFNKSCORRELATEDTIME CorrelatedTime;
    LONGLONG Granularity;
    LONGLONG Error;
    ULONG Flags;

}KSIDEFAULTCLOCK, *PKSIDEFAULTCLOCK;

/* When a client wants to be notified, follows its KSEVENT_ENTRY */
typedef struct
{
    LONGLONG Next;                      /* MAXLONGLONG: never again */
    LONGLONG TimeBase;
    LONGLONG Interval;                  /* 0: only once */
}KSCLOCK_MARK, *PKSCLOCK_MARK;

#define EVENT_MARK(EventEntry) ((PKSCLOCK_MARK)((EventEntry) + 1))

typedef struct
{
    LONG ref;
    PKSCLOCK_CREATE ClockCreate;
    PKSIDEFAULTCLOCK DefaultClock;
    PKSIOBJECT_HEADER ObjectHeader;
}KSICLOCK, *PKSICLOCK;

NTSTATUS NTAPI ClockPropertyTime(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);
NTSTATUS NTAPI ClockPropertyPhysicalTime(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);
NTSTATUS NTAPI ClockPropertyCorrelatedTime(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);
NTSTATUS NTAPI ClockPropertyCorrelatedPhysicalTime(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);
NTSTATUS NTAPI ClockPropertyResolution(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);
NTSTATUS NTAPI ClockPropertyState(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);
NTSTATUS NTAPI ClockPropertyFunctionTable(IN PIRP Irp, IN PKSIDENTIFIER Request, IN OUT PVOID Data);

NTSTATUS NTAPI ClockAddMark(IN PIRP Irp, IN PKSEVENTDATA EventData, IN PKSEVENT_ENTRY EventEntry);

DEFINE_KSPROPERTY_CLOCKSET(ClockPropertyTable, ClockPropertyTime, ClockPropertyPhysicalTime, ClockPropertyCorrelatedTime, ClockPropertyCorrelatedPhysicalTime, ClockPropertyResolution, ClockPropertyState, ClockPropertyFunctionTable);

KSPROPERTY_SET ClockPropertySet[] =
{
    {
        &KSPROPSETID_Clock,
        sizeof(ClockPropertyTable) / sizeof(KSPROPERTY_ITEM),
        (const KSPROPERTY_ITEM*)&ClockPropertyTable,
        0,
        NULL
    }
};

static const KSEVENT_ITEM ClockEventTable[] =
{
    { KSEVENT_CLOCK_INTERVAL_MARK, sizeof(KSEVENT_TIME_INTERVAL), sizeof(KSCLOCK_MARK), ClockAddMark, NULL, NULL },
    { KSEVENT_CLOCK_POSITION_MARK, sizeof(KSEVENT_TIME_MARK), sizeof(KSCLOCK_MARK), ClockAddMark, NULL, NULL }
};

static KSEVENT_SET ClockEventSet[] =
{
    { &KSEVENTSETID_Clock, RTL_NUMBER_OF(ClockEventTable), ClockEventTable }
};

/* The performance counter in units of 100 ns */
static
LONGLONG
ClockQueryCounter(VOID)
{
    LARGE_INTEGER Counter, Frequency;

    Counter = KeQueryPerformanceCounter(&Frequency);
    /* Without an overflow after some hours */
    return Counter.QuadPart / Frequency.QuadPart * 10000000 +
           Counter.QuadPart % Frequency.QuadPart * 10000000 / Frequency.QuadPart;
}

/* The lock must be held */
static
LONGLONG
ClockCurrentTime(
    IN PKSIDEFAULTCLOCK Clock)
{
    if (Clock->State != KSSTATE_RUN)
        return Clock->Time;

    return Clock->Time + (ClockQueryCounter() - Clock->StartTime);
}

/* The lock must not be held, as the owner may have to take its own one, under
 * which it may call us */
static
LONGLONG
ClockQueryTime(
    IN PKSIDEFAULTCLOCK Clock,
    OUT PLONGLONG SystemTime)
{
    LONGLONG Time;
    KIRQL OldIrql;

    if (Clock->CorrelatedTime && ExAcquireRundownProtection(&Clock->OwnerRundown))
    {
        Time = Clock->CorrelatedTime(Clock->Context, SystemTime);
        ExReleaseRundownProtection(&Clock->OwnerRundown);
        return Time;
    }

    KeAcquireSpinLock(&Clock->TimeLock, &OldIrql);
    Time = ClockCurrentTime(Clock);
    *SystemTime = KeQueryInterruptTime();
    KeReleaseSpinLock(&Clock->TimeLock, OldIrql);
    return Time;
}

/* The first mark of an interval after a time */
static
LONGLONG
ClockNextMark(
    IN PKSCLOCK_MARK Mark,
    IN LONGLONG Time)
{
    LONGLONG Last;

    if (Time < Mark->TimeBase)
        return Mark->TimeBase;

    /* The difference may not fit into a signed number */
    Last = Time - (LONGLONG)(((ULONGLONG)Time - (ULONGLONG)Mark->TimeBase) % (ULONGLONG)Mark->Interval);
    if (Last > 0 && Mark->Interval > MAXLONGLONG - Last)
        return MAXLONGLONG;
    return Last + Mark->Interval;
}

/* Notifies the clients whose time has come, and sets the timer for the next one */
static
VOID
NTAPI
ClockDpc(
    IN PKDPC Dpc,
    IN PVOID DeferredContext,
    IN PVOID SystemArgument1,
    IN PVOID SystemArgument2)
{
    PKSIDEFAULTCLOCK Clock = DeferredContext;
    LONGLONG Time, SystemTime, Next = MAXLONGLONG;
    PKSEVENT_ENTRY EventEntry;
    PKSCLOCK_MARK Mark;
    PLIST_ENTRY Entry;
    LARGE_INTEGER DueTime;
    ULONGLONG Delta;

    Time = ClockQueryTime(Clock, &SystemTime);

    KeAcquireSpinLockAtDpcLevel(&Clock->TimeLock);

    /* Time stands still otherwise. The owner starts us again */
    if (Clock->State == KSSTATE_RUN)
    {
        for (Entry = Clock->Events.Flink; Entry != &Clock->Events; Entry = Entry->Flink)
        {
            EventEntry = CONTAINING_RECORD(Entry, KSEVENT_ENTRY, ListEntry);
            Mark = EVENT_MARK(EventEntry);

            if (Mark->Next != MAXLONGLONG && Mark->Next <= Time)
            {
                KsGenerateEvent(EventEntry);
                Mark->Next = Mark->Interval ? ClockNextMark(Mark, Time) : MAXLONGLONG;
            }
            Next = min(Next, Mark->Next);
        }

        if (Next != MAXLONGLONG)
        {
            Delta = (ULONGLONG)Next - (ULONGLONG)Time;
            DueTime.QuadPart = -(LONGLONG)min(Delta, MAXLONGLONG);
            if (Clock->SetTimer)
                Clock->SetTimer(Clock->Context, &Clock->Timer, DueTime, &Clock->Dpc);
            else
                KeSetTimer(&Clock->Timer, DueTime, &Clock->Dpc);
        }
    }

    KeReleaseSpinLockFromDpcLevel(&Clock->TimeLock);
}

static
VOID
ClockCancelTimer(
    IN PKSIDEFAULTCLOCK Clock)
{
    if (Clock->CancelTimer)
        Clock->CancelTimer(Clock->Context, &Clock->Timer);
    else
        KeCancelTimer(&Clock->Timer);
}

/* Adds a KSEVENT_CLOCK_INTERVAL_MARK or KSEVENT_CLOCK_POSITION_MARK */
NTSTATUS
NTAPI
ClockAddMark(
    IN PIRP Irp,
    IN PKSEVENTDATA EventData,
    IN PKSEVENT_ENTRY EventEntry)
{
    PFILE_OBJECT FileObject = IoGetCurrentIrpStackLocation(Irp)->FileObject;
    PKSIDEFAULTCLOCK Clock = ((PKSICLOCK)((PKSIOBJECT_HEADER)FileObject->FsContext2)->ObjectType)->DefaultClock;
    PKSCLOCK_MARK Mark = EVENT_MARK(EventEntry);

    if (EventEntry->EventItem->EventId == KSEVENT_CLOCK_INTERVAL_MARK)
    {
        PKSEVENT_TIME_INTERVAL Interval = (PKSEVENT_TIME_INTERVAL)EventData;

        if (Interval->Interval <= 0)
            return STATUS_INVALID_PARAMETER;

        Mark->TimeBase = Interval->TimeBase;
        Mark->Interval = Interval->Interval;
    }
    else
    {
        Mark->TimeBase = ((PKSEVENT_TIME_MARK)EventData)->MarkTime;
        Mark->Interval = 0;
    }
    Mark->Next = Mark->TimeBase;

    ExInterlockedInsertTailList(&Clock->Events, &EventEntry->ListEntry, &Clock->TimeLock);
    KeInsertQueueDpc(&Clock->Dpc, NULL, NULL);
    return STATUS_SUCCESS;
}

static
PKSIDEFAULTCLOCK
ClockFromFileObject(
    IN PFILE_OBJECT FileObject)
{
    PKSIOBJECT_HEADER ObjectHeader = (PKSIOBJECT_HEADER)FileObject->FsContext2;

    ASSERT(ObjectHeader);
    return ((PKSICLOCK)ObjectHeader->ObjectType)->DefaultClock;
}

LONGLONG
FASTCALL
ClockGetPhysicalTime(
    IN PFILE_OBJECT FileObject)
{
    /* It goes on when the stream does not */
    return ClockQueryCounter() - ClockFromFileObject(FileObject)->CreateTime;
}

LONGLONG
FASTCALL
ClockGetCorrelatedTime(
    IN PFILE_OBJECT FileObject,
    OUT PLONGLONG SystemTime)
{
    return ClockQueryTime(ClockFromFileObject(FileObject), SystemTime);
}

LONGLONG
FASTCALL
ClockGetTime(
    IN PFILE_OBJECT FileObject)
{
    LONGLONG SystemTime;

    return ClockQueryTime(ClockFromFileObject(FileObject), &SystemTime);
}

LONGLONG
FASTCALL
ClockGetCorrelatedPhysicalTime(
    IN PFILE_OBJECT FileObject,
    OUT PLONGLONG SystemTime)
{
    LONGLONG Time;
    KIRQL OldIrql;

    /* Nothing may come between the two */
    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    Time = ClockGetPhysicalTime(FileObject);
    *SystemTime = KeQueryInterruptTime();
    KeLowerIrql(OldIrql);
    return Time;
}

NTSTATUS
NTAPI
ClockPropertyTime(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PLONGLONG Time = (PLONGLONG)Data;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    DPRINT("ClockPropertyTime\n");

    *Time = ClockGetTime(IoStack->FileObject);

    Irp->IoStatus.Information = sizeof(LONGLONG);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
ClockPropertyPhysicalTime(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PLONGLONG Time = (PLONGLONG)Data;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    DPRINT("ClockPropertyPhysicalTime\n");

    *Time = ClockGetPhysicalTime(IoStack->FileObject);

    Irp->IoStatus.Information = sizeof(LONGLONG);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
ClockPropertyCorrelatedTime(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PKSCORRELATED_TIME Time = (PKSCORRELATED_TIME)Data;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    DPRINT("ClockPropertyCorrelatedTime\n");

    Time->Time = ClockGetCorrelatedTime(IoStack->FileObject, &Time->SystemTime);

    Irp->IoStatus.Information = sizeof(KSCORRELATED_TIME);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
ClockPropertyCorrelatedPhysicalTime(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PKSCORRELATED_TIME Time = (PKSCORRELATED_TIME)Data;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    DPRINT("ClockPropertyCorrelatedPhysicalTime\n");

    Time->Time = ClockGetCorrelatedPhysicalTime(IoStack->FileObject, &Time->SystemTime);

    Irp->IoStatus.Information = sizeof(KSCORRELATED_TIME);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
ClockPropertyResolution(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PKSICLOCK Clock;
    PKSIOBJECT_HEADER ObjectHeader;
    PIO_STACK_LOCATION IoStack;
    PKSRESOLUTION Resolution = (PKSRESOLUTION)Data;

    DPRINT("ClockPropertyResolution\n");

    /* get stack location */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* get the object header */
    ObjectHeader = (PKSIOBJECT_HEADER)IoStack->FileObject->FsContext2;

    /* sanity check */
    ASSERT(ObjectHeader);

    /* locate ks pin implementation from KSPIN offset */
    Clock = (PKSICLOCK)ObjectHeader->ObjectType;

    Resolution->Error = Clock->DefaultClock->Error;
    Resolution->Granularity = Clock->DefaultClock->Granularity;

    Irp->IoStatus.Information = sizeof(KSRESOLUTION);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
ClockPropertyState(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PKSICLOCK Clock;
    PKSIOBJECT_HEADER ObjectHeader;
    PKSSTATE State = (PKSSTATE)Data;
    PIO_STACK_LOCATION IoStack;

    DPRINT("ClockPropertyState\n");

    /* get stack location */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    /* get the object header */
    ObjectHeader = (PKSIOBJECT_HEADER)IoStack->FileObject->FsContext2;

    /* sanity check */
    ASSERT(ObjectHeader);

    /* locate ks pin implementation from KSPIN offset */
    Clock = (PKSICLOCK)ObjectHeader->ObjectType;

    *State = Clock->DefaultClock->State;
    Irp->IoStatus.Information = sizeof(KSSTATE);

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
ClockPropertyFunctionTable(
    IN PIRP Irp,
    IN PKSIDENTIFIER Request,
    IN OUT PVOID Data)
{
    PKSCLOCK_FUNCTIONTABLE Table = (PKSCLOCK_FUNCTIONTABLE)Data;

    DPRINT("ClockPropertyFunctionTable\n");

    Table->GetCorrelatedPhysicalTime = ClockGetCorrelatedPhysicalTime;
    Table->GetCorrelatedTime = ClockGetCorrelatedTime;
    Table->GetPhysicalTime = ClockGetPhysicalTime;
    Table->GetTime = ClockGetTime;

    Irp->IoStatus.Information = sizeof(KSCLOCK_FUNCTIONTABLE);
    return STATUS_SUCCESS;
}


/*
    @implemented
*/
KSDDKAPI NTSTATUS NTAPI
KsCreateClock(
    IN  HANDLE ConnectionHandle,
    IN  PKSCLOCK_CREATE ClockCreate,
    OUT PHANDLE ClockHandle)
{
    return KspCreateObjectType(ConnectionHandle,
                               KSSTRING_Clock,
                               ClockCreate,
                               sizeof(KSCLOCK_CREATE),
                               GENERIC_READ,
                               ClockHandle);
}

/*
    @implemented
*/
KSDDKAPI
NTSTATUS
NTAPI
KsValidateClockCreateRequest(
    IN  PIRP Irp,
    OUT PKSCLOCK_CREATE* OutClockCreate)
{
    PKSCLOCK_CREATE ClockCreate;
    NTSTATUS Status;
    ULONG Size;

    /* minimum request size */
    Size = sizeof(KSCLOCK_CREATE);

    /* copy create request */
    Status = KspCopyCreateRequest(Irp,
                                  KSSTRING_Clock,
                                  &Size,
                                  (PVOID*)&ClockCreate);

    if (!NT_SUCCESS(Status))
        return Status;

    if (ClockCreate->CreateFlags != 0)
    {
        /* flags must be zero */
        FreeItem(ClockCreate);
        return STATUS_INVALID_PARAMETER;
    }

    *OutClockCreate = ClockCreate;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
IKsClock_DispatchDeviceIoControl(
    IN PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;
    PKSIDEFAULTCLOCK Clock;
    NTSTATUS Status;

    DPRINT("IKsClock_DispatchDeviceIoControl\n");

    /* get current io stack */
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    Clock = ClockFromFileObject(IoStack->FileObject);

    if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_PROPERTY)
        Status = KsPropertyHandler(Irp, 1, ClockPropertySet);
    else if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_ENABLE_EVENT)
        Status = KsEnableEvent(Irp, RTL_NUMBER_OF(ClockEventSet), ClockEventSet, NULL, KSEVENTS_NONE, NULL);
    else if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_KS_DISABLE_EVENT)
        Status = KsDisableEvent(Irp, &Clock->Events, KSEVENTS_SPINLOCK, &Clock->TimeLock);
    else
        Status = STATUS_INVALID_DEVICE_REQUEST;

    DPRINT("IKsClock_DispatchDeviceIoControl Status %lx ResultLength %lu\n", Status, Irp->IoStatus.Information);

    Irp->IoStatus.Status = Status;
    CompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

static
VOID
ClockDereference(
    IN PKSIDEFAULTCLOCK Clock)
{
    if (InterlockedDecrement(&Clock->ReferenceCount) == 0)
    {
        /* The owner is gone, so the clock is stopped, but a new event may have
         * queued the DPC since then */
        ASSERT(IsListEmpty(&Clock->Events));
        KeFlushQueuedDpcs();
        FreeItem(Clock);
    }
}

NTSTATUS
NTAPI
IKsClock_DispatchClose(
    IN PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp)
{
    PFILE_OBJECT FileObject = IoGetCurrentIrpStackLocation(Irp)->FileObject;
    PKSIOBJECT_HEADER ObjectHeader = (PKSIOBJECT_HEADER)FileObject->FsContext2;
    PKSICLOCK Clock = (PKSICLOCK)ObjectHeader->ObjectType;

    KsFreeEventList(FileObject, &Clock->DefaultClock->Events, KSEVENTS_SPINLOCK, &Clock->DefaultClock->TimeLock);
    ClockDereference(Clock->DefaultClock);
    FreeItem(Clock->ClockCreate);
    FreeItem(Clock);
    KsFreeObjectHeader(ObjectHeader);
    FileObject->FsContext2 = NULL;

    Irp->IoStatus.Status = STATUS_SUCCESS;
    CompleteRequest(Irp, IO_NO_INCREMENT);

    return STATUS_SUCCESS;
}

static KSDISPATCH_TABLE DispatchTable =
{
    IKsClock_DispatchDeviceIoControl,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    IKsClock_DispatchClose,
    KsDispatchQuerySecurity,
    KsDispatchSetSecurity,
    KsDispatchFastIoDeviceControlFailure,
    KsDispatchFastReadFailure,
    KsDispatchFastReadFailure,
};

/*
    @implemented
*/
KSDDKAPI
NTSTATUS
NTAPI
KsCreateDefaultClock(
    IN  PIRP Irp,
    IN  PKSDEFAULTCLOCK DefaultClock)
{
    NTSTATUS Status;
    PKSCLOCK_CREATE ClockCreate;
    PKSICLOCK Clock;

    Status = KsValidateClockCreateRequest(Irp, &ClockCreate);
    if (!NT_SUCCESS(Status))
        return Status;

    /* let's allocate the clock struct */
    Clock = AllocateItem(NonPagedPool, sizeof(KSICLOCK));
    if (!Clock)
    {
        FreeItem(ClockCreate);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* now allocate the object header */
    Status = KsAllocateObjectHeader((PVOID*)&Clock->ObjectHeader, 0, NULL, Irp, &DispatchTable);

    /* did it work */
    if (!NT_SUCCESS(Status))
    {
        /* failed */
        FreeItem(ClockCreate);
        FreeItem(Clock);
        return Status;
    }

    /* initialize clock */
    /* FIXME IKsClock */
    Clock->ObjectHeader->ObjectType = (PVOID)Clock;
    Clock->ref = 1;
    Clock->ClockCreate = ClockCreate;
    Clock->DefaultClock = (PKSIDEFAULTCLOCK)DefaultClock;

    /* increment reference count */
    InterlockedIncrement(&Clock->DefaultClock->ReferenceCount);

    return Status;
}

/*
    @implemented
*/
KSDDKAPI
NTSTATUS
NTAPI
KsAllocateDefaultClock(
    OUT PKSDEFAULTCLOCK* DefaultClock)
{
    return KsAllocateDefaultClockEx(DefaultClock, NULL, NULL, NULL, NULL, NULL, 0);
}

/*
    @implemented
*/
KSDDKAPI
NTSTATUS
NTAPI
KsAllocateDefaultClockEx(
    OUT PKSDEFAULTCLOCK* DefaultClock,
    IN  PVOID Context OPTIONAL,
    IN  PFNKSSETTIMER SetTimer OPTIONAL,
    IN  PFNKSCANCELTIMER CancelTimer OPTIONAL,
    IN  PFNKSCORRELATEDTIME CorrelatedTime OPTIONAL,
    IN  const KSRESOLUTION* Resolution OPTIONAL,
    IN  ULONG Flags)
{
    PKSIDEFAULTCLOCK Clock;
    LARGE_INTEGER Frequency;

    if (!DefaultClock)
       return STATUS_INVALID_PARAMETER_1;

    /* allocate default clock */
    Clock = AllocateItem(NonPagedPool, sizeof(KSIDEFAULTCLOCK));
    if (!Clock)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* initialize default clock */
    KeInitializeSpinLock(&Clock->TimeLock);
    KeInitializeTimer(&Clock->Timer);
    KeInitializeDpc(&Clock->Dpc, ClockDpc, Clock);
    ExInitializeRundownProtection(&Clock->OwnerRundown);
    InitializeListHead(&Clock->Events);
    Clock->State = KSSTATE_STOP;
    Clock->CreateTime = ClockQueryCounter();
    Clock->ReferenceCount = 1;
    Clock->Context = Context;
    Clock->SetTimer = SetTimer;
    Clock->CancelTimer = CancelTimer;
    Clock->CorrelatedTime = CorrelatedTime;
    Clock->Flags = Flags;

    /* What the performance counter and the timers of the kernel can do */
    KeQueryPerformanceCounter(&Frequency);
    Clock->Granularity = max(10000000 / Frequency.QuadPart, 1);
    Clock->Error = KeQueryTimeIncrement();

    if (Resolution)
    {
        if (SetTimer)
        {
            Clock->Error = Resolution->Error;
        }

        if (CorrelatedTime)
        {
            Clock->Granularity = Resolution->Granularity;
        }
    }

    *DefaultClock = (PKSDEFAULTCLOCK)Clock;
    return STATUS_SUCCESS;
}

/*
    @implemented
*/
KSDDKAPI
VOID
NTAPI
KsFreeDefaultClock(
    IN  PKSDEFAULTCLOCK DefaultClock)
{
    PKSIDEFAULTCLOCK Clock = (PKSIDEFAULTCLOCK)DefaultClock;
    LONGLONG Time, SystemTime;
    KIRQL OldIrql;

    /* Only the owner calls this. Clients may still have the clock open, but it
     * stands still from now on, and the functions of the owner are not called
     * any more */
    Time = ClockQueryTime(Clock, &SystemTime);
    KeAcquireSpinLock(&Clock->TimeLock, &OldIrql);
    Clock->Time = Time;
    Clock->State = KSSTATE_STOP;
    KeReleaseSpinLock(&Clock->TimeLock, OldIrql);

    ExWaitForRundownProtectionRelease(&Clock->OwnerRundown);
    KeFlushQueuedDpcs();
    ClockCancelTimer(Clock);
    KeFlushQueuedDpcs();

    ClockDereference(Clock);
}

/*
    @implemented
*/
KSDDKAPI
KSSTATE
NTAPI
KsGetDefaultClockState(
    IN  PKSDEFAULTCLOCK DefaultClock)
{
    PKSIDEFAULTCLOCK Clock = (PKSIDEFAULTCLOCK)DefaultClock;
    return Clock->State;
}

/*
    @implemented
*/
KSDDKAPI
VOID
NTAPI
KsSetDefaultClockState(
    IN  PKSDEFAULTCLOCK DefaultClock,
    IN  KSSTATE State)
{
    PKSIDEFAULTCLOCK Clock = (PKSIDEFAULTCLOCK)DefaultClock;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Clock->TimeLock, &OldIrql);
    if (State != Clock->State)
    {
        /* Time goes on only while the clock runs */
        Clock->Time = ClockCurrentTime(Clock);
        Clock->StartTime = ClockQueryCounter();
        Clock->State = State;
    }
    KeReleaseSpinLock(&Clock->TimeLock, OldIrql);

    /* The events depend on it */
    KeInsertQueueDpc(&Clock->Dpc, NULL, NULL);
}

/*
    @implemented
*/
KSDDKAPI
LONGLONG
NTAPI
KsGetDefaultClockTime(
    IN  PKSDEFAULTCLOCK DefaultClock)
{
    LONGLONG SystemTime;

    return ClockQueryTime((PKSIDEFAULTCLOCK)DefaultClock, &SystemTime);
}

/*
    @implemented
*/
KSDDKAPI
VOID
NTAPI
KsSetDefaultClockTime(
    IN  PKSDEFAULTCLOCK DefaultClock,
    IN  LONGLONG Time)
{
    PKSIDEFAULTCLOCK Clock = (PKSIDEFAULTCLOCK)DefaultClock;
    PKSCLOCK_MARK Mark;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Clock->TimeLock, &OldIrql);
    Clock->Time = Time;
    Clock->StartTime = ClockQueryCounter();

    /* After a step back the intervals begin earlier again */
    for (Entry = Clock->Events.Flink; Entry != &Clock->Events; Entry = Entry->Flink)
    {
        Mark = EVENT_MARK(CONTAINING_RECORD(Entry, KSEVENT_ENTRY, ListEntry));
        if (Mark->Interval)
            Mark->Next = min(Mark->Next, ClockNextMark(Mark, Time));
    }
    KeReleaseSpinLock(&Clock->TimeLock, OldIrql);

    KeInsertQueueDpc(&Clock->Dpc, NULL, NULL);
}
