/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test what the callbacks of the thread pool can do
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

typedef BOOL (WINAPI *PTRY_SUBMIT)(PTP_SIMPLE_CALLBACK, PVOID, PTP_CALLBACK_ENVIRON);

static HANDLE DoneEvent;
static DWORD ExitCode, CreateError;
static BOOL Impersonating;
static HANDLE WaitHandle;
static BOOL Unregistered;
static LONG CallbackCount;

/* csrss takes part in this, so it has to know the thread */
static
VOID
CreateChild(VOID)
{
    STARTUPINFOW Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Process;
    WCHAR CommandLine[] = L"cmd.exe /c exit 7";

    ExitCode = 0;
    CreateError = ERROR_SUCCESS;
    if (!CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, NULL, &Startup, &Process))
    {
        CreateError = GetLastError();
    }
    else
    {
        WaitForSingleObject(Process.hProcess, 20000);
        GetExitCodeProcess(Process.hProcess, &ExitCode);
        CloseHandle(Process.hThread);
        CloseHandle(Process.hProcess);
    }
    SetEvent(DoneEvent);
}

static DWORD WINAPI WorkItem(PVOID Context)
{
    CreateChild();
    return 0;
}

static VOID CALLBACK WaitCallback(PVOID Context, BOOLEAN TimedOut)
{
    CreateChild();
}

static VOID CALLBACK SimpleCallback(PTP_CALLBACK_INSTANCE Instance, PVOID Context)
{
    CreateChild();
}

static
VOID
CheckChild(PCSTR Name)
{
    ok(WaitForSingleObject(DoneEvent, 30000) == WAIT_OBJECT_0, "%s: no callback\n", Name);
    ok(CreateError == ERROR_SUCCESS, "%s: CreateProcess failed with %lu\n", Name, CreateError);
    ok(ExitCode == 7, "%s: exit code %lu\n", Name, ExitCode);
}

static VOID CALLBACK TokenCallback(PVOID Context, BOOLEAN TimedOut)
{
    HANDLE Token;

    Impersonating = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &Token);
    if (Impersonating)
        CloseHandle(Token);
    SetEvent(DoneEvent);
}

static VOID CALLBACK UnregisterCallback(PVOID Context, BOOLEAN TimedOut)
{
    /* This does not wait for the callback that it comes from */
    Unregistered = UnregisterWaitEx(WaitHandle, Context);
    SetEvent(DoneEvent);
}

static VOID CALLBACK CountCallback(PVOID Context, BOOLEAN TimedOut)
{
    InterlockedIncrement(&CallbackCount);
    SetEvent(DoneEvent);
}

START_TEST(ThreadpoolCallback)
{
    static const ULONG Flags[] = { WT_EXECUTEDEFAULT, WT_EXECUTEINWAITTHREAD, WT_EXECUTEINIOTHREAD };
    PTRY_SUBMIT TrySubmit;
    HANDLE Event, BadEvent, Wait, BadWait;
    CHAR Name[64];
    ULONG i;

    DoneEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    ok(DoneEvent && Event, "No events\n");

    /* All kinds of threads */
    ok(QueueUserWorkItem(WorkItem, NULL, WT_EXECUTEDEFAULT), "Error %lu\n", GetLastError());
    CheckChild("Work item");
    ok(QueueUserWorkItem(WorkItem, NULL, WT_EXECUTEINPERSISTENTTHREAD), "Error %lu\n", GetLastError());
    CheckChild("Persistent work item");

    TrySubmit = (PTRY_SUBMIT)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "TrySubmitThreadpoolCallback");
    if (TrySubmit)
    {
        ok(TrySubmit(SimpleCallback, NULL, NULL), "Error %lu\n", GetLastError());
        CheckChild("Simple callback");
    }
    else
    {
        skip("No TrySubmitThreadpoolCallback\n");
    }

    for (i = 0; i < _countof(Flags); i++)
    {
        sprintf(Name, "Wait with flags %lx", Flags[i]);
        ok(RegisterWaitForSingleObject(&Wait, Event, WaitCallback, NULL, INFINITE,
                                       Flags[i] | WT_EXECUTEONLYONCE), "Error %lu\n", GetLastError());
        SetEvent(Event);
        CheckChild(Name);
        ok(UnregisterWaitEx(Wait, INVALID_HANDLE_VALUE), "%s: error %lu\n", Name, GetLastError());

        /* From inside the callback */
        ok(RegisterWaitForSingleObject(&WaitHandle, Event, UnregisterCallback, NULL, INFINITE,
                                       Flags[i] | WT_EXECUTEONLYONCE), "Error %lu\n", GetLastError());
        Unregistered = FALSE;
        SetEvent(Event);
        ok(WaitForSingleObject(DoneEvent, 5000) == WAIT_OBJECT_0, "%s: no callback\n", Name);
        ok(Unregistered, "%s: not unregistered\n", Name);
    }

    /* The token of the thread that registers the wait */
    ok(ImpersonateSelf(SecurityImpersonation), "Error %lu\n", GetLastError());
    ok(RegisterWaitForSingleObject(&Wait, Event, TokenCallback, NULL, INFINITE,
                                   WT_TRANSFER_IMPERSONATION | WT_EXECUTEONLYONCE), "Error %lu\n", GetLastError());
    RevertToSelf();
    SetEvent(Event);
    ok(WaitForSingleObject(DoneEvent, 5000) == WAIT_OBJECT_0, "No callback\n");
    ok(Impersonating, "The callback does not impersonate\n");
    ok(UnregisterWaitEx(Wait, INVALID_HANDLE_VALUE), "Error %lu\n", GetLastError());

    /* Other waits go on when the handle of one is closed too early */
    BadEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    ok(RegisterWaitForSingleObject(&BadWait, BadEvent, CountCallback, NULL, INFINITE,
                                   WT_EXECUTEINWAITTHREAD), "Error %lu\n", GetLastError());
    ok(RegisterWaitForSingleObject(&Wait, Event, CountCallback, NULL, INFINITE,
                                   WT_EXECUTEINWAITTHREAD), "Error %lu\n", GetLastError());
    Sleep(100);
    CloseHandle(BadEvent);
    for (i = 0; i < 3; i++)
    {
        SetEvent(Event);
        ok(WaitForSingleObject(DoneEvent, 5000) == WAIT_OBJECT_0, "%lu: no callback\n", i);
    }
    ok_long(CallbackCount, 3);
    ok(UnregisterWaitEx(Wait, INVALID_HANDLE_VALUE), "Error %lu\n", GetLastError());
    ok(UnregisterWaitEx(BadWait, INVALID_HANDLE_VALUE), "Error %lu\n", GetLastError());

    CloseHandle(Event);
    CloseHandle(DoneEvent);
}
