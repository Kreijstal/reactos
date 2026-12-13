/*
 * PROJECT:     ReactOS Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Reproduce a stack walker faulting on a suspended thread's page
 */

#define WIN32_NO_STATUS
#include <windows.h>
#include <stdio.h>
#define NTOS_MODE_USER
#include <ndk/ntndk.h>

/*
 * Each touch starts a new 64 KiB read-ahead range. The first thread reports
 * the range before touching it. Suspend it and have another thread read the
 * same byte, as a profiler would when decoding the suspended instruction.
 * A third thread observes the waits and always resumes the first reader.
 * Exit 0 for success, 1 for the wait cycle, 2 for an inconclusive run.
 */
#define STRIDE 65536
#define RANGES 256
#define WATCHDOG_MS 30000

static volatile BYTE *View;
static volatile LONG CurrentRange = -1, RequestedRange;
static HANDLE Request, Done;
static DWORD FirstId, SecondId;
static PVOID Buffer;
static ULONG BufferSize;

static DWORD WINAPI
FirstReader(PVOID Parameter)
{
    LONG i;

    for (i = 0; i < RANGES; ++i)
    {
        InterlockedExchange(&CurrentRange, i);
        (void)View[i * STRIDE];
    }
    InterlockedExchange(&CurrentRange, RANGES);
    return 0;
}

static DWORD WINAPI
SecondReader(PVOID Parameter)
{
    while (WaitForSingleObject(Request, INFINITE) == WAIT_OBJECT_0)
    {
        if (RequestedRange < 0)
            break;
        (void)View[RequestedRange * STRIDE];
        SetEvent(Done);
    }
    return 0;
}

static BOOL
QueryReaders(PBOOL FirstSuspended, PBOOL SecondWaiting)
{
    PSYSTEM_PROCESS_INFORMATION Process;
    PSYSTEM_THREAD_INFORMATION Thread;
    NTSTATUS Status;
    ULONG i;

    for (;;)
    {
        Status = NtQuerySystemInformation(SystemProcessInformation, Buffer, BufferSize, NULL);
        if (Status != STATUS_INFO_LENGTH_MISMATCH)
            break;
        if (Buffer)
            HeapFree(GetProcessHeap(), 0, Buffer);
        BufferSize = BufferSize ? 2 * BufferSize : 0x40000;
        Buffer = HeapAlloc(GetProcessHeap(), 0, BufferSize);
        if (!Buffer)
            return FALSE;
    }
    if (!NT_SUCCESS(Status))
        return FALSE;

    Process = Buffer;
    while (Process->UniqueProcessId != NtCurrentTeb()->ClientId.UniqueProcess)
    {
        if (!Process->NextEntryOffset)
            return FALSE;
        Process = (PSYSTEM_PROCESS_INFORMATION)((PBYTE)Process + Process->NextEntryOffset);
    }

    *FirstSuspended = *SecondWaiting = FALSE;
    Thread = (PSYSTEM_THREAD_INFORMATION)(Process + 1);
    for (i = 0; i < Process->NumberOfThreads; ++i, ++Thread)
    {
        if (Thread->ThreadState != Waiting)
            continue;
        if (Thread->ClientId.UniqueThread == ULongToHandle(FirstId))
            *FirstSuspended = Thread->WaitReason == Suspended || Thread->WaitReason == WrSuspended;
        if (Thread->ClientId.UniqueThread == ULongToHandle(SecondId))
            *SecondWaiting = Thread->WaitReason == DelayExecution;
    }
    return TRUE;
}

static int
TryRange(PLONG Last, PULONG Samples)
{
    BOOL FirstSuspended, SecondWaiting;
    DWORD Start = GetTickCount();

    /* SuspendThread queues an APC. Wait for actual suspension. */
    do
    {
        if (CurrentRange == RANGES)
            return 0;
        if (!QueryReaders(&FirstSuspended, &SecondWaiting))
            return 2;
        if (FirstSuspended)
            break;
        SwitchToThread();
    } while (GetTickCount() - Start < WATCHDOG_MS);

    if (!FirstSuspended)
        return 2;

    *Last = CurrentRange;
    if (*Last == RANGES)
        return 0;

    ++*Samples;
    RequestedRange = *Last;
    SetEvent(Request);
    while (WaitForSingleObject(Done, 0) != WAIT_OBJECT_0)
    {
        if (!QueryReaders(&FirstSuspended, &SecondWaiting))
            return 2;
        /* The second reader never sleeps. The section fault retry does. */
        if (FirstSuspended && SecondWaiting)
        {
            printf("Range %ld: thread %lu suspended, thread %lu in DelayExecution\n",
                   *Last, FirstId, SecondId);
            return 1;
        }
        if (GetTickCount() - Start >= WATCHDOG_MS)
            return 2;
        SwitchToThread();
    }
    return 0;
}

int
main(void)
{
    WCHAR Temp[MAX_PATH], Name[MAX_PATH];
    HANDLE File, Map, First, Second;
    DWORD Written, Length;
    PVOID Page;
    LONG Last = -1;
    ULONG Samples = 0;
    int Result = 0;

    Length = GetTempPathW(ARRAYSIZE(Temp), Temp);
    if (!Length || Length >= ARRAYSIZE(Temp) || !GetTempFileNameW(Temp, L"pgf", 0, Name))
        return 2;
    File = CreateFileW(Name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                       FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_NO_BUFFERING, NULL);
    if (File == INVALID_HANDLE_VALUE)
    {
        DeleteFileW(Name);
        return 2;
    }

    /* Give the file a valid data length without warming the mapped pages. */
    Page = VirtualAlloc(NULL, PAGE_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!Page ||
        SetFilePointer(File, RANGES * STRIDE - PAGE_SIZE, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER ||
        !WriteFile(File, Page, PAGE_SIZE, &Written, NULL) || Written != PAGE_SIZE)
        return 2;

    Map = CreateFileMappingW(File, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!Map || !(View = MapViewOfFile(Map, FILE_MAP_READ, 0, 0, 0)))
        return 2;

    Request = CreateEventW(NULL, FALSE, FALSE, NULL);
    Done = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!Request || !Done)
        return 2;
    Second = CreateThread(NULL, 0, SecondReader, NULL, 0, &SecondId);
    First = CreateThread(NULL, 0, FirstReader, NULL, 0, &FirstId);
    if (!First || !Second)
        return 2;

    while (CurrentRange != RANGES)
    {
        if (CurrentRange == Last)
        {
            if (WaitForSingleObject(First, 1) == WAIT_OBJECT_0)
                break;
            continue;
        }
        if (SuspendThread(First) == (DWORD)-1)
        {
            if (CurrentRange != RANGES)
                return 2;
            break;
        }
        Result = TryRange(&Last, &Samples);
        if (ResumeThread(First) == (DWORD)-1 && CurrentRange != RANGES)
            return 2;
        if (Result)
            break;
    }

    if (Result == 1 && WaitForSingleObject(Done, WATCHDOG_MS) != WAIT_OBJECT_0)
        return 2;
    RequestedRange = -1;
    SetEvent(Request);
    if (WaitForSingleObject(First, WATCHDOG_MS) != WAIT_OBJECT_0 ||
        WaitForSingleObject(Second, WATCHDOG_MS) != WAIT_OBJECT_0)
        return 2;

    UnmapViewOfFile((PVOID)View);
    CloseHandle(Map);
    CloseHandle(File);
    printf("%lu suspended reads, %s\n", Samples,
           (!Samples || Result == 2) ? "inconclusive" :
           Result ? "blocked until resume" : "no wait cycle");
    return Samples ? Result : 2;
}
