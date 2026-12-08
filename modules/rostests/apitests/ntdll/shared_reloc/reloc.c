/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A DLL with relocations, linked at the same base as its twin
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 */

#include <windows.h>

static int Target;
/* Writable data and read-only data that point into the image */
int *volatile RelocPointer = &Target;
static int *const RelocConstPointer = &Target;

__declspec(dllexport)
BOOL
WINAPI
RelocCheck(VOID)
{
    int *const volatile *Const = &RelocConstPointer;

    return (RelocPointer == &Target) && (*Const == &Target);
}

BOOL
WINAPI
DllMain(
    _In_ HINSTANCE hinstDLL,
    _In_ DWORD fdwReason,
    _In_ LPVOID lpvReserved)
{
    return TRUE;
}
