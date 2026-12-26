/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for running programs while hardly any memory is left
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */
#include "precomp.h"

#define MB              (1024 * 1024)
#define MAX_PIPES       4000
#define MAX_BLOCKS      256
#define BLOCK_SIZE      (8 * MB)

static ULONGLONG
AvailableMemory(void)
{
    MEMORYSTATUSEX Status = { sizeof(Status) };

    GlobalMemoryStatusEx(&Status);
    return Status.ullAvailPhys;
}

/* Milliseconds to start a program and wait for its end */
static DWORD
RunProgram(void)
{
    WCHAR CommandLine[] = L"cmd.exe /c ver";
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION ProcessInfo;
    DWORD Start = GetTickCount();

    if (!CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL,
                        &StartupInfo, &ProcessInfo))
    {
        return 0;
    }
    WaitForSingleObject(ProcessInfo.hProcess, INFINITE);
    CloseHandle(ProcessInfo.hProcess);
    CloseHandle(ProcessInfo.hThread);
    return GetTickCount() - Start;
}

START_TEST(FullMemory)
{
    MEMORYSTATUSEX Status = { sizeof(Status) };
    static HANDLE Pipes[MAX_PIPES][2];
    static PCHAR Blocks[MAX_BLOCKS];
    ULONG PipeCount = 0, BlockCount = 0, i, k;
    DWORD Written, Mode = PIPE_NOWAIT, Time, Worst = 0;
    ULONGLONG Limit;
    PCHAR Buffer;

    /* Without a paging file nothing but code can be taken from programs. With
     * much memory it would take too long to fill it. */
    GlobalMemoryStatusEx(&Status);
    if (Status.ullTotalPageFile > Status.ullTotalPhys || Status.ullTotalPhys > 2048ULL * MB)
    {
        skip("Needs a system with at most 2 GB and no paging file\n");
        return;
    }

    Buffer = VirtualAlloc(NULL, MB, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    ok(Buffer != NULL, "Error %lu\n", GetLastError());
    if (!Buffer)
        return;
    memset(Buffer, 1, MB);

    /* Most of it with private memory */
    while (BlockCount < MAX_BLOCKS && AvailableMemory() > 200 * MB)
    {
        Blocks[BlockCount] = VirtualAlloc(NULL, BLOCK_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!Blocks[BlockCount])
            break;
        for (i = 0; i < BLOCK_SIZE; i += 4096)
            Blocks[BlockCount][i] = 1;
        BlockCount++;
    }

    /* And the rest with memory of the kernel, which stays where it is: up to a
     * bit more than 1/64 of the memory, which ReactOS keeps for its pager */
    Limit = Status.ullTotalPhys / 64 * 3 / 2;
    while (PipeCount < MAX_PIPES && AvailableMemory() > Limit)
    {
        if (!CreatePipe(&Pipes[PipeCount][0], &Pipes[PipeCount][1], NULL, MB))
            break;
        PipeCount++;
        SetNamedPipeHandleState(Pipes[PipeCount - 1][1], &Mode, NULL, NULL);
        if (!WriteFile(Pipes[PipeCount - 1][1], Buffer,
                       AvailableMemory() > 2 * Limit ? MB : MB / 16, &Written, NULL) || !Written)
        {
            break;
        }
    }
    trace("%lu MB private, %lu pipes, %I64u KB left\n",
          BlockCount * (BLOCK_SIZE / MB), PipeCount, AvailableMemory() / 1024);

    /* Everybody can go on */
    for (k = 0; k < 10; k++)
    {
        PCHAR Memory;

        Time = GetTickCount();
        Memory = VirtualAlloc(NULL, MB, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (Memory)
        {
            for (i = 0; i < MB; i += 4096)
                Memory[i] = 1;
            VirtualFree(Memory, 0, MEM_RELEASE);
        }
        Time = GetTickCount() - Time;
        Worst = max(Worst, Time);
        Time = RunProgram();
        Worst = max(Worst, Time);
    }

    for (i = 0; i < PipeCount; i++)
    {
        CloseHandle(Pipes[i][0]);
        CloseHandle(Pipes[i][1]);
    }
    for (i = 0; i < BlockCount; i++)
        VirtualFree(Blocks[i], 0, MEM_RELEASE);
    VirtualFree(Buffer, 0, MEM_RELEASE);

    ok(Worst < 5000, "1 MB of memory or a small program took up to %lu ms\n", Worst);
    trace("Longest wait: %lu ms\n", Worst);
}
