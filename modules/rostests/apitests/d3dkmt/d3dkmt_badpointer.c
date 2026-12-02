/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     D3DKMT system calls given a pointer user mode cannot access
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * A D3DKMT call takes its arguments in one structure in the caller's memory.
 * The kernel must probe and capture it: a pointer into kernel space or to
 * unmapped memory fails the call with STATUS_INVALID_PARAMETER, the kernel
 * neither reads kernel memory on the caller's behalf nor faults.  A call
 * that has nothing to report does not write the structure, so a read-only
 * one works.
 *
 * Verified against Windows 8.1: every call answers STATUS_INVALID_PARAMETER,
 * except D3DKMTWaitForSynchronizationObject, which gdi32 turns into another
 * call in user mode and so faults reading the structure there, before any
 * system call.
 */

#include "precomp.h"

typedef NTSTATUS (APIENTRY *PFN_ANY)(PVOID);

/* A bad structure fails the call; a thunk that reads it in user mode
 * faults there instead (Windows 8.1 gdi32's D3DKMTWaitForSynchronizationObject) */
static
VOID
CheckBadPointer(
    _In_ PCSTR Call,
    _In_ PCSTR Kind,
    _In_ NTSTATUS Status,
    _In_ BOOLEAN Raised)
{
    if (Raised)
        ok(Status == STATUS_ACCESS_VIOLATION, "%s(%s pointer) raised 0x%08lx\n", Call, Kind, Status);
    else
        ok(Status == STATUS_INVALID_PARAMETER, "%s(%s pointer) returned 0x%08lx\n", Call, Kind, Status);
}

static
NTSTATUS
CallGuarded(
    _In_ PFN_ANY pCall,
    _In_ PVOID Argument,
    _Out_ PBOOLEAN Raised)
{
    NTSTATUS Status;

    *Raised = FALSE;
    _SEH2_TRY
    {
        Status = pCall(Argument);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
        *Raised = TRUE;
    }
    _SEH2_END;
    return Status;
}

static const char * const Calls[] =
{
    "D3DKMTQueryAdapterInfo",
    "D3DKMTEscape",
    "D3DKMTWaitForSynchronizationObject",
    "D3DKMTLock",
    "D3DKMTGetDeviceState",
    "D3DKMTCreateContext",
    "D3DKMTOpenAdapterFromHdc",
    "D3DKMTEnumAdapters",
};

START_TEST(badpointer)
{
#ifdef _WIN64
    PVOID KernelPointer = (PVOID)(ULONG_PTR)0xFFFFF78000000000ULL; /* KUSER_SHARED_DATA */
#else
    PVOID KernelPointer = (PVOID)(ULONG_PTR)0xFFDF0000;
#endif
    PFN_D3DKMTQueryAdapterInfo pQueryAdapterInfo;
    D3DKMT_QUERYADAPTERINFO *ReadOnly;
    PVOID Unmapped;
    NTSTATUS Status;
    BOOLEAN Raised;
    ULONG i;

    for (i = 0; i < ARRAYSIZE(Calls); i++)
    {
        PFN_ANY pCall = (PFN_ANY)LoadD3DKMTProc(Calls[i]);

        if (!pCall)
        {
            skip("%s is not exported\n", Calls[i]);
            continue;
        }
        Status = CallGuarded(pCall, KernelPointer, &Raised);
        CheckBadPointer(Calls[i], "kernel", Status, Raised);
    }

    /* Unmapped user memory */
    Unmapped = VirtualAlloc(NULL, 0x10000, MEM_RESERVE, PAGE_NOACCESS);
    ok(Unmapped != NULL, "VirtualAlloc failed: %lu\n", GetLastError());
    if (Unmapped)
    {
        for (i = 0; i < ARRAYSIZE(Calls); i++)
        {
            PFN_ANY pCall = (PFN_ANY)LoadD3DKMTProc(Calls[i]);

            if (!pCall)
                continue;
            Status = CallGuarded(pCall, Unmapped, &Raised);
            CheckBadPointer(Calls[i], "unmapped", Status, Raised);
        }
        VirtualFree(Unmapped, 0, MEM_RELEASE);
    }

    /* A read-only structure the call does not change */
    pQueryAdapterInfo = (PFN_D3DKMTQueryAdapterInfo)LoadD3DKMTProc("D3DKMTQueryAdapterInfo");
    ReadOnly = VirtualAlloc(NULL, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (pQueryAdapterInfo && ReadOnly)
    {
        DWORD OldProtect;
        static UINT Data;

        ReadOnly->hAdapter = 0x7FFFFFF0; /* no such adapter */
        ReadOnly->Type = KMTQAITYPE_UMDRIVERNAME;
        ReadOnly->pPrivateDriverData = &Data;
        ReadOnly->PrivateDriverDataSize = sizeof(Data);
        ok(VirtualProtect(ReadOnly, 0x1000, PAGE_READONLY, &OldProtect),
           "VirtualProtect failed: %lu\n", GetLastError());
        Status = pQueryAdapterInfo(ReadOnly);
        ok(Status != STATUS_ACCESS_VIOLATION && !NT_SUCCESS(Status),
           "D3DKMTQueryAdapterInfo(read-only, bad adapter) returned 0x%08lx\n", Status);
    }
    if (ReadOnly)
        VirtualFree(ReadOnly, 0, MEM_RELEASE);
}
