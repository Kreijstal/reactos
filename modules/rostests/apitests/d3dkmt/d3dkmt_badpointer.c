/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     D3DKMT system calls given a pointer user mode cannot access
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * A D3DKMT call takes its arguments in one structure in the caller's memory.
 * The kernel must probe and capture it: a pointer into kernel space or to
 * unmapped memory fails the call with STATUS_ACCESS_VIOLATION, the kernel
 * neither reads kernel memory on the caller's behalf nor faults.  A call
 * that has nothing to report does not write the structure, so a read-only
 * one works.
 */

#include "precomp.h"

typedef NTSTATUS (APIENTRY *PFN_ANY)(PVOID);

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
    ULONG i;

    for (i = 0; i < ARRAYSIZE(Calls); i++)
    {
        PFN_ANY pCall = (PFN_ANY)LoadD3DKMTProc(Calls[i]);

        if (!pCall)
        {
            skip("%s is not exported\n", Calls[i]);
            continue;
        }
        Status = pCall(KernelPointer);
        ok(Status == STATUS_ACCESS_VIOLATION, "%s(kernel pointer) returned 0x%08lx\n",
           Calls[i], Status);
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
            Status = pCall(Unmapped);
            ok(Status == STATUS_ACCESS_VIOLATION, "%s(unmapped pointer) returned 0x%08lx\n",
               Calls[i], Status);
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
