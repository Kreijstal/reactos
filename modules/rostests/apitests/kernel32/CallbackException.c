/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Exceptions that are handled in functions the system calls
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <winuser.h>
#include <pseh/pseh2.h>

#define EXCEPTION_CONTINUE 0xE0001234

static volatile LONG Handled, Continued;
static HWND MessageWindow;

static LONG CALLBACK VectoredHandler(PEXCEPTION_POINTERS Pointers)
{
    if (Pointers->ExceptionRecord->ExceptionCode != EXCEPTION_CONTINUE)
        return EXCEPTION_CONTINUE_SEARCH;
    Continued++;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static VOID Raise(VOID)
{
    /* One that is unwound, one after which the code goes on */
    _SEH2_TRY
    {
        *(volatile int *)NULL = 1;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Handled++;
    }
    _SEH2_END;

    RaiseException(EXCEPTION_CONTINUE, 0, 0, NULL);
}

static VOID CALLBACK NestedApc(ULONG_PTR Parameter)
{
    Raise();
}

static VOID CALLBACK ApcRoutine(ULONG_PTR Parameter)
{
    Raise();
    if (Parameter)
    {
        QueueUserAPC(NestedApc, GetCurrentThread(), 0);
        SleepEx(0, TRUE);
        /* Calls the window procedure back in the kernel */
        SendMessageW(MessageWindow, WM_NULL, 0, 0);
        DestroyWindow(CreateWindowW(L"CallbackException", NULL, 0, 0, 0, 10, 10, HWND_MESSAGE, NULL, NULL, NULL));
        Raise();
    }
}

static LRESULT CALLBACK WindowProc(HWND Window, UINT Message, WPARAM wParam, LPARAM lParam)
{
    if (Message == WM_USER)
    {
        Raise();
        return 0x1234;
    }
    return DefWindowProcW(Window, Message, wParam, lParam);
}

static DWORD WINAPI SendThread(PVOID Parameter)
{
    return (DWORD)SendMessageW(Parameter, WM_USER, 0, 0);
}

START_TEST(CallbackException)
{
    PVOID Handler = AddVectoredExceptionHandler(1, VectoredHandler);
    WNDCLASSW Class = { 0 };
    HANDLE Thread;
    DWORD Result = 0;
    MSG Message;

    Class.lpfnWndProc = WindowProc;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.lpszClassName = L"CallbackException";
    RegisterClassW(&Class);
    MessageWindow = CreateWindowW(Class.lpszClassName, NULL, 0, 0, 0, 10, 10, HWND_MESSAGE, NULL, Class.hInstance, NULL);
    ok(MessageWindow != NULL, "Error %lu\n", GetLastError());

    Raise();
    ok_long(Handled, 1);
    ok_long(Continued, 1);

    ok(QueueUserAPC(ApcRoutine, GetCurrentThread(), 0), "Error %lu\n", GetLastError());
    ok_long(SleepEx(0, TRUE), WAIT_IO_COMPLETION);
    ok_long(Handled, 2);
    ok_long(Continued, 2);

    ok(QueueUserAPC(ApcRoutine, GetCurrentThread(), 1), "Error %lu\n", GetLastError());
    SleepEx(0, TRUE);
    ok_long(Handled, 5);
    ok_long(Continued, 5);

    /* The message of another thread comes in a callback of the kernel */
    Thread = CreateThread(NULL, 0, SendThread, MessageWindow, 0, NULL);
    while (MsgWaitForMultipleObjects(1, &Thread, FALSE, 10000, QS_ALLINPUT) == WAIT_OBJECT_0 + 1)
    {
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&Message);
    }
    GetExitCodeThread(Thread, &Result);
    ok_hex(Result, 0x1234);
    ok_long(Handled, 6);
    ok_long(Continued, 6);

    CloseHandle(Thread);
    DestroyWindow(MessageWindow);
    RemoveVectoredExceptionHandler(Handler);
}
