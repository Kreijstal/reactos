/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     VirtualUnlock on memory that is not locked, as programs do to give it back early
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define TEST_PAGES  16384

START_TEST(VirtualUnlock)
{
    SYSTEM_INFO Info;
    SIZE_T Size, Page, Wrong;
    DWORD Start, Time;
    PUCHAR Memory;
    ULONG Round;
    BOOL Ret;

    GetSystemInfo(&Info);
    Size = (SIZE_T)TEST_PAGES * Info.dwPageSize;

    Memory = VirtualAlloc(NULL, Size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    ok(Memory != NULL, "VirtualAlloc failed: %lu\n", GetLastError());
    if (!Memory)
        return;

    for (Page = 0; Page < TEST_PAGES; Page++)
        *(PULONG)&Memory[Page * Info.dwPageSize] = (ULONG)Page + 1;

    /* It fails, and is quick about it: garbage collectors do this all the time */
    Start = GetTickCount();
    for (Round = 0; Round < 4; Round++)
    {
        SetLastError(0xdeadbeef);
        Ret = VirtualUnlock(Memory, Size);
        ok(Ret == FALSE, "Round %lu: VirtualUnlock succeeded\n", Round);
        ok(GetLastError() == ERROR_NOT_LOCKED, "Round %lu: error %lu\n", Round, GetLastError());
    }
    Time = GetTickCount() - Start;
    trace("%u pages, 4 rounds: %lu ms\n", TEST_PAGES, Time);
    ok(Time < 1000, "VirtualUnlock took %lu ms\n", Time);

    /* The memory stays valid and keeps its contents */
    Wrong = 0;
    for (Page = 0; Page < TEST_PAGES; Page++)
    {
        if (*(PULONG)&Memory[Page * Info.dwPageSize] != (ULONG)Page + 1)
            Wrong++;
    }
    ok(Wrong == 0, "%lu pages lost their contents\n", (ULONG)Wrong);

    /* A page that is locked is still unlocked properly */
    Ret = VirtualLock(Memory, Info.dwPageSize);
    ok(Ret == TRUE, "VirtualLock failed: %lu\n", GetLastError());
    Ret = VirtualUnlock(Memory, Info.dwPageSize);
    ok(Ret == TRUE, "VirtualUnlock failed: %lu\n", GetLastError());
    SetLastError(0xdeadbeef);
    Ret = VirtualUnlock(Memory, Info.dwPageSize);
    ok(Ret == FALSE, "The second VirtualUnlock succeeded\n");
    ok(GetLastError() == ERROR_NOT_LOCKED, "error %lu\n", GetLastError());

    VirtualFree(Memory, 0, MEM_RELEASE);
}
