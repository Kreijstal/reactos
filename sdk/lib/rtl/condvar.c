/*
 * COPYRIGHT:         See COPYING in the top level directory
 * PROJECT:           ReactOS system libraries
 * PURPOSE:           Condition Variable Routines
 * PROGRAMMERS:       Thomas Weidenmueller <w3seek@reactos.com>
 *                    Stephan A. R�ger
 */

/* NOTE: This functionality can be optimized for releasing single
   threads or for releasing all waiting threads at once. This
   implementation is optimized for releasing a single thread at a time.
   It wakes up sleeping threads in FIFO order.

   Like Windows 8 and later, the NT 6.2+ build blocks a sleeper with
   NtWaitForAlertByThreadId and wakes it with NtAlertThreadByThreadId. The
   alert latches and never waits for its target, so a wake cannot block:
   not on a sleeper that has not reached its wait yet, and not on one that
   will never get there because ExitProcess terminated it while it slept
   (a DLL_PROCESS_DETACH routine that wakes a condition variable, as Mesa's
   util_queue does, runs after every other thread is gone). Older builds
   rendezvous on the keyed event, where the waker blocks until its sleeper
   arrives, as on Windows Vista and 7. */

/* INCLUDES ******************************************************************/

#include <rtl_vista.h>

#define NDEBUG
#include <debug.h>

/* INTERNAL TYPES ************************************************************/

#define COND_VAR_UNUSED_FLAG         ((ULONG_PTR)1)
#define COND_VAR_LOCKED_FLAG         ((ULONG_PTR)2)
#define COND_VAR_FLAGS_MASK          ((ULONG_PTR)3)
#define COND_VAR_ADDRESS_MASK        (~COND_VAR_FLAGS_MASK)

typedef struct _COND_VAR_WAIT_ENTRY
{
    /* ListEntry must have an alignment of at least 32-bits, since we
       want COND_VAR_ADDRESS_MASK to cover all of the address. */
    LIST_ENTRY ListEntry;
    PVOID WaitKey;
    /* The next entry the same wake releases, once off the list */
    struct _COND_VAR_WAIT_ENTRY *NextToWake;
#if (NTDDI_VERSION >= NTDDI_WIN8)
    /* The sleeper, for NtAlertThreadByThreadId */
    HANDLE ThreadId;
    /* Set by the waker once it is done with the entry; the sleeper
       returns, and frees the entry, only after it sees this */
    LONG Woken;
#endif
    BOOLEAN ListRemovalHandled;
} COND_VAR_WAIT_ENTRY, * PCOND_VAR_WAIT_ENTRY;

#define CONTAINING_COND_VAR_WAIT_ENTRY(address, field) \
    CONTAINING_RECORD(address, COND_VAR_WAIT_ENTRY, field)

/* INTERNAL FUNCTIONS ********************************************************/

FORCEINLINE
ULONG_PTR
InternalCmpXChgCondVarAcq(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable,
                          IN ULONG_PTR Exchange,
                          IN ULONG_PTR Comperand)
{
    return (ULONG_PTR)InterlockedCompareExchangePointerAcquire(&ConditionVariable->Ptr,
                                                               (PVOID)Exchange,
                                                               (PVOID)Comperand);
}

FORCEINLINE
ULONG_PTR
InternalCmpXChgCondVarRel(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable,
                          IN ULONG_PTR Exchange,
                          IN ULONG_PTR Comperand)
{
    return (ULONG_PTR)InterlockedCompareExchangePointerRelease(&ConditionVariable->Ptr,
                                                               (PVOID)Exchange,
                                                               (PVOID)Comperand);
}

FORCEINLINE
BOOLEAN *
InternalGetListRemovalHandledFlag(IN PCOND_VAR_WAIT_ENTRY Entry)
{
    return (BOOLEAN *)&Entry->ListRemovalHandled;
}

static
PCOND_VAR_WAIT_ENTRY
InternalLockCondVar(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable,
                    IN PCOND_VAR_WAIT_ENTRY InsertEntry OPTIONAL,
                    IN BOOLEAN * AbortIfLocked OPTIONAL)
{
    /* InsertEntry and AbortIfLocked may be NULL on entry. This routine
       will return NULL if the lock was not acquired. Otherwise it has
       successfully acquired the lock and the return value is a valid
       reference to the list head associated with ConditionVariable.
       The caller must in this case call InternalUnlockCondVar later
       in order to unlock the condition variable.

       If InsertEntry is NULL and there are no entries on the list, this
       routine will not acquire the lock and return NULL. If InsertEntry
       is not NULL this routine ensures that InsertEntry will be on the
       list when it returns successfully.

       If the lock is owned by another thread and AbortIfLocked is NULL,
       this routine will block until it acquires the lock. If AbortIfLocked
       is not NULL and the lock is owned by another thread, this routine
       will periodically check if *AbortIfLocked is nonzero and if so, will
       return NULL instead of continuing the wait. */

    ULONG_PTR OldVal = (ULONG_PTR)ConditionVariable->Ptr;

    for (;;)
    {
        ULONG_PTR NewVal, LockRes;
        PLIST_ENTRY OldListHead;

        if (OldVal & COND_VAR_LOCKED_FLAG)
        {
            /* The locked flag is set, indicating someone else currently
               holds the lock. We'll spin until this flag becomes
               clear or we're asked to abort. */
            YieldProcessor();

            if ((AbortIfLocked != NULL) && *AbortIfLocked)
            {
                /* The caller wants us to abort in this case. */
                return NULL;
            }

            /* Refresh OldVal and try again. */
            OldVal = *(ULONG_PTR *)&ConditionVariable->Ptr;
            continue;
        }

        /* Retrieve the list head currently associated with the
           condition variable. */
        OldListHead = (PLIST_ENTRY)(OldVal & COND_VAR_ADDRESS_MASK);
        if (InsertEntry == NULL)
        {
            /* The caller doesn't want to put any entry on the list. */
            if (OldListHead == NULL)
            {
                /* The list is empty, so there is nothing to lock. */
                return NULL;
            }

            /* The list isn't empty. In this case we need to preserve
               all of OldVal. */
            NewVal = OldVal;
        }
        else
        {
            /* Let InsertEntry be the new list head. Preserve only the
               bits inside the COND_VAR_FLAGS_MASK range. */
            NewVal = ((OldVal & COND_VAR_FLAGS_MASK) |
                      (ULONG_PTR)&InsertEntry->ListEntry);
        }

        /* Set the flag that indicates someone is holding the lock and
           try to update the condition variable thread-safe. */
        NewVal |= COND_VAR_LOCKED_FLAG;
        LockRes = InternalCmpXChgCondVarAcq(ConditionVariable, NewVal, OldVal);
        if (LockRes == OldVal)
        {
            /* We successfully updated ConditionVariable the way we
               wanted and now hold the lock. */
            if (InsertEntry == NULL)
            {
                /* We know that OldVal contains a valid address in
                   this case. */
                ASSERT(OldListHead != NULL);
                return CONTAINING_COND_VAR_WAIT_ENTRY(OldListHead, ListEntry);
            }

            /* InsertEntry is not on the list yet, so add it. In any
               case InsertEntry will be the new list head. */
            if (OldListHead == NULL)
            {
                /* List was empty before. */
                InitializeListHead(&InsertEntry->ListEntry);
            }
            else
            {
                /* Make InsertEntry the last entry of the old list.
                   As InsertEntry will take the role as new list head,
                   OldListHead will become the second entry (InsertEntry->Flink)
                   on the new list. */
                InsertTailList(OldListHead, &InsertEntry->ListEntry);
            }

            return InsertEntry;
        }

        /* We didn't manage to update ConditionVariable, so try again. */
        OldVal = LockRes;
    }
}

static
VOID
InternalUnlockCondVar(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable,
                      IN PCOND_VAR_WAIT_ENTRY RemoveEntry OPTIONAL)
{
    /* This routine assumes that the lock is being held on entry.
       RemoveEntry may be NULL. If it is not NULL, this routine
       assumes that RemoveEntry is on the list and will remove it
       before releasing the lock. */
    ULONG_PTR OldVal = (ULONG_PTR)ConditionVariable->Ptr;
    PLIST_ENTRY NewHeadEntry;

    ASSERT((OldVal & COND_VAR_LOCKED_FLAG) &&
           (OldVal & COND_VAR_ADDRESS_MASK));

    NewHeadEntry = (PLIST_ENTRY)(OldVal & COND_VAR_ADDRESS_MASK);
    if (RemoveEntry != NULL)
    {
        /* We have to drop RemoveEntry from the list. */
        if (&RemoveEntry->ListEntry == NewHeadEntry)
        {
            /* RemoveEntry is the list head. */
            if (!IsListEmpty(NewHeadEntry))
            {
                /* The second entry in the list will become the new
                   list head. It's from the thread that arrived
                   right before the owner of RemoveEntry. */
                NewHeadEntry = NewHeadEntry->Flink;
                RemoveEntryList(&RemoveEntry->ListEntry);
            }
            else
            {
                /* The list will be empty, so discard the list. */
                NewHeadEntry = NULL;
            }
        }
        else
        {
            /* RemoveEntry is not the list head. The current list head
               will remain. */
            RemoveEntryList(&RemoveEntry->ListEntry);
        }

        /* Indicate to the owner of RemoveEntry that the entry
           was removed from the list. RemoveEntry may not be touched
           from here on. We don't use volatile semantics here since
           the cache will anyway be flushed soon when we update
           ConditionVariable. */
        RemoveEntry->ListRemovalHandled = TRUE;
    }

    /* Now unlock thread-safe, while preserving any flags within the
       COND_VAR_FLAGS_MASK range except for COND_VAR_LOCKED_FLAG. */
    for (;;)
    {
        ULONG_PTR NewVal = ((OldVal & (COND_VAR_FLAGS_MASK ^ COND_VAR_LOCKED_FLAG)) |
                            (ULONG_PTR)NewHeadEntry);
        ULONG_PTR LockRes = InternalCmpXChgCondVarRel(ConditionVariable, NewVal, OldVal);
        if (LockRes == OldVal)
        {
            /* We unlocked. */
            break;
        }

        /* Try again. */
        OldVal = LockRes;
    }
}

static
VOID
InternalWake(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable,
             IN BOOLEAN ReleaseAll)
{
    /* If ReleaseAll is zero on entry, one thread at most will be woken.
       Otherwise all waiting threads are woken. Wakeups happen in FIFO
       order.

       A woken entry is taken off the list and marked as handled under
       the lock, then released once the lock is dropped. A sleeper that
       has left the caller's lock but not yet started waiting, or whose
       wait just timed out, still gets the wakeup, as InternalSleep
       consumes it when it finds its entry handled.

       On NT 6.2+ the release marks the entry woken and alerts the
       sleeper's thread, which does not wait for the sleeper: the alert
       latches until its next wait, and a sleeper that ExitProcess
       terminated simply is not alerted. Before, the release is a keyed
       event rendezvous, which waits for the sleeper to reach
       NtWaitForKeyedEvent. Releasing with a zero timeout instead lost
       the wakeup in that window, and the sleeper slept until its own
       timeout. */
    PCOND_VAR_WAIT_ENTRY CONST HeadEntry = InternalLockCondVar(ConditionVariable, NULL, NULL);
    PCOND_VAR_WAIT_ENTRY Entry;
    PCOND_VAR_WAIT_ENTRY NextEntry;
    PCOND_VAR_WAIT_ENTRY RemoveOnUnlockEntry;
    PCOND_VAR_WAIT_ENTRY WakeList = NULL;
    PCOND_VAR_WAIT_ENTRY *WakeTail = &WakeList;

    if (HeadEntry == NULL)
    {
        /* There is noone there to wake up. In this case do nothing
           and return immediately. We don't stockpile releases. */
        return;
    }

    RemoveOnUnlockEntry = NULL;

    /* Take the sleeping threads off the list. We will iterate from the
       last entry on the list to the first. Note that the loop condition
       is always true for the initial test. */
    for (Entry = CONTAINING_COND_VAR_WAIT_ENTRY(HeadEntry->ListEntry.Blink, ListEntry);
         Entry != NULL;
         Entry = NextEntry)
    {
        if (HeadEntry == Entry)
        {
            /* After the current entry we've iterated through the
               entire list in backward direction. Then exit. */
            NextEntry = NULL;

            /* This is the list head. We can't remove it as easily as
               other entries and will pass it to the unlock routine,
               which marks it as handled. */
            RemoveOnUnlockEntry = HeadEntry;
        }
        else
        {
            NextEntry = CONTAINING_COND_VAR_WAIT_ENTRY(Entry->ListEntry.Blink, ListEntry);
            RemoveEntryList(&Entry->ListEntry);
            Entry->ListRemovalHandled = TRUE;
        }

        Entry->NextToWake = NULL;
        *WakeTail = Entry;
        WakeTail = &Entry->NextToWake;

        if (!ReleaseAll)
        {
            /* One thread is all the caller asked for. */
            break;
        }
    }

    InternalUnlockCondVar(ConditionVariable, RemoveOnUnlockEntry);

    /* The entries stay valid until their owner is released */
    for (Entry = WakeList; Entry != NULL; Entry = NextEntry)
    {
#if (NTDDI_VERSION >= NTDDI_WIN8)
        HANDLE ThreadId = Entry->ThreadId;

        NextEntry = Entry->NextToWake;

        /* Our last access to the entry: its owner may free it as soon as
           it sees this. The alert fails with STATUS_INVALID_CID if the
           owner was terminated, which needs nothing more from us. */
        InterlockedExchange(&Entry->Woken, TRUE);
        NtAlertThreadByThreadId(ThreadId);
#else
        NTSTATUS Status;

        NextEntry = Entry->NextToWake;
        Status = NtReleaseKeyedEvent(NULL, &Entry->WaitKey, FALSE, NULL);
        ASSERT(NT_SUCCESS(Status));
#endif
    }
}

#if (NTDDI_VERSION >= NTDDI_WIN8)
static
BOOLEAN
InternalIsWoken(IN PCOND_VAR_WAIT_ENTRY Entry)
{
    return InterlockedCompareExchange(&Entry->Woken, FALSE, FALSE) != FALSE;
}

static
NTSTATUS
InternalWaitForWake(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable,
                    IN PCOND_VAR_WAIT_ENTRY OwnEntry,
                    IN const LARGE_INTEGER * TimeOut OPTIONAL)
{
    /* Wait until a waker marks OwnEntry woken, or until the timeout.
       The alert is per thread rather than per entry: one left over from
       an earlier wake, or sent by a waker that marked us woken before we
       looked, ends a wait early without OwnEntry being woken, so every
       return from the wait re-checks the entry and the deadline. */
    LARGE_INTEGER Deadline;
    LARGE_INTEGER Remaining;
    PLARGE_INTEGER WaitTimeOut = NULL;
    NTSTATUS Status;

    /* A retried wait must not restart a relative timeout */
    if ((TimeOut != NULL) && (TimeOut->QuadPart < 0))
    {
        NtQuerySystemTime(&Deadline);
        Deadline.QuadPart -= TimeOut->QuadPart;
    }
    else if (TimeOut != NULL)
    {
        Deadline = *TimeOut;
    }

    while (!InternalIsWoken(OwnEntry))
    {
        if (TimeOut != NULL)
        {
            NtQuerySystemTime(&Remaining);
            Remaining.QuadPart -= Deadline.QuadPart;
            if (Remaining.QuadPart >= 0)
                break;
            WaitTimeOut = &Remaining;
        }

        Status = NtWaitForAlertByThreadId(OwnEntry, WaitTimeOut);
        ASSERT(Status == STATUS_ALERTED || Status == STATUS_TIMEOUT);
    }

    if (InternalIsWoken(OwnEntry))
        return STATUS_SUCCESS;

    /* Timed out. Take OwnEntry off the list, unless a waker already did:
       that waker is then committed to marking it woken, and does so
       without waiting for anything, so we wait for that. */
    if (!*InternalGetListRemovalHandledFlag(OwnEntry) &&
        InternalLockCondVar(ConditionVariable,
                            NULL,
                            InternalGetListRemovalHandledFlag(OwnEntry)))
    {
        if (!OwnEntry->ListRemovalHandled)
        {
            InternalUnlockCondVar(ConditionVariable, OwnEntry);
            return STATUS_TIMEOUT;
        }

        InternalUnlockCondVar(ConditionVariable, NULL);
    }

    while (!InternalIsWoken(OwnEntry))
    {
        Status = NtWaitForAlertByThreadId(OwnEntry, NULL);
        ASSERT(Status == STATUS_ALERTED);
    }

    return STATUS_SUCCESS;
}
#endif

VOID
NTAPI
RtlAcquireSRWLockExclusive(IN OUT PRTL_SRWLOCK SRWLock);
VOID
NTAPI
RtlAcquireSRWLockShared(IN OUT PRTL_SRWLOCK SRWLock);
VOID
NTAPI
RtlReleaseSRWLockExclusive(IN OUT PRTL_SRWLOCK SRWLock);
VOID
NTAPI
RtlReleaseSRWLockShared(IN OUT PRTL_SRWLOCK SRWLock);

static
#if defined(__GNUC__) && defined(_M_AMD64)
__attribute__((force_align_arg_pointer))
#endif
NTSTATUS
InternalSleep(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable,
              IN OUT PRTL_CRITICAL_SECTION CriticalSection OPTIONAL,
              IN OUT PRTL_SRWLOCK SRWLock OPTIONAL,
              IN ULONG SRWFlags,
              IN const LARGE_INTEGER * TimeOut OPTIONAL)
{
    /* Either CriticalSection or SRWLock must be NULL, but not both.
       These caller provided lock must be held on entry and will be
       held again on return. */

    PCOND_VAR_WAIT_ENTRY OwnEntry;
    NTSTATUS Status;

    ASSERT((CriticalSection == NULL) != (SRWLock == NULL));

    OwnEntry = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY,
                               sizeof(*OwnEntry));
    if (!OwnEntry)
        return STATUS_NO_MEMORY;

#if (NTDDI_VERSION >= NTDDI_WIN8)
    OwnEntry->ThreadId = NtCurrentTeb()->ClientId.UniqueThread;
#endif

    /* Put OwnEntry on the list. */
    InternalLockCondVar(ConditionVariable, OwnEntry, NULL);
    InternalUnlockCondVar(ConditionVariable, NULL);

    /* We can now drop the caller provided lock as a preparation for
       going to sleep. */
    if (CriticalSection == NULL)
    {
        if (0 == (RTL_CONDITION_VARIABLE_LOCKMODE_SHARED & SRWFlags))
        {
            RtlReleaseSRWLockExclusive(SRWLock);
        }
        else
        {
            RtlReleaseSRWLockShared(SRWLock);
        }
    }
    else
    {
        RtlLeaveCriticalSection(CriticalSection);
    }

#if (NTDDI_VERSION >= NTDDI_WIN8)
    Status = InternalWaitForWake(ConditionVariable, OwnEntry, TimeOut);
#else
    /* Now sleep using the caller provided timeout. */
    Status = NtWaitForKeyedEvent(NULL,
                                 &OwnEntry->WaitKey,
                                 FALSE,
                                 (PLARGE_INTEGER)TimeOut);

    ASSERT(STATUS_INVALID_HANDLE != Status);

    if (Status != STATUS_SUCCESS)
    {
        /* The wait ended without a wakeup (a timeout, an alert or a user
           APC). Take OwnEntry off the list, unless a waker already did:
           that waker is then committed to releasing us, and we have to
           take its release so that it is not left waiting for us. */
        BOOLEAN Woken = TRUE;

        if (!*InternalGetListRemovalHandledFlag(OwnEntry) &&
            InternalLockCondVar(ConditionVariable,
                                NULL,
                                InternalGetListRemovalHandledFlag(OwnEntry)))
        {
            Woken = OwnEntry->ListRemovalHandled;
            InternalUnlockCondVar(ConditionVariable, Woken ? NULL : OwnEntry);
        }

        if (Woken)
        {
            Status = NtWaitForKeyedEvent(NULL, &OwnEntry->WaitKey, FALSE, NULL);
            ASSERT(NT_SUCCESS(Status));
            Status = STATUS_SUCCESS;
        }
    }
#endif

#ifdef _DEBUG
    /* Clear OwnEntry to aid in detecting bugs. */
    RtlZeroMemory(OwnEntry, sizeof(*OwnEntry));
#endif

    /* Reacquire the caller provided lock, as we are about to return. */
    if (CriticalSection == NULL)
    {
        if (0 == (RTL_CONDITION_VARIABLE_LOCKMODE_SHARED & SRWFlags))
        {
            RtlAcquireSRWLockExclusive(SRWLock);
        }
        else
        {
            RtlAcquireSRWLockShared(SRWLock);
        }
    }
    else
    {
        RtlEnterCriticalSection(CriticalSection);
    }

    RtlFreeHeap(RtlGetProcessHeap(), 0, OwnEntry);

    /* Return whatever NtWaitForKeyedEvent returned. */
    return Status;
}

/* EXPORTED FUNCTIONS ********************************************************/

VOID
NTAPI
RtlInitializeConditionVariable(OUT PRTL_CONDITION_VARIABLE ConditionVariable)
{
    ConditionVariable->Ptr = NULL;
}

VOID
NTAPI
RtlWakeConditionVariable(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable)
{
    InternalWake(ConditionVariable, FALSE);
}

VOID
NTAPI
RtlWakeAllConditionVariable(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable)
{
    InternalWake(ConditionVariable, TRUE);
}

NTSTATUS
NTAPI
RtlSleepConditionVariableCS(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable,
                            IN OUT PRTL_CRITICAL_SECTION CriticalSection,
                            IN PLARGE_INTEGER TimeOut OPTIONAL)
{
    return InternalSleep(ConditionVariable,
                         CriticalSection,
                         (PRTL_SRWLOCK)NULL,
                         0,
                         TimeOut);
}

NTSTATUS
NTAPI
RtlSleepConditionVariableSRW(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable,
                             IN OUT PRTL_SRWLOCK SRWLock,
                             IN PLARGE_INTEGER TimeOut OPTIONAL,
                             IN ULONG Flags)
{
    return InternalSleep(ConditionVariable,
                         (PRTL_CRITICAL_SECTION)NULL,
                         SRWLock,
                         Flags,
                         TimeOut);
}

/* EOF */
