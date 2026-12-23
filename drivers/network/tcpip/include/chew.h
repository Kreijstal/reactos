/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS kernel
 * FILE:            include/reactos/chew/chew.h
 * PURPOSE:         Common Highlevel Executive Worker
 *
 * PROGRAMMERS:     arty (ayerkes@speakeasy.net)
 */

#ifndef _REACTOS_CHEW_H
#define _REACTOS_CHEW_H

/**
 * Initialize CHEW, given a device object (since IoAllocateWorkItem relies on
 * it).
 */
VOID ChewInit(PDEVICE_OBJECT DeviceObject);

/**
 * Shutdown CHEW, waits for remaining work items.
 */
VOID ChewShutdown(VOID);

/**
 * Creates and queues a work item.
 */
BOOLEAN ChewCreate(VOID (*Worker)(PVOID), PVOID WorkerContext);

/**
 * A queue whose entries are processed one after the other, in the order they were
 * queued in. Work items of ChewCreate run on several processors in any order.
 */
typedef struct _CHEW_QUEUE
{
    KSPIN_LOCK Lock;
    LIST_ENTRY Entries;
    VOID (*Worker)(PLIST_ENTRY Entry);
    BOOLEAN Active;     /* A work item takes the entries off the queue */
    BOOLEAN Stopped;
    KEVENT Idle;        /* Set while not Active */
} CHEW_QUEUE, *PCHEW_QUEUE;

VOID ChewQueueInit(PCHEW_QUEUE Queue, VOID (*Worker)(PLIST_ENTRY Entry));

/**
 * Queues an entry. Returns FALSE if there is no memory or the queue is stopped, and
 * the entry stays the caller's then.
 */
BOOLEAN ChewQueueInsert(PCHEW_QUEUE Queue, PLIST_ENTRY Entry);

/**
 * Accepts no more entries, and waits until all others are processed.
 */
VOID ChewQueueStop(PCHEW_QUEUE Queue);

#endif/*_REACTOS_CHEW_H*/
