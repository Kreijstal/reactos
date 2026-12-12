/* SPDX-License-Identifier: GPL-2.0-or-later
 * Build as a freestanding PE with just the Kernel32 import library.
 * Return distinct exit codes so a guest without a console can run it too.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static volatile LONG stage;

static DWORD WINAPI
Worker(void *parameter)
{
    if (parameter != (void *)&stage || InterlockedExchange(&stage, 2) != 1)
        return 1;
    return 0x376;
}

void
GuestEntry(void)
{
    DWORD result = 0;
    HANDLE thread;
    WCHAR text[2];

    if (!GetCurrentProcessId() || !GetCurrentThreadId())
        ExitProcess(10);
    if (MultiByteToWideChar(CP_ACP, 0, "A", -1, text, 2) != 2 ||
        text[0] != L'A' || text[1])
        ExitProcess(11);
    if (InterlockedExchange(&stage, 1))
        ExitProcess(12);
    thread = CreateThread(NULL, 0, Worker, (void *)&stage, 0, NULL);
    if (!thread)
        ExitProcess(13);
    if (WaitForSingleObject(thread, 10000) != WAIT_OBJECT_0)
        ExitProcess(14);
    if (!GetExitCodeThread(thread, &result) || result != 0x376 || stage != 2)
        ExitProcess(15);
    if (!CloseHandle(thread))
        ExitProcess(16);
    ExitProcess(0);
}
