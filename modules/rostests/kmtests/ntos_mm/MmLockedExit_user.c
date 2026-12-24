/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the exit of a process while a device reads into a page of one of its views
 */

#include <kmt_test.h>

/* See MmLockedExit_drv.c */
#define IOCTL_GET_STATE 1
#define STATE_PENDING   1
#define STATE_COMPLETED 3

typedef enum _VIEW_TYPE
{
    ViewFileCopy,
    ViewPageFile,
    ViewMax
} VIEW_TYPE;

/* Runs in the child, whose own main thread never starts */
static
DWORD
WINAPI
ReadIntoView(
    _In_ LPVOID Parameter)
{
    VIEW_TYPE Type = (VIEW_TYPE)(ULONG_PTR)Parameter;
    WCHAR Path[MAX_PATH];
    HANDLE File = INVALID_HANDLE_VALUE, Section, Device;
    PUCHAR View;
    DWORD Read;

    if (Type == ViewFileCopy)
    {
        GetSystemDirectoryW(Path, RTL_NUMBER_OF(Path) - 20);
        wcscat(Path, L"\\ntdll.dll");
        File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        if (File == INVALID_HANDLE_VALUE)
            return 1;
    }
    Section = CreateFileMappingW(File, NULL, Type == ViewFileCopy ? PAGE_WRITECOPY : PAGE_READWRITE, 0,
                                 Type == ViewFileCopy ? 0 : 4 * PAGE_SIZE, NULL);
    if (Section == NULL)
        return 2;
    View = MapViewOfFile(Section, Type == ViewFileCopy ? FILE_MAP_COPY : FILE_MAP_WRITE, 0, 0, 0);
    if (View == NULL)
        return 3;
    CloseHandle(Section);
    FillMemory(View + PAGE_SIZE, PAGE_SIZE, 0xAA);
    Device = CreateFileW(L"\\\\.\\Global\\GLOBALROOT\\Device\\Kmtest-MmLockedExit", GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (Device == INVALID_HANDLE_VALUE)
        return 4;
    ReadFile(Device, View + PAGE_SIZE, PAGE_SIZE, &Read, NULL);
    return 5;
}

static
LONG
GetState(VOID)
{
    LONG State = -1;
    DWORD Length = sizeof(State);

    KmtSendBufferToDriver(IOCTL_GET_STATE, &State, 0, &Length);
    return State;
}

static
VOID
TestExit(
    _In_ VIEW_TYPE Type)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 16];
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION Child;
    HANDLE Thread;
    DWORD ExitCode = 0, i;
    LONG State = 0;
    BOOL Success;

    trace("View %d\n", Type);
    GetModuleFileNameW(NULL, Path, RTL_NUMBER_OF(Path));
    _snwprintf(CommandLine, RTL_NUMBER_OF(CommandLine), L"\"%ls\" --list", Path);
    Success = CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, NULL, NULL,
                             &StartupInfo, &Child);
    ok(Success, "No child: %lu\n", GetLastError());
    if (!Success)
        return;
    /* It is the same image at the same address */
    Thread = CreateRemoteThread(Child.hProcess, NULL, 0, ReadIntoView, (LPVOID)(ULONG_PTR)Type, 0, NULL);
    ok(Thread != NULL, "No thread in the child: %lu\n", GetLastError());
    if (Thread != NULL)
    {
        for (i = 0; i < 100 && State != STATE_PENDING && WaitForSingleObject(Thread, 100) == WAIT_TIMEOUT; i++)
            State = GetState();
        GetExitCodeThread(Thread, &ExitCode);
        ok(State == STATE_PENDING, "State %ld, thread exit code %lx\n", State, ExitCode);
        CloseHandle(Thread);
    }

    TerminateProcess(Child.hProcess, 0);
    ok_eq_ulong(WaitForSingleObject(Child.hProcess, 30000), (ULONG)WAIT_OBJECT_0);
    /* The process stays until the device is done with its page */
    if (State == STATE_PENDING)
    {
        State = GetState();
        ok_eq_long(State, (LONG)STATE_COMPLETED);
    }
    CloseHandle(Child.hThread);
    CloseHandle(Child.hProcess);
}

START_TEST(MmLockedExit)
{
    VIEW_TYPE Type;
    DWORD Error;

    Error = KmtLoadAndOpenDriver(L"MmLockedExit", FALSE);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error)
        return;
    for (Type = 0; Type < ViewMax; Type++)
        TestExit(Type);
    KmtCloseDriver();
    KmtUnloadDriver();
}
