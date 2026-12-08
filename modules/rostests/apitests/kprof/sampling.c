/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the stack sampling profiler (kprofdrv.sys)
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winioctl.h>
#include <winsvc.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/setypes.h>
#include <reactos/kprof.h>

static volatile ULONG Sink;
static volatile BOOL Stop;
static PUCHAR Records;
static ULONG RecordsLength;

/* The stack the sampler must find: BusyOuter -> BusyMiddle -> BusyInner */
DECLSPEC_NOINLINE static ULONG BusyInner(ULONG Count)
{
    ULONG i, Sum = 0;

    for (i = 0; i < Count; i++)
        Sum += i ^ Sink;
    return Sum;
}

DECLSPEC_NOINLINE static void BusyMiddle(void)
{
    while (!Stop)
        Sink += BusyInner(100000);
}

DECLSPEC_NOINLINE static DWORD WINAPI BusyOuter(PVOID Parameter)
{
    BusyMiddle();
    Sink++;
    return 0;
}

/* A thread that mostly runs in the kernel */
DECLSPEC_NOINLINE static DWORD WINAPI SyscallLoop(PVOID Parameter)
{
    UCHAR Information[512];
    ULONG Length;

    while (!Stop)
        NtQuerySystemInformation(SystemProcessorPerformanceInformation, Information, sizeof(Information), &Length);
    Sink++;
    return 0;
}

typedef struct _RANGE
{
    ULONG_PTR Begin, End;
} RANGE;

static RANGE FunctionRange(PVOID Function)
{
    RANGE Range = { (ULONG_PTR)Function, (ULONG_PTR)Function + 64 };
#ifdef _M_AMD64
    PRUNTIME_FUNCTION Entry;
    ULONG64 ImageBase;

    Entry = RtlLookupFunctionEntry((ULONG64)(ULONG_PTR)Function, &ImageBase, NULL);
    if (Entry)
    {
        Range.Begin = (ULONG_PTR)ImageBase + Entry->BeginAddress;
        Range.End = (ULONG_PTR)ImageBase + Entry->EndAddress;
    }
#endif
    return Range;
}

static BOOL InRange(ULONGLONG Address, RANGE Range, BOOL ReturnAddress)
{
    /* A return address may follow a call at the very end */
    if (ReturnAddress)
        Address--;
    return (Address >= Range.Begin) && (Address < Range.End);
}

static BOOL LoadDriver(void)
{
    SC_HANDLE Manager, Service;
    BOOL Result;

    Manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!Manager)
        return FALSE;
    Service = OpenServiceW(Manager, KPROF_SERVICE_NAME, SERVICE_ALL_ACCESS);
    if (!Service)
    {
        Service = CreateServiceW(Manager, KPROF_SERVICE_NAME, L"Stack sampling profiler", SERVICE_ALL_ACCESS,
                                 SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                 L"System32\\drivers\\kprofdrv.sys", NULL, NULL, NULL, NULL, NULL);
    }
    if (!Service)
    {
        CloseServiceHandle(Manager);
        return FALSE;
    }
    Result = StartServiceW(Service, 0, NULL) || (GetLastError() == ERROR_SERVICE_ALREADY_RUNNING);
    CloseServiceHandle(Service);
    CloseServiceHandle(Manager);
    return Result;
}

static void Drain(HANDLE Device)
{
    DWORD Read;

    for (;;)
    {
        if (!DeviceIoControl(Device, IOCTL_KPROF_READ, NULL, 0, Records + RecordsLength,
                             16 * 1024 * 1024 - RecordsLength, &Read, NULL) || !Read)
        {
            break;
        }
        RecordsLength += Read;
    }
}

/* Run the function on threads for Milliseconds, and count its loop */
static void RunThreads(LPTHREAD_START_ROUTINE Busy, LPTHREAD_START_ROUTINE Syscalls,
                       PDWORD BusyId, PDWORD SyscallId, ULONG Milliseconds)
{
    HANDLE Threads[2];

    Stop = FALSE;
    Threads[0] = CreateThread(NULL, 0, Busy, NULL, 0, BusyId);
    Threads[1] = CreateThread(NULL, 0, Syscalls, NULL, 0, SyscallId);
    Sleep(Milliseconds);
    Stop = TRUE;
    WaitForMultipleObjects(2, Threads, TRUE, INFINITE);
    CloseHandle(Threads[0]);
    CloseHandle(Threads[1]);
}

/* How many BusyInner calls run in 300 ms */
static ULONG Throughput(void)
{
    ULONG Start = GetTickCount(), Count = 0;

    while (GetTickCount() - Start < 300)
    {
        Sink += BusyInner(10000);
        Count++;
    }
    return Count;
}

static void TraceSample(PKPROF_SAMPLE Sample)
{
    ULONG i;

    trace("Sample: flags 0x%x irql %u, %u kernel and %u user frames:\n",
          Sample->Flags, Sample->Irql, Sample->KernelFrames, Sample->UserFrames);
    for (i = 0; i < (ULONG)Sample->KernelFrames + Sample->UserFrames; i++)
        trace("  %s %p\n", i < Sample->KernelFrames ? "kernel" : "user", (PVOID)(ULONG_PTR)Sample->Frames[i]);
}

START_TEST(sampling)
{
    HANDLE Device;
    KPROF_START Start;
    KPROF_STATS Stats;
    BOOLEAN WasEnabled;
    DWORD Read, BusyId = 0, SyscallId = 0;
    ULONG Offset, Samples = 0, BusySamples = 0, BusyLeaf = 0, BusyChain = 0;
    ULONG SyscallSamples = 0, SyscallKernel = 0, SyscallChain = 0, Images = 0, OurImage = 0;
    ULONG Base, Sampled, i;
    PKPROF_RECORD Record;
    PKPROF_SAMPLE Sample;
    PKPROF_IMAGE Image;
    RANGE Inner, Middle, Outer, Loop;
    BOOL FoundMiddle, FoundOuter, FoundLoop;
    ULONGLONG *User;

    RtlAdjustPrivilege(SE_SYSTEM_PROFILE_PRIVILEGE, TRUE, FALSE, &WasEnabled);
    RtlAdjustPrivilege(SE_LOAD_DRIVER_PRIVILEGE, TRUE, FALSE, &WasEnabled);

    if (!LoadDriver())
    {
        skip("kprofdrv.sys is not available: %lu\n", GetLastError());
        return;
    }
    Device = CreateFileW(L"\\\\.\\KProf", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(Device != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
    if (Device == INVALID_HANDLE_VALUE)
        return;

    Records = VirtualAlloc(NULL, 16 * 1024 * 1024, MEM_COMMIT, PAGE_READWRITE);
    ok_hex(NtSetIntervalProfile(10000, ProfileTime), STATUS_SUCCESS);

    Inner = FunctionRange(BusyInner);
    Middle = FunctionRange(BusyMiddle);
    Outer = FunctionRange(BusyOuter);
    Loop = FunctionRange(SyscallLoop);

    /* Throughput without sampling */
    Base = Throughput();

    ZeroMemory(&Start, sizeof(Start));
    Start.Version = KPROF_VERSION;
    Start.ProcessId = GetCurrentProcessId();
    Start.MaxKernelFrames = 64;
    Start.MaxUserFrames = 64;
    ok(DeviceIoControl(Device, IOCTL_KPROF_START, &Start, sizeof(Start), NULL, 0, &Read, NULL),
       "Start failed: %lu\n", GetLastError());

    /* A second start fails while it samples */
    ok(!DeviceIoControl(Device, IOCTL_KPROF_START, &Start, sizeof(Start), NULL, 0, &Read, NULL),
       "Second start succeeded\n");

    RunThreads(BusyOuter, SyscallLoop, &BusyId, &SyscallId, 1000);

    /* Sampling every millisecond must not slow us down much */
    Sampled = Throughput();

    ok(DeviceIoControl(Device, IOCTL_KPROF_STOP, NULL, 0, NULL, 0, &Read, NULL), "Stop failed: %lu\n", GetLastError());
    Drain(Device);
    ok(DeviceIoControl(Device, IOCTL_KPROF_STATS, NULL, 0, &Stats, sizeof(Stats), &Read, NULL),
       "Stats failed: %lu\n", GetLastError());
    CloseHandle(Device);

    ok(Sampled * 10 >= Base * 8, "Throughput %lu with sampling, %lu without\n", Sampled, Base);
    trace("Throughput %lu with sampling, %lu without\n", Sampled, Base);

    for (Offset = 0; Offset + sizeof(KPROF_RECORD) <= RecordsLength; Offset += Record->Size)
    {
        Record = (PKPROF_RECORD)(Records + Offset);
        if (Record->Size < sizeof(KPROF_RECORD))
        {
            ok(0, "Bad record size %u at %lu\n", Record->Size, Offset);
            break;
        }
        if (Record->Type == KPROF_RECORD_IMAGE)
        {
            Image = (PKPROF_IMAGE)Record;
            Images++;
            if ((Image->ProcessId == GetCurrentProcessId()) && (Image->Base == (ULONG_PTR)GetModuleHandleW(NULL)))
                OurImage++;
            continue;
        }
        if (Record->Type != KPROF_RECORD_SAMPLE)
            continue;

        Sample = (PKPROF_SAMPLE)Record;
        Samples++;
        ok(Sample->ProcessId == GetCurrentProcessId(), "Sample of process %lu\n", Sample->ProcessId);
        User = &Sample->Frames[Sample->KernelFrames];

        if (Sample->ThreadId == BusyId)
        {
            if (BusySamples == 500)
                TraceSample(Sample);
            BusySamples++;
            if ((Sample->Flags & KPROF_SAMPLE_USER_MODE) && Sample->UserFrames && InRange(User[0], Inner, FALSE))
            {
                BusyLeaf++;
                FoundMiddle = FoundOuter = FALSE;
                for (i = 1; i < Sample->UserFrames; i++)
                {
                    FoundMiddle |= InRange(User[i], Middle, TRUE);
                    FoundOuter |= InRange(User[i], Outer, TRUE);
                }
                if (FoundMiddle && FoundOuter)
                    BusyChain++;
            }
        }
        else if (Sample->ThreadId == SyscallId)
        {
            if (SyscallSamples == 100)
                TraceSample(Sample);
            SyscallSamples++;
            if (!(Sample->Flags & KPROF_SAMPLE_USER_MODE) && (Sample->KernelFrames >= 2) &&
                (Sample->Frames[0] >= (ULONG_PTR)0x80000000))
            {
                SyscallKernel++;
                FoundLoop = FALSE;
                for (i = 0; i < Sample->UserFrames; i++)
                    FoundLoop |= InRange(User[i], Loop, i != 0);
                if (FoundLoop)
                    SyscallChain++;
            }
        }
    }

    trace("BusyInner %p-%p, BusyMiddle %p-%p, BusyOuter %p-%p, SyscallLoop %p-%p\n",
          (PVOID)Inner.Begin, (PVOID)Inner.End, (PVOID)Middle.Begin, (PVOID)Middle.End,
          (PVOID)Outer.Begin, (PVOID)Outer.End, (PVOID)Loop.Begin, (PVOID)Loop.End);
    trace("%lu samples, %lu images; busy thread %lu (%lu in BusyInner, %lu with the whole stack); "
          "syscall thread %lu (%lu in the kernel, %lu back to SyscallLoop); dropped %I64u, unwind stops %I64u/%I64u\n",
          Samples, Images, BusySamples, BusyLeaf, BusyChain, SyscallSamples, SyscallKernel, SyscallChain,
          Stats.Dropped, Stats.KernelUnwindStops, Stats.UserUnwindStops);

    ok(OurImage >= 1, "Our image was not reported\n");
    ok(Stats.Dropped == 0, "%I64u samples dropped\n", Stats.Dropped);

    /* Two busy threads for a second at 1 ms: about 1000 samples each */
    ok(BusySamples >= 300 && BusySamples <= 2000, "%lu samples of the busy thread\n", BusySamples);
    ok(SyscallSamples >= 300 && SyscallSamples <= 2000, "%lu samples of the syscall thread\n", SyscallSamples);

    /* The busy function dominates its thread, and its callers are found */
    ok(BusyLeaf * 10 >= BusySamples * 8, "%lu of %lu samples in BusyInner\n", BusyLeaf, BusySamples);
#ifdef _M_AMD64
    ok(BusyChain * 10 >= BusyLeaf * 9, "%lu of %lu BusyInner samples unwound to BusyOuter\n", BusyChain, BusyLeaf);

    /* System calls: a kernel stack, then the user stack that made the call */
    ok(SyscallKernel * 10 >= SyscallSamples * 3, "%lu of %lu syscall samples in the kernel\n", SyscallKernel, SyscallSamples);
    ok(SyscallChain * 10 >= SyscallKernel * 8, "%lu of %lu kernel samples unwound to SyscallLoop\n", SyscallChain, SyscallKernel);
#endif
}
