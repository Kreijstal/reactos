/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Address requirements for VirtualAlloc2
 */

#include "precomp.h"
#include <ndk/mmtypes.h>

typedef PVOID (WINAPI *PVIRTUALALLOC2)(HANDLE, PVOID, SIZE_T, ULONG, ULONG,
                                       PMEM_EXTENDED_PARAMETER, ULONG);

static void
TestExecutableCommit(PVIRTUALALLOC2 Allocate)
{
    DWORD OldProtect;
    PVOID Base, Result;

    Base = VirtualAlloc(NULL, 0x10000, MEM_RESERVE, PAGE_NOACCESS);
    ok(Base != NULL, "VirtualAlloc failed, error %lu\n", GetLastError());
    if (!Base)
        return;

    Result = VirtualAlloc(Base, 0x1000, MEM_COMMIT, PAGE_EXECUTE_READWRITE | PAGE_TARGETS_INVALID);
    ok(Result == Base, "Executable commit returned %p, error %lu\n", Result, GetLastError());
    if (Result)
    {
        ok(VirtualProtect(Base, 0x1000, PAGE_EXECUTE_READ | PAGE_TARGETS_NO_UPDATE, &OldProtect),
           "Changing execute protection failed, error %lu\n", GetLastError());
    }

    Result = Allocate(NULL, (PBYTE)Base + 0x1000, 0x1000, MEM_COMMIT,
                      PAGE_EXECUTE_READ | PAGE_TARGETS_INVALID, NULL, 0);
    ok(Result == (PBYTE)Base + 0x1000, "VirtualAlloc2 commit returned %p, error %lu\n",
       Result, GetLastError());
    ok(VirtualFree(Base, 0, MEM_RELEASE), "VirtualFree failed\n");
}

START_TEST(VirtualAlloc2)
{
    HMODULE KernelBase = LoadLibraryW(L"kernelbase.dll");
    PVIRTUALALLOC2 Allocate = KernelBase ?
        (PVIRTUALALLOC2)GetProcAddress(KernelBase, "VirtualAlloc2") : NULL;
    MEM_ADDRESS_REQUIREMENTS Requirements = {0};
    MEM_EXTENDED_PARAMETER Parameter = {0};
    PVOID Base;

    if (!Allocate)
    {
        skip("VirtualAlloc2 is unavailable\n");
        if (KernelBase)
            FreeLibrary(KernelBase);
        return;
    }

    Parameter.Type = MemExtendedParameterAddressRequirements;
    Parameter.Pointer = &Requirements;
#ifdef _WIN64
    /* A 4 GiB alignment must survive the transition to the kernel. */
    Requirements.Alignment = (SIZE_T)1 << 32;
#else
    Requirements.Alignment = 1 << 22;
#endif
    Base = Allocate(NULL, NULL, 0x10000, MEM_RESERVE, PAGE_NOACCESS, &Parameter, 1);
    ok(Base != NULL, "Reservation failed with error %lu\n", GetLastError());
    if (Base)
    {
        ok(((ULONG_PTR)Base & (Requirements.Alignment - 1)) == 0,
           "Misaligned reservation %p\n", Base);
        ok(VirtualFree(Base, 0, MEM_RELEASE), "VirtualFree failed\n");
    }

    Requirements.Alignment = 0x30000;
    SetLastError(0xdeadbeef);
    Base = Allocate(GetCurrentProcess(), NULL, 0x10000, MEM_RESERVE,
                    PAGE_READWRITE, &Parameter, 1);
    ok(!Base && GetLastError() == ERROR_INVALID_PARAMETER,
       "Non-power-of-two alignment returned %p, error %lu\n", Base, GetLastError());
    if (Base)
        VirtualFree(Base, 0, MEM_RELEASE);

    TestExecutableCommit(Allocate);
    FreeLibrary(KernelBase);
}
