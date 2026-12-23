/*
 * PROJECT:     ReactOS Storport Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Host unit test for the locks of message signaled interrupts.
 *
 * Not built by CMake.  It compiles the functions under test out of fdo.c:
 *     sed -n -e 's/\r$//' \
 *         -e '/^PortFdoConnectMessageInterrupt(/,/^}/{s/^PortFdoConnect/static NTSTATUS &/;p}' \
 *         -e '/^PortFdoAcquireInterruptLocks(/,/^}/{s/^PortFdoAcquire/static KIRQL &/;p}' \
 *         -e '/^PortFdoReleaseInterruptLocks(/,/^}/{s/^PortFdoRelease/static VOID &/;p}' \
 *         fdo.c > msglock_fdo.h
 *     gcc -std=gnu99 -Wall -o test_msglock test_msglock.c && ./test_msglock
 *
 * A miniport with InterruptSynchronizeAll must never have two of its message
 * routines running at once, one with InterruptSynchronizePerMessage may.  The
 * port must be able to hold off all routines in both modes, without taking a
 * lock twice.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define _In_
#define VOID void
#define TRUE 1
#define FALSE 0
#define DISPATCH_LEVEL 2
#define CONNECT_LINE_BASED 2
#define CONNECT_MESSAGE_BASED 3
#define STATUS_SUCCESS 0
#define NT_SUCCESS(Status) ((Status) >= 0)
#define DPRINT1(...) ((void)0)
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define max(a, b) (((a) > (b)) ? (a) : (b))

typedef int NTSTATUS;
typedef unsigned int ULONG;
typedef unsigned char KIRQL, BOOLEAN;
typedef long KSPIN_LOCK, *PKSPIN_LOCK;
typedef struct { PKSPIN_LOCK ActualLock; KSPIN_LOCK OwnLock; KIRQL SynchronizeIrql; } KINTERRUPT, *PKINTERRUPT;
typedef struct { PKINTERRUPT InterruptObject; KIRQL Irql; } IO_INTERRUPT_MESSAGE_INFO_ENTRY;
typedef struct { KIRQL UnifiedIrql; ULONG MessageCount; IO_INTERRUPT_MESSAGE_INFO_ENTRY MessageInfo[3]; }
    IO_INTERRUPT_MESSAGE_INFO, *PIO_INTERRUPT_MESSAGE_INFO;
typedef enum { InterruptSynchronizeAll, InterruptSynchronizePerMessage } INTERRUPT_SYNCHRONIZATION_MODE;

typedef struct
{
    ULONG Version;
    struct
    {
        void *PhysicalDeviceObject;
        union { PIO_INTERRUPT_MESSAGE_INFO *InterruptMessageTable; } ConnectionContext;
        void *MessageServiceRoutine;
        void *ServiceContext;
        PKSPIN_LOCK SpinLock;
        KIRQL SynchronizeIrql;
        BOOLEAN FloatingSave;
        void *FallBackServiceRoutine;
    } MessageBased;
} IO_CONNECT_INTERRUPT_PARAMETERS;

typedef struct
{
    void *PhysicalDevice;
    PKINTERRUPT Interrupt;
    ULONG InterruptIrql;
    BOOLEAN MessageInterrupts;
    PIO_INTERRUPT_MESSAGE_INFO MessageInfo;
    KSPIN_LOCK MessageLock;
    struct { struct { INTERRUPT_SYNCHRONIZATION_MODE InterruptSynchronizationMode; } PortConfig; } Miniport;
} FDO_DEVICE_EXTENSION, *PFDO_DEVICE_EXTENSION;

static KIRQL CurrentIrql;
static int Deadlocks;
static KINTERRUPT Interrupts[3];
static IO_INTERRUPT_MESSAGE_INFO Table;
static char PortFdoMessageInterruptRoutine[1], PortFdoInterruptRoutine[1];

static KIRQL KeGetCurrentIrql(void) { return CurrentIrql; }
static inline void KeInitializeSpinLock(PKSPIN_LOCK Lock) { *Lock = 0; }

static KIRQL KeAcquireInterruptSpinLock(PKINTERRUPT Interrupt)
{
    KIRQL OldIrql = CurrentIrql;

    if (*Interrupt->ActualLock)
        Deadlocks++;
    *Interrupt->ActualLock = 1;
    if (CurrentIrql < Interrupt->SynchronizeIrql)
        CurrentIrql = Interrupt->SynchronizeIrql;
    return OldIrql;
}

static void KeReleaseInterruptSpinLock(PKINTERRUPT Interrupt, KIRQL OldIrql)
{
    *Interrupt->ActualLock = 0;
    CurrentIrql = OldIrql;
}

/* What the kernel documents: with a lock, all messages use it at the highest IRQL */
static NTSTATUS IoConnectInterruptEx(IO_CONNECT_INTERRUPT_PARAMETERS *Parameters)
{
    static const KIRQL Irqls[3] = { 7, 10, 8 };
    PKSPIN_LOCK Lock = Parameters->MessageBased.SpinLock;
    int i;

    memset(Interrupts, 0, sizeof(Interrupts));
    Table.UnifiedIrql = Lock ? 10 : 0;
    Table.MessageCount = 3;
    for (i = 0; i < 3; i++)
    {
        Interrupts[i].ActualLock = Lock ? Lock : &Interrupts[i].OwnLock;
        Interrupts[i].SynchronizeIrql = Lock ? 10 : Irqls[i];
        Table.MessageInfo[i].InterruptObject = &Interrupts[i];
        Table.MessageInfo[i].Irql = Irqls[i];
    }
    *Parameters->MessageBased.ConnectionContext.InterruptMessageTable = &Table;
    return STATUS_SUCCESS;
}

#include "msglock_fdo.h"

static int Failures;

static void Check(const char *Mode, const char *Name, int Ok)
{
    printf("  %s  %s: %s\n", Ok ? "PASS" : "FAIL", Mode, Name);
    Failures += !Ok;
}

/* Whether the kernel could run the routine of a message now on another processor */
static int CanRun(int Message) { return *Interrupts[Message].ActualLock == 0; }

static void TestMode(const char *Name, INTERRUPT_SYNCHRONIZATION_MODE Mode)
{
    FDO_DEVICE_EXTENSION Fdo;
    KIRQL OldIrql;

    memset(&Fdo, 0, sizeof(Fdo));
    Fdo.Miniport.PortConfig.InterruptSynchronizationMode = Mode;
    CurrentIrql = 0;
    Deadlocks = 0;

    PortFdoConnectMessageInterrupt(&Fdo);
    Check(Name, "interrupt IRQL is the highest one", Fdo.InterruptIrql == 10);

    /* The routine of message 0 runs */
    OldIrql = KeAcquireInterruptSpinLock(&Interrupts[0]);
    Check(Name, "other messages while one runs",
          CanRun(1) == (Mode == InterruptSynchronizePerMessage) && CanRun(2) == CanRun(1));
    KeReleaseInterruptSpinLock(&Interrupts[0], OldIrql);

    OldIrql = PortFdoAcquireInterruptLocks(&Fdo);
    Check(Name, "the port holds off all messages", !CanRun(0) && !CanRun(1) && !CanRun(2));
    Check(Name, "at the interrupt IRQL", CurrentIrql == 10);
    PortFdoReleaseInterruptLocks(&Fdo, OldIrql);
    Check(Name, "and lets go of them", CanRun(0) && CanRun(1) && CanRun(2) && CurrentIrql == 0);
    Check(Name, "no lock is taken twice", Deadlocks == 0);
}

int main(void)
{
    TestMode("synchronize all", InterruptSynchronizeAll);
    TestMode("per message", InterruptSynchronizePerMessage);
    printf("%d failures\n", Failures);
    return Failures != 0;
}
