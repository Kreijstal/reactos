/*
 * PROJECT:     ReactOS Storport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host unit test for the queues of the LUNs and of the adapter.
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 *
 * Not built by CMake.  It compiles the functions under test out of the driver:
 *     sed -n -e 's/\r$//' -e '/^ \* @brief Whether the first waiting request/,/^PortPdoScsi(/p' \
 *         srb.c | sed -e '1i/**' | head -n -3 > flowcontrol_new.h
 *     sed -n -e 's/\r$//' -e '/^ \* @brief Takes the requests that can be issued/,/^ \* @brief Takes the requests of all/p' \
 *         srb.c | sed -e '1i/**' | head -n -2 > flowcontrol_done.h
 *     gcc -std=gnu99 -Wall -o test_flowcontrol test_flowcontrol.c && ./test_flowcontrol
 *
 * Every request must reach the miniport exactly once and for its own LUN, in the
 * order it came, neither limit may be exceeded, an ordered request must be alone
 * at its LUN, and nothing may be left waiting while there is room for it. A busy
 * LUN or adapter gets nothing until enough requests have completed, and a paused
 * one nothing until the pause is over.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#define _In_
#define _Inout_
#define VOID void
#define TRUE 1
#define FALSE 0
#define MAXULONG 0xFFFFFFFFu
#define TEST_FLAG(Flags, Bit) (((Flags) & (Bit)) != 0)
#define SRB_FLAGS_QUEUE_ACTION_ENABLE 0x2
#define SRB_FLAGS_BYPASS_FROZEN_QUEUE 0x10
#define SRB_FLAGS_BYPASS_LOCKED_QUEUE 0x20
#define SRB_SIMPLE_TAG_REQUEST 0x20
#define SRB_ORDERED_QUEUE_TAG_REQUEST 0x22
#define CONTAINING_RECORD(p, t, f) ((t *)((char *)(p) - offsetof(t, f)))

typedef unsigned int ULONG;
typedef int LONG;
typedef unsigned char UCHAR, BOOLEAN;
typedef struct _LIST_ENTRY { struct _LIST_ENTRY *Flink, *Blink; } LIST_ENTRY, *PLIST_ENTRY;
typedef struct { ULONG SrbFlags; UCHAR QueueAction; } SCSI_REQUEST_BLOCK, *PSCSI_REQUEST_BLOCK;
typedef int KLOCK_QUEUE_HANDLE;

typedef struct
{
    BOOLEAN IsLocked, IsFrozen, IsWaitingForFdo;
    volatile LONG RemainingBusyRequests, RemainingPauseTime;
    ULONG StrongOrderedCount, OutstandingRequestCount;
    LIST_ENTRY ActiveRequestsListHead, AwaitingRequestsListHead, WaitingPdoEntry;
} PDO_IO_FLOW_CONTROL, *PPDO_IO_FLOW_CONTROL;
typedef struct
{
    int Lock;
    BOOLEAN IsResetting;
    volatile LONG RemainingBusyRequests, RemainingPauseTime;
    ULONG OutstandingRequestCount;
    LIST_ENTRY WaitingPdoListHead;
} FDO_IO_FLOW_CONTROL, *PFDO_IO_FLOW_CONTROL;
typedef struct { FDO_IO_FLOW_CONTROL FlowControl; ULONG OutstandingRequestMax; } FDO_DEVICE_EXTENSION, *PFDO_DEVICE_EXTENSION;
typedef struct { PDO_IO_FLOW_CONTROL FlowControl; ULONG OutstandingRequestMax, LastIssued; } PDO_DEVICE_EXTENSION, *PPDO_DEVICE_EXTENSION;
typedef struct
{
    LIST_ENTRY FdoEntry, PdoEntry;
    PPDO_DEVICE_EXTENSION PdoExtension;
    PSCSI_REQUEST_BLOCK Srb;
    BOOLEAN IsOutstanding, StrongOrdered;
    SCSI_REQUEST_BLOCK TheSrb;
    ULONG Number, Issued, Done;
} QUEUED_REQUEST_REFERENCE, *PQUEUED_REQUEST_REFERENCE;

static int Failures, Locked;
#define Check(c, m) do { if (!(c)) { if (Failures++ < 10) printf("FAIL line %d: %s\n", __LINE__, m); } } while (0)

static void InitializeListHead(PLIST_ENTRY h) { h->Flink = h->Blink = h; }
static BOOLEAN IsListEmpty(PLIST_ENTRY h) { return h->Flink == h; }
static void RemoveEntryList(PLIST_ENTRY e) { e->Blink->Flink = e->Flink; e->Flink->Blink = e->Blink; }
static PLIST_ENTRY RemoveHeadList(PLIST_ENTRY h) { PLIST_ENTRY e = h->Flink; RemoveEntryList(e); return e; }
static void InsertTailList(PLIST_ENTRY h, PLIST_ENTRY e)
{
    e->Flink = h; e->Blink = h->Blink; h->Blink->Flink = e; h->Blink = e;
}
static void KeAcquireInStackQueuedSpinLock(int *l, int *h) { Check(!Locked, "recursive lock"); Locked = 1; }
static void KeReleaseInStackQueuedSpinLock(int *h) { Locked = 0; }
#define StorpCheckFlowControl(Fdo) ((void)0)

static LONG InterlockedCompareExchange(volatile LONG *p, LONG New, LONG Old) { return __sync_val_compare_and_swap(p, Old, New); }

#define LUNS 6
#define REQUESTS 4000
static FDO_DEVICE_EXTENSION Fdo;
static PDO_DEVICE_EXTENSION Pdo[LUNS];
static QUEUED_REQUEST_REFERENCE Requests[REQUESTS], *Active[REQUESTS];
static ULONG ActiveCount;

static void PortPdoIssueRequest(PPDO_DEVICE_EXTENSION PdoExtension, PQUEUED_REQUEST_REFERENCE Request)
{
    ULONG i, Same = 0;

    Check(!Locked, "issued with the lock held");
    Check(PdoExtension == Request->PdoExtension, "the wrong LUN");
    Check(Request->Issued++ == 0, "issued twice");
    Check(Request->Number > PdoExtension->LastIssued, "out of order");
    PdoExtension->LastIssued = Request->Number;
    for (i = 0; i < ActiveCount; i++)
    {
        if (Active[i]->PdoExtension == PdoExtension)
        {
            Same++;
            Check(!Active[i]->StrongOrdered && !Request->StrongOrdered, "an ordered request is not alone");
        }
    }
    Active[ActiveCount++] = Request;
    Check(Same < PdoExtension->OutstandingRequestMax, "too many for the LUN");
    Check(ActiveCount <= Fdo.OutstandingRequestMax, "too many for the adapter");
    Check(!Fdo.FlowControl.RemainingBusyRequests && !Fdo.FlowControl.RemainingPauseTime, "the adapter is not ready");
    Check(!PdoExtension->FlowControl.RemainingBusyRequests && !PdoExtension->FlowControl.RemainingPauseTime, "the LUN is not ready");
}

#include "flowcontrol_new.h"
#include "flowcontrol_done.h"

static void Complete(ULONG Index)
{
    PQUEUED_REQUEST_REFERENCE Request = Active[Index];
    PPDO_DEVICE_EXTENSION PdoExtension = Request->PdoExtension;
    LIST_ENTRY IssueListHead;

    Active[Index] = Active[--ActiveCount];
    Request->Done++;
    /* As PortCompleteRequest does */
    InitializeListHead(&IssueListHead);
    Fdo.FlowControl.OutstandingRequestCount--;
    RemoveEntryList(&Request->PdoEntry);
    --PdoExtension->FlowControl.OutstandingRequestCount;
    if (Request->StrongOrdered)
        --PdoExtension->FlowControl.StrongOrderedCount;
    PortCountBusyRequest(&Fdo.FlowControl.RemainingBusyRequests, Fdo.FlowControl.OutstandingRequestCount);
    PortCountBusyRequest(&PdoExtension->FlowControl.RemainingBusyRequests, PdoExtension->FlowControl.OutstandingRequestCount);
    PortTakeRequestsOnCompletion(PdoExtension, &Fdo, &IssueListHead);
    PortIssueRequestList(&IssueListHead);
}

/* As PortRestartQueuesDpc does */
static void Restart(ULONG Luns)
{
    LIST_ENTRY IssueListHead;
    ULONG i;

    InitializeListHead(&IssueListHead);
    if (Fdo.FlowControl.OutstandingRequestCount == 0)
        Fdo.FlowControl.RemainingBusyRequests = 0;
    for (i = 0; i < Luns; i++)
    {
        if (Pdo[i].FlowControl.OutstandingRequestCount == 0)
            Pdo[i].FlowControl.RemainingBusyRequests = 0;
        PortTakeRequestsOnCompletion(&Pdo[i], &Fdo, &IssueListHead);
    }
    PortIssueRequestList(&IssueListHead);
}

/* The miniport holds the adapter or a LUN back, or lets it go */
static void Hold(ULONG Luns)
{
    PPDO_IO_FLOW_CONTROL Flow = &Pdo[rand() % Luns].FlowControl;

    switch (rand() % 6)
    {
        case 0: Fdo.FlowControl.RemainingBusyRequests = rand() % 5; break;
        case 1: Flow->RemainingBusyRequests = rand() % 5; break;
        case 2: Fdo.FlowControl.RemainingPauseTime = 1; break;
        case 3: Flow->RemainingPauseTime = 1; break;
        default:
        {
            ULONG i;
            Fdo.FlowControl.RemainingPauseTime = 0;
            for (i = 0; i < Luns; i++)
                Pdo[i].FlowControl.RemainingPauseTime = 0;
        }
    }
    Restart(Luns);
}

static BOOLEAN IsHeld(ULONG Luns)
{
    ULONG i;

    for (i = 0; i < Luns; i++)
    {
        if (!IsListEmpty(&Pdo[i].FlowControl.AwaitingRequestsListHead))
            return TRUE;
    }
    return FALSE;
}

static void Run(ULONG Luns, ULONG FdoMax, ULONG PdoMax, int OrderedPercent, int HoldPercent, unsigned Seed)
{
    ULONG i, Next = 0, Sum;

    srand(Seed);
    memset(&Fdo, 0, sizeof(Fdo));
    memset(Pdo, 0, sizeof(Pdo));
    memset(Requests, 0, sizeof(Requests));
    ActiveCount = 0;
    Fdo.OutstandingRequestMax = FdoMax;
    InitializeListHead(&Fdo.FlowControl.WaitingPdoListHead);
    for (i = 0; i < LUNS; i++)
    {
        Pdo[i].OutstandingRequestMax = PdoMax;
        InitializeListHead(&Pdo[i].FlowControl.ActiveRequestsListHead);
        InitializeListHead(&Pdo[i].FlowControl.AwaitingRequestsListHead);
    }

    while (Next < REQUESTS || ActiveCount != 0 || IsHeld(Luns))
    {
        if (rand() % 100 < HoldPercent)
        {
            Hold(Luns);
        }
        else if (Next < REQUESTS && (ActiveCount == 0 || rand() % 100 < 60))
        {
            PQUEUED_REQUEST_REFERENCE Request = &Requests[Next++];

            Request->Number = Next;
            Request->Srb = &Request->TheSrb;
            Request->PdoExtension = &Pdo[rand() % Luns];
            Request->TheSrb.SrbFlags = SRB_FLAGS_QUEUE_ACTION_ENABLE;
            Request->TheSrb.QueueAction = SRB_SIMPLE_TAG_REQUEST;
            if (rand() % 100 < OrderedPercent)
            {
                if (rand() & 1)
                    Request->TheSrb.SrbFlags = 0;
                else
                    Request->TheSrb.QueueAction = SRB_ORDERED_QUEUE_TAG_REQUEST;
            }
            PortPdoScheduleRequestFlowControlled(Request->PdoExtension, &Fdo, Request);
        }
        else if (ActiveCount != 0)
        {
            Complete(rand() % ActiveCount);
        }

        /* Nothing may wait for no reason */
        for (i = 0, Sum = 0; i < Luns; i++)
        {
            PPDO_IO_FLOW_CONTROL Flow = &Pdo[i].FlowControl;

            Sum += Flow->OutstandingRequestCount;
            if (!IsListEmpty(&Flow->AwaitingRequestsListHead) && ActiveCount < FdoMax &&
                !Flow->RemainingBusyRequests && !Flow->RemainingPauseTime &&
                !Fdo.FlowControl.RemainingBusyRequests && !Fdo.FlowControl.RemainingPauseTime)
            {
                PQUEUED_REQUEST_REFERENCE First = CONTAINING_RECORD(Flow->AwaitingRequestsListHead.Flink,
                                                                    QUEUED_REQUEST_REFERENCE, PdoEntry);
                Check(Flow->OutstandingRequestCount == PdoMax || Flow->StrongOrderedCount ||
                      (First->StrongOrdered && Flow->OutstandingRequestCount), "waits although there is room");
            }
        }
        Check(Sum == ActiveCount && Sum == Fdo.FlowControl.OutstandingRequestCount, "the counts");
    }

    for (i = 0; i < REQUESTS; i++)
        Check(Requests[i].Issued == 1 && Requests[i].Done == 1, "a request was lost");
}

int main(void)
{
    unsigned Seed;

    for (Seed = 1; Seed <= 40; Seed++)
    {
        Run(1, 8, 8, 0, 0, Seed);
        Run(1, 8, 8, 0, 10, Seed);
        Run(1, 8, 254, 5, 0, Seed);
        Run(1, 8, 254, 5, 10, Seed);
        Run(2, 8, 254, 0, 0, Seed);
        Run(2, 8, 254, 0, 10, Seed);
        Run(LUNS, 1, 3, 10, 0, Seed);
        Run(LUNS, 1, 3, 10, 10, Seed);
        Run(LUNS, 16, 4, 20, 0, Seed);
        Run(LUNS, 16, 4, 20, 10, Seed);
        Run(LUNS, 1000, 32, 2, 0, Seed);
        Run(LUNS, 1000, 32, 2, 10, Seed);
    }
    printf("%d failures\n", Failures);
    return Failures != 0;
}
