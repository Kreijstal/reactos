/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for messages to a window that its thread destroys
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "precomp.h"

typedef enum { SEND, SEND_TIMEOUT, SEND_BLOCK, SEND_CALLBACK } SEND_KIND;

typedef struct
{
    SEND_KIND Kind;
    HWND hwnd;
    LRESULT Result;
} SENDER;

static LONG s_cReceived, s_cCallbacks;

static LRESULT CALLBACK TestProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    if (uMsg == WM_APP)
    {
        ++s_cReceived;
        return 123;
    }
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

static VOID CALLBACK SendCallback(HWND hwnd, UINT uMsg, ULONG_PTR dwData, LRESULT lResult)
{
    ++s_cCallbacks;
    ok(uMsg == WM_APP, "uMsg was %u\n", uMsg);
    ok(dwData == 456, "dwData was %Iu\n", dwData);
    ok(lResult == 0, "lResult was %Id\n", lResult);
}

static DWORD WINAPI SenderThread(LPVOID lpParameter)
{
    SENDER *Sender = lpParameter;
    DWORD_PTR dwResult;
    DWORD dwStart;
    MSG msg;

    switch (Sender->Kind)
    {
        case SEND:
            Sender->Result = SendMessageW(Sender->hwnd, WM_APP, 0, 0);
            break;
        case SEND_TIMEOUT:
        case SEND_BLOCK:
            Sender->Result = SendMessageTimeoutW(Sender->hwnd, WM_APP, 0, 0,
                                                 Sender->Kind == SEND_BLOCK ? SMTO_BLOCK : SMTO_NORMAL,
                                                 60000, &dwResult);
            break;
        case SEND_CALLBACK:
            Sender->Result = SendMessageCallbackW(Sender->hwnd, WM_APP, 0, 0, SendCallback, 456);
            dwStart = GetTickCount();
            while (!s_cCallbacks && GetTickCount() - dwStart < 10000)
            {
                MsgWaitForMultipleObjects(0, NULL, FALSE, 100, QS_ALLINPUT);
                PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE);
            }
            break;
    }
    return 0;
}

static void Test_Destroy(SEND_KIND Kind)
{
    SENDER Sender = { Kind, NULL, 77 };
    HANDLE hThread;
    DWORD dwStart, dwWait;
    MSG msg;

    winetest_push_context("Kind %u", Kind);
    s_cReceived = s_cCallbacks = 0;
    Sender.hwnd = CreateWindowW(L"SendMessageDestroy", NULL, WS_POPUP, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    ok(Sender.hwnd != NULL, "No window\n");
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);

    hThread = CreateThread(NULL, 0, SenderThread, &Sender, 0, NULL);
    ok(hThread != NULL, "No thread\n");

    /* This does not receive the message */
    dwStart = GetTickCount();
    while (!(HIWORD(GetQueueStatus(QS_SENDMESSAGE)) & QS_SENDMESSAGE) && GetTickCount() - dwStart < 10000)
        Sleep(1);
    ok(HIWORD(GetQueueStatus(QS_SENDMESSAGE)) & QS_SENDMESSAGE, "The message did not arrive\n");

    ok_int(DestroyWindow(Sender.hwnd), TRUE);

    /* The callback needs us to look at the messages, the others do not */
    if (Kind == SEND_CALLBACK)
        PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE);
    dwWait = WaitForSingleObject(hThread, 5000);
    ok(dwWait == WAIT_OBJECT_0, "The sender does not return\n");
    if (dwWait != WAIT_OBJECT_0)
    {
        /* Let it go on */
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
        WaitForSingleObject(hThread, 10000);
    }
    CloseHandle(hThread);

    ok_long(s_cReceived, 0);
    ok_long(s_cCallbacks, Kind == SEND_CALLBACK ? 1 : 0);
    if (Kind == SEND_CALLBACK)
        ok(Sender.Result == TRUE, "Result was %Id\n", Sender.Result);
    else
        ok(Sender.Result == 0, "Result was %Id\n", Sender.Result);

    /* The queue still works */
    ok(!PeekMessageW(&msg, NULL, WM_APP, WM_APP, PM_REMOVE), "There is a message\n");
    winetest_pop_context();
}

typedef struct
{
    HWND hwnd;
    HANDLE hReady;
} RECEIVER;

/* Exits with a window that has a message */
static DWORD WINAPI ReceiverThread(LPVOID lpParameter)
{
    RECEIVER *Receiver = lpParameter;
    DWORD dwStart;
    MSG msg;

    Receiver->hwnd = CreateWindowW(L"SendMessageDestroy", NULL, WS_POPUP, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
    SetEvent(Receiver->hReady);

    dwStart = GetTickCount();
    while (!(HIWORD(GetQueueStatus(QS_SENDMESSAGE)) & QS_SENDMESSAGE) && GetTickCount() - dwStart < 10000)
        Sleep(0);
    return 0;
}

static void Test_ThreadExit(UINT fuFlags)
{
    RECEIVER Receiver;
    HANDLE hThread;
    DWORD dwStart;
    LRESULT Result;
    DWORD_PTR dwResult;

    s_cReceived = 0;
    Receiver.hwnd = NULL;
    Receiver.hReady = CreateEventW(NULL, FALSE, FALSE, NULL);
    hThread = CreateThread(NULL, 0, ReceiverThread, &Receiver, 0, NULL);
    ok(hThread != NULL, "No thread\n");
    ok_long(WaitForSingleObject(Receiver.hReady, 10000), WAIT_OBJECT_0);

    dwStart = GetTickCount();
    Result = SendMessageTimeoutW(Receiver.hwnd, WM_APP, 0, 0, fuFlags, 20000, &dwResult);
    ok(Result == 0, "Result was %Id\n", Result);
    ok(GetTickCount() - dwStart < 10000, "It took %lu ms\n", GetTickCount() - dwStart);
    ok_long(s_cReceived, 0);

    ok_long(WaitForSingleObject(hThread, 10000), WAIT_OBJECT_0);
    CloseHandle(hThread);
    CloseHandle(Receiver.hReady);
}

typedef enum { SENDER_EXITS_BEFORE, SENDER_EXITS_DURING, RECEIVER_EXITS } EXIT_KIND;

static struct
{
    EXIT_KIND Kind;
    HWND hwnd;
    HANDLE hThread;
    HANDLE hReady;
    HANDLE hGo;
    LONG cReceived;
    LONG cCallbacks;
} s_Exit;

static LRESULT CALLBACK ExitProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    if (uMsg != WM_APP)
        return DefWindowProcW(hwnd, uMsg, wParam, lParam);

    ++s_Exit.cReceived;
    if (s_Exit.Kind == SENDER_EXITS_DURING)
    {
        /* The answer has nowhere to go when this returns */
        SetEvent(s_Exit.hGo);
        ok_long(WaitForSingleObject(s_Exit.hThread, 10000), WAIT_OBJECT_0);
    }
    return 123;
}

static VOID CALLBACK ExitCallback(HWND hwnd, UINT uMsg, ULONG_PTR dwData, LRESULT lResult)
{
    ++s_Exit.cCallbacks;
    ok(dwData == 456, "dwData was %Iu\n", dwData);
    ok(lResult == 123, "lResult was %Id\n", lResult);
    if (s_Exit.Kind == RECEIVER_EXITS)
    {
        SetEvent(s_Exit.hGo);
        ok_long(WaitForSingleObject(s_Exit.hThread, 10000), WAIT_OBJECT_0);
    }
}

static DWORD WINAPI ExitSenderThread(LPVOID lpParameter)
{
    ok(SendMessageCallbackW(s_Exit.hwnd, WM_APP, 0, 0, ExitCallback, 456), "It was not sent\n");
    if (s_Exit.Kind == SENDER_EXITS_DURING)
        ok_long(WaitForSingleObject(s_Exit.hGo, 10000), WAIT_OBJECT_0);
    return 0;
}

static DWORD WINAPI ExitReceiverThread(LPVOID lpParameter)
{
    DWORD dwStart;
    MSG msg;

    s_Exit.hwnd = CreateWindowW(L"SendMessageExit", NULL, WS_POPUP, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    SetEvent(s_Exit.hReady);

    dwStart = GetTickCount();
    while (!s_Exit.cReceived && GetTickCount() - dwStart < 10000)
    {
        MsgWaitForMultipleObjects(0, NULL, FALSE, 100, QS_ALLINPUT);
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
    }
    ok_long(WaitForSingleObject(s_Exit.hGo, 10000), WAIT_OBJECT_0);
    return 0;
}

/* One of the two threads exits before the message is done with */
static void Test_CallbackExit(EXIT_KIND Kind)
{
    DWORD dwStart;
    MSG msg;

    winetest_push_context("Exit %u", Kind);
    ZeroMemory(&s_Exit, sizeof(s_Exit));
    s_Exit.Kind = Kind;
    s_Exit.hReady = CreateEventW(NULL, FALSE, FALSE, NULL);
    s_Exit.hGo = CreateEventW(NULL, FALSE, FALSE, NULL);

    if (Kind == RECEIVER_EXITS)
    {
        s_Exit.hThread = CreateThread(NULL, 0, ExitReceiverThread, NULL, 0, NULL);
        ok_long(WaitForSingleObject(s_Exit.hReady, 10000), WAIT_OBJECT_0);
        ok(SendMessageCallbackW(s_Exit.hwnd, WM_APP, 0, 0, ExitCallback, 456), "It was not sent\n");
    }
    else
    {
        s_Exit.hwnd = CreateWindowW(L"SendMessageExit", NULL, WS_POPUP, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
        s_Exit.hThread = CreateThread(NULL, 0, ExitSenderThread, NULL, CREATE_SUSPENDED, NULL);
        ResumeThread(s_Exit.hThread);
        if (Kind == SENDER_EXITS_BEFORE)
            ok_long(WaitForSingleObject(s_Exit.hThread, 10000), WAIT_OBJECT_0);
    }

    dwStart = GetTickCount();
    while (!(Kind == RECEIVER_EXITS ? s_Exit.cCallbacks : s_Exit.cReceived) &&
           GetTickCount() - dwStart < 10000)
    {
        MsgWaitForMultipleObjects(0, NULL, FALSE, 100, QS_ALLINPUT);
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
    }

    ok_long(s_Exit.cReceived, 1);
    ok_long(s_Exit.cCallbacks, Kind == RECEIVER_EXITS ? 1 : 0);

    ok_long(WaitForSingleObject(s_Exit.hThread, 10000), WAIT_OBJECT_0);
    if (Kind != RECEIVER_EXITS)
        DestroyWindow(s_Exit.hwnd);
    CloseHandle(s_Exit.hThread);
    CloseHandle(s_Exit.hReady);
    CloseHandle(s_Exit.hGo);
    winetest_pop_context();
}

START_TEST(SendMessageDestroy)
{
    WNDCLASSW wc = { 0 };
    UINT i;

    wc.lpfnWndProc = TestProc;
    wc.lpszClassName = L"SendMessageDestroy";
    ok(RegisterClassW(&wc) != 0, "No class\n");
    wc.lpfnWndProc = ExitProc;
    wc.lpszClassName = L"SendMessageExit";
    ok(RegisterClassW(&wc) != 0, "No class\n");

    /* More than once, because the messages are used again */
    for (i = 0; i < 5; ++i)
    {
        Test_Destroy(SEND);
        Test_Destroy(SEND_TIMEOUT);
        Test_Destroy(SEND_BLOCK);
        Test_Destroy(SEND_CALLBACK);
    }
    for (i = 0; i < 25; ++i)
    {
        Test_ThreadExit(SMTO_NORMAL);
        Test_ThreadExit(SMTO_BLOCK);
    }
    for (i = 0; i < 50; ++i)
    {
        Test_CallbackExit(SENDER_EXITS_BEFORE);
        Test_CallbackExit(SENDER_EXITS_DURING);
        Test_CallbackExit(RECEIVER_EXITS);
    }
}
