/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that ws2_32.dll gives back what it took when it is unloaded
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"

/* More than there are TLS indexes */
#define ROUNDS 1200

START_TEST(WinsockUnload)
{
    DWORD Before, After, HandlesBefore = 0, HandlesAfter = 0;
    HMODULE Module;
    ULONG Round;

    /* Winsock itself stays loaded once it was started, so that is not done here */
    if (GetModuleHandleW(L"ws2_32.dll") != NULL)
    {
        skip("ws2_32.dll is already in use\n");
        return;
    }

    /* The first time other DLLs come with it, and may stay */
    Module = LoadLibraryW(L"ws2_32.dll");
    ok(Module != NULL, "LoadLibraryW failed with %lu\n", GetLastError());
    FreeLibrary(Module);
    if (GetModuleHandleW(L"ws2_32.dll") != NULL)
    {
        skip("ws2_32.dll stays loaded\n");
        return;
    }

    Before = TlsAlloc();
    TlsFree(Before);
    GetProcessHandleCount(GetCurrentProcess(), &HandlesBefore);

    for (Round = 0; Round < ROUNDS; Round++)
    {
        Module = LoadLibraryW(L"ws2_32.dll");
        if (Module == NULL)
            break;
        FreeLibrary(Module);
    }
    ok(Round == ROUNDS, "Round %lu: LoadLibraryW failed with %lu\n", Round, GetLastError());

    After = TlsAlloc();
    TlsFree(After);
    GetProcessHandleCount(GetCurrentProcess(), &HandlesAfter);
    ok(After == Before, "The next TLS index was %lu, now it is %lu\n", Before, After);
    ok(HandlesAfter <= HandlesBefore + 5, "%lu handles before, %lu after\n", HandlesBefore, HandlesAfter);
}
