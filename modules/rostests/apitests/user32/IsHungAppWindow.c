/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Distinguish idle message pumps from unresponsive threads
 */

#include "precomp.h"

enum wait_type { GET_MESSAGE, WAIT_MESSAGE, MSG_WAIT, BLOCKED, WAIT_COUNT };

static HWND windows[WAIT_COUNT];
static HANDLE ready[WAIT_COUNT], stop;

static DWORD WINAPI
WindowThread(void *param)
{
    DWORD index = PtrToUlong(param);
    MSG msg;

    windows[index] = CreateWindowW(L"STATIC", NULL, 0, 0, 0, 0, 0,
                                  HWND_MESSAGE, NULL, NULL, NULL);
    if (!windows[index])
    {
        SetEvent(ready[index]);
        return 1;
    }

    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);

    /* A completed input wait must not exempt a later, unrelated wait. */
    if (index == BLOCKED)
        MsgWaitForMultipleObjectsEx(0, NULL, 0, QS_ALLINPUT, 0);

    SetEvent(ready[index]);
    if (index == BLOCKED)
    {
        WaitForSingleObject(stop, 30000);
    }
    else if (index == GET_MESSAGE)
    {
        while (GetMessageW(&msg, NULL, 0, 0) > 0)
            DispatchMessageW(&msg);
    }
    else
    {
        for (;;)
        {
            if (index == WAIT_MESSAGE)
                WaitMessage();
            else if (MsgWaitForMultipleObjectsEx(1, &stop, 30000, QS_ALLINPUT,
                                                 MWMO_INPUTAVAILABLE) != WAIT_OBJECT_0 + 1)
                break;

            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
            {
                if (msg.message == WM_QUIT)
                    goto done;
                DispatchMessageW(&msg);
            }
        }
    }
done:
    DestroyWindow(windows[index]);
    return 0;
}

START_TEST(IsHungAppWindow)
{
    static const char *names[] = { "GetMessage", "WaitMessage", "MsgWaitForMultipleObjectsEx",
                                   "WaitForSingleObject" };
    HANDLE threads[WAIT_COUNT] = {0};
    DWORD ids[WAIT_COUNT], i, wait;

    stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    ok(stop != NULL, "CreateEvent failed: %lu\n", GetLastError());
    if (!stop)
        return;

    for (i = 0; i < WAIT_COUNT; ++i)
    {
        ready[i] = CreateEventW(NULL, TRUE, FALSE, NULL);
        ok(ready[i] != NULL, "CreateEvent failed: %lu\n", GetLastError());
        if (!ready[i])
            goto cleanup;
        threads[i] = CreateThread(NULL, 0, WindowThread, UlongToPtr(i), 0, &ids[i]);
        ok(threads[i] != NULL, "CreateThread failed: %lu\n", GetLastError());
        if (!threads[i])
            goto cleanup;
    }

    wait = WaitForMultipleObjects(WAIT_COUNT, ready, TRUE, 10000);
    ok(wait == WAIT_OBJECT_0, "Window setup wait returned %lu\n", wait);
    if (wait != WAIT_OBJECT_0)
        goto cleanup;

    /* Age all four queues past the five-second hung-window threshold. */
    Sleep(6000);
    for (i = 0; i < WAIT_COUNT; ++i)
    {
        ok(windows[i] != NULL, "%s: no window\n", names[i]);
        if (windows[i])
            ok(!!IsHungAppWindow(windows[i]) == (i == BLOCKED),
               "%s: incorrect hung state\n", names[i]);
    }

cleanup:
    SetEvent(stop);
    for (i = 0; i < WAIT_COUNT; ++i)
    {
        if (threads[i])
        {
            PostThreadMessageW(ids[i], WM_QUIT, 0, 0);
            wait = WaitForSingleObject(threads[i], 5000);
            ok(wait == WAIT_OBJECT_0, "%s: thread wait returned %lu\n", names[i], wait);
            CloseHandle(threads[i]);
        }
        if (ready[i])
            CloseHandle(ready[i]);
    }
    CloseHandle(stop);
}
