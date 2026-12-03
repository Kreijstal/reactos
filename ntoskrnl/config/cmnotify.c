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

static
VOID
CmpCompletePost(IN PCM_POST_BLOCK PostBlock,
                IN NTSTATUS Status)
{
    ASSERT(KeAreAllApcsDisabled());
    RemoveEntryList(&PostBlock->PostList);

    if (PostBlock->IoStatusBlock)
    {
        _SEH2_TRY
        {
            PostBlock->IoStatusBlock->Status = Status;
            PostBlock->IoStatusBlock->Information = 0;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
        }
        _SEH2_END;
    }

    if (PostBlock->Event)
    {
        KeSetEvent(PostBlock->Event, IO_NO_INCREMENT, FALSE);
        ObDereferenceObject(PostBlock->Event);
    }

    ExFreePoolWithTag(PostBlock, TAG_CM);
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
                        CmpCompletePost(PostBlock, STATUS_SUCCESS);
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
