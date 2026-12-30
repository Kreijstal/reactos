/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     LGPL-2.0-or-later (https://spdx.org/licenses/LGPL-2.0-or-later)
 * PURPOSE:     Test InSendMessageEx for messages whose sender has ended
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#define WM_TEST_NOTIFY   (WM_USER + 1)
#define WM_TEST_CALLBACK (WM_USER + 2)

static struct
{
    DWORD Before;
    BOOL Replied;
    DWORD After;
    BOOL RepliedTwice;
    int Count;
} Notify, Callback;
static int CallbackCalls;

static LRESULT CALLBACK WndProc(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    if (Msg == WM_TEST_NOTIFY || Msg == WM_TEST_CALLBACK)
    {
        DWORD Before = InSendMessageEx(NULL);
        BOOL Replied = ReplyMessage(5);
        DWORD After = InSendMessageEx(NULL);
        BOOL RepliedTwice = ReplyMessage(6);

        if (Msg == WM_TEST_NOTIFY)
        {
            Notify.Before = Before;
            Notify.Replied = Replied;
            Notify.After = After;
            Notify.RepliedTwice = RepliedTwice;
            Notify.Count++;
        }
        else
        {
            Callback.Before = Before;
            Callback.Replied = Replied;
            Callback.After = After;
            Callback.RepliedTwice = RepliedTwice;
            Callback.Count++;
        }
        return 0;
    }
    return DefWindowProcW(hWnd, Msg, wParam, lParam);
}

static VOID CALLBACK SendCallback(HWND hWnd, UINT Msg, ULONG_PTR Data, LRESULT Result)
{
    CallbackCalls++;
}

static DWORD WINAPI SendThread(LPVOID Parameter)
{
    HWND hWnd = Parameter;

    if (!SendNotifyMessageW(hWnd, WM_TEST_NOTIFY, 0, 0))
        return 1;
    if (!SendMessageCallbackW(hWnd, WM_TEST_CALLBACK, 0, 0, SendCallback, 0))
        return 2;
    return 0;
}

START_TEST(InSendMessageEx)
{
    WNDCLASSW Class = { 0 };
    HANDLE Thread;
    DWORD ExitCode = 0xdead;
    HWND hWnd;
    MSG Msg;

    Class.lpfnWndProc = WndProc;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.lpszClassName = L"InSendMessageExTest";
    ok(RegisterClassW(&Class) != 0, "RegisterClassW failed, error %lu\n", GetLastError());
    hWnd = CreateWindowW(Class.lpszClassName, NULL, 0, 0, 0, 0, 0, NULL, NULL, Class.hInstance, NULL);
    ok(hWnd != NULL, "CreateWindowW failed, error %lu\n", GetLastError());

    /* The thread is gone before its messages are received */
    Thread = CreateThread(NULL, 0, SendThread, hWnd, 0, NULL);
    ok(Thread != NULL, "CreateThread failed, error %lu\n", GetLastError());
    ok(WaitForSingleObject(Thread, 10000) == WAIT_OBJECT_0, "The thread did not end\n");
    GetExitCodeThread(Thread, &ExitCode);
    ok(ExitCode == 0, "The thread returned %lu\n", ExitCode);
    CloseHandle(Thread);
    ok(Notify.Count == 0 && Callback.Count == 0, "Received too early\n");

    while (PeekMessageW(&Msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&Msg);

    ok(Notify.Count == 1, "Received %d times\n", Notify.Count);
    ok(Notify.Before == ISMEX_NOTIFY, "Got 0x%lx\n", Notify.Before);
    ok(Notify.Replied == TRUE, "ReplyMessage failed\n");
    ok(Notify.After == ISMEX_NOTIFY, "Got 0x%lx\n", Notify.After);

    ok(Callback.Count == 1, "Received %d times\n", Callback.Count);
    ok(Callback.Before == ISMEX_CALLBACK, "Got 0x%lx\n", Callback.Before);
    ok(Callback.Replied == TRUE, "ReplyMessage failed\n");
    ok(Callback.After == (ISMEX_CALLBACK | ISMEX_REPLIED), "Got 0x%lx\n", Callback.After);
    ok(Callback.RepliedTwice == FALSE, "The second ReplyMessage worked\n");
    ok(CallbackCalls == 0, "The callback was called\n");

    DestroyWindow(hWnd);
    UnregisterClassW(Class.lpszClassName, Class.hInstance);
}
