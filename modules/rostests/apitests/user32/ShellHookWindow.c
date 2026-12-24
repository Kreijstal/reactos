/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test that shell hook windows can come and go while notifications are sent
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * The notifications go to a copy of the list of these windows. If the list
 * grows while it is copied, the copy is too small and the pool is damaged.
 */

#include "precomp.h"

#define THREADS  3
#define WINDOWS  4
#define DURATION 4000

static volatile LONG Stop;
static volatile LONG Registrations, Changes;

static DWORD WINAPI RegisterThread(PVOID Parameter)
{
    HWND Windows[WINDOWS];
    MSG Msg;
    ULONG i;

    for (i = 0; i < WINDOWS; i++)
    {
        Windows[i] = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, NULL, NULL);
        if (!Windows[i])
            InterlockedExchange(&Stop, 2);
    }

    while (!Stop)
    {
        for (i = 0; i < WINDOWS; i++)
            if (RegisterShellHookWindow(Windows[i]))
                InterlockedIncrement(&Registrations);
        for (i = 0; i < WINDOWS; i++)
            DeregisterShellHookWindow(Windows[i]);
        while (PeekMessageW(&Msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&Msg);
    }

    for (i = 0; i < WINDOWS; i++)
        DestroyWindow(Windows[i]);
    return 0;
}

static DWORD WINAPI NotifyThread(PVOID Parameter)
{
    HWND Window = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    MSG Msg;

    if (!Window)
        InterlockedExchange(&Stop, 2);
    while (!Stop)
    {
        /* The shell is told about the new title */
        SetWindowTextW(Window, (Changes & 1) ? L"One" : L"Two");
        InterlockedIncrement(&Changes);
        while (PeekMessageW(&Msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&Msg);
    }
    DestroyWindow(Window);
    return 0;
}

static ULONG CountNotifications(UINT Message, HWND About)
{
    MSG Msg;
    ULONG Count = 0;

    while (PeekMessageW(&Msg, NULL, 0, 0, PM_REMOVE))
    {
        if (Msg.message == Message && (HWND)Msg.lParam == About &&
            (Msg.wParam & 0x7FFF) == HSHELL_REDRAW)
        {
            Count++;
        }
        DispatchMessageW(&Msg);
    }
    return Count;
}

START_TEST(ShellHookWindow)
{
    HANDLE Threads[2 * THREADS];
    HWND Hook, Window;
    UINT Message = RegisterWindowMessageW(L"SHELLHOOK");
    ULONG i;

    Hook = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, NULL, NULL);
    Window = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 100,
                             NULL, NULL, NULL, NULL);
    ok(Hook != NULL && Window != NULL, "No windows, error %lu\n", GetLastError());

    ok(!RegisterShellHookWindow((HWND)(ULONG_PTR)0xDEAD), "Registered what is no window\n");
    ok(RegisterShellHookWindow(Hook), "RegisterShellHookWindow failed\n");
    CountNotifications(Message, Window);
    SetWindowTextW(Window, L"Registered");
    Sleep(200);
    ok(CountNotifications(Message, Window) != 0, "No notification\n");
    ok(DeregisterShellHookWindow(Hook), "DeregisterShellHookWindow failed\n");
    CountNotifications(Message, Window);
    SetWindowTextW(Window, L"Not registered");
    Sleep(200);
    ok(CountNotifications(Message, Window) == 0, "Notification after DeregisterShellHookWindow\n");
    DestroyWindow(Window);
    DestroyWindow(Hook);

    for (i = 0; i < 2 * THREADS; i++)
    {
        Threads[i] = CreateThread(NULL, 0, (i & 1) ? NotifyThread : RegisterThread, NULL, 0, NULL);
        ok(Threads[i] != NULL, "No thread, error %lu\n", GetLastError());
    }
    Sleep(DURATION);
    ok(Stop == 0, "A window was not created\n");
    InterlockedExchange(&Stop, 1);
    for (i = 0; i < 2 * THREADS; i++)
    {
        ok(WaitForSingleObject(Threads[i], 20000) == WAIT_OBJECT_0, "Thread %lu does not end\n", i);
        CloseHandle(Threads[i]);
    }
    trace("%ld registrations, %ld title changes\n", Registrations, Changes);
}
