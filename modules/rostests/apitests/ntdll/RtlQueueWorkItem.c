/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     Check thread pool startup while DLL initialization is blocked
 */

#include "precomp.h"

typedef struct
{
    HANDLE Ready;
    HANDLE Queued;
    NTSTATUS LockStatus;
} LOADER_WAIT;

/* Bound the wait so an implementation which waits for the worker to
 * complete DLL_THREAD_ATTACH fails the test instead of hanging forever. */
static DWORD WINAPI
HoldLoaderLock(PVOID Context)
{
    LOADER_WAIT *Wait = Context;
    ULONG_PTR Cookie;
    DWORD Result;

    Wait->LockStatus = LdrLockLoaderLock(0, NULL, &Cookie);
    SetEvent(Wait->Ready);
    if (!NT_SUCCESS(Wait->LockStatus))
        return WAIT_FAILED;
    Result = WaitForSingleObject(Wait->Queued, 3000);
    LdrUnlockLoaderLock(0, Cookie);
    return Result;
}

static VOID NTAPI
WorkItem(PVOID Context)
{
    SetEvent(Context);
}

static void
TestWorker(ULONG Flags)
{
    LOADER_WAIT Wait;
    HANDLE Thread, Complete;
    DWORD Result;
    NTSTATUS Status;

    Wait.Ready = CreateEventW(NULL, FALSE, FALSE, NULL);
    Wait.Queued = CreateEventW(NULL, FALSE, FALSE, NULL);
    Complete = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!Wait.Ready || !Wait.Queued || !Complete)
    {
        skip("Cannot create events, error %lu\n", GetLastError());
        goto Cleanup;
    }

    Thread = CreateThread(NULL, 0, HoldLoaderLock, &Wait, 0, NULL);
    if (!Thread)
    {
        skip("Cannot create loader thread, error %lu\n", GetLastError());
        goto Cleanup;
    }

    WaitForSingleObject(Wait.Ready, INFINITE);
    ok_ntstatus(Wait.LockStatus, STATUS_SUCCESS);
    if (NT_SUCCESS(Wait.LockStatus))
    {
        Status = RtlQueueWorkItem(WorkItem, Complete, Flags);
        SetEvent(Wait.Queued);
        ok_ntstatus(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            Result = WaitForSingleObject(Complete, 5000);
            ok(Result == WAIT_OBJECT_0, "Work item %#lx did not run, wait %#lx\n", Flags, Result);
            if (Result != WAIT_OBJECT_0)
                Complete = NULL; /* The worker might still signal this handle. */
        }
    }

    WaitForSingleObject(Thread, INFINITE);
    GetExitCodeThread(Thread, &Result);
    ok(Result == WAIT_OBJECT_0, "Submitting work %#lx waited for DLL initialization, wait %#lx\n",
       Flags, Result);
    CloseHandle(Thread);

Cleanup:
    if (Complete) CloseHandle(Complete);
    if (Wait.Queued) CloseHandle(Wait.Queued);
    if (Wait.Ready) CloseHandle(Wait.Ready);
}

START_TEST(RtlQueueWorkItem)
{
    TestWorker(WT_EXECUTEDEFAULT);
    TestWorker(WT_EXECUTEINIOTHREAD);
}
