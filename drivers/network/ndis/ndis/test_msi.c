/*
 * PROJECT:     ReactOS NDIS library
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Host unit test for the message signaled interrupts of NDIS 6
 *              miniports (NdisMRegisterInterruptEx).
 *
 * Not built by CMake.  It compiles the interrupt section out of 60io.c:
 *     (echo '/''*'; sed -n '/Interrupt registration . Phase 2/,$p' 60io.c) > msi_60io.h
 *     gcc -std=gnu99 -Wall -o test_msi test_msi.c && ./test_msi
 *
 * A model of the kernel connects three messages, or the line interrupt, and
 * runs service routines and the DPC the way the kernel would.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define _In_
#define _In_opt_
#define _Inout_
#define _Out_
#define VOID void
#define NTAPI
#define TRUE 1
#define FALSE 0
#define UNREFERENCED_PARAMETER(P) ((void)(P))
#define RTL_NUMBER_OF(A) (sizeof(A) / sizeof((A)[0]))
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define RtlCopyMemory memcpy
#define DbgPrint(...) ((void)0)
#define NT_SUCCESS(Status) ((Status) >= 0)
#define NDIS_STATUS_SUCCESS 0
#define NDIS_STATUS_INVALID_PARAMETER (-1)
#define NDIS_STATUS_RESOURCES (-2)
#define CONNECT_LINE_BASED 2
#define CONNECT_MESSAGE_BASED 3
#define CM_RESOURCE_INTERRUPT_LATCHED 1

typedef void *PVOID, *NDIS_HANDLE, **PNDIS_HANDLE;
typedef int NTSTATUS, NDIS_STATUS, LONG;
typedef unsigned int ULONG, *PULONG;
typedef unsigned short USHORT;
typedef unsigned char BOOLEAN, *PBOOLEAN, KIRQL;
typedef uintptr_t ULONG_PTR;
typedef long KSPIN_LOCK, *PKSPIN_LOCK;
typedef enum { LevelSensitive, Latched } KINTERRUPT_MODE;
typedef enum { NDIS_CONNECT_LINE_BASED = 1, NDIS_CONNECT_MESSAGE_BASED } NDIS_INTERRUPT_TYPE;

/* The second ULONG is a list pointer in the kernel's structure on i386 */
typedef struct { ULONG TypeSize, ListEntry; int Connected; } KINTERRUPT, *PKINTERRUPT;
typedef struct { ULONG UnifiedIrql, MessageCount; struct { PKINTERRUPT InterruptObject; } MessageInfo[3]; }
    IO_INTERRUPT_MESSAGE_INFO, *PIO_INTERRUPT_MESSAGE_INFO;
typedef struct _KDPC { void (*Routine)(struct _KDPC *, PVOID, PVOID, PVOID); PVOID Context; int Queued; } KDPC, *PKDPC;
typedef BOOLEAN KSERVICE_ROUTINE(PKINTERRUPT, PVOID);
typedef BOOLEAN KMESSAGE_SERVICE_ROUTINE(PKINTERRUPT, PVOID, ULONG);

typedef struct
{
    ULONG Version;
    struct
    {
        PVOID PhysicalDeviceObject;
        union { PVOID *Generic; PIO_INTERRUPT_MESSAGE_INFO *InterruptMessageTable; PKINTERRUPT *InterruptObject; } ConnectionContext;
        KMESSAGE_SERVICE_ROUTINE *MessageServiceRoutine;
        PVOID ServiceContext;
        PKSPIN_LOCK SpinLock;
        KIRQL SynchronizeIrql;
        BOOLEAN FloatingSave;
        KSERVICE_ROUTINE *FallBackServiceRoutine;
    } MessageBased;
} IO_CONNECT_INTERRUPT_PARAMETERS;

typedef struct
{
    ULONG Version;
    union { PIO_INTERRUPT_MESSAGE_INFO InterruptMessageTable; PKINTERRUPT InterruptObject; } ConnectionContext;
} IO_DISCONNECT_INTERRUPT_PARAMETERS;

typedef struct
{
    struct { USHORT Size; } Header;
    BOOLEAN (*InterruptHandler)(NDIS_HANDLE, PBOOLEAN, PULONG);
    VOID (*InterruptDpcHandler)(NDIS_HANDLE, PVOID, PVOID, PVOID);
    BOOLEAN MsiSupported;
    BOOLEAN MsiSyncWithAllMessages;
    BOOLEAN (*MessageInterruptHandler)(NDIS_HANDLE, ULONG, PBOOLEAN, PULONG);
    VOID (*MessageInterruptDpcHandler)(NDIS_HANDLE, ULONG, PVOID, PVOID, PVOID);
    NDIS_INTERRUPT_TYPE InterruptType;
    PIO_INTERRUPT_MESSAGE_INFO MessageInfoTable;
} NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS, *PNDIS_MINIPORT_INTERRUPT_CHARACTERISTICS;

typedef struct
{
    PVOID PhysicalDeviceObject;
    PKINTERRUPT InterruptObject;
    KSPIN_LOCK IsrLock;
    KDPC InterruptDpc;
    NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS IntChars;
    NDIS_HANDLE MiniportInterruptContext;
    PIO_INTERRUPT_MESSAGE_INFO MsiTable;
    BOOLEAN MsiConnected;
    LONG PendingMessages[2048 / 32];
    LONG LineDpcPending;
    ULONG InterruptVector, InterruptFlags;
    KIRQL InterruptIrql;
    ULONG_PTR InterruptAffinity;
} NDIS6_ADAPTER_EXT, *PNDIS6_ADAPTER_EXT;

/* The model of the kernel */
static int DeviceHasMessages;
static KINTERRUPT Objects[3];
static IO_INTERRUPT_MESSAGE_INFO Table;
static PKSPIN_LOCK ConnectedLock;
static KMESSAGE_SERVICE_ROUTINE *MessageRoutine;
static KSERVICE_ROUTINE *LineRoutine;
static PVOID RoutineContext;
static int LateDpcs;

static PNDIS6_ADAPTER_EXT Ndis6IoExtFromHandle(NDIS_HANDLE Handle) { return Handle; }
static LONG InterlockedExchange(LONG *p, LONG v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static inline LONG InterlockedOr(LONG *p, LONG v) { return __atomic_fetch_or(p, v, __ATOMIC_SEQ_CST); }

static void KeInitializeDpc(PKDPC Dpc, void (*Routine)(PKDPC, PVOID, PVOID, PVOID), PVOID Context)
{
    Dpc->Routine = Routine;
    Dpc->Context = Context;
    Dpc->Queued = 0;
}

static BOOLEAN KeInsertQueueDpc(PKDPC Dpc, PVOID a, PVOID b)
{
    BOOLEAN Inserted = !Dpc->Queued;
    Dpc->Queued = 1;
    return Inserted;
}

static void RunDpc(PKDPC Dpc)
{
    if (Dpc->Queued)
    {
        Dpc->Queued = 0;
        Dpc->Routine(Dpc, Dpc->Context, NULL, NULL);
    }
}

static int AnyConnected(void) { return Objects[0].Connected || Objects[1].Connected || Objects[2].Connected; }

static BOOLEAN KeRemoveQueueDpc(PKDPC Dpc)
{
    /* A service routine that can still run would queue the DPC again */
    LateDpcs += AnyConnected();
    Dpc->Queued = 0;
    return TRUE;
}

static inline void KeFlushQueuedDpcs(void) { }

static NTSTATUS IoConnectInterruptEx(IO_CONNECT_INTERRUPT_PARAMETERS *p)
{
    int i;

    RoutineContext = p->MessageBased.ServiceContext;
    ConnectedLock = p->MessageBased.SpinLock;
    if (!DeviceHasMessages)
    {
        LineRoutine = p->MessageBased.FallBackServiceRoutine;
        Objects[0].Connected = 1;
        Objects[0].ListEntry = 0x81234560;
        *p->MessageBased.ConnectionContext.InterruptObject = &Objects[0];
        p->Version = CONNECT_LINE_BASED;
        return 0;
    }
    MessageRoutine = p->MessageBased.MessageServiceRoutine;
    Table.MessageCount = 3;
    for (i = 0; i < 3; i++)
    {
        Objects[i].Connected = 1;
        Table.MessageInfo[i].InterruptObject = &Objects[i];
    }
    *p->MessageBased.ConnectionContext.InterruptMessageTable = &Table;
    return 0;
}

static NTSTATUS IoConnectInterrupt(PKINTERRUPT *Interrupt, KSERVICE_ROUTINE *Routine, PVOID Context,
                                   PKSPIN_LOCK Lock, ULONG Vector, KIRQL Irql, KIRQL SyncIrql,
                                   KINTERRUPT_MODE Mode, BOOLEAN Share, ULONG_PTR Affinity, BOOLEAN Fp)
{
    return -1;
}

static void IoDisconnectInterrupt(PKINTERRUPT Interrupt) { Interrupt->Connected = 0; }

static inline void IoDisconnectInterruptEx(IO_DISCONNECT_INTERRUPT_PARAMETERS *p)
{
    int i;

    for (i = 0; i < 3; i++)
        p->ConnectionContext.InterruptMessageTable->MessageInfo[i].InterruptObject->Connected = 0;
}

#include "msi_60io.h"

/* The miniport */
static int LineDpcs, MessageDpcs[3];

static BOOLEAN Isr(NDIS_HANDLE c, PBOOLEAN Queue, PULONG t) { *Queue = TRUE; return TRUE; }
static VOID Dpc(NDIS_HANDLE c, PVOID a, PVOID b, PVOID d) { LineDpcs++; }
static BOOLEAN MessageIsr(NDIS_HANDLE c, ULONG Id, PBOOLEAN Queue, PULONG t) { *Queue = TRUE; return TRUE; }
static VOID MessageDpc(NDIS_HANDLE c, ULONG Id, PVOID a, PVOID b, PVOID d) { MessageDpcs[Id]++; }

static int Failures;

static void Check(const char *Name, int Ok)
{
    printf("  %s  %s\n", Ok ? "PASS" : "FAIL", Name);
    Failures += !Ok;
}

static NDIS6_ADAPTER_EXT Ext;
static NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS Chars;
static NDIS_HANDLE Handle;

static void Register(int HasMessages, int MessageHandlers, int Sync)
{
    memset(&Ext, 0, sizeof(Ext));
    memset(&Chars, 0, sizeof(Chars));
    memset(Objects, 0, sizeof(Objects));
    memset(MessageDpcs, 0, sizeof(MessageDpcs));
    LineDpcs = LateDpcs = 0;
    DeviceHasMessages = HasMessages;
    Ext.PhysicalDeviceObject = &Ext;
    Chars.Header.Size = sizeof(Chars);
    Chars.InterruptHandler = Isr;
    Chars.InterruptDpcHandler = Dpc;
    Chars.MsiSupported = TRUE;
    Chars.MsiSyncWithAllMessages = Sync;
    if (MessageHandlers)
    {
        Chars.MessageInterruptHandler = MessageIsr;
        Chars.MessageInterruptDpcHandler = MessageDpc;
    }
    NdisMRegisterInterruptEx(&Ext, &Ext, &Chars, &Handle);
}

int main(void)
{
    printf("message handlers\n");
    Register(1, 1, 1);
    Check("the miniport is told about its messages", Chars.InterruptType == NDIS_CONNECT_MESSAGE_BASED);
    Check("MsiSyncWithAllMessages gives all messages one lock", ConnectedLock != NULL);
    MessageRoutine(&Objects[0], RoutineContext, 0);
    MessageRoutine(&Objects[2], RoutineContext, 2);
    RunDpc(&Ext.InterruptDpc);
    Check("each message gets its own DPC call",
          MessageDpcs[0] == 1 && MessageDpcs[1] == 0 && MessageDpcs[2] == 1 && LineDpcs == 0);
    NdisMDeregisterInterruptEx(Handle);
    Check("every message is disconnected", !AnyConnected());
    Check("before the DPC is removed", LateDpcs == 0);

    printf("messages served by the line handlers\n");
    Register(1, 0, 0);
    Check("no common lock unless asked for", ConnectedLock == NULL);
    MessageRoutine(&Objects[1], RoutineContext, 1);
    RunDpc(&Ext.InterruptDpc);
    Check("the DPC handler of the line runs", LineDpcs == 1);
    NdisMDeregisterInterruptEx(Handle);
    Check("every message is disconnected", !AnyConnected());

    printf("a device without messages\n");
    Register(0, 1, 1);
    Check("the miniport is told about the line", Chars.InterruptType == NDIS_CONNECT_LINE_BASED);
    LineRoutine(&Objects[0], RoutineContext);
    RunDpc(&Ext.InterruptDpc);
    Check("the DPC handler of the line runs", LineDpcs == 1 && MessageDpcs[0] == 0);
    if (Chars.InterruptType == NDIS_CONNECT_LINE_BASED)
        NdisMDeregisterInterruptEx(Handle);
    Check("the line is disconnected", !AnyConnected());

    printf("%d failures\n", Failures);
    return Failures != 0;
}
