/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test services a 32-bit process reaches through WoW64 the same
 *              way a native one reaches them directly
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "precomp.h"
#include <pseh/pseh2.h>

typedef BOOL (WINAPI *PFN_IsWow64Process2)(HANDLE, USHORT *, USHORT *);
typedef BOOL (WINAPI *PFN_CancelIoEx)(HANDLE, LPOVERLAPPED);
typedef BOOL (WINAPI *PFN_GetQueuedCompletionStatusEx)(HANDLE, LPOVERLAPPED_ENTRY, ULONG, PULONG, DWORD, BOOL);

static BOOL IsWow64;

/* kernel32 exports the NT6 I/O services only from Vista on */
static FARPROC GetVistaExport(PCSTR Name)
{
    FARPROC Proc = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), Name);

    if (GetNTVersion() >= _WIN32_WINNT_VISTA)
        ok(Proc != NULL, "kernel32 does not export %s\n", Name);
    else
        ok(Proc == NULL, "kernel32 exports %s before Vista\n", Name);
    return Proc;
}

/* An unmasked x87 exception reaches the handler as a float exception */
static void Test_X87Exception(void)
{
#if defined(__GNUC__) && (defined(_M_IX86) || defined(_M_AMD64))
    static const unsigned short UnmaskZeroDivide = 0x037B;
    static const unsigned short Default = 0x037F;
    volatile double One = 1.0, Zero = 0.0, Result;
    NTSTATUS Status = STATUS_SUCCESS;

    _SEH2_TRY
    {
        __asm__ __volatile__("fldcw %0" : : "m"(UnmaskZeroDivide));
        __asm__ __volatile__("fldl %1\n\t"
                             "fdivl %2\n\t"
                             "fstpl %0\n\t"
                             "fwait"
                             : "=m"(Result) : "m"(One), "m"(Zero));
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    __asm__ __volatile__("fnclex\n\tfldcw %0" : : "m"(Default));
    ok_hex(Status, STATUS_FLOAT_DIVIDE_BY_ZERO);
#else
    skip("x87 test needs GCC inline assembly\n");
#endif
}

static void Test_Machines(void)
{
    PFN_IsWow64Process2 pIsWow64Process2;
    SYSTEM_INFO Info, NativeInfo;
    USHORT ProcessMachine = 0xdead, NativeMachine = 0xbeef;

    GetSystemInfo(&Info);
    GetNativeSystemInfo(&NativeInfo);
#ifdef _M_IX86
    ok_int(Info.wProcessorArchitecture, PROCESSOR_ARCHITECTURE_INTEL);
#endif
    if (IsWow64)
    {
        ok(NativeInfo.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ||
           NativeInfo.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64,
           "native architecture %u\n", NativeInfo.wProcessorArchitecture);
    }
    else
    {
        ok_int(NativeInfo.wProcessorArchitecture, Info.wProcessorArchitecture);
    }

    pIsWow64Process2 = (PFN_IsWow64Process2)GetProcAddress(GetModuleHandleW(L"kernel32.dll"),
                                                           "IsWow64Process2");
    if (GetNTVersion() >= _WIN32_WINNT_WIN10)
    {
        ok(pIsWow64Process2 != NULL, "kernel32 does not export IsWow64Process2\n");
    }
    if (!pIsWow64Process2)
    {
        skip("No IsWow64Process2\n");
        return;
    }

    ok_int(pIsWow64Process2(GetCurrentProcess(), &ProcessMachine, &NativeMachine), TRUE);
    ok_int(ProcessMachine, IsWow64 ? IMAGE_FILE_MACHINE_I386 : IMAGE_FILE_MACHINE_UNKNOWN);
#ifdef _M_AMD64
    ok_int(NativeMachine, IMAGE_FILE_MACHINE_AMD64);
#endif
    if (IsWow64)
    {
        ok(NativeMachine == IMAGE_FILE_MACHINE_AMD64 || NativeMachine == IMAGE_FILE_MACHINE_ARM64,
           "native machine %#x\n", NativeMachine);
    }
}

/* Sysnative is the real System32, and a few System32 directories are shared */
static void Test_FsRedirection(void)
{
    WCHAR Path[MAX_PATH];
    DWORD Attributes;

    if (!IsWow64)
    {
        skip("Not a WoW64 process\n");
        return;
    }

    GetWindowsDirectoryW(Path, _countof(Path));
    StringCchCatW(Path, _countof(Path), L"\\Sysnative");
    Attributes = GetFileAttributesW(Path);
    ok(Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_DIRECTORY),
       "Sysnative: attributes %#lx, error %lu\n", Attributes, GetLastError());

    StringCchCatW(Path, _countof(Path), L"\\ntoskrnl.exe");
    Attributes = GetFileAttributesW(Path);
    ok(Attributes != INVALID_FILE_ATTRIBUTES, "Sysnative\\ntoskrnl.exe: error %lu\n", GetLastError());

    GetSystemDirectoryW(Path, _countof(Path));
    StringCchCatW(Path, _countof(Path), L"\\drivers\\etc");
    Attributes = GetFileAttributesW(Path);
    ok(Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_DIRECTORY),
       "System32\\drivers\\etc: attributes %#lx, error %lu\n", Attributes, GetLastError());
}

static DWORD ApcCount;

static VOID NTAPI CountApc(ULONG_PTR Parameter)
{
    ok(Parameter == 0x1234, "parameter %Iu\n", Parameter);
    ApcCount++;
}

static void Test_Apc(void)
{
    ApcCount = 0;
    ok_int(QueueUserAPC(CountApc, GetCurrentThread(), 0x1234), TRUE);
    ok_long(SleepEx(0, TRUE), WAIT_IO_COMPLETION);
    ok_long(ApcCount, 1);
}

static DWORD IoApcCount;
static DWORD IoApcError;

static VOID WINAPI CountIoApc(DWORD Error, DWORD Transferred, LPOVERLAPPED Overlapped)
{
    IoApcError = Error;
    ok(Transferred == 4, "transferred %lu\n", Transferred);
    ok(Overlapped->hEvent == (HANDLE)0x55, "hEvent %p\n", Overlapped->hEvent);
    IoApcCount++;
}

/* A completion routine of a 32-bit process runs 32-bit */
static void Test_IoApc(void)
{
    WCHAR Path[MAX_PATH], File[MAX_PATH];
    OVERLAPPED Overlapped = { 0 };
    HANDLE Handle;
    DWORD Data = 0x11223344;

    GetTempPathW(_countof(Path), Path);
    GetTempFileNameW(Path, L"wow", 0, File);
    Handle = CreateFileW(File, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                         FILE_FLAG_OVERLAPPED | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(Handle != INVALID_HANDLE_VALUE, "CreateFileW failed with %lu\n", GetLastError());
    if (Handle == INVALID_HANDLE_VALUE)
        return;

    IoApcCount = 0;
    IoApcError = 0xdead;
    Overlapped.hEvent = (HANDLE)0x55;
    ok_int(WriteFileEx(Handle, &Data, sizeof(Data), &Overlapped, CountIoApc), TRUE);
    ok_long(SleepEx(5000, TRUE), WAIT_IO_COMPLETION);
    ok_long(IoApcCount, 1);
    ok_long(IoApcError, ERROR_SUCCESS);
    CloseHandle(Handle);
}

/* CancelIoEx finds the request of a 32-bit OVERLAPPED */
static void Test_CancelIoEx(void)
{
    PFN_CancelIoEx pCancelIoEx = (PFN_CancelIoEx)GetVistaExport("CancelIoEx");
    HANDLE Server, Client;
    OVERLAPPED Overlapped = { 0 };
    DWORD Buffer, Transferred = 0xdead;
    BOOL Result;

    if (!pCancelIoEx)
    {
        skip("No CancelIoEx\n");
        return;
    }

    Server = CreateNamedPipeW(L"\\\\.\\pipe\\wow64services", PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                              PIPE_TYPE_BYTE, 1, 64, 64, 0, NULL);
    ok(Server != INVALID_HANDLE_VALUE, "CreateNamedPipeW failed with %lu\n", GetLastError());
    if (Server == INVALID_HANDLE_VALUE)
        return;
    Client = CreateFileW(L"\\\\.\\pipe\\wow64services", GENERIC_READ | GENERIC_WRITE, 0, NULL,
                         OPEN_EXISTING, 0, NULL);
    ok(Client != INVALID_HANDLE_VALUE, "CreateFileW failed with %lu\n", GetLastError());

    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Result = ReadFile(Server, &Buffer, sizeof(Buffer), NULL, &Overlapped);
    ok(!Result && GetLastError() == ERROR_IO_PENDING, "ReadFile: %d, error %lu\n", Result, GetLastError());

    ok_int(pCancelIoEx(Server, &Overlapped), TRUE);
    Result = GetOverlappedResult(Server, &Overlapped, &Transferred, TRUE);
    ok(!Result && GetLastError() == ERROR_OPERATION_ABORTED,
       "GetOverlappedResult: %d, error %lu\n", Result, GetLastError());

    SetLastError(0xdeadbeef);
    ok_int(pCancelIoEx(Server, &Overlapped), FALSE);
    ok_long(GetLastError(), ERROR_NOT_FOUND);

    CloseHandle(Overlapped.hEvent);
    if (Client != INVALID_HANDLE_VALUE)
        CloseHandle(Client);
    CloseHandle(Server);
}

static void Test_CompletionPort(void)
{
    PFN_GetQueuedCompletionStatusEx pGetQueuedCompletionStatusEx =
        (PFN_GetQueuedCompletionStatusEx)GetVistaExport("GetQueuedCompletionStatusEx");
    OVERLAPPED_ENTRY Entries[2];
    ULONG Removed = 0xdead;
    HANDLE Port;

    if (!pGetQueuedCompletionStatusEx)
    {
        skip("No GetQueuedCompletionStatusEx\n");
        return;
    }

    Port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
    ok(Port != NULL, "CreateIoCompletionPort failed with %lu\n", GetLastError());
    if (!Port)
        return;

    ok_int(PostQueuedCompletionStatus(Port, 7, 0x1111, (LPOVERLAPPED)0x2222), TRUE);
    ok_int(pGetQueuedCompletionStatusEx(Port, Entries, _countof(Entries), &Removed, 0, FALSE), TRUE);
    ok_long(Removed, 1);
    ok(Entries[0].lpCompletionKey == 0x1111, "key %Iu\n", Entries[0].lpCompletionKey);
    ok(Entries[0].lpOverlapped == (LPOVERLAPPED)0x2222, "overlapped %p\n", Entries[0].lpOverlapped);
    ok_long(Entries[0].dwNumberOfBytesTransferred, 7);
    CloseHandle(Port);
}

static void Test_RegistryNotify(void)
{
    HKEY Key;
    HANDLE Event;
    LONG Error;

    Error = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Wow64ServicesTest", 0, NULL, 0,
                            KEY_ALL_ACCESS, NULL, &Key, NULL);
    ok_long(Error, ERROR_SUCCESS);
    if (Error)
        return;

    ok_long(RegFlushKey(Key), ERROR_SUCCESS);

    Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    ok_long(RegNotifyChangeKeyValue(Key, FALSE, REG_NOTIFY_CHANGE_LAST_SET, Event, TRUE), ERROR_SUCCESS);
    ok_long(WaitForSingleObject(Event, 0), WAIT_TIMEOUT);
    ok_long(RegSetValueExW(Key, L"Value", 0, REG_DWORD, (const BYTE *)&Error, sizeof(Error)), ERROR_SUCCESS);
    ok_long(WaitForSingleObject(Event, 5000), WAIT_OBJECT_0);

    CloseHandle(Event);
    RegCloseKey(Key);
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Wow64ServicesTest");
}

static void Test_Jobs(void)
{
    HANDLE Job;
    BOOL InJob = 2;

    Job = CreateJobObjectW(NULL, NULL);
    ok(Job != NULL, "CreateJobObjectW failed with %lu\n", GetLastError());
    if (!Job)
        return;
    ok_int(IsProcessInJob(GetCurrentProcess(), Job, &InJob), TRUE);
    ok_int(InJob, FALSE);
    CloseHandle(Job);
}

START_TEST(Wow64Services)
{
    if (!IsWow64Process(GetCurrentProcess(), &IsWow64))
        IsWow64 = FALSE;
    trace("WoW64 process: %d\n", IsWow64);

    Test_X87Exception();
    Test_Machines();
    Test_FsRedirection();
    Test_Apc();
    Test_IoApc();
    Test_CancelIoEx();
    Test_CompletionPort();
    Test_RegistryNotify();
    Test_Jobs();
}
