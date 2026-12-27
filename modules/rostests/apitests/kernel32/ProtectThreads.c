/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for VirtualProtect while another thread writes to the page
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define ROUNDS 500

static volatile LONG *s_Page;
static volatile LONG s_Stop, s_Refused;

static BOOL TryWrite(LONG Value)
{
    _SEH2_TRY
    {
        *s_Page = Value;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return FALSE);
    }
    _SEH2_END;
    return TRUE;
}

static DWORD WINAPI Writer(PVOID Parameter)
{
    LONG Value = 0;

    while (!s_Stop)
    {
        if (!TryWrite(++Value))
        {
            InterlockedIncrement(&s_Refused);
            while (!s_Stop && s_Refused)
                YieldProcessor();
        }
    }
    return 0;
}

static void Test_Protect(LPCSTR Name, PVOID Page)
{
    int i, j, Written = 0;
    HANDLE hThread;
    DWORD Old;
    LONG Value;

    s_Page = Page;
    s_Stop = s_Refused = 0;
    hThread = CreateThread(NULL, 0, Writer, NULL, 0, NULL);
    ok(hThread != NULL, "%s: no thread\n", Name);
    if (!hThread)
        return;

    for (i = 0; i < ROUNDS; i++)
    {
        /* Let it write for a moment */
        Value = *s_Page;
        for (j = 0; (j < 10000000) && (*s_Page == Value); j++)
            YieldProcessor();

        if (!VirtualProtect(Page, 4096, PAGE_READONLY, &Old))
        {
            ok(FALSE, "%s: PAGE_READONLY: %lu\n", Name, GetLastError());
            break;
        }

        /* Now the page cannot change anymore */
        Value = *s_Page;
        for (j = 0; (j < 20000) && (*s_Page == Value); j++)
            YieldProcessor();
        if (*s_Page != Value)
            Written++;

        VirtualProtect(Page, 4096, PAGE_READWRITE, &Old);
        InterlockedExchange(&s_Refused, 0);
    }
    ok(Written == 0, "%s: written %d times of %d while it was read-only\n", Name, Written, i);

    s_Stop = 1;
    WaitForSingleObject(hThread, INFINITE);
    CloseHandle(hThread);
}

START_TEST(ProtectThreads)
{
    SYSTEM_INFO Info;
    HANDLE hSection;
    PVOID pv;

    GetSystemInfo(&Info);
    if (Info.dwNumberOfProcessors < 2)
    {
        skip("Needs two processors\n");
        return;
    }

    pv = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    ok(pv != NULL, "No memory\n");
    if (pv)
    {
        Test_Protect("private", pv);
        VirtualFree(pv, 0, MEM_RELEASE);
    }

    hSection = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, NULL);
    pv = MapViewOfFile(hSection, FILE_MAP_WRITE, 0, 0, 0);
    ok(pv != NULL, "No view\n");
    if (pv)
    {
        Test_Protect("shared", pv);
        UnmapViewOfFile(pv);
    }
    CloseHandle(hSection);
}
