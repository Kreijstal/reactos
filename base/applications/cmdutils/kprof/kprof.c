/*
 * PROJECT:     ReactOS kernel profiler
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Profile the system: profile object buckets (like kernrate),
 *              or call stacks sampled by kprofdrv.sys
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winnls.h>
#include <winioctl.h>
#include <winsvc.h>
#include <tlhelp32.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/setypes.h>
#include <ndk/ldrtypes.h>
#include <reactos/kprof.h>

typedef struct _OPTIONS
{
    BOOL Stacks;
    ULONG Interval;
    ULONG Seconds;
    PCWSTR Output;
    ULONG ProcessId;
    CHAR ImageName[16];
    ULONG KernelFrames;
    ULONG UserFrames;
    ULONG BucketShift;
    ULONG BufferMB;
    BOOL NoPrefault;
    PWSTR Command;
} OPTIONS;

static OPTIONS Options;
static HANDLE Child;

static void Usage(void)
{
    fprintf(stderr,
        "Usage: kprof stacks|buckets [options] [-- command line]\n"
        "  stacks    sample call stacks with kprofdrv.sys into a binary file\n"
        "  buckets   count program counters in the kernel modules (and -p's)\n"
        "Options:\n"
        "  -i N   profile interval in 100 ns units (default 10000: 1 ms)\n"
        "  -t N   seconds to profile (default 10); with a command, the most\n"
        "  -o F   output file (default kprof.kps / kprof.txt)\n"
        "  -p N   stacks: only process N; buckets: also the modules of process N\n"
        "  -n X   stacks: only processes whose image name is X (e.g. chrome.exe)\n"
        "  -k N   stacks: kernel frames per sample (default 64)\n"
        "  -u N   stacks: user frames per sample (default 64, 0 for none)\n"
        "  -m N   stacks: MB of buffer per processor (default 8)\n"
        "  -U     stacks: do not page in the unwind data of user mode images\n"
        "  -b N   buckets: bucket size as log2 bytes (default 4)\n"
        "With a command, profiling stops when it exits.\n");
}

static BOOL ParseOptions(int argc, wchar_t **argv)
{
    int i;
    PWSTR CommandLine, Separator;

    if (argc < 2)
        return FALSE;
    if (!_wcsicmp(argv[1], L"stacks"))
        Options.Stacks = TRUE;
    else if (_wcsicmp(argv[1], L"buckets"))
        return FALSE;

    Options.Interval = 10000;
    Options.Seconds = 10;
    Options.KernelFrames = 64;
    Options.UserFrames = 64;
    Options.BucketShift = 4;
    Options.BufferMB = 8;

    for (i = 2; i < argc; i++)
    {
        if (!wcscmp(argv[i], L"--"))
            break;
        if (!wcscmp(argv[i], L"-U"))
        {
            Options.NoPrefault = TRUE;
            continue;
        }
        if ((argv[i][0] != L'-') || !argv[i][1] || argv[i][2] || (i + 1 >= argc))
            return FALSE;
        switch (argv[i][1])
        {
            case L'i': Options.Interval = wcstoul(argv[++i], NULL, 0); break;
            case L't': Options.Seconds = wcstoul(argv[++i], NULL, 0); break;
            case L'o': Options.Output = argv[++i]; break;
            case L'p': Options.ProcessId = wcstoul(argv[++i], NULL, 0); break;
            case L'n': WideCharToMultiByte(CP_ACP, 0, argv[++i], -1, Options.ImageName, sizeof(Options.ImageName) - 1, NULL, NULL); break;
            case L'k': Options.KernelFrames = wcstoul(argv[++i], NULL, 0); break;
            case L'u': Options.UserFrames = wcstoul(argv[++i], NULL, 0); break;
            case L'm': Options.BufferMB = wcstoul(argv[++i], NULL, 0); break;
            case L'b': Options.BucketShift = wcstoul(argv[++i], NULL, 0); break;
            default: return FALSE;
        }
    }

    /* The command is the rest of our own command line, as typed */
    if (i < argc)
    {
        CommandLine = GetCommandLineW();
        Separator = wcsstr(CommandLine, L" -- ");
        if (!Separator)
            return FALSE;
        Options.Command = _wcsdup(Separator + 4);
    }

    if (!Options.Output)
        Options.Output = Options.Stacks ? L"kprof.kps" : L"kprof.txt";
    return TRUE;
}

static BOOL StartCommand(void)
{
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION ProcessInfo;

    if (!Options.Command)
        return TRUE;

    if (!CreateProcessW(NULL, Options.Command, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        fprintf(stderr, "kprof: cannot start %ls: %lu\n", Options.Command, GetLastError());
        return FALSE;
    }
    CloseHandle(ProcessInfo.hThread);
    Child = ProcessInfo.hProcess;
    printf("kprof: started process %lu\n", ProcessInfo.dwProcessId);
    return TRUE;
}

/* Milliseconds since Start. GetTickCount64 is Vista+; a DWORD difference
 * stays right across the 49-day wrap for any run shorter than that. */
static ULONGLONG ElapsedMs(DWORD Start)
{
    return (DWORD)(GetTickCount() - Start);
}

/* Wait for the command or the time, whichever comes first */
static BOOL KeepRunning(DWORD Start)
{
    if (ElapsedMs(Start) >= (ULONGLONG)Options.Seconds * 1000)
        return FALSE;
    if (Child && (WaitForSingleObject(Child, 0) == WAIT_OBJECT_0))
        return FALSE;
    return TRUE;
}

static void FinishCommand(void)
{
    DWORD ExitCode;

    if (!Child)
        return;
    if (GetExitCodeProcess(Child, &ExitCode) && (ExitCode != STILL_ACTIVE))
        printf("kprof: command exited with %lu\n", ExitCode);
    else
        printf("kprof: command still runs\n");
    CloseHandle(Child);
}

static ULONG ProcessorCount(void)
{
    SYSTEM_INFO SystemInfo;

    GetSystemInfo(&SystemInfo);
    return SystemInfo.dwNumberOfProcessors;
}

static BOOL SetInterval(void)
{
    NTSTATUS Status;
    ULONG Interval = 0;

    Status = NtSetIntervalProfile(Options.Interval, ProfileTime);
    if (NT_SUCCESS(Status))
        Status = NtQueryIntervalProfile(ProfileTime, &Interval);
    if (!NT_SUCCESS(Status) || !Interval)
    {
        fprintf(stderr, "kprof: the timer profile source is not available (0x%lx)\n", Status);
        return FALSE;
    }
    if (Interval != Options.Interval)
        printf("kprof: the interval is %lu, not %lu\n", Interval, Options.Interval);
    Options.Interval = Interval;
    return TRUE;
}

/* STACKS *********************************************************************/

/* Load kprofdrv.sys, registering the service the first time */
static BOOL LoadDriver(void)
{
    SC_HANDLE Manager, Service;
    BOOL Result;

    Manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!Manager)
    {
        fprintf(stderr, "kprof: OpenSCManager failed: %lu\n", GetLastError());
        return FALSE;
    }

    Service = OpenServiceW(Manager, KPROF_SERVICE_NAME, SERVICE_ALL_ACCESS);
    if (!Service)
    {
        Service = CreateServiceW(Manager, KPROF_SERVICE_NAME, L"Stack sampling profiler", SERVICE_ALL_ACCESS,
                                 SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                 L"System32\\drivers\\kprofdrv.sys", NULL, NULL, NULL, NULL, NULL);
    }
    if (!Service)
    {
        fprintf(stderr, "kprof: cannot create the kprof service: %lu\n", GetLastError());
        CloseServiceHandle(Manager);
        return FALSE;
    }

    Result = StartServiceW(Service, 0, NULL) || (GetLastError() == ERROR_SERVICE_ALREADY_RUNNING);
    if (!Result)
        fprintf(stderr, "kprof: cannot start kprofdrv.sys: %lu\n", GetLastError());

    CloseServiceHandle(Service);
    CloseServiceHandle(Manager);
    return Result;
}

static int Stacks(void)
{
    HANDLE Device, File;
    KPROF_START Start;
    KPROF_STATS Stats;
    KPROF_FILE_HEADER Header;
    PUCHAR Buffer;
    ULONG BufferSize = 8 * 1024 * 1024;
    DWORD Read, Written;
    ULONGLONG Total = 0;
    DWORD Begin;
    BOOL Ok;

    if (!LoadDriver())
        return 1;

    Device = CreateFileW(L"\\\\.\\KProf", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (Device == INVALID_HANDLE_VALUE)
    {
        fprintf(stderr, "kprof: cannot open \\\\.\\KProf: %lu\n", GetLastError());
        return 1;
    }

    File = CreateFileW(Options.Output, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    if (File == INVALID_HANDLE_VALUE)
    {
        fprintf(stderr, "kprof: cannot create %ls: %lu\n", Options.Output, GetLastError());
        return 1;
    }

    Buffer = VirtualAlloc(NULL, BufferSize, MEM_COMMIT, PAGE_READWRITE);
    if (!Buffer || !SetInterval())
        return 1;

    ZeroMemory(&Header, sizeof(Header));
    Header.Magic = KPROF_FILE_MAGIC;
    Header.Version = KPROF_VERSION;
    Header.Interval = Options.Interval;
    Header.Processors = ProcessorCount();
    WriteFile(File, &Header, sizeof(Header), &Written, NULL);

    ZeroMemory(&Start, sizeof(Start));
    Start.Version = KPROF_VERSION;
    Start.ProcessId = Options.ProcessId;
    memcpy(Start.ImageName, Options.ImageName, sizeof(Start.ImageName));
    Start.MaxKernelFrames = Options.KernelFrames;
    Start.MaxUserFrames = Options.UserFrames;
    Start.BufferSize = Options.BufferMB * 1024 * 1024;
    Start.Flags = Options.NoPrefault ? KPROF_FLAG_NO_PREFAULT : 0;
    if (!DeviceIoControl(Device, IOCTL_KPROF_START, &Start, sizeof(Start), NULL, 0, &Read, NULL))
    {
        fprintf(stderr, "kprof: cannot start sampling: %lu\n", GetLastError());
        return 1;
    }

    printf("kprof: sampling every %lu.%04lu ms\n", Options.Interval / 10000, Options.Interval % 10000);
    if (!StartCommand())
        Options.Seconds = 0;

    Begin = GetTickCount();
    for (;;)
    {
        Ok = KeepRunning(Begin);
        if (!Ok)
            DeviceIoControl(Device, IOCTL_KPROF_STOP, NULL, 0, NULL, 0, &Read, NULL);

        /* Drain until a read comes back short */
        do
        {
            if (!DeviceIoControl(Device, IOCTL_KPROF_READ, NULL, 0, Buffer, BufferSize, &Read, NULL))
            {
                fprintf(stderr, "kprof: read failed: %lu\n", GetLastError());
                Ok = FALSE;
                break;
            }
            WriteFile(File, Buffer, Read, &Written, NULL);
            Total += Read;
        } while (Read > BufferSize / 2);

        if (!Ok)
            break;
        Sleep(100);
    }

    if (DeviceIoControl(Device, IOCTL_KPROF_STATS, NULL, 0, &Stats, sizeof(Stats), &Read, NULL))
    {
        printf("kprof: %I64u samples (%I64u in other processes, %I64u dropped), "
               "unwind stopped early: kernel %I64u, user %I64u\n",
               Stats.Samples, Stats.Filtered, Stats.Dropped, Stats.KernelUnwindStops, Stats.UserUnwindStops);
    }
    printf("kprof: wrote %I64u bytes to %ls in %I64u ms\n", Total, Options.Output, ElapsedMs(Begin));

    FinishCommand();
    CloseHandle(File);
    CloseHandle(Device);
    return 0;
}

/* BUCKETS ********************************************************************/

typedef struct _RANGE
{
    CHAR Name[256];
    ULONG_PTR Base;
    ULONG Size;
    ULONG ProcessId;
    PULONG Buckets;
    ULONG BucketCount;
    HANDLE Profile;
    ULONGLONG Total;
} RANGE, *PRANGE;

static PRANGE Ranges;
static ULONG RangeCount, RangeMax;

static PRANGE AddRange(PCSTR Name, ULONG_PTR Base, ULONG Size, ULONG ProcessId)
{
    PRANGE Range;

    if (RangeCount == RangeMax)
    {
        RangeMax = RangeMax ? RangeMax * 2 : 256;
        Ranges = realloc(Ranges, RangeMax * sizeof(RANGE));
    }
    Range = &Ranges[RangeCount++];
    ZeroMemory(Range, sizeof(*Range));
    strncpy(Range->Name, Name, sizeof(Range->Name) - 1);
    Range->Base = Base;
    Range->Size = Size;
    Range->ProcessId = ProcessId;
    return Range;
}

static BOOL CreateRangeProfile(PRANGE Range, HANDLE Process, KAFFINITY Affinity)
{
    NTSTATUS Status;

    Range->BucketCount = (ULONG)(((ULONGLONG)Range->Size + (1ULL << Options.BucketShift) - 1) >> Options.BucketShift);
    Range->Buckets = VirtualAlloc(NULL, Range->BucketCount * sizeof(ULONG), MEM_COMMIT, PAGE_READWRITE);
    if (!Range->Buckets)
        return FALSE;

    Status = NtCreateProfile(&Range->Profile, Process, (PVOID)Range->Base, Range->Size, Options.BucketShift,
                             Range->Buckets, Range->BucketCount * sizeof(ULONG), ProfileTime, Affinity);
    if (!NT_SUCCESS(Status))
    {
        fprintf(stderr, "kprof: cannot profile %s: 0x%lx\n", Range->Name, Status);
        Range->Profile = NULL;
        return FALSE;
    }
    return TRUE;
}

static int CompareRanges(const void *A, const void *B)
{
    const RANGE *Ra = A, *Rb = B;
    return (Rb->Total > Ra->Total) - (Rb->Total < Ra->Total);
}

static int Buckets(void)
{
    PRTL_PROCESS_MODULES Modules;
    ULONG Length = 0x100000, i, j;
    NTSTATUS Status;
    KAFFINITY Affinity, SystemAffinity;
    DWORD_PTR ProcessAffinity;
    HANDLE Snapshot, Process = NULL;
    MODULEENTRY32W Module;
    CHAR Name[256];
    FILE *Out;
    ULONGLONG Elapsed, Total = 0;
    DWORD Begin;
    PRANGE Range;

    GetProcessAffinityMask(GetCurrentProcess(), &ProcessAffinity, (PDWORD_PTR)&SystemAffinity);
    Affinity = SystemAffinity;

    Modules = malloc(Length);
    Status = NtQuerySystemInformation(SystemModuleInformation, Modules, Length, &Length);
    if (!NT_SUCCESS(Status))
    {
        fprintf(stderr, "kprof: no module list: 0x%lx\n", Status);
        return 1;
    }

    for (i = 0; i < Modules->NumberOfModules; i++)
    {
        Range = AddRange((PCSTR)Modules->Modules[i].FullPathName + Modules->Modules[i].OffsetToFileName,
                         (ULONG_PTR)Modules->Modules[i].ImageBase, Modules->Modules[i].ImageSize, 0);
        CreateRangeProfile(Range, NULL, Affinity);
    }

    if (Options.ProcessId)
    {
        Process = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, Options.ProcessId);
        Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, Options.ProcessId);
        if (!Process || (Snapshot == INVALID_HANDLE_VALUE))
        {
            fprintf(stderr, "kprof: cannot open process %lu: %lu\n", Options.ProcessId, GetLastError());
            return 1;
        }
        Module.dwSize = sizeof(Module);
        for (j = Module32FirstW(Snapshot, &Module); j; j = Module32NextW(Snapshot, &Module))
        {
            WideCharToMultiByte(CP_ACP, 0, Module.szModule, -1, Name, sizeof(Name), NULL, NULL);
            Range = AddRange(Name, (ULONG_PTR)Module.modBaseAddr, Module.modBaseSize, Options.ProcessId);
            CreateRangeProfile(Range, Process, Affinity);
        }
        CloseHandle(Snapshot);
    }

    if (!SetInterval())
        return 1;

    for (i = 0; i < RangeCount; i++)
    {
        if (Ranges[i].Profile)
        {
            Status = NtStartProfile(Ranges[i].Profile);
            if (!NT_SUCCESS(Status))
                fprintf(stderr, "kprof: cannot start the profile of %s: 0x%lx\n", Ranges[i].Name, Status);
        }
    }

    printf("kprof: counting every %lu.%04lu ms in %lu ranges\n", Options.Interval / 10000, Options.Interval % 10000, RangeCount);
    if (!StartCommand())
        Options.Seconds = 0;
    Begin = GetTickCount();
    while (KeepRunning(Begin))
        Sleep(50);
    Elapsed = ElapsedMs(Begin);

    for (i = 0; i < RangeCount; i++)
    {
        if (Ranges[i].Profile)
        {
            NtStopProfile(Ranges[i].Profile);
            NtClose(Ranges[i].Profile);
        }
        for (j = 0; j < Ranges[i].BucketCount; j++)
            Ranges[i].Total += Ranges[i].Buckets[j];
        Total += Ranges[i].Total;
    }
    FinishCommand();

    qsort(Ranges, RangeCount, sizeof(RANGE), CompareRanges);

    Out = _wfopen(Options.Output, L"w");
    if (!Out)
    {
        fprintf(stderr, "kprof: cannot create %ls\n", Options.Output);
        return 1;
    }
    fprintf(Out, "# kprof buckets interval %lu bucketshift %lu ms %I64u processors %lu hits %I64u\n",
            Options.Interval, Options.BucketShift, Elapsed, ProcessorCount(), Total);
    for (i = 0; i < RangeCount; i++)
    {
        if (!Ranges[i].Total)
            continue;
        fprintf(Out, "module %s %Ix %lx %lu %I64u\n", Ranges[i].Name, Ranges[i].Base, Ranges[i].Size,
                Ranges[i].ProcessId, Ranges[i].Total);
        for (j = 0; j < Ranges[i].BucketCount; j++)
        {
            if (Ranges[i].Buckets[j])
                fprintf(Out, "%lx %lu\n", j << Options.BucketShift, Ranges[i].Buckets[j]);
        }
    }
    fclose(Out);

    printf("kprof: %I64u hits in %I64u ms, top modules:\n", Total, Elapsed);
    for (i = 0; (i < RangeCount) && (i < 10) && Ranges[i].Total; i++)
        printf("  %-24s %8I64u  %5.1f%%\n", Ranges[i].Name, Ranges[i].Total, Ranges[i].Total * 100.0 / max(Total, 1));
    if (Process)
        CloseHandle(Process);
    return 0;
}

int wmain(int argc, wchar_t **argv)
{
    BOOLEAN WasEnabled;
    NTSTATUS Status;

    if (!ParseOptions(argc, argv))
    {
        Usage();
        return 2;
    }

    Status = RtlAdjustPrivilege(SE_SYSTEM_PROFILE_PRIVILEGE, TRUE, FALSE, &WasEnabled);
    if (!NT_SUCCESS(Status))
        fprintf(stderr, "kprof: no profile privilege (0x%lx)\n", Status);
    RtlAdjustPrivilege(SE_LOAD_DRIVER_PRIVILEGE, TRUE, FALSE, &WasEnabled);

    return Options.Stacks ? Stacks() : Buckets();
}
