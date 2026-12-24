/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            ntoskrnl/config/cmnotify.c
 * PURPOSE:         Configuration Manager - Wrappers for Hive Operations
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 */

/* INCLUDES ******************************************************************/

#include "ntoskrnl.h"
#define NDEBUG
#include "debug.h"

/* GLOBALS *******************************************************************/

/*
 * Protects the hives' notify lists and every notify block's post list. Key
 * creation reports its change with the registry lock held shared, so several
 * processors can walk a notify list and complete posts at once; as in NT
 * (CmpPostLock) they are serialized here. Taken after the registry lock and
 * the KCB locks.
 */
KGUARDED_MUTEX CmpPostLock;

/* FUNCTIONS *****************************************************************/

/*
 * Frees a watch that is on no list any more. The references may be the last
 * ones and callers hold the registry and post locks, so their release is
 * deferred.
 */
VOID
NTAPI
CmpFreePostBlock(IN PCM_POST_BLOCK PostBlock)
{
    ASSERT(PostBlock->Master == NULL);
    ASSERT(PostBlock->Slave == NULL);

    if (PostBlock->Event)
        ObDereferenceObjectDeferDelete(PostBlock->Event);
    if (PostBlock->SlaveKeyBody)
        ObDereferenceObjectDeferDelete(PostBlock->SlaveKeyBody);
    if (PostBlock->Thread)
        ObDereferenceObjectDeferDelete(PostBlock->Thread);

    ExFreePoolWithTag(PostBlock, TAG_CM);
}

/* Takes a master watch and its subordinate watch off their notify blocks */
static
VOID
CmpUnlinkPost(IN PCM_POST_BLOCK PostBlock)
{
    ASSERT(PostBlock->Master == NULL);
    RemoveEntryList(&PostBlock->PostList);
    /* A watch with a work item belongs to no thread */
    if (PostBlock->Thread)
        RemoveEntryList(&PostBlock->ThreadList);
    if (PostBlock->Slave)
    {
        RemoveEntryList(&PostBlock->Slave->PostList);
        ExFreePoolWithTag(PostBlock->Slave, TAG_CM);
        PostBlock->Slave = NULL;
    }
}

/* Called with the post lock held by a synchronous waiter that gives up */
VOID
NTAPI
CmpCancelPostBlock(IN PCM_POST_BLOCK PostBlock)
{
    ASSERT(PostBlock->Synchronous);
    if (!PostBlock->Completed)
    {
        CmpUnlinkPost(PostBlock);
        PostBlock->Completed = TRUE;
    }
}

/*
 * Runs in the context of the thread that asked for the watch: only there
 * can its I/O status block be written.
 */
VOID
NTAPI
CmpPostApcKernelRoutine(IN PKAPC Apc,
                        IN OUT PKNORMAL_ROUTINE *NormalRoutine,
                        IN OUT PVOID *NormalContext,
                        IN OUT PVOID *SystemArgument1,
                        IN OUT PVOID *SystemArgument2)
{
    PCM_POST_BLOCK PostBlock = CONTAINING_RECORD(Apc, CM_POST_BLOCK, Apc);

    UNREFERENCED_PARAMETER(NormalRoutine);
    UNREFERENCED_PARAMETER(NormalContext);

    _SEH2_TRY
    {
#if defined(_WIN64) && defined(BUILD_WOW64_ENABLED)
        if (PostBlock->IoStatusBlock32)
        {
            PostBlock->IoStatusBlock32->Status = PostBlock->Status;
            PostBlock->IoStatusBlock32->Information = 0;
        }
        else
#endif
        {
            PostBlock->IoStatusBlock->Status = PostBlock->Status;
            PostBlock->IoStatusBlock->Information = 0;
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
    }
    _SEH2_END;

    if (PostBlock->Event)
        KeSetEvent(PostBlock->Event, IO_NO_INCREMENT, FALSE);

    /* The user routine is a PIO_APC_ROUTINE */
    *SystemArgument1 = PostBlock->IoStatusBlock;
#if defined(_WIN64) && defined(BUILD_WOW64_ENABLED)
    if (PostBlock->IoStatusBlock32)
        *SystemArgument1 = PostBlock->IoStatusBlock32;
#endif
    *SystemArgument2 = NULL;

    CmpFreePostBlock(PostBlock);
}

VOID
NTAPI
CmpPostApcRundownRoutine(IN PKAPC Apc)
{
    CmpFreePostBlock(CONTAINING_RECORD(Apc, CM_POST_BLOCK, Apc));
}

/*
 * A thread that exits ends its watches, as in NT: their events are
 * signaled, so that whoever waits on them looks at the key again.
 */
VOID
NTAPI
CmNotifyRunDown(IN PETHREAD Thread)
{
    PCM_POST_BLOCK PostBlock;

    ASSERT(Thread == PsGetCurrentThread());

    /* Only this thread adds to its list */
    if (IsListEmpty(&Thread->PostBlockList))
        return;

    KeAcquireGuardedMutex(&CmpPostLock);
    while (!IsListEmpty(&Thread->PostBlockList))
    {
        PostBlock = CONTAINING_RECORD(Thread->PostBlockList.Flink,
                                      CM_POST_BLOCK,
                                      ThreadList);
        CmpUnlinkPost(PostBlock);
        PostBlock->Completed = TRUE;
        if (PostBlock->Event)
            KeSetEvent(PostBlock->Event, IO_NO_INCREMENT, FALSE);
        CmpFreePostBlock(PostBlock);
    }
    KeReleaseGuardedMutex(&CmpPostLock);
}

static
VOID
CmpCompletePost(IN PCM_POST_BLOCK PostBlock,
                IN NTSTATUS Status)
{
    ASSERT(KeAreAllApcsDisabled());

    /* A change to a subordinate key completes the watch it belongs to */
    if (PostBlock->Master)
    {
        PostBlock = PostBlock->Master;
        ASSERT(PostBlock->Slave);
        PostBlock->Slave->Master = NULL;
    }

    CmpUnlinkPost(PostBlock);
    PostBlock->Status = Status;
    PostBlock->Completed = TRUE;

    if (PostBlock->Synchronous)
    {
        /* The waiter writes the status and frees the watch */
        KeSetEvent(&PostBlock->SyncEvent, IO_NO_INCREMENT, FALSE);
        return;
    }

    if (PostBlock->WorkItem)
    {
        /* The caller's status block can be gone by now, so it is not written */
        if (PostBlock->Event)
            KeSetEvent(PostBlock->Event, IO_NO_INCREMENT, FALSE);
        ExQueueWorkItem(PostBlock->WorkItem, PostBlock->WorkQueueType);
        CmpFreePostBlock(PostBlock);
        return;
    }

    /* Otherwise complete it in the context of the thread that asked for it */
    if (!KeInsertQueueApc(&PostBlock->Apc, NULL, NULL, IO_NO_INCREMENT))
    {
        /* That thread is gone */
        CmpFreePostBlock(PostBlock);
    }
}

VOID
NTAPI
CmpReportNotify(IN PCM_KEY_CONTROL_BLOCK Kcb,
                IN PHHIVE Hive,
                IN HCELL_INDEX Cell,
                IN ULONG Filter)
{
    PLIST_ENTRY ListEntry, NextEntry;
    PCM_NOTIFY_BLOCK NotifyBlock;
    PCM_POST_BLOCK PostBlock;
    PCM_KEY_CONTROL_BLOCK CurrentKcb;
    PCMHIVE CmHive;

    UNREFERENCED_PARAMETER(Cell);

    CmHive = CONTAINING_RECORD(Hive, CMHIVE, Hive);
    KeAcquireGuardedMutex(&CmpPostLock);
    ListEntry = CmHive->NotifyList.Flink;
    while (ListEntry != &CmHive->NotifyList)
    {
        NextEntry = ListEntry->Flink;
        NotifyBlock = CONTAINING_RECORD(ListEntry, CM_NOTIFY_BLOCK, HiveList);

        CurrentKcb = Kcb;
        if ((Filter & REG_NOTIFY_CHANGE_NAME) && CurrentKcb->ParentKcb)
            CurrentKcb = CurrentKcb->ParentKcb;

        while (CurrentKcb)
        {
            if (CurrentKcb == NotifyBlock->KeyControlBlock)
            {
                PLIST_ENTRY PostEntry, NextPostEntry;

                /* The filter and the tree flag are the handle's, set by its
                 * first watch: a match completes every watch queued on it */
                if ((NotifyBlock->Filter & Filter) &&
                    ((CurrentKcb == Kcb) ||
                     (Filter & REG_NOTIFY_CHANGE_NAME) ||
                     NotifyBlock->WatchTree))
                {
                    PostEntry = NotifyBlock->PostList.Flink;
                    while (PostEntry != &NotifyBlock->PostList)
                    {
                        NextPostEntry = PostEntry->Flink;
                        PostBlock = CONTAINING_RECORD(PostEntry,
                                                      CM_POST_BLOCK,
                                                      PostList);
                        /* The registry fills no buffer: the caller has to
                         * look at the key, like NT tells it */
                        CmpCompletePost(PostBlock, STATUS_NOTIFY_ENUM_DIR);
                        PostEntry = NextPostEntry;
                    }
                }

                /* Other notify blocks may watch this key or another ancestor of it */
                break;
            }

            CurrentKcb = CurrentKcb->ParentKcb;
        }

        ListEntry = NextEntry;
    }
    KeReleaseGuardedMutex(&CmpPostLock);
}

VOID
NTAPI
CmpFlushNotify(IN PCM_KEY_BODY KeyBody,
               IN BOOLEAN LockHeld)
{
    PCM_NOTIFY_BLOCK NotifyBlock;

    if (!LockHeld)
        CmpLockRegistryExclusive();

    KeAcquireGuardedMutex(&CmpPostLock);
    if (KeyBody->NotifyBlock)
    {
        NotifyBlock = KeyBody->NotifyBlock;
        while (!IsListEmpty(&NotifyBlock->PostList))
        {
            CmpCompletePost(CONTAINING_RECORD(NotifyBlock->PostList.Flink,
                                              CM_POST_BLOCK,
                                              PostList),
                            STATUS_NOTIFY_CLEANUP);
        }

        RemoveEntryList(&NotifyBlock->HiveList);
        KeyBody->NotifyBlock = NULL;
        ExFreePoolWithTag(NotifyBlock, TAG_CM);
    }
    KeReleaseGuardedMutex(&CmpPostLock);

    if (!LockHeld)
        CmpUnlockRegistry();
}
