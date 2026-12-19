/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     RtlEncodePointer asks the kernel for the process cookie once
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Windows' ntdll caches the process cookie: encoding and decoding pointers
 * (the vectored exception handler list does it on every exception) takes no
 * system call. The test redirects ntdll's NtQueryInformationProcess stub to
 * a counter that answers with the real cookie and counts the calls.
 */

#include "precomp.h"

#if defined(_M_AMD64) || defined(_M_IX86)

static ULONG RealCookie;
static LONG CookieQueries;
static LONG OtherQueries;

static
NTSTATUS
NTAPI
CountingQueryInformationProcess(
    HANDLE ProcessHandle,
    PROCESSINFOCLASS ProcessInformationClass,
    PVOID ProcessInformation,
    ULONG ProcessInformationLength,
    PULONG ReturnLength)
{
    if (ProcessInformationClass != ProcessCookie ||
        ProcessHandle != NtCurrentProcess() ||
        ProcessInformationLength != sizeof(ULONG))
    {
        InterlockedIncrement(&OtherQueries);
        return STATUS_NOT_IMPLEMENTED;
    }

    InterlockedIncrement(&CookieQueries);
    *(PULONG)ProcessInformation = RealCookie;
    if (ReturnLength)
        *ReturnLength = sizeof(ULONG);
    return STATUS_SUCCESS;
}

START_TEST(RtlEncodePointer)
{
    PUCHAR Stub = (PUCHAR)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
    UCHAR Saved[16], Patch[16];
    SIZE_T PatchSize;
    DWORD OldProtect;
    PVOID Encoded1, Encoded2, Decoded;
    NTSTATUS Status;
    PVOID Pointer = (PVOID)(ULONG_PTR)0x12345678;

    ok(Stub != NULL, "NtQueryInformationProcess not found\n");
    if (!Stub)
        return;

    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessCookie,
                                       &RealCookie, sizeof(RealCookie), NULL);
    ok(Status == STATUS_SUCCESS, "ProcessCookie query failed: 0x%lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;

    /* Warm up, as any process has by the time it runs its own code */
    Encoded1 = RtlEncodePointer(Pointer);

#ifdef _M_AMD64
    /* mov rax, imm64; jmp rax */
    Patch[0] = 0x48; Patch[1] = 0xB8;
    *(ULONG_PTR UNALIGNED *)&Patch[2] = (ULONG_PTR)CountingQueryInformationProcess;
    Patch[10] = 0xFF; Patch[11] = 0xE0;
    PatchSize = 12;
#else
    /* mov eax, imm32; jmp eax */
    Patch[0] = 0xB8;
    *(ULONG_PTR UNALIGNED *)&Patch[1] = (ULONG_PTR)CountingQueryInformationProcess;
    Patch[5] = 0xFF; Patch[6] = 0xE0;
    PatchSize = 7;
#endif

    if (!VirtualProtect(Stub, PatchSize, PAGE_EXECUTE_READWRITE, &OldProtect))
    {
        ok(0, "VirtualProtect failed with %lu\n", GetLastError());
        return;
    }
    memcpy(Saved, Stub, PatchSize);
    memcpy(Stub, Patch, PatchSize);
    FlushInstructionCache(GetCurrentProcess(), Stub, PatchSize);

    Encoded2 = RtlEncodePointer(Pointer);
    Decoded = RtlDecodePointer(Encoded2);
    RtlDecodePointer(Encoded1);

    memcpy(Stub, Saved, PatchSize);
    FlushInstructionCache(GetCurrentProcess(), Stub, PatchSize);
    VirtualProtect(Stub, PatchSize, OldProtect, &OldProtect);

    ok(OtherQueries == 0, "%ld other process queries while patched\n", OtherQueries);
    ok(CookieQueries == 0, "RtlEncodePointer/RtlDecodePointer asked for the cookie %ld times\n",
       CookieQueries);
    ok(Encoded2 == Encoded1, "Encoded %p, then %p\n", Encoded1, Encoded2);
    ok(Decoded == Pointer, "Decoded %p, expected %p\n", Decoded, Pointer);
}

#else

START_TEST(RtlEncodePointer)
{
    skip("No stub patch for this architecture\n");
}

#endif
