/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test services a 32-bit process reaches through WoW64 the same
 *              way a native one reaches them directly
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "precomp.h"
#include <pseh/pseh2.h>
#include <ndk/cmfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/obfuncs.h>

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

/* The path the loader gives a module loaded as Name */
static void ok_module_dir_(int Line, HMODULE Module, PCWSTR Name, PCWSTR Directory)
{
    WCHAR Path[MAX_PATH], Expected[MAX_PATH];

    ok_(__FILE__, Line)(Module != NULL, "%ls not loaded: %lu\n", Name, GetLastError());
    if (!Module)
        return;
    StringCchPrintfW(Expected, _countof(Expected), L"%ls\\%ls", Directory, Name);
    ok_(__FILE__, Line)(GetModuleFileNameW(Module, Path, _countof(Path)) != 0,
                        "GetModuleFileNameW failed: %lu\n", GetLastError());
    ok_(__FILE__, Line)(!_wcsicmp(Path, Expected), "%ls is %ls, expected %ls\n", Name, Path, Expected);
}
#define ok_module_dir(Module, Name, Directory) ok_module_dir_(__LINE__, Module, Name, Directory)

/*
 * The 32-bit system DLLs are named by their SysWOW64 path, however they were
 * found: through the search path, KnownDlls or an explicit System32 path.
 */
static void Test_ModulePaths(void)
{
    WCHAR SystemDir[MAX_PATH], ModuleDir[MAX_PATH], Explicit[MAX_PATH];
    HMODULE Module;

    GetSystemDirectoryW(SystemDir, _countof(SystemDir));
    if (IsWow64)
        GetSystemWow64DirectoryW(ModuleDir, _countof(ModuleDir));
    else
        StringCchCopyW(ModuleDir, _countof(ModuleDir), SystemDir);

    ok_module_dir(GetModuleHandleW(L"ntdll.dll"), L"ntdll.dll", ModuleDir);
    ok_module_dir(GetModuleHandleW(L"kernel32.dll"), L"kernel32.dll", ModuleDir);

    Module = LoadLibraryW(L"version.dll");
    ok_module_dir(Module, L"version.dll", ModuleDir);
    if (Module)
        FreeLibrary(Module);

    StringCchPrintfW(Explicit, _countof(Explicit), L"%ls\\msimg32.dll", SystemDir);
    Module = LoadLibraryW(Explicit);
    ok_module_dir(Module, L"msimg32.dll", ModuleDir);
    if (Module)
        FreeLibrary(Module);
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

/* The full NT name of a key */
static BOOL GetKeyPath(HKEY Key, PWSTR Path, SIZE_T Chars)
{
    BYTE Buffer[sizeof(KEY_NAME_INFORMATION) + 512 * sizeof(WCHAR)];
    PKEY_NAME_INFORMATION Info = (PKEY_NAME_INFORMATION)Buffer;
    ULONG Length;
    NTSTATUS Status;

    Status = NtQueryKey(Key, KeyNameInformation, Info, sizeof(Buffer), &Length);
    ok(NT_SUCCESS(Status), "NtQueryKey failed: 0x%lx\n", Status);
    if (!NT_SUCCESS(Status))
        return FALSE;
    StringCchCopyNW(Path, Chars, Info->Name, Info->NameLength / sizeof(WCHAR));
    return TRUE;
}

/* Open HKLM\SubKey with Access and check the key it resolves to */
#define ok_key_path(SubKey, Access, Expected) ok_key_path_(__LINE__, SubKey, Access, Expected)
static void ok_key_path_(int Line, PCWSTR SubKey, REGSAM Access, PCWSTR Expected)
{
    WCHAR Path[600];
    HKEY Key;
    LONG Error;

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, SubKey, 0, KEY_READ | Access, &Key);
    ok_(__FILE__, Line)(Error == ERROR_SUCCESS, "RegOpenKeyExW(%ls, %#lx) failed: %ld\n", SubKey, Access, Error);
    if (Error)
        return;
    if (GetKeyPath(Key, Path, _countof(Path)))
    {
        ok_(__FILE__, Line)(!_wcsicmp(Path, Expected), "%ls with %#lx opened %ls, expected %ls\n",
                            SubKey, Access, Path, Expected);
    }
    RegCloseKey(Key);
}

/*
 * The 32-bit registry view: HKLM\Software and the COM class keys are
 * redirected to Wow6432Node, the shared keys are not. A 32-bit process opens
 * it by default, a 64-bit one with KEY_WOW64_32KEY.
 */
static void Test_RegistryView(void)
{
    REGSAM View32 = IsWow64 ? 0 : KEY_WOW64_32KEY;
    WCHAR ProgramFiles32[MAX_PATH], ProgramFiles64[MAX_PATH], ProgramW6432[MAX_PATH];
    DWORD Size;
    HKEY Key;
    LONG Error;

#ifndef _WIN64
    if (!IsWow64)
    {
        skip("No 32-bit registry view on a 32-bit system\n");
        return;
    }
#endif

    ok_key_path(L"Software", View32, L"\\REGISTRY\\MACHINE\\SOFTWARE\\Wow6432Node");
    ok_key_path(L"Software", KEY_WOW64_64KEY, L"\\REGISTRY\\MACHINE\\SOFTWARE");
    ok_key_path(L"Software\\Microsoft", View32, L"\\REGISTRY\\MACHINE\\SOFTWARE\\Wow6432Node\\Microsoft");
    ok_key_path(L"Software\\Wow6432Node\\Microsoft", View32,
                L"\\REGISTRY\\MACHINE\\SOFTWARE\\Wow6432Node\\Microsoft");
    ok_key_path(L"Software\\Classes\\CLSID", View32,
                L"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\CLSID");
    ok_key_path(L"Software\\Classes\\CLSID", KEY_WOW64_64KEY, L"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\CLSID");
    /* Shared keys */
    ok_key_path(L"Software\\Classes", View32, L"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes");
    ok_key_path(L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", View32,
                L"\\REGISTRY\\MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts");
    ok_key_path(L"System", View32, L"\\REGISTRY\\MACHINE\\SYSTEM");

    /* A key created in the 32-bit view lives in Wow6432Node */
    Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Wow64RegistryViewTest", 0, NULL, 0,
                            KEY_ALL_ACCESS | View32, NULL, &Key, NULL);
    ok_long(Error, ERROR_SUCCESS);
    if (!Error)
    {
        RegCloseKey(Key);
        Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Wow64RegistryViewTest", 0,
                              KEY_READ | KEY_WOW64_64KEY, &Key);
        ok_long(Error, ERROR_FILE_NOT_FOUND);
        if (!Error)
            RegCloseKey(Key);
        ok_key_path(L"Software\\Wow6432Node\\Wow64RegistryViewTest", KEY_WOW64_64KEY,
                    L"\\REGISTRY\\MACHINE\\SOFTWARE\\Wow6432Node\\Wow64RegistryViewTest");
        ok_long(RegDeleteKeyW(HKEY_LOCAL_MACHINE, L"Software\\Wow6432Node\\Wow64RegistryViewTest"),
                ERROR_SUCCESS);
    }

    /* Each view has its own ProgramFilesDir */
    ProgramFiles32[0] = ProgramFiles64[0] = ProgramW6432[0] = UNICODE_NULL;
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion", 0,
                       KEY_READ | View32, &Key))
    {
        Size = sizeof(ProgramFiles32);
        ok_long(RegQueryValueExW(Key, L"ProgramFilesDir", NULL, NULL, (PBYTE)ProgramFiles32, &Size),
                ERROR_SUCCESS);
        RegCloseKey(Key);
    }
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion", 0,
                       KEY_READ | KEY_WOW64_64KEY, &Key))
    {
        Size = sizeof(ProgramFiles64);
        ok_long(RegQueryValueExW(Key, L"ProgramFilesDir", NULL, NULL, (PBYTE)ProgramFiles64, &Size),
                ERROR_SUCCESS);
        Size = sizeof(ProgramW6432);
        ok_long(RegQueryValueExW(Key, L"ProgramW6432Dir", NULL, NULL, (PBYTE)ProgramW6432, &Size),
                ERROR_SUCCESS);
        RegCloseKey(Key);
    }
    ok(wcsstr(ProgramFiles32, L" (x86)") != NULL, "32-bit ProgramFilesDir '%ls'\n", ProgramFiles32);
    ok(wcsstr(ProgramFiles64, L" (x86)") == NULL, "64-bit ProgramFilesDir '%ls'\n", ProgramFiles64);
    ok(!_wcsicmp(ProgramW6432, ProgramFiles64), "ProgramW6432Dir '%ls'\n", ProgramW6432);
}

/* The Program Files variables of the process' own bitness */
static void Test_Environment(void)
{
    WCHAR Arch[64], ProgramFiles[MAX_PATH], ProgramFilesX86[MAX_PATH], ProgramW6432[MAX_PATH];
    WCHAR CommonFiles[MAX_PATH], CommonFilesX86[MAX_PATH], CommonW6432[MAX_PATH];

#ifndef _WIN64
    if (!IsWow64)
    {
        skip("No WoW64 environment on a 32-bit system\n");
        return;
    }
#endif

    ok(GetEnvironmentVariableW(L"PROCESSOR_ARCHITECTURE", Arch, _countof(Arch)) != 0, "No PROCESSOR_ARCHITECTURE\n");
    ok(GetEnvironmentVariableW(L"ProgramFiles", ProgramFiles, _countof(ProgramFiles)) != 0, "No ProgramFiles\n");
    ok(GetEnvironmentVariableW(L"ProgramFiles(x86)", ProgramFilesX86, _countof(ProgramFilesX86)) != 0,
       "No ProgramFiles(x86)\n");
    ok(GetEnvironmentVariableW(L"ProgramW6432", ProgramW6432, _countof(ProgramW6432)) != 0, "No ProgramW6432\n");
    ok(GetEnvironmentVariableW(L"CommonProgramFiles", CommonFiles, _countof(CommonFiles)) != 0,
       "No CommonProgramFiles\n");
    ok(GetEnvironmentVariableW(L"CommonProgramFiles(x86)", CommonFilesX86, _countof(CommonFilesX86)) != 0,
       "No CommonProgramFiles(x86)\n");
    ok(GetEnvironmentVariableW(L"CommonProgramW6432", CommonW6432, _countof(CommonW6432)) != 0,
       "No CommonProgramW6432\n");

    ok(wcsstr(ProgramFilesX86, L" (x86)") != NULL, "ProgramFiles(x86) '%ls'\n", ProgramFilesX86);
    ok(wcsstr(ProgramW6432, L" (x86)") == NULL, "ProgramW6432 '%ls'\n", ProgramW6432);
    if (IsWow64)
    {
        ok(!wcscmp(Arch, L"x86"), "PROCESSOR_ARCHITECTURE '%ls'\n", Arch);
        ok(!_wcsicmp(ProgramFiles, ProgramFilesX86), "ProgramFiles '%ls', (x86) '%ls'\n", ProgramFiles, ProgramFilesX86);
        ok(!_wcsicmp(CommonFiles, CommonFilesX86), "CommonProgramFiles '%ls', (x86) '%ls'\n", CommonFiles, CommonFilesX86);
    }
    else
    {
        ok(wcscmp(Arch, L"x86") != 0, "PROCESSOR_ARCHITECTURE '%ls'\n", Arch);
        ok(!_wcsicmp(ProgramFiles, ProgramW6432), "ProgramFiles '%ls', W6432 '%ls'\n", ProgramFiles, ProgramW6432);
        ok(!_wcsicmp(CommonFiles, CommonW6432), "CommonProgramFiles '%ls', W6432 '%ls'\n", CommonFiles, CommonW6432);
    }
}

static HANDLE ContextEvent;
static volatile LONG SpinStop;

static DWORD WINAPI WaitingThread(PVOID Param)
{
    return WaitForSingleObject(ContextEvent, INFINITE);
}

static DWORD WINAPI SpinningThread(PVOID Param)
{
    while (!SpinStop)
        ;
    return 0;
}

static BOOL InModule(HMODULE Module, ULONG_PTR Address)
{
    PIMAGE_NT_HEADERS Nt = RtlImageNtHeader(Module);

    return Nt && Address >= (ULONG_PTR)Module &&
           Address < (ULONG_PTR)Module + Nt->OptionalHeader.SizeOfImage;
}

/* The context of a thread stopped in a system call and in its own code */
static void Test_ThreadContext(void)
{
    HMODULE Ntdll = GetModuleHandleW(L"ntdll.dll");
    HMODULE Exe = GetModuleHandleW(NULL);
    CONTEXT Context;
    HANDLE Thread;
    ULONG_PTR Pc;
#if defined(_M_IX86)
    DWORD Cs = IsWow64 ? 0x23 : 0x1b;
#elif defined(_M_AMD64)
    DWORD Cs = 0x33;
#endif

    ContextEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    ok(ContextEvent != NULL, "CreateEvent failed: %lu\n", GetLastError());
    Thread = CreateThread(NULL, 0, WaitingThread, NULL, 0, NULL);
    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (!ContextEvent || !Thread)
        return;
    Sleep(200);
    ok_int(SuspendThread(Thread), 0);
    ZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = CONTEXT_FULL;
    ok_int(GetThreadContext(Thread, &Context), TRUE);
#if defined(_M_IX86)
    Pc = Context.Eip;
#elif defined(_M_AMD64)
    Pc = Context.Rip;
#else
    Pc = Context.Pc;
#endif
#if defined(_M_IX86) || defined(_M_AMD64)
    ok(Context.SegCs == Cs, "waiting: SegCs 0x%lx, expected 0x%lx\n", (ULONG)Context.SegCs, Cs);
#endif
    ok(InModule(Ntdll, Pc), "waiting: pc %p is not in ntdll %p\n", (PVOID)Pc, Ntdll);
    ResumeThread(Thread);
    SetEvent(ContextEvent);
    ok_int(WaitForSingleObject(Thread, 5000), WAIT_OBJECT_0);
    CloseHandle(Thread);
    CloseHandle(ContextEvent);

    SpinStop = 0;
    Thread = CreateThread(NULL, 0, SpinningThread, NULL, 0, NULL);
    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (!Thread)
        return;
    Sleep(200);
    ok_int(SuspendThread(Thread), 0);
    ZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = CONTEXT_FULL;
    ok_int(GetThreadContext(Thread, &Context), TRUE);
#if defined(_M_IX86)
    Pc = Context.Eip;
#elif defined(_M_AMD64)
    Pc = Context.Rip;
#else
    Pc = Context.Pc;
#endif
#if defined(_M_IX86) || defined(_M_AMD64)
    ok(Context.SegCs == Cs, "spinning: SegCs 0x%lx, expected 0x%lx\n", (ULONG)Context.SegCs, Cs);
#endif
    ok(InModule(Exe, Pc), "spinning: pc %p is not in the test %p\n", (PVOID)Pc, Exe);
    SpinStop = 1;
    ResumeThread(Thread);
    ok_int(WaitForSingleObject(Thread, 5000), WAIT_OBJECT_0);
    CloseHandle(Thread);
}

static volatile ULONG_PTR SetContextValue;

/* The new Eip of a thread: the value comes in ecx (rcx on amd64, x0 on arm64) */
static void __fastcall SetContextTarget(ULONG_PTR Value)
{
    SetContextValue = Value;
    ExitThread((DWORD)Value);
}

/* Send a suspended thread to SetContextTarget(Value) on a stack below its own */
static void SetContextToTarget(HANDLE Thread, ULONG_PTR Value, PCSTR What)
{
    CONTEXT Context;

    ZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = CONTEXT_FULL;
    ok(GetThreadContext(Thread, &Context), "%s: GetThreadContext failed: %lu\n", What, GetLastError());
#if defined(_M_IX86)
    Context.Eip = (ULONG_PTR)SetContextTarget;
    Context.Ecx = Value;
    Context.Esp = ((Context.Esp - 0x400) & ~15) - sizeof(PVOID);
#elif defined(_M_AMD64)
    Context.Rip = (ULONG_PTR)SetContextTarget;
    Context.Rcx = Value;
    Context.Rsp = ((Context.Rsp - 0x400) & ~15) - sizeof(PVOID);
#elif defined(_M_ARM64)
    Context.Pc = (ULONG_PTR)SetContextTarget;
    Context.X0 = Value;
    Context.Sp = (Context.Sp - 0x400) & ~15;
#endif
    ok(SetThreadContext(Thread, &Context), "%s: SetThreadContext failed: %lu\n", What, GetLastError());
}

/* The registers of a thread in a system call and in its own code are set */
static void Test_SetThreadContext(void)
{
    CONTEXT Context;
    HANDLE Thread;
    DWORD Code;

#if !defined(_M_IX86) && !defined(_M_AMD64) && !defined(_M_ARM64)
    skip("Not implemented for this processor\n");
    return;
#endif

    /* Waiting: the new context takes over when the wait ends */
    SetContextValue = 0;
    ContextEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Thread = CreateThread(NULL, 0, WaitingThread, NULL, 0, NULL);
    ok(ContextEvent && Thread, "CreateEvent/CreateThread failed: %lu\n", GetLastError());
    if (!ContextEvent || !Thread)
        return;
    Sleep(200);
    ok_int(SuspendThread(Thread), 0);
    SetContextToTarget(Thread, 0x1234, "waiting");

    /* A second read gives what was set */
    ZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = CONTEXT_FULL;
    ok_int(GetThreadContext(Thread, &Context), TRUE);
#if defined(_M_IX86)
    ok(Context.Eip == (ULONG_PTR)SetContextTarget, "waiting: Eip %lx\n", Context.Eip);
    ok(Context.Ecx == 0x1234, "waiting: Ecx %lx\n", Context.Ecx);
#elif defined(_M_AMD64)
    ok(Context.Rip == (ULONG_PTR)SetContextTarget, "waiting: Rip %p\n", (PVOID)Context.Rip);
    ok(Context.Rcx == 0x1234, "waiting: Rcx %p\n", (PVOID)Context.Rcx);
#elif defined(_M_ARM64)
    ok(Context.Pc == (ULONG_PTR)SetContextTarget, "waiting: Pc %p\n", (PVOID)Context.Pc);
    ok(Context.X0 == 0x1234, "waiting: X0 %p\n", (PVOID)Context.X0);
#endif
    ResumeThread(Thread);
    SetEvent(ContextEvent);
    ok_int(WaitForSingleObject(Thread, 5000), WAIT_OBJECT_0);
#ifdef _M_AMD64
    /* The system call returns to the new rip, but it destroys rcx */
    ok(GetExitCodeThread(Thread, &Code) && Code == (DWORD)SetContextValue, "waiting: exit code 0x%lx\n", Code);
    ok(SetContextValue != 0 && SetContextValue != 0x1234, "waiting: value 0x%lx\n", (ULONG)SetContextValue);
#else
    ok(GetExitCodeThread(Thread, &Code) && Code == 0x1234, "waiting: exit code 0x%lx\n", Code);
    ok(SetContextValue == 0x1234, "waiting: value 0x%lx\n", (ULONG)SetContextValue);
#endif
    CloseHandle(Thread);
    CloseHandle(ContextEvent);

    /* Running its own code */
    SetContextValue = 0;
    SpinStop = 0;
    Thread = CreateThread(NULL, 0, SpinningThread, NULL, 0, NULL);
    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (!Thread)
        return;
    Sleep(200);
    ok_int(SuspendThread(Thread), 0);
    SetContextToTarget(Thread, 0x5678, "spinning");
    ResumeThread(Thread);
    if (WaitForSingleObject(Thread, 5000) != WAIT_OBJECT_0)
    {
        ok(0, "spinning: the thread did not take the new context\n");
        SpinStop = 1;
        WaitForSingleObject(Thread, 5000);
    }
    ok(GetExitCodeThread(Thread, &Code) && Code == 0x5678, "spinning: exit code 0x%lx\n", Code);
    ok(SetContextValue == 0x5678, "spinning: value 0x%lx\n", (ULONG)SetContextValue);
    CloseHandle(Thread);
}

/*
 * A 64-bit process sets the 32-bit context of a thread of a 32-bit process
 * that is in a system call (Wow64SetThreadContext): it reads back what it set.
 */
typedef BOOL (WINAPI *PFN_Wow64ThreadContext)(HANDLE, PWOW64_CONTEXT);
typedef DWORD (WINAPI *PFN_Wow64SuspendThread)(HANDLE);
static void Test_Wow64SetThreadContext(void)
{
#ifdef _WIN64
    PFN_Wow64ThreadContext pWow64GetThreadContext =
        (PFN_Wow64ThreadContext)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "Wow64GetThreadContext");
    PFN_Wow64ThreadContext pWow64SetThreadContext =
        (PFN_Wow64ThreadContext)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "Wow64SetThreadContext");
    PFN_Wow64SuspendThread pWow64SuspendThread =
        (PFN_Wow64SuspendThread)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "Wow64SuspendThread");
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    WOW64_CONTEXT Context;
    WCHAR Path[MAX_PATH];
    ULONG Eip;

    if (!pWow64GetThreadContext || !pWow64SetThreadContext || !pWow64SuspendThread)
    {
        ok(GetNTVersion() < _WIN32_WINNT_VISTA, "No Wow64Get/SetThreadContext\n");
        return;
    }
    GetSystemWow64DirectoryW(Path, _countof(Path));
    StringCchCatW(Path, _countof(Path), L"\\cmd.exe");
    /* Waits for console input in a system call */
    if (!CreateProcessW(Path, NULL, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, NULL, &si, &pi))
    {
        ok(0, "CreateProcess(%ls) failed: %lu\n", Path, GetLastError());
        return;
    }
    Sleep(2000);
    ok(pWow64SuspendThread(pi.hThread) != (DWORD)-1, "Wow64SuspendThread failed: %lu\n", GetLastError());
    ZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = WOW64_CONTEXT_FULL;
    ok(pWow64GetThreadContext(pi.hThread, &Context), "Wow64GetThreadContext failed: %lu\n", GetLastError());
    ok(Context.SegCs == 0x23, "SegCs 0x%lx\n", Context.SegCs);
    Eip = Context.Eip;
    Context.Eip = Eip + 1;
    Context.Ebx = 0x12345678;
    Context.Esi = 0x9abcdef0;
    ok(pWow64SetThreadContext(pi.hThread, &Context), "Wow64SetThreadContext failed: %lu\n", GetLastError());
    ZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = WOW64_CONTEXT_FULL;
    ok(pWow64GetThreadContext(pi.hThread, &Context), "Wow64GetThreadContext failed: %lu\n", GetLastError());
    ok(Context.Eip == Eip + 1, "Eip 0x%lx, expected 0x%lx\n", Context.Eip, Eip + 1);
    ok(Context.Ebx == 0x12345678, "Ebx 0x%lx\n", Context.Ebx);
    ok(Context.Esi == 0x9abcdef0, "Esi 0x%lx\n", Context.Esi);

    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
#endif
}

typedef NTSTATUS (NTAPI *PFN_NtQuerySystemInformationEx)(ULONG, PVOID, ULONG, PVOID, ULONG, PULONG);

/* The processor relationships come in this process' own layout */
static void Test_LogicalProcessorInformationEx(void)
{
    PFN_NtQuerySystemInformationEx pNtQuerySystemInformationEx;
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *Entry;
    LOGICAL_PROCESSOR_RELATIONSHIP Relationship = RelationAll;
    ULONG Length = 0, Offset, Cores = 0, Groups = 0;
    NTSTATUS Status;
    PUCHAR Buffer;

    pNtQuerySystemInformationEx = (PFN_NtQuerySystemInformationEx)
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformationEx");
    if (!pNtQuerySystemInformationEx)
    {
        skip("No NtQuerySystemInformationEx\n");
        return;
    }

    Status = pNtQuerySystemInformationEx(107, &Relationship, sizeof(Relationship), NULL, 0, &Length);
    ok(Status == STATUS_INFO_LENGTH_MISMATCH, "Status 0x%lx\n", Status);
    if (Status != STATUS_INFO_LENGTH_MISMATCH || !Length)
        return;
    Buffer = HeapAlloc(GetProcessHeap(), 0, Length);
    if (!Buffer)
        return;
    Status = pNtQuerySystemInformationEx(107, &Relationship, sizeof(Relationship), Buffer, Length, &Length);
    ok(Status == STATUS_SUCCESS, "Status 0x%lx\n", Status);
    for (Offset = 0; NT_SUCCESS(Status) && Offset < Length; Offset += Entry->Size)
    {
        Entry = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(Buffer + Offset);
        if (!Entry->Size)
        {
            ok(0, "Entry at %lu has no size\n", Offset);
            break;
        }
        if (Entry->Relationship == RelationProcessorCore)
        {
            Cores++;
            ok(Entry->Size == FIELD_OFFSET(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX,
                                           Processor.GroupMask[Entry->Processor.GroupCount]),
               "Core entry size %lu for %u groups\n", Entry->Size, Entry->Processor.GroupCount);
            ok(Entry->Processor.GroupMask[0].Mask != 0, "Core without processors\n");
        }
        else if (Entry->Relationship == RelationGroup)
        {
            Groups++;
            ok(Entry->Group.ActiveGroupCount == 1, "%u active groups\n", Entry->Group.ActiveGroupCount);
            ok(Entry->Group.GroupInfo[0].ActiveProcessorCount != 0, "No active processors\n");
        }
    }
    ok(Offset == Length, "Entries end at %lu of %lu\n", Offset, Length);
    ok(Cores != 0, "No processor cores\n");
    ok(Groups == 1, "%lu groups\n", Groups);
    HeapFree(GetProcessHeap(), 0, Buffer);
}

/* The virtual memory a process has is its own address space */
static void Test_MemoryStatus(void)
{
    MEMORYSTATUSEX Status = { sizeof(Status) };
    SYSTEM_INFO Info;
    ULONGLONG Expected;

    GetSystemInfo(&Info);
    Expected = (ULONG_PTR)Info.lpMaximumApplicationAddress -
               (ULONG_PTR)Info.lpMinimumApplicationAddress + 1;
    ok_int(GlobalMemoryStatusEx(&Status), TRUE);
    ok(Status.ullTotalVirtual == Expected, "TotalVirtual 0x%I64x, expected 0x%I64x\n",
       Status.ullTotalVirtual, Expected);
    ok(Status.ullAvailVirtual <= Status.ullTotalVirtual, "AvailVirtual 0x%I64x\n", Status.ullAvailVirtual);
#ifndef _WIN64
    if (!(RtlImageNtHeader(GetModuleHandleW(NULL))->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE))
        ok(Status.ullTotalVirtual == 0x7FFE0000, "TotalVirtual 0x%I64x\n", Status.ullTotalVirtual);
#endif
}

typedef DWORD (WINAPI *PFN_WaitForInputIdle)(HANDLE, DWORD);
typedef HWND (WINAPI *PFN_FindWindowExW)(HWND, HWND, LPCWSTR, LPCWSTR);
typedef DWORD (WINAPI *PFN_GetWindowThreadProcessId)(HWND, LPDWORD);
typedef BOOL (WINAPI *PFN_IsWindowVisible)(HWND);

/* A GUI program of our bitness gets to its message loop and shows its window */
static void Test_GuiChild(PCWSTR Program)
{
    HMODULE User32 = LoadLibraryW(L"user32.dll");
    PFN_WaitForInputIdle pWaitForInputIdle;
    PFN_FindWindowExW pFindWindowExW;
    PFN_GetWindowThreadProcessId pGetWindowThreadProcessId;
    PFN_IsWindowVisible pIsWindowVisible;
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    WCHAR Path[MAX_PATH];
    DWORD Wait, Pid, i;
    HWND Window = NULL;
    ULONG Visible = 0;

    if (!User32)
    {
        skip("No user32\n");
        return;
    }
    pWaitForInputIdle = (PFN_WaitForInputIdle)GetProcAddress(User32, "WaitForInputIdle");
    pFindWindowExW = (PFN_FindWindowExW)GetProcAddress(User32, "FindWindowExW");
    pGetWindowThreadProcessId = (PFN_GetWindowThreadProcessId)GetProcAddress(User32, "GetWindowThreadProcessId");
    pIsWindowVisible = (PFN_IsWindowVisible)GetProcAddress(User32, "IsWindowVisible");

    GetSystemDirectoryW(Path, _countof(Path));
    StringCchCatW(Path, _countof(Path), L"\\");
    StringCchCatW(Path, _countof(Path), Program);
    if (GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES)
    {
        skip("No %ls\n", Path);
        return;
    }
    if (!CreateProcessW(Path, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    {
        ok(0, "CreateProcess(%ls) failed: %lu\n", Path, GetLastError());
        return;
    }

    /* A wait result, not a status: a 32-bit caller reaches win32k too. The
       child has not called into win32k yet, but CSRSS made it a GUI process
       when it was created: the wait ends when it first waits for input. */
    Wait = pWaitForInputIdle(pi.hProcess, 30000);
    ok(Wait == 0, "%ls: WaitForInputIdle returned 0x%lx (error %lu)\n", Program, Wait, GetLastError());

    /* Its window may follow the first idle a little later */
    for (i = 0; i < 100 && !Visible; i++)
    {
        while ((Window = pFindWindowExW(NULL, Window, NULL, NULL)) != NULL)
        {
            pGetWindowThreadProcessId(Window, &Pid);
            if (Pid == pi.dwProcessId && pIsWindowVisible(Window))
                Visible++;
        }
        if (!Visible)
            Sleep(100);
    }
    ok(Visible != 0, "%ls shows no window\n", Program);
    ok(WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT, "%ls exited\n", Program);

    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

/* A service that writes the IO_STATUS_BLOCK itself fills it, success too */
static void Test_IoStatusBlock(void)
{
    WCHAR Dir[MAX_PATH], Path[MAX_PATH];
    UNICODE_STRING NtPath;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Iosb;
    HANDLE File;
    NTSTATUS Status;

    GetTempPathW(_countof(Dir), Dir);
    if (!GetTempFileNameW(Dir, L"wio", 0, Path))
    {
        skip("GetTempFileName failed: %lu\n", GetLastError());
        return;
    }
    DeleteFileW(Path);
    if (!RtlDosPathNameToNtPathName_U(Path, &NtPath, NULL, NULL))
    {
        skip("No NT path for %ls\n", Path);
        return;
    }
    InitializeObjectAttributes(&Attributes, &NtPath, OBJ_CASE_INSENSITIVE, NULL, NULL);

    memset(&Iosb, 0xCC, sizeof(Iosb));
    Status = NtCreateFile(&File, GENERIC_WRITE | DELETE | SYNCHRONIZE, &Attributes, &Iosb, NULL,
                          FILE_ATTRIBUTE_NORMAL, 0, FILE_CREATE,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_DELETE_ON_CLOSE,
                          NULL, 0);
    ok(Status == STATUS_SUCCESS, "NtCreateFile returned 0x%lx\n", Status);
    ok(Iosb.Status == STATUS_SUCCESS, "Iosb.Status 0x%lx\n", Iosb.Status);
    ok(Iosb.Information == FILE_CREATED, "Iosb.Information 0x%Ix\n", Iosb.Information);
    if (NT_SUCCESS(Status))
    {
        memset(&Iosb, 0xCC, sizeof(Iosb));
        Status = NtFlushBuffersFile(File, &Iosb);
        ok(Status == STATUS_SUCCESS, "NtFlushBuffersFile returned 0x%lx\n", Status);
        ok(Iosb.Status == STATUS_SUCCESS, "Flush Iosb.Status 0x%lx\n", Iosb.Status);
        ok(Iosb.Information == 0, "Flush Iosb.Information 0x%Ix\n", Iosb.Information);
        NtClose(File);
    }
    RtlFreeUnicodeString(&NtPath);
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
    Test_ModulePaths();
    Test_Apc();
    Test_IoApc();
    Test_CancelIoEx();
    Test_CompletionPort();
    Test_RegistryNotify();
    Test_RegistryView();
    Test_Environment();
    Test_ThreadContext();
    Test_SetThreadContext();
    Test_Wow64SetThreadContext();
    Test_LogicalProcessorInformationEx();
    Test_MemoryStatus();
    Test_IoStatusBlock();
    Test_GuiChild(L"notepad.exe");
    Test_GuiChild(L"wordpad.exe");
    Test_Jobs();
}
