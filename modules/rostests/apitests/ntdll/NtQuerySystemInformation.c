/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for NtQuerySystemInformation
 * COPYRIGHT:   Copyright 2019 Thomas Faber (thomas.faber@reactos.org)
 */

#include "precomp.h"

/*
 * Boot-start drivers are loaded by the OS loader, but the kernel must be able
 * to recognize them as already loaded when their service is loaded again, so
 * their full name must be the one the kernel would build for that service.
 */
static
VOID
TestBootDriverModuleNames(VOID)
{
    static const PCSTR BootDrivers[] = { "disk.sys", "partmgr.sys", "mountmgr.sys" };
    PRTL_PROCESS_MODULES Modules;
    PRTL_PROCESS_MODULE_INFORMATION Module;
    CHAR Expected[MAX_PATH];
    ULONG Length = 0, i, j;
    BOOLEAN Found;
    NTSTATUS Status;

    Status = NtQuerySystemInformation(SystemModuleInformation, NULL, 0, &Length);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);
    if (Length == 0)
    {
        skip("No module information length\n");
        return;
    }

    /* Leave room for a driver loaded in the meantime */
    Length += 16 * sizeof(RTL_PROCESS_MODULE_INFORMATION);
    Modules = RtlAllocateHeap(RtlGetProcessHeap(), 0, Length);
    if (!Modules)
    {
        skip("Out of memory\n");
        return;
    }

    Status = NtQuerySystemInformation(SystemModuleInformation, Modules, Length, &Length);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Modules);
        return;
    }

    for (i = 0; i < _countof(BootDrivers); i++)
    {
        Found = FALSE;
        for (j = 0; j < Modules->NumberOfModules; j++)
        {
            Module = &Modules->Modules[j];
            if (Module->OffsetToFileName >= sizeof(Module->FullPathName) ||
                _stricmp(&Module->FullPathName[Module->OffsetToFileName], BootDrivers[i]) != 0)
            {
                continue;
            }

            Found = TRUE;
            StringCbPrintfA(Expected, sizeof(Expected), "\\SystemRoot\\System32\\drivers\\%s", BootDrivers[i]);
            ok(_stricmp(Module->FullPathName, Expected) == 0,
               "Module %s has full name '%s', expected '%s'\n",
               BootDrivers[i], Module->FullPathName, Expected);
            ok(Module->OffsetToFileName == strlen(Expected) - strlen(BootDrivers[i]),
               "Module %s has file name offset %u\n", BootDrivers[i], Module->OffsetToFileName);
        }

        if (!Found)
            skip("%s is not loaded\n", BootDrivers[i]);
    }

    RtlFreeHeap(RtlGetProcessHeap(), 0, Modules);
}

/*
 * The kernel creates the first thread of the session manager itself
 * (RtlCreateUserProcess at NT 5.2, NtCreateUserProcess at NT 6+). Like every
 * thread of a user process, it must start at a user-mode address.
 */
static
VOID
TestSmssThreadStartAddresses(VOID)
{
    SYSTEM_BASIC_INFORMATION BasicInfo;
    PSYSTEM_PROCESS_INFORMATION Process;
    PSYSTEM_THREAD_INFORMATION Thread;
    PVOID Buffer;
    ULONG Length = 0, i;
    BOOLEAN Found = FALSE;
    NTSTATUS Status;

    Status = NtQuerySystemInformation(SystemBasicInformation, &BasicInfo, sizeof(BasicInfo), NULL);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    Status = NtQuerySystemInformation(SystemProcessInformation, NULL, 0, &Length);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);
    if (Length == 0)
    {
        skip("No process information length\n");
        return;
    }

    /* Leave room for processes and threads created in the meantime */
    Length += 0x10000;
    Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Length);
    if (!Buffer)
    {
        skip("Out of memory\n");
        return;
    }

    Status = NtQuerySystemInformation(SystemProcessInformation, Buffer, Length, &Length);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
        return;
    }

    Process = Buffer;
    for (;;)
    {
        if (Process->ImageName.Buffer &&
            _wcsnicmp(Process->ImageName.Buffer, L"smss.exe",
                      Process->ImageName.Length / sizeof(WCHAR)) == 0 &&
            Process->ImageName.Length == sizeof(L"smss.exe") - sizeof(WCHAR))
        {
            Found = TRUE;
            ok(Process->NumberOfThreads != 0, "smss.exe has no threads\n");
            Thread = (PSYSTEM_THREAD_INFORMATION)(Process + 1);
            for (i = 0; i < Process->NumberOfThreads; i++)
            {
                ok((ULONG_PTR)Thread[i].StartAddress <= BasicInfo.MaximumUserModeAddress,
                   "smss.exe thread %p started at %p, above the user address space (%p)\n",
                   Thread[i].ClientId.UniqueThread, Thread[i].StartAddress,
                   (PVOID)BasicInfo.MaximumUserModeAddress);
            }
        }

        if (Process->NextEntryOffset == 0)
            break;
        Process = (PSYSTEM_PROCESS_INFORMATION)((PUCHAR)Process + Process->NextEntryOffset);
    }

    if (!Found)
        skip("smss.exe is not running\n");

    RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
}

/* Every paging file has an entry of its own, with its size and its name */
static
VOID
TestPageFiles(VOID)
{
    PSYSTEM_PAGEFILE_INFORMATION Buffer, Info;
    ULONG Needed = 0, Length = 0, Size, Count = 0;
    PUCHAR End;
    NTSTATUS Status;

    Status = NtQuerySystemInformation(SystemPageFileInformation, NULL, 0, &Needed);
    if (Status == STATUS_SUCCESS)
    {
        ok(Needed == 0, "Success without a buffer, but the length is %lu\n", Needed);
        skip("No paging file\n");
        return;
    }
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    Size = Needed + 1024;
    Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (!Buffer)
    {
        skip("Out of memory\n");
        return;
    }
    RtlFillMemory(Buffer, Size, 0xCC);

    Status = NtQuerySystemInformation(SystemPageFileInformation, Buffer, Size, &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Length > sizeof(*Buffer) && Length <= Size, "Length is %lu\n", Length);
    if (!NT_SUCCESS(Status) || Length < sizeof(*Buffer) || Length > Size)
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
        return;
    }
    End = (PUCHAR)Buffer + Length;

    for (Info = Buffer;; Info = (PSYSTEM_PAGEFILE_INFORMATION)((PUCHAR)Info + Info->NextEntryOffset))
    {
        Count++;
        ok(Info->TotalSize != 0, "%lu: the size is 0\n", Count);
        ok(Info->TotalInUse <= Info->PeakUsage && Info->PeakUsage <= Info->TotalSize,
           "%lu: %lu pages in use, peak %lu, size %lu\n",
           Count, Info->TotalInUse, Info->PeakUsage, Info->TotalSize);
        ok(Info->PageFileName.Buffer == (PWSTR)(Info + 1),
           "%lu: the name is at %p, the entry at %p\n", Count, Info->PageFileName.Buffer, Info);
        ok(Info->PageFileName.Length != 0, "%lu: no name\n", Count);
        if (Info->PageFileName.Buffer == (PWSTR)(Info + 1) &&
            (PUCHAR)(Info + 1) + Info->PageFileName.Length + sizeof(WCHAR) <= End)
        {
            trace("%ls: %lu pages, %lu in use, peak %lu\n",
                  Info->PageFileName.Buffer, Info->TotalSize, Info->TotalInUse, Info->PeakUsage);
            ok(Info->PageFileName.Buffer[Info->PageFileName.Length / sizeof(WCHAR)] == UNICODE_NULL,
               "%lu: the name is not terminated\n", Count);
            ok(wcschr(Info->PageFileName.Buffer, L'\\') != NULL, "%lu: '%ls' is no path\n",
               Count, Info->PageFileName.Buffer);
        }
        else
        {
            ok(FALSE, "%lu: the name is not in the buffer\n", Count);
        }

        if (Info->NextEntryOffset == 0)
            break;
        if ((PUCHAR)Info + Info->NextEntryOffset + sizeof(*Info) > End)
        {
            ok(FALSE, "%lu: the next entry is not in the buffer\n", Count);
            break;
        }
    }

    /* Without room for the last name */
    Status = NtQuerySystemInformation(SystemPageFileInformation, Buffer, Count * sizeof(*Buffer), &Length);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
}

/*
 * The lists of open handles have the type of each object. They have no handles
 * of the idle process: these would be the entries of the table with the process
 * and thread IDs.
 */
static
VOID
TestHandleTypes(VOID)
{
    PSYSTEM_HANDLE_INFORMATION_EX Extended;
    PSYSTEM_HANDLE_INFORMATION Handles;
    ULONG_PTR Pid = (ULONG_PTR)NtCurrentTeb()->ClientId.UniqueProcess;
    HANDLE Objects[3] = { NULL, NULL, NULL };
    ULONG Types[3] = { 0, 0, 0 }, ExtendedTypes[3] = { 0, 0, 0 };
    ULONG Size = 4 * 1024 * 1024, Length, NoProcess, i;
    ULONG_PTR Index;
    PVOID Buffer;
    NTSTATUS Status;

    Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (!Buffer)
    {
        skip("No memory\n");
        return;
    }

    Status = NtCreateEvent(&Objects[0], EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);
    ok_hex(Status, STATUS_SUCCESS);
    Status = NtCreateEvent(&Objects[1], EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);
    ok_hex(Status, STATUS_SUCCESS);
    Status = NtCreateSemaphore(&Objects[2], SEMAPHORE_ALL_ACCESS, NULL, 0, 1);
    ok_hex(Status, STATUS_SUCCESS);

    Status = NtQuerySystemInformation(SystemHandleInformation, Buffer, Size, &Length);
    ok_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Handles = Buffer;
        NoProcess = 0;
        for (Index = 0; Index < Handles->NumberOfHandles; Index++)
        {
            if (Handles->Handles[Index].UniqueProcessId == 0)
                NoProcess++;
            for (i = 0; i < RTL_NUMBER_OF(Objects); i++)
            {
                if (Handles->Handles[Index].UniqueProcessId == (USHORT)Pid &&
                    Handles->Handles[Index].HandleValue == (USHORT)(ULONG_PTR)Objects[i])
                {
                    Types[i] = Handles->Handles[Index].ObjectTypeIndex;
                }
            }
        }
        ok(NoProcess == 0, "%lu handles without a process\n", NoProcess);
        ok(Types[0] != 0, "The event has no type\n");
        ok(Types[2] != 0, "The semaphore has no type\n");
        ok(Types[0] == Types[1], "Two events have the types %lu and %lu\n", Types[0], Types[1]);
        ok(Types[0] != Types[2], "An event and a semaphore have the type %lu\n", Types[0]);
    }

    Status = NtQuerySystemInformation(SystemExtendedHandleInformation, Buffer, Size, &Length);
    ok_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Extended = Buffer;
        NoProcess = 0;
        for (Index = 0; Index < Extended->NumberOfHandles; Index++)
        {
            if (Extended->Handles[Index].UniqueProcessId == 0)
                NoProcess++;
            for (i = 0; i < RTL_NUMBER_OF(Objects); i++)
            {
                if (Extended->Handles[Index].UniqueProcessId == Pid &&
                    Extended->Handles[Index].HandleValue == (ULONG_PTR)Objects[i])
                {
                    ExtendedTypes[i] = Extended->Handles[Index].ObjectTypeIndex;
                }
            }
        }
        ok(NoProcess == 0, "%lu handles without a process\n", NoProcess);
        for (i = 0; i < RTL_NUMBER_OF(Objects); i++)
        {
            ok(ExtendedTypes[i] != 0 && ExtendedTypes[i] == Types[i],
               "Object %lu has the types %lu and %lu\n", i, Types[i], ExtendedTypes[i]);
        }
    }

    for (i = 0; i < RTL_NUMBER_OF(Objects); i++)
        NtClose(Objects[i]);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
}

START_TEST(NtQuerySystemInformation)
{
    NTSTATUS Status;

    Status = NtQuerySystemInformation(0, NULL, 0, NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    Status = NtQuerySystemInformation(0x80000000, NULL, 0, NULL);
    ok_hex(Status, STATUS_INVALID_INFO_CLASS);

    TestBootDriverModuleNames();
    TestSmssThreadStartAddresses();
    TestPageFiles();
    TestHandleTypes();
}
