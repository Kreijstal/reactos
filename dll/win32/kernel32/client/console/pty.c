/* SPDX-License-Identifier: GPL-2.0-or-later
 * Windows 10 headless consoles.
 */
#include <k32.h>
#include <drivers/condrv/pty.h>

#ifndef EXTENDED_STARTUPINFO_PRESENT
#define EXTENDED_STARTUPINFO_PRESENT 0x00080000
#endif

/* Part of the ABI used by Terminal's src/winconpty and Wine kernelbase.
 * UpdateProcThreadAttribute receives this pointer directly, not its address. */
typedef struct _BASE_PSEUDO_CONSOLE
{
    HANDLE Signal;
    HANDLE Reference;
    HANDLE Process;
} BASE_PSEUDO_CONSOLE;

/* The three standard handles in a newly attached console are private
 * CSRSS table indices. A PTY owner (e.g. MSYS2) can duplicate them from
 * a helper before attaching, then let that helper exit. Give each slot
 * its own inheritable reference to the shared input event, so the object
 * manager enforces PROCESS_DUP_HANDLE and manages the copies' lifetimes. */
BOOL
BasepInitPtyHandles(VOID)
{
    PRTL_USER_PROCESS_PARAMETERS Params = NtCurrentPeb()->ProcessParameters;
    HANDLE Slots[] = {Params->StandardInput, Params->StandardOutput, Params->StandardError};
    HANDLE Events[ARRAYSIZE(Slots)];
    NTSTATUS Status;
    ULONG i;

    for (i = 0; i < ARRAYSIZE(Slots); ++i)
    {
        if (!IsConsoleHandle(Slots[i]) || (ULONG_PTR)Slots[i] > BASE_PTY_SLOT_MASK)
            goto Fail;
        Status = NtDuplicateObject(NtCurrentProcess(), GetConsoleInputWaitHandle(),
                                   NtCurrentProcess(), &Events[i], SYNCHRONIZE, OBJ_INHERIT, 0);
        if (!NT_SUCCESS(Status))
            goto Fail;
        if ((ULONG_PTR)Events[i] > (BASE_PTY_EVENT_MASK >> 2))
        {
            NtClose(Events[i]);
            goto Fail;
        }
    }
    Params->StandardInput = BasepPtyHandle(Events[0], Slots[0]);
    Params->StandardOutput = BasepPtyHandle(Events[1], Slots[1]);
    Params->StandardError = BasepPtyHandle(Events[2], Slots[2]);
    return TRUE;

Fail:
    while (i) NtClose(Events[--i]);
    return FALSE;
}

/* Only resolve a transferred slot in the console that created it. The
 * event remains unique across detach, reattach and console ID reuse. */
HANDLE
BasepResolvePtyHandle(HANDLE Handle)
{
    if (!BasepIsPtyHandle(Handle))
        return Handle;
    if (!NT_SUCCESS(NtCompareObjects(BasepPtyEvent(Handle), GetConsoleInputWaitHandle())))
        return INVALID_HANDLE_VALUE;
    return ULongToHandle(HandleToULong(Handle) & BASE_PTY_SLOT_MASK);
}

static BOOL
ValidPtySize(COORD Size)
{
    return Size.X > 0 && Size.Y > 0 && Size.X <= PTY_MAX_COLUMNS &&
           Size.X * Size.Y <= PTY_MAX_CELLS;
}

DWORD
BasepGetPtyHost(HANDLE Reference)
{
    DWORD Pid, Bytes;
    if (!DeviceIoControl(Reference, IOCTL_CONDRV_GET_HOST, NULL, 0,
                         &Pid, sizeof(Pid), &Bytes, NULL) ||
        Bytes != sizeof(Pid) || Pid == MAXDWORD)
        return 0;
    return Pid;
}

/* winconpty can start a client immediately after launching the host.
 * Wait for the host to own a console before attaching the child to it. */
HANDLE
BasepGetPtyReference(PVOID Handle)
{
    BASE_PSEUDO_CONSOLE Pty;
    DWORD Bytes, Expected, Pid, Start = GetTickCount();

    _SEH2_TRY
    {
        Pty = *(BASE_PSEUDO_CONSOLE *)Handle;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        _SEH2_YIELD(return NULL);
    }
    _SEH2_END;

    Expected = GetProcessId(Pty.Process);
    if (!Expected) return NULL;
    do
    {
        if (!DeviceIoControl(Pty.Reference, IOCTL_CONDRV_GET_HOST, NULL, 0,
                             &Pid, sizeof(Pid), &Bytes, NULL))
            return NULL;
        if (Bytes != sizeof(Pid) || (Pid && Pid != Expected) ||
            WaitForSingleObject(Pty.Process, Pid ? 0 : 10) != WAIT_TIMEOUT)
        {
            SetLastError(ERROR_INVALID_HANDLE);
            return NULL;
        }
        if (Pid) return Pty.Reference;
    } while (GetTickCount() - Start < 10000);

    SetLastError(ERROR_TIMEOUT);
    return NULL;
}

VOID WINAPI
ClosePseudoConsole(PVOID Handle)
{
    BASE_PSEUDO_CONSOLE *Pty = Handle;
    if (!Pty) return;
    if (Pty->Reference) CloseHandle(Pty->Reference);
    if (Pty->Signal) CloseHandle(Pty->Signal);
    if (Pty->Process)
    {
        /* Closing the signal writer releases the host even when output
         * is backpressured. Never wait indefinitely for a stuck host. */
        WaitForSingleObject(Pty->Process, 5000);
        CloseHandle(Pty->Process);
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Pty);
}

HRESULT WINAPI
ResizePseudoConsole(PVOID Handle, COORD Size)
{
    BASE_PSEUDO_CONSOLE *Pty = Handle;
    WORD Packet[] = {PTY_SIGNAL_RESIZE, Size.X, Size.Y};
    DWORD Bytes;

    if (!Pty || !ValidPtySize(Size)) return E_INVALIDARG;
    if (!WriteFile(Pty->Signal, Packet, sizeof(Packet), &Bytes, NULL))
        return HRESULT_FROM_WIN32(GetLastError());
    return Bytes == sizeof(Packet) ? S_OK : E_FAIL;
}

HRESULT WINAPI
CreatePseudoConsole(COORD Size, HANDLE Input, HANDLE Output, DWORD Flags, PVOID *Handle)
{
    static const WCHAR HostName[] = L"\\conhost.exe";
    UNICODE_STRING ServerName = RTL_CONSTANT_STRING(L"\\Device\\ConDrv\\Server");
    UNICODE_STRING ReferenceName = RTL_CONSTANT_STRING(L"Reference");
    BASE_PSEUDO_CONSOLE *Pty;
    STARTUPINFOEXW Startup = {0};
    PROCESS_INFORMATION Process;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK IoStatus;
    WCHAR Path[MAX_PATH], Command[MAX_PATH + 160];
    HANDLE Inherited[4] = {NULL};
    SIZE_T Bytes = 0;
    NTSTATUS Status;
    DWORD Length, Error = ERROR_SUCCESS;
    UINT i;

    if (!Handle) return E_INVALIDARG;
    *Handle = NULL;
    if (!ValidPtySize(Size) || (Flags & ~1u)) return E_INVALIDARG;
    if ((!Input || Input == INVALID_HANDLE_VALUE) && (!Output || Output == INVALID_HANDLE_VALUE))
        return E_INVALIDARG;
    if (!Input || !Output || Input == INVALID_HANDLE_VALUE || Output == INVALID_HANDLE_VALUE)
        return HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE);

    Length = GetSystemDirectoryW(Path, ARRAYSIZE(Path));
    if (!Length || Length > ARRAYSIZE(Path) - ARRAYSIZE(HostName))
        return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    wcscpy(Path + Length, HostName);
    Pty = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Pty));
    if (!Pty) return E_OUTOFMEMORY;

    InitializeObjectAttributes(&Attributes, &ServerName, OBJ_CASE_INSENSITIVE | OBJ_INHERIT, NULL, NULL);
    Status = NtOpenFile(&Inherited[0], GENERIC_ALL, &Attributes, &IoStatus,
                        FILE_SHARE_VALID_FLAGS, 0);
    if (!NT_SUCCESS(Status))
    {
        Error = RtlNtStatusToDosError(Status);
        goto Done;
    }
    InitializeObjectAttributes(&Attributes, &ReferenceName, OBJ_CASE_INSENSITIVE, Inherited[0], NULL);
    Status = NtOpenFile(&Pty->Reference, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
                        &Attributes, &IoStatus, FILE_SHARE_VALID_FLAGS, FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
    {
        Error = RtlNtStatusToDosError(Status);
        goto Done;
    }

    if (!DuplicateHandle(GetCurrentProcess(), Input, GetCurrentProcess(), &Inherited[1],
                         0, TRUE, DUPLICATE_SAME_ACCESS) ||
        !DuplicateHandle(GetCurrentProcess(), Output, GetCurrentProcess(), &Inherited[2],
                         0, TRUE, DUPLICATE_SAME_ACCESS) ||
        !CreatePipe(&Inherited[3], &Pty->Signal, NULL, 0) ||
        !SetHandleInformation(Inherited[3], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT))
    {
        Error = GetLastError();
        goto Done;
    }

    Startup.StartupInfo.cb = sizeof(Startup);
    Startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW | PTY_HOST_STARTUP_FLAG;
    Startup.StartupInfo.hStdInput = Inherited[1];
    Startup.StartupInfo.hStdOutput = Startup.StartupInfo.hStdError = Inherited[2];
    Startup.StartupInfo.wShowWindow = SW_HIDE;
    InitializeProcThreadAttributeList(NULL, 1, 0, &Bytes);
    Startup.lpAttributeList = RtlAllocateHeap(RtlGetProcessHeap(), 0, Bytes);
    if (!Startup.lpAttributeList)
    {
        Error = ERROR_OUTOFMEMORY;
        goto Done;
    }
    if (!InitializeProcThreadAttributeList(Startup.lpAttributeList, 1, 0, &Bytes) ||
        !UpdateProcThreadAttribute(Startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   Inherited, sizeof(Inherited), NULL, NULL))
    {
        Error = GetLastError();
        goto Done;
    }

    _snwprintf(Command, ARRAYSIZE(Command),
               L"\"%ls\" --headless %ls--width %d --height %d --signal 0x%p --server 0x%p",
               Path, Flags ? L"--inheritcursor " : L"", Size.X, Size.Y, Inherited[3], Inherited[0]);
    if (!CreateProcessW(Path, Command, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT,
                        NULL, NULL, &Startup.StartupInfo, &Process))
    {
        Error = GetLastError();
        goto Done;
    }
    CloseHandle(Process.hThread);
    Pty->Process = Process.hProcess;
    if (!BasepGetPtyReference(Pty))
    {
        Error = GetLastError();
        goto Done;
    }
    *Handle = Pty;

Done:
    if (Startup.lpAttributeList)
    {
        DeleteProcThreadAttributeList(Startup.lpAttributeList);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Startup.lpAttributeList);
    }
    for (i = 0; i < ARRAYSIZE(Inherited); i++)
        if (Inherited[i]) CloseHandle(Inherited[i]);
    if (!*Handle) ClosePseudoConsole(Pty);
    return HRESULT_FROM_WIN32(Error);
}
