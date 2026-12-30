/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     LGPL-2.0-or-later (https://spdx.org/licenses/LGPL-2.0-or-later)
 * PURPOSE:     Test that 32-bit code can load the GS register
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#ifdef _M_IX86

/* push gs; pop gs; ret */
static const UCHAR ReloadGs[] = { 0x0F, 0xA8, 0x0F, 0xA9, 0xC3 };
/* xor eax, eax; mov gs, ax; ret */
static const UCHAR ClearGs[] = { 0x31, 0xC0, 0x8E, 0xE8, 0xC3 };
/* push gs; xor eax, eax; mov gs, ax; mov eax, gs:[0]; pop gs; ret */
static const UCHAR ReadNullGs[] =
{
    0x0F, 0xA8, 0x31, 0xC0, 0x8E, 0xE8, 0x65, 0xA1, 0, 0, 0, 0, 0x0F, 0xA9, 0xC3
};

static VOID CallCode(PVOID Memory, const UCHAR *Code, SIZE_T Size)
{
    CopyMemory(Memory, Code, Size);
    FlushInstructionCache(GetCurrentProcess(), Memory, Size);
    ((VOID (*)(VOID))Memory)();
}

static DWORD WINAPI GsThread(LPVOID Memory)
{
    DWORD Exception = 0;
    int i;

    for (i = 0; i < 1000; i++)
    {
        /* Something that enters the kernel right after it, and an exception */
        CallCode(Memory, (i & 1) ? ReloadGs : ClearGs, sizeof(ReloadGs));
        Sleep(0);
    }

    _SEH2_TRY
    {
        CallCode(Memory, ReadNullGs, sizeof(ReadNullGs));
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Exception = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    return Exception;
}

START_TEST(SegmentGs)
{
    PVOID Memory;
    HANDLE Thread;
    DWORD ExitCode = 0;

    C_ASSERT(sizeof(ReloadGs) == sizeof(ClearGs));
    Memory = VirtualAlloc(NULL, 4096, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    ok(Memory != NULL, "VirtualAlloc failed, error %lu\n", GetLastError());
    Thread = CreateThread(NULL, 0, GsThread, Memory, 0, NULL);
    ok(Thread != NULL, "CreateThread failed, error %lu\n", GetLastError());
    ok_long(WaitForSingleObject(Thread, 30000), WAIT_OBJECT_0);
    GetExitCodeThread(Thread, &ExitCode);
    ok_hex(ExitCode, STATUS_ACCESS_VIOLATION);
    CloseHandle(Thread);
    VirtualFree(Memory, 0, MEM_RELEASE);
}

#else

START_TEST(SegmentGs)
{
    skip("Only for 32-bit x86 code\n");
}

#endif
