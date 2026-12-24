/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel-Mode Test Suite for registry change notifications
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <kmt_test.h>

#define TEST_KEY L"\\Registry\\Machine\\SOFTWARE\\KmtestCmNotify"

static
NTSTATUS
CreateVolatileKey(
    _Out_ PHANDLE Key,
    _In_opt_ HANDLE Root,
    _In_ PCWSTR Name)
{
    UNICODE_STRING KeyName;
    OBJECT_ATTRIBUTES ObjectAttributes;

    RtlInitUnicodeString(&KeyName, Name);
    InitializeObjectAttributes(&ObjectAttributes, &KeyName,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, Root, NULL);
    return ZwCreateKey(Key, KEY_ALL_ACCESS, &ObjectAttributes, 0, NULL,
                       REG_OPTION_VOLATILE, NULL);
}

static
NTSTATUS
CreateEventHandle(
    _Out_ PHANDLE Event)
{
    OBJECT_ATTRIBUTES ObjectAttributes;

    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    return ZwCreateEvent(Event, EVENT_ALL_ACCESS, &ObjectAttributes, NotificationEvent, FALSE);
}

/* A change below two watched keys completes both watches */
static
VOID
TestNestedWatchers(VOID)
{
    HANDLE Parent = NULL, Child = NULL, ParentEvent = NULL, ChildEvent = NULL;
    IO_STATUS_BLOCK ParentIosb, ChildIosb;
    UNICODE_STRING ValueName;
    LARGE_INTEGER Timeout;
    ULONG Value = 1;
    NTSTATUS Status;

    Status = CreateVolatileKey(&Parent, NULL, TEST_KEY);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    Status = CreateVolatileKey(&Child, Parent, L"Child");
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = CreateEventHandle(&ParentEvent);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = CreateEventHandle(&ChildEvent);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!ParentEvent || !ChildEvent)
        goto Cleanup;

    /* The parent watches its tree, the child itself; the parent arms first */
    Status = ZwNotifyChangeKey(Parent, ParentEvent, NULL, NULL, &ParentIosb,
                               REG_NOTIFY_CHANGE_LAST_SET, TRUE, NULL, 0, TRUE);
    ok_eq_hex(Status, STATUS_PENDING);
    Status = ZwNotifyChangeKey(Child, ChildEvent, NULL, NULL, &ChildIosb,
                               REG_NOTIFY_CHANGE_LAST_SET, FALSE, NULL, 0, TRUE);
    ok_eq_hex(Status, STATUS_PENDING);

    RtlInitUnicodeString(&ValueName, L"Value");
    Status = ZwSetValueKey(Child, &ValueName, 0, REG_DWORD, &Value, sizeof(Value));
    ok_eq_hex(Status, STATUS_SUCCESS);

    Timeout.QuadPart = -10000LL * 1000;
    Status = ZwWaitForSingleObject(ParentEvent, FALSE, &Timeout);
    ok(Status == STATUS_SUCCESS, "Parent watch not completed (0x%08lx)\n", Status);
    Status = ZwWaitForSingleObject(ChildEvent, FALSE, &Timeout);
    ok(Status == STATUS_SUCCESS, "Child watch not completed (0x%08lx)\n", Status);

Cleanup:
    /* Closing the keys cancels a watch that is still pending */
    if (Child)
    {
        ZwDeleteKey(Child);
        ZwClose(Child);
    }
    if (Parent)
    {
        ZwDeleteKey(Parent);
        ZwClose(Parent);
    }
    if (ChildEvent)
        ZwClose(ChildEvent);
    if (ParentEvent)
        ZwClose(ParentEvent);
}

/*
 * Two handles to one key, each watching it: a change completes both, and the
 * watch of the handle that stays open keeps working after the other one is
 * closed.
 */
static
VOID
TestSameKeyWatchers(VOID)
{
    HANDLE First = NULL, Second = NULL, FirstEvent = NULL, SecondEvent = NULL;
    IO_STATUS_BLOCK FirstIosb, SecondIosb;
    UNICODE_STRING ValueName;
    LARGE_INTEGER Timeout;
    ULONG Value = 1;
    NTSTATUS Status;

    Status = CreateVolatileKey(&First, NULL, TEST_KEY);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    Status = CreateVolatileKey(&Second, NULL, TEST_KEY);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = CreateEventHandle(&FirstEvent);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = CreateEventHandle(&SecondEvent);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!FirstEvent || !SecondEvent)
        goto Cleanup;
    RtlInitUnicodeString(&ValueName, L"Value");
    Timeout.QuadPart = -10000LL * 1000;

    /* Both watch the same key */
    Status = ZwNotifyChangeKey(First, FirstEvent, NULL, NULL, &FirstIosb,
                               REG_NOTIFY_CHANGE_LAST_SET, FALSE, NULL, 0, TRUE);
    ok_eq_hex(Status, STATUS_PENDING);
    Status = ZwNotifyChangeKey(Second, SecondEvent, NULL, NULL, &SecondIosb,
                               REG_NOTIFY_CHANGE_LAST_SET, FALSE, NULL, 0, TRUE);
    ok_eq_hex(Status, STATUS_PENDING);

    Status = ZwSetValueKey(First, &ValueName, 0, REG_DWORD, &Value, sizeof(Value));
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = ZwWaitForSingleObject(FirstEvent, FALSE, &Timeout);
    ok(Status == STATUS_SUCCESS, "First watch not completed (0x%08lx)\n", Status);
    Status = ZwWaitForSingleObject(SecondEvent, FALSE, &Timeout);
    ok(Status == STATUS_SUCCESS, "Second watch not completed (0x%08lx)\n", Status);

    /* Both watch again; the first handle goes away, the second one's watch stays */
    ZwClearEvent(FirstEvent);
    ZwClearEvent(SecondEvent);
    Status = ZwNotifyChangeKey(First, FirstEvent, NULL, NULL, &FirstIosb,
                               REG_NOTIFY_CHANGE_LAST_SET, FALSE, NULL, 0, TRUE);
    ok_eq_hex(Status, STATUS_PENDING);
    Status = ZwNotifyChangeKey(Second, SecondEvent, NULL, NULL, &SecondIosb,
                               REG_NOTIFY_CHANGE_LAST_SET, FALSE, NULL, 0, TRUE);
    ok_eq_hex(Status, STATUS_PENDING);

    /* Closing the handle completes its own watch, not the other one */
    ZwClose(First);
    First = NULL;
    Status = ZwWaitForSingleObject(FirstEvent, FALSE, &Timeout);
    ok(Status == STATUS_SUCCESS, "Watch of the closed handle not completed (0x%08lx)\n", Status);
    ok_eq_hex(FirstIosb.Status, STATUS_NOTIFY_CLEANUP);
    Timeout.QuadPart = 0;
    Status = ZwWaitForSingleObject(SecondEvent, FALSE, &Timeout);
    ok_eq_hex(Status, STATUS_TIMEOUT);

    Value = 2;
    Status = ZwSetValueKey(Second, &ValueName, 0, REG_DWORD, &Value, sizeof(Value));
    ok_eq_hex(Status, STATUS_SUCCESS);
    Timeout.QuadPart = -10000LL * 1000;
    Status = ZwWaitForSingleObject(SecondEvent, FALSE, &Timeout);
    ok(Status == STATUS_SUCCESS, "Watch not completed after another handle was closed (0x%08lx)\n", Status);
    ok_eq_hex(SecondIosb.Status, STATUS_NOTIFY_ENUM_DIR);

Cleanup:
    if (Second)
    {
        ZwDeleteKey(Second);
        ZwClose(Second);
    }
    if (First)
        ZwClose(First);
    if (SecondEvent)
        ZwClose(SecondEvent);
    if (FirstEvent)
        ZwClose(FirstEvent);
}

/*
 * Key creations below a watched tree, made in parallel: creating a key reports
 * the change with the registry lock held shared, so several processors walk
 * the notify list at once, and the watch's post must be completed once, not
 * once per creator.
 */
#define CREATOR_THREADS 4

typedef struct _CREATOR
{
    HANDLE Root;
    ULONG Index;
    volatile LONG *Stop;
    ULONG Created;
} CREATOR, *PCREATOR;

static
VOID
NTAPI
CreatorThread(
    _In_ PVOID Context)
{
    PCREATOR Creator = Context;
    HANDLE Parent = NULL, Child;
    WCHAR Name[16];
    NTSTATUS Status;
    ULONG i;

    /* One parent each, so the creators take different key locks */
    RtlStringCbPrintfW(Name, sizeof(Name), L"P%lu", Creator->Index);
    Status = CreateVolatileKey(&Parent, Creator->Root, Name);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    for (i = 0; !*Creator->Stop; i++)
    {
        RtlStringCbPrintfW(Name, sizeof(Name), L"C%lu", i % 8);
        Status = CreateVolatileKey(&Child, Parent, Name);
        if (!NT_SUCCESS(Status))
        {
            ok_eq_hex(Status, STATUS_SUCCESS);
            break;
        }
        ZwDeleteKey(Child);
        ZwClose(Child);
        Creator->Created++;
    }

    ZwDeleteKey(Parent);
    ZwClose(Parent);
}

static
VOID
TestConcurrentReports(VOID)
{
    HANDLE Root = NULL, Event = NULL;
    IO_STATUS_BLOCK Iosb;
    CREATOR Creators[CREATOR_THREADS];
    PKTHREAD Threads[CREATOR_THREADS];
    volatile LONG Stop = 0;
    LARGE_INTEGER Timeout, Start, Now;
    ULONG i, Started = 0, Completions = 0, Created = 0;
    NTSTATUS Status;

    if (KeNumberProcessors < 2)
    {
        skip(FALSE, "Needs two processors\n");
        return;
    }

    Status = CreateVolatileKey(&Root, NULL, TEST_KEY);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    Status = CreateEventHandle(&Event);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!Event)
        goto Cleanup;

    for (i = 0; i < CREATOR_THREADS; i++)
    {
        Creators[i].Root = Root;
        Creators[i].Index = i;
        Creators[i].Stop = &Stop;
        Creators[i].Created = 0;
        Threads[i] = KmtStartThread(CreatorThread, &Creators[i]);
        if (Threads[i])
            Started++;
    }

    /* Keep a watch armed over the tree for five seconds */
    KeQuerySystemTime(&Start);
    do
    {
        ZwClearEvent(Event);
        Status = ZwNotifyChangeKey(Root, Event, NULL, NULL, &Iosb,
                                   REG_NOTIFY_CHANGE_NAME, TRUE, NULL, 0, TRUE);
        if (Status != STATUS_PENDING)
        {
            ok_eq_hex(Status, STATUS_PENDING);
            break;
        }
        Timeout.QuadPart = -10000LL * 1000;
        Status = ZwWaitForSingleObject(Event, FALSE, &Timeout);
        if (Status != STATUS_SUCCESS)
        {
            ok(Status == STATUS_SUCCESS, "Watch not completed (0x%08lx)\n", Status);
            break;
        }
        Completions++;
        KeQuerySystemTime(&Now);
    } while (Now.QuadPart - Start.QuadPart < 5 * 10000000LL);

    InterlockedExchange(&Stop, 1);
    for (i = 0; i < CREATOR_THREADS; i++)
    {
        if (Threads[i])
            KmtFinishThread(Threads[i], NULL);
        Created += Creators[i].Created;
    }
    trace("%lu creators, %lu keys created, %lu watch completions\n", Started, Created, Completions);
    ok(Completions > 0, "No watch completed\n");

Cleanup:
    if (Root)
    {
        /* Closing the key cancels the last watch */
        ZwDeleteKey(Root);
        ZwClose(Root);
    }
    if (Event)
        ZwClose(Event);
}

/*
 * A driver that gives no event passes a work item and its queue in place of the
 * APC routine and its context. The watch stays when the thread that asked for it
 * ends, and the status block, often on the stack of that thread, is not written.
 */
#define IOSB_MARKER 0x12345678

typedef struct _WORK_WATCH
{
    HANDLE Key;
    IO_STATUS_BLOCK Iosb;
    WORK_QUEUE_ITEM WorkItem;
    KEVENT Event;
    volatile LONG Runs;
    KIRQL Irql;
} WORK_WATCH, *PWORK_WATCH;

static
VOID
NTAPI
WatchWorker(
    _In_ PVOID Context)
{
    PWORK_WATCH Watch = Context;

    Watch->Irql = KeGetCurrentIrql();
    InterlockedIncrement(&Watch->Runs);
    KeSetEvent(&Watch->Event, IO_NO_INCREMENT, FALSE);
}

static
VOID
NTAPI
WatchThread(
    _In_ PVOID Context)
{
    PWORK_WATCH Watch = Context;
    NTSTATUS Status;

    Status = ZwNotifyChangeKey(Watch->Key, NULL, (PIO_APC_ROUTINE)(ULONG_PTR)&Watch->WorkItem,
                               (PVOID)(ULONG_PTR)DelayedWorkQueue, &Watch->Iosb,
                               REG_NOTIFY_CHANGE_LAST_SET, TRUE, NULL, 0, TRUE);
    ok_eq_hex(Status, STATUS_PENDING);
}

static
VOID
TestWorkItem(VOID)
{
    PWORK_WATCH Watch;
    PKTHREAD Thread;
    UNICODE_STRING ValueName;
    LARGE_INTEGER Timeout;
    ULONG Value;
    NTSTATUS Status;

    Watch = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Watch), 'wNmC');
    if (skip(Watch != NULL, "Out of memory\n"))
        return;
    RtlZeroMemory(Watch, sizeof(*Watch));
    KeInitializeEvent(&Watch->Event, SynchronizationEvent, FALSE);
    ExInitializeWorkItem(&Watch->WorkItem, WatchWorker, Watch);
    RtlInitUnicodeString(&ValueName, L"Value");
    Timeout.QuadPart = -10000LL * 5000;

    Status = CreateVolatileKey(&Watch->Key, NULL, TEST_KEY);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    /* Twice, as the driver watches again from its worker */
    for (Value = 1; Value <= 2; Value++)
    {
        Thread = KmtStartThread(WatchThread, Watch);
        KmtFinishThread(Thread, NULL);
        ok_eq_long(Watch->Runs, (LONG)Value - 1);

        Watch->Iosb.Status = IOSB_MARKER;
        Status = ZwSetValueKey(Watch->Key, &ValueName, 0, REG_DWORD, &Value, sizeof(Value));
        ok_eq_hex(Status, STATUS_SUCCESS);
        Status = KeWaitForSingleObject(&Watch->Event, Executive, KernelMode, FALSE, &Timeout);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok_eq_long(Watch->Runs, (LONG)Value);
        ok_eq_uint(Watch->Irql, PASSIVE_LEVEL);
        ok_eq_hex(Watch->Iosb.Status, IOSB_MARKER);
    }

    ZwDeleteKey(Watch->Key);
    ZwClose(Watch->Key);

Cleanup:
    ExFreePoolWithTag(Watch, 'wNmC');
}

START_TEST(CmNotify)
{
    TestNestedWatchers();
    TestSameKeyWatchers();
    TestWorkItem();
    TestConcurrentReports();
}
