/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for NtStartProfile
 * COPYRIGHT:   Copyright 2021 Thomas Faber (thomas.faber@reactos.org)
 */

#include "precomp.h"
#include <versionhelpers.h>

#define SIZEOF_MDL (5 * sizeof(PVOID) + 2 * sizeof(ULONG))
typedef ULONG_PTR PFN_NUMBER;
/* Maximum size that can be described by an MDL on 2003 and earlier */
#define MAX_MDL_BUFFER_SIZE ((MAXUSHORT - SIZEOF_MDL) / sizeof(PFN_NUMBER) * PAGE_SIZE + PAGE_SIZE - 1)

static BOOL IsWow64;
static KAFFINITY SystemAffinityMask;
static ULONG DummyBuffer[4096];

/* The "Buffer[Offset]++;" should likely be within 128 bytes of the start
 * of the function on any architecture we support
 */
#define LOOP_FUNCTION_SIZE_SHIFT 7
#define LOOP_FUNCTION_SIZE (1UL << LOOP_FUNCTION_SIZE_SHIFT)
C_ASSERT(LOOP_FUNCTION_SIZE == 128);
typedef void LOOP_FUNCTION(volatile ULONG *, ULONG, ULONG);
static
void
LoopFunction(
    _Inout_updates_all_(BufferSize) volatile ULONG *Buffer,
    _In_ ULONG BufferSizeInElements,
    _In_ ULONG LoopCount)
{
    ULONG i;
    ULONG Offset;

    for (i = 0; i < LoopCount; i++)
    {
        for (Offset = 0; Offset < BufferSizeInElements; Offset++)
        {
            Buffer[Offset]++;
        }
    }
}

static
void
ProfileLoopFunction(
    _In_ LOOP_FUNCTION *Function,
    _Out_writes_bytes_(BufferSize) PULONG Buffer,
    _In_ ULONG BufferSize,
    _In_range_(0, BufferSize / sizeof(ULONG)) ULONG BufferOffset
    )
{
    NTSTATUS Status;
    HANDLE ProfileHandle;
    ULONG Buffer1Value;

    Status = NtCreateProfile(&ProfileHandle,
                             NtCurrentProcess(),
                             (PVOID)((ULONG_PTR)Function - LOOP_FUNCTION_SIZE),
                             3 * LOOP_FUNCTION_SIZE,
                             LOOP_FUNCTION_SIZE_SHIFT,
                             Buffer,
                             BufferSize,
                             ProfileTime,
                             SystemAffinityMask);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        skip("Failed to create profile\n");
        return;
    }

    Status = NtStartProfile(ProfileHandle);
    ok_hex(Status, STATUS_SUCCESS);

    /* Can't validate Buffer contents here, since we don't know what's next to our function */

    /*
     * This takes around 10-12 seconds on my machine, which is not ideal.
     * But on my Win2003 VM it only results in counts of 10-12,
     * which means we can't really make it shorter.
     */

    /* Run a long loop */
    Function(DummyBuffer,
             RTL_NUMBER_OF(DummyBuffer),
             1000000);

    /* The buffer should get live updates */
    Buffer1Value = Buffer[BufferOffset];
    ok(Buffer1Value != 0, "Buffer[%lu] = %lu\n", BufferOffset, Buffer1Value);

    /* Run a shorter loop, we should see a smaller increase */
    Function(DummyBuffer,
             RTL_NUMBER_OF(DummyBuffer),
             200000);

    ok(Buffer[BufferOffset] > Buffer1Value,
       "Buffer[%lu] = %lu, expected more than %lu\n",
       BufferOffset, Buffer[BufferOffset], Buffer1Value);

    Status = NtStopProfile(ProfileHandle);
    ok_hex(Status, STATUS_SUCCESS);

    /* The expectation is that Buffer[BufferOffset] is somewhere around 20% larger than Buffer1Value.
     * Allow anywhere from one more count to twice as many to make the test robust.
     */
    ok(Buffer[BufferOffset] > Buffer1Value,
       "Buffer[%lu] = %lu, expected more than %lu\n", BufferOffset, Buffer[BufferOffset], Buffer1Value);
    ok(Buffer[BufferOffset] < 2 * Buffer1Value,
       "Buffer[%lu] = %lu, expected less than %lu\n", BufferOffset, Buffer[BufferOffset], 2 * Buffer1Value);

    trace("Buffer1Value = %lu\n", Buffer1Value);
    trace("Buffer[%lu] = %lu\n", BufferOffset - 1, Buffer[BufferOffset - 1]);
    trace("Buffer[%lu] = %lu\n", BufferOffset, Buffer[BufferOffset]);
    trace("Buffer[%lu] = %lu\n", BufferOffset + 1, Buffer[BufferOffset + 1]);

    Status = NtClose(ProfileHandle);
    ok_hex(Status, STATUS_SUCCESS);
}

/* Run LoopFunction on one processor for about Milliseconds */
static
void
SpinOnProcessor(
    _In_ ULONG Processor,
    _In_ ULONG Milliseconds)
{
    LOOP_FUNCTION * volatile Function = LoopFunction;
    DWORD_PTR OldMask;
    ULONG Start;

    OldMask = SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)1 << Processor);
    Sleep(0);
    Start = GetTickCount();
    while (GetTickCount() - Start < Milliseconds)
        Function(DummyBuffer, RTL_NUMBER_OF(DummyBuffer), 20);
    SetThreadAffinityMask(GetCurrentThread(), OldMask);
}

/* The part of our image that holds LoopFunction */
static
void
GetLoopFunctionRange(
    _Out_ PULONG_PTR Begin,
    _Out_ PULONG_PTR End)
{
#ifdef _M_AMD64
    PRUNTIME_FUNCTION Function;
    ULONG64 ImageBase;

    Function = RtlLookupFunctionEntry((ULONG64)(ULONG_PTR)LoopFunction, &ImageBase, NULL);
    if (Function)
    {
        *Begin = (ULONG_PTR)ImageBase + Function->BeginAddress;
        *End = (ULONG_PTR)ImageBase + Function->EndAddress;
        return;
    }
#endif
    *Begin = (ULONG_PTR)LoopFunction;
    *End = (ULONG_PTR)LoopFunction + LOOP_FUNCTION_SIZE;
}

static
ULONG
QueryTimeInterval(void)
{
    NTSTATUS Status;
    ULONG Interval = 0xdeadbeef;

    Status = NtQueryIntervalProfile(ProfileTime, &Interval);
    ok_hex(Status, STATUS_SUCCESS);
    return Interval;
}

/* Windows reports 0 for a source it does not have, e.g. in some virtual machines */
static BOOLEAN TimerSupported;

static
void
TestInterval(void)
{
    NTSTATUS Status;
    ULONG Interval, Original;

    Original = QueryTimeInterval();
    TimerSupported = (Original != 0);
    if (!TimerSupported)
    {
        skip("ProfileTime is not supported\n");
        return;
    }

    /* Setting always succeeds, and the HAL clamps the interval */
    Status = NtSetIntervalProfile(1, ProfileTime);
    ok_hex(Status, STATUS_SUCCESS);
    Interval = QueryTimeInterval();
    ok(Interval > 1 && Interval <= 10000, "Minimum interval %lu\n", Interval);
    trace("Minimum interval %lu\n", Interval);

    Status = NtSetIntervalProfile(MAXULONG, ProfileTime);
    ok_hex(Status, STATUS_SUCCESS);
    Interval = QueryTimeInterval();
    ok(Interval >= 1000000 && Interval < MAXULONG, "Maximum interval %lu\n", Interval);
    trace("Maximum interval %lu\n", Interval);

    Status = NtSetIntervalProfile(10000, ProfileTime);
    ok_hex(Status, STATUS_SUCCESS);
    ok_long(QueryTimeInterval(), 10000);

    /* The alignment fixup interval is kept as is */
    Status = NtSetIntervalProfile(5, ProfileAlignmentFixup);
    ok_hex(Status, STATUS_SUCCESS);
    Status = NtQueryIntervalProfile(ProfileAlignmentFixup, &Interval);
    ok_hex(Status, STATUS_SUCCESS);
    ok_long(Interval, 5);

    /* Unknown sources have no interval */
    Status = NtSetIntervalProfile(5000, (KPROFILE_SOURCE)1000);
    ok_hex(Status, STATUS_SUCCESS);
    Interval = 0xdeadbeef;
    Status = NtQueryIntervalProfile((KPROFILE_SOURCE)1000, &Interval);
    ok_hex(Status, STATUS_SUCCESS);
    ok_long(Interval, 0);

    Status = NtQueryIntervalProfile(ProfileTime, (PULONG)(ULONG_PTR)1);
    ok_hex(Status, STATUS_ACCESS_VIOLATION);

    NtSetIntervalProfile(Original, ProfileTime);
}

static
void
TestErrors(void)
{
    NTSTATUS Status;
    HANDLE ProfileHandle;
    ULONG Buffer[16];
    PVOID Base = (PVOID)LoopFunction;

    /* Only the sources the HAL has, checked after the sizes */
    Status = NtCreateProfile(&ProfileHandle, NtCurrentProcess(), Base, 0x40, 2,
                             Buffer, sizeof(Buffer), ProfileAlignmentFixup, SystemAffinityMask);
    ok_hex(Status, STATUS_NOT_SUPPORTED);
    Status = NtCreateProfile(&ProfileHandle, NtCurrentProcess(), Base, 0x40, 2,
                             Buffer, sizeof(Buffer), (KPROFILE_SOURCE)1000, SystemAffinityMask);
    ok_hex(Status, STATUS_NOT_SUPPORTED);
    Status = NtCreateProfile(&ProfileHandle, NtCurrentProcess(), Base, 0x10000, 2,
                             Buffer, sizeof(Buffer), (KPROFILE_SOURCE)1000, SystemAffinityMask);
    ok_hex(Status, STATUS_BUFFER_TOO_SMALL);
    Status = NtCreateProfile(&ProfileHandle, NtCurrentProcess(), Base, 0x40, 2,
                             (PVOID)(ULONG_PTR)1, sizeof(Buffer), (KPROFILE_SOURCE)1000, SystemAffinityMask);
    ok_hex(Status, STATUS_NOT_SUPPORTED);

    /* The affinity must name processors that exist, after the buffer probe */
    Status = NtCreateProfile(&ProfileHandle, NtCurrentProcess(), Base, 0x40, 2,
                             Buffer, sizeof(Buffer), ProfileTime, 0);
    ok_hex(Status, STATUS_INVALID_PARAMETER);
    if (SystemAffinityMask != (KAFFINITY)-1)
    {
        Status = NtCreateProfile(&ProfileHandle, NtCurrentProcess(), Base, 0x40, 2,
                                 Buffer, sizeof(Buffer), ProfileTime, SystemAffinityMask + 1);
        ok_hex(Status, STATUS_INVALID_PARAMETER);
    }
    Status = NtCreateProfile(&ProfileHandle, NtCurrentProcess(), Base, 0x40, 2,
                             (PVOID)(ULONG_PTR)4, sizeof(Buffer), ProfileTime, 0);
    ok_hex(Status, STATUS_ACCESS_VIOLATION);
    Status = NtCreateProfile(&ProfileHandle, (HANDLE)(ULONG_PTR)0x1234, Base, 0x40, 2,
                             Buffer, sizeof(Buffer), ProfileTime, 0);
    ok_hex(Status, STATUS_INVALID_PARAMETER);

    /* Stop before start, start twice, stop twice */
    Status = NtCreateProfile(&ProfileHandle, NtCurrentProcess(), Base, 0x40, 2,
                             Buffer, sizeof(Buffer), ProfileTime, SystemAffinityMask);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    Status = NtStopProfile(ProfileHandle);
    ok_hex(Status, STATUS_PROFILING_NOT_STARTED);
    Status = NtStartProfile(ProfileHandle);
    if (!TimerSupported)
    {
        ok_hex(Status, STATUS_NOT_SUPPORTED);
    }
    else
    {
        ok_hex(Status, STATUS_SUCCESS);
        Status = NtStartProfile(ProfileHandle);
        ok_hex(Status, STATUS_PROFILING_NOT_STOPPED);
        Status = NtStopProfile(ProfileHandle);
        ok_hex(Status, STATUS_SUCCESS);
        Status = NtStopProfile(ProfileHandle);
        ok_hex(Status, STATUS_PROFILING_NOT_STARTED);

        /* Closing a started profile stops it */
        Status = NtStartProfile(ProfileHandle);
        ok_hex(Status, STATUS_SUCCESS);
    }
    Status = NtClose(ProfileHandle);
    ok_hex(Status, STATUS_SUCCESS);
}

/*
 * Profile our whole image while spinning in LoopFunction on each processor
 * in turn: the profile interrupt must run on all of them, at the interval
 * we set, and count our program counter into the right buckets.
 */
static
void
TestProcessors(void)
{
    NTSTATUS Status;
    HANDLE ProfileHandle;
    PIMAGE_NT_HEADERS NtHeaders;
    PUCHAR ImageBase = (PUCHAR)GetModuleHandleW(NULL);
    ULONG ImageSize, BufferSize, Buckets, Processor, i, Total, InLoop, Expected, Original;
    ULONG_PTR LoopBegin, LoopEnd, Address;
    PULONG Buffer;
    SYSTEM_INFO SystemInfo;

    if (!TimerSupported)
    {
        skip("ProfileTime is not supported\n");
        return;
    }

    GetSystemInfo(&SystemInfo);
    NtHeaders = RtlImageNtHeader(ImageBase);
    ImageSize = NtHeaders->OptionalHeader.SizeOfImage;
    GetLoopFunctionRange(&LoopBegin, &LoopEnd);

    /* 16-byte buckets */
    Buckets = (ImageSize + 15) / 16;
    BufferSize = Buckets * sizeof(ULONG);
    Buffer = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, BufferSize);
    if (!Buffer)
    {
        skip("Out of memory\n");
        return;
    }

    Original = QueryTimeInterval();
    Status = NtSetIntervalProfile(10000, ProfileTime);
    ok_hex(Status, STATUS_SUCCESS);

    Status = NtCreateProfile(&ProfileHandle, NtCurrentProcess(), ImageBase, ImageSize, 4,
                             Buffer, BufferSize, ProfileTime, SystemAffinityMask);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    /* Start it on the first processor, then run on each of them */
    SetThreadAffinityMask(GetCurrentThread(), 1);
    Status = NtStartProfile(ProfileHandle);
    ok_hex(Status, STATUS_SUCCESS);
    SetThreadAffinityMask(GetCurrentThread(), SystemAffinityMask);

    /* 1 ms interval: about 300 samples in 300 ms */
    Expected = 300;
    for (Processor = 0; Processor < SystemInfo.dwNumberOfProcessors; Processor++)
    {
        RtlZeroMemory(Buffer, BufferSize);
        SpinOnProcessor(Processor, 300);
        Total = InLoop = 0;
        for (i = 0; i < Buckets; i++)
        {
            Address = (ULONG_PTR)ImageBase + i * 16;
            Total += Buffer[i];
            if (Address + 16 > LoopBegin && Address < LoopEnd)
                InLoop += Buffer[i];
        }
        ok(Total >= Expected / 4 && Total <= Expected * 2,
           "Processor %lu: %lu samples, expected about %lu\n", Processor, Total, Expected);
        ok(InLoop >= Total * 3 / 4, "Processor %lu: %lu of %lu samples in LoopFunction\n", Processor, InLoop, Total);
        trace("Processor %lu: %lu samples, %lu in LoopFunction\n", Processor, Total, InLoop);
    }

    /* A quarter of the interval gives about four times the samples */
    Status = NtSetIntervalProfile(2500, ProfileTime);
    ok_hex(Status, STATUS_SUCCESS);
    RtlZeroMemory(Buffer, BufferSize);
    SpinOnProcessor(0, 300);
    for (Total = 0, i = 0; i < Buckets; i++) Total += Buffer[i];
    ok(Total >= Expected * 2 && Total <= Expected * 6, "Interval 2500: %lu samples in 300 ms\n", Total);
    trace("Interval 2500: %lu samples in 300 ms\n", Total);

    Status = NtStopProfile(ProfileHandle);
    ok_hex(Status, STATUS_SUCCESS);

    /* Nothing counts once it stopped */
    RtlZeroMemory(Buffer, BufferSize);
    SpinOnProcessor(0, 100);
    for (Total = 0, i = 0; i < Buckets; i++) Total += Buffer[i];
    ok_long(Total, 0);

    NtClose(ProfileHandle);
Cleanup:
    NtSetIntervalProfile(Original, ProfileTime);
    HeapFree(GetProcessHeap(), 0, Buffer);
}

/* A system-wide profile of the kernel catches our system calls */
static
void
TestSystemProfile(void)
{
    NTSTATUS Status;
    HANDLE ProfileHandle;
    PRTL_PROCESS_MODULES Modules;
    ULONG Length, Buckets, BufferSize, Total, i, Start;
    PULONG Buffer;
    BOOLEAN WasEnabled;
    UCHAR Information[256];

    if (!TimerSupported)
    {
        skip("ProfileTime is not supported\n");
        return;
    }

    Modules = HeapAlloc(GetProcessHeap(), 0, 0x100000);
    Status = NtQuerySystemInformation(SystemModuleInformation, Modules, 0x100000, &Length);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status) || !Modules->Modules[0].ImageBase)
    {
        skip("No kernel module information\n");
        HeapFree(GetProcessHeap(), 0, Modules);
        return;
    }

    /* 256-byte buckets over the kernel image */
    Buckets = (Modules->Modules[0].ImageSize + 255) / 256;
    BufferSize = Buckets * sizeof(ULONG);
    Buffer = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, BufferSize);

    Status = RtlAdjustPrivilege(SE_SYSTEM_PROFILE_PRIVILEGE, TRUE, FALSE, &WasEnabled);
    if (!NT_SUCCESS(Status))
    {
        skip("No profile privilege: 0x%lx\n", Status);
        goto Cleanup;
    }

    Status = NtCreateProfile(&ProfileHandle, NULL, Modules->Modules[0].ImageBase,
                             Modules->Modules[0].ImageSize, 8, Buffer, BufferSize,
                             ProfileTime, SystemAffinityMask);
    ok_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Status = NtStartProfile(ProfileHandle);
        ok_hex(Status, STATUS_SUCCESS);
        Start = GetTickCount();
        while (GetTickCount() - Start < 500)
            NtQuerySystemInformation(SystemProcessorPerformanceInformation, Information, sizeof(Information), &Length);
        Status = NtStopProfile(ProfileHandle);
        ok_hex(Status, STATUS_SUCCESS);
        for (Total = 0, i = 0; i < Buckets; i++) Total += Buffer[i];
        ok(Total > 0, "No kernel samples\n");
        trace("%lu kernel samples\n", Total);
        NtClose(ProfileHandle);
    }

    RtlAdjustPrivilege(SE_SYSTEM_PROFILE_PRIVILEGE, WasEnabled, FALSE, &WasEnabled);
Cleanup:
    HeapFree(GetProcessHeap(), 0, Buffer);
    HeapFree(GetProcessHeap(), 0, Modules);
}

START_TEST(NtStartProfile)
{
    NTSTATUS Status;
    ULONG StackBuffer[3] = { 0 };
    DWORD_PTR ProcessAffinityMask;

    IsWow64Process(GetCurrentProcess(), &IsWow64);

    GetProcessAffinityMask(GetCurrentProcess(), &ProcessAffinityMask, &SystemAffinityMask);

    /* Parameter validation is pretty simple... */
    Status = NtStartProfile(NULL);
    ok_hex(Status, STATUS_INVALID_HANDLE);

    TestInterval();
    TestErrors();

    /* Do an actual simple profile */
    if (TimerSupported)
    {
        ProfileLoopFunction(LoopFunction,
                            StackBuffer,
                            sizeof(StackBuffer),
                            1);
    }

    TestProcessors();
    TestSystemProfile();
}
