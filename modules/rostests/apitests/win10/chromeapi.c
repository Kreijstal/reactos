/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     APIs Chromium needs: process information, discarded memory,
 *              packages, asynchronous name resolution, and the security
 *              descriptor of the crash handler's pipe
 */
#define COBJMACROS
#include <apitest.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <aclapi.h>
#include <sddl.h>
#include <appmodel.h>
#include <mmsystem.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <shobjidl.h>

#if (DLL_EXPORT_VERSION >= 0xA00)

static void test_process_information(void)
{
    MEMORY_PRIORITY_INFORMATION Memory;
    PROCESS_POWER_THROTTLING_STATE Throttling;

    /* Memory priority: normal by default, the application picks up to normal */
    Memory.MemoryPriority = 0xdeadbeef;
    ok(GetProcessInformation(GetCurrentProcess(), ProcessMemoryPriority, &Memory, sizeof(Memory)),
       "Get memory priority failed: %lu\n", GetLastError());
    ok_long(Memory.MemoryPriority, MEMORY_PRIORITY_NORMAL);

    Memory.MemoryPriority = MEMORY_PRIORITY_LOW;
    ok(SetProcessInformation(GetCurrentProcess(), ProcessMemoryPriority, &Memory, sizeof(Memory)),
       "Set memory priority failed: %lu\n", GetLastError());
    Memory.MemoryPriority = 0xdeadbeef;
    ok(GetProcessInformation(GetCurrentProcess(), ProcessMemoryPriority, &Memory, sizeof(Memory)),
       "Get memory priority failed: %lu\n", GetLastError());
    ok_long(Memory.MemoryPriority, MEMORY_PRIORITY_LOW);

    Memory.MemoryPriority = MEMORY_PRIORITY_NORMAL + 1;
    SetLastError(0xdeadbeef);
    ok(!SetProcessInformation(GetCurrentProcess(), ProcessMemoryPriority, &Memory, sizeof(Memory)),
       "Above normal accepted\n");
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);

    Memory.MemoryPriority = MEMORY_PRIORITY_NORMAL;
    ok(SetProcessInformation(GetCurrentProcess(), ProcessMemoryPriority, &Memory, sizeof(Memory)),
       "Restoring memory priority failed: %lu\n", GetLastError());

    /* Power throttling: what the process asks for, among what it controls */
    Throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    Throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    Throttling.StateMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    ok(SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &Throttling, sizeof(Throttling)),
       "Set throttling failed: %lu\n", GetLastError());
    ZeroMemory(&Throttling, sizeof(Throttling));
    ok(GetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &Throttling, sizeof(Throttling)),
       "Get throttling failed: %lu\n", GetLastError());
    ok_long(Throttling.Version, PROCESS_POWER_THROTTLING_CURRENT_VERSION);
    ok_long(Throttling.ControlMask, PROCESS_POWER_THROTTLING_EXECUTION_SPEED);
    ok_long(Throttling.StateMask, PROCESS_POWER_THROTTLING_EXECUTION_SPEED);

    /* Asking for throttling it does not control */
    Throttling.ControlMask = 0;
    ok(!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &Throttling, sizeof(Throttling)),
       "StateMask outside ControlMask accepted\n");
    Throttling.ControlMask = Throttling.StateMask;
    Throttling.Version = 2;
    ok(!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &Throttling, sizeof(Throttling)),
       "Unknown version accepted\n");

    /* Back to the system's choice */
    Throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    Throttling.ControlMask = Throttling.StateMask = 0;
    ok(SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &Throttling, sizeof(Throttling)),
       "Resetting throttling failed: %lu\n", GetLastError());

    SetLastError(0xdeadbeef);
    ok(!GetProcessInformation(GetCurrentProcess(), ProcessMemoryPriority, &Memory, sizeof(Memory) + 1),
       "Wrong size accepted\n");
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);
}

static void test_discard_memory(void)
{
    SIZE_T Size = 0x10000;
    PUCHAR Memory;

    Memory = VirtualAlloc(NULL, Size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    ok(Memory != NULL, "VirtualAlloc failed: %lu\n", GetLastError());
    if (!Memory)
        return;

    Memory[0] = 1;
    ok_long(DiscardVirtualMemory(Memory, Size), ERROR_SUCCESS);

    /* Still committed and writable */
    Memory[Size - 1] = 2;
    ok(VirtualFree(Memory, 0, MEM_RELEASE), "VirtualFree failed: %lu\n", GetLastError());

    /* Nothing to discard where nothing is allocated */
    ok(DiscardVirtualMemory(Memory, Size) != ERROR_SUCCESS, "Discarding free memory succeeded\n");
}

static void test_packages(void)
{
    UINT32 Count = 0xdeadbeef, Length = 0xdeadbeef;

    /* No package is installed */
    ok_long(GetPackagesByPackageFamily(L"ReactOS.Test_8wekyb3d8bbwe", &Count, NULL, &Length, NULL),
            ERROR_SUCCESS);
    ok_long(Count, 0);
    ok_long(Length, 0);

    Length = 0;
    ok_long(GetPackagePathByFullName(L"ReactOS.Test_1.0.0.0_x64__8wekyb3d8bbwe", &Length, NULL),
            ERROR_NOT_FOUND);

    ok_long(GetPackagesByPackageFamily(NULL, &Count, NULL, &Length, NULL), ERROR_INVALID_PARAMETER);
    ok_long(GetPackagePathByFullName(NULL, &Length, NULL), ERROR_INVALID_PARAMETER);
}

static LONG CompletionCalls;
static INT CompletionError;

static VOID CALLBACK LookupCompleted(DWORD Error, DWORD Bytes, LPWSAOVERLAPPED Overlapped)
{
    CompletionError = Error;
    InterlockedIncrement(&CompletionCalls);
}

static BOOL ResultHasLoopback(PADDRINFOEXW Result)
{
    for (; Result; Result = Result->ai_next)
    {
        if (Result->ai_family == AF_INET &&
            ((PSOCKADDR_IN)Result->ai_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK) &&
            ((PSOCKADDR_IN)Result->ai_addr)->sin_port == htons(443))
        {
            return TRUE;
        }
    }
    return FALSE;
}

static void test_getaddrinfoex(void)
{
    ADDRINFOEXW Hints = { 0 };
    PADDRINFOEXW Result;
    OVERLAPPED Overlapped = { 0 };
    HANDLE Handle, Bogus = (HANDLE)0x1234;
    WSADATA Data;
    INT Error, Cancel;
    unsigned i;

    ok_long(WSAStartup(MAKEWORD(2, 2), &Data), 0);
    Hints.ai_family = AF_INET;
    Hints.ai_flags = AI_NUMERICHOST;

    /* Synchronous */
    Result = (PADDRINFOEXW)(ULONG_PTR)0xdeadbeef;
    ok_long(GetAddrInfoExW(L"127.0.0.1", L"443", NS_DNS, NULL, &Hints, &Result, NULL, NULL, NULL, NULL), 0);
    ok(ResultHasLoopback(Result), "No 127.0.0.1:443 in the result\n");
    FreeAddrInfoExW(Result);

    /* Completion through the event */
    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Result = NULL;
    Handle = NULL;
    Error = GetAddrInfoExW(L"127.0.0.1", L"443", NS_ALL, NULL, &Hints, &Result, NULL, &Overlapped, NULL, &Handle);
    ok_long(Error, WSA_IO_PENDING);
    ok(Handle != NULL, "No cancel handle\n");
    ok_long(WaitForSingleObject(Overlapped.hEvent, 10000), WAIT_OBJECT_0);
    ok_long(GetAddrInfoExOverlappedResult(&Overlapped), 0);
    ok(ResultHasLoopback(Result), "No 127.0.0.1:443 in the result\n");
    FreeAddrInfoExW(Result);

    /* A completed query can no longer be cancelled */
    ok_long(GetAddrInfoExCancel(&Handle), WSA_INVALID_HANDLE);
    ok_long(GetAddrInfoExCancel(&Bogus), WSA_INVALID_HANDLE);

    /* Cancelled while pending, it completes as cancelled */
    ResetEvent(Overlapped.hEvent);
    Result = NULL;
    Error = GetAddrInfoExW(L"127.0.0.1", L"443", NS_DNS, NULL, &Hints, &Result, NULL, &Overlapped, NULL, &Handle);
    ok_long(Error, WSA_IO_PENDING);
    Cancel = GetAddrInfoExCancel(&Handle);
    ok(Cancel == NO_ERROR || Cancel == WSA_INVALID_HANDLE, "Cancel returned %d\n", Cancel);
    ok_long(WaitForSingleObject(Overlapped.hEvent, 10000), WAIT_OBJECT_0);
    if (Cancel == NO_ERROR)
    {
        ok_long(GetAddrInfoExOverlappedResult(&Overlapped), WSA_E_CANCELLED);
        ok(Result == NULL, "Cancelled query has a result\n");
    }
    else
    {
        ok_long(GetAddrInfoExOverlappedResult(&Overlapped), 0);
    }
    FreeAddrInfoExW(Result);
    CloseHandle(Overlapped.hEvent);

    /* Completion through the routine, which rules out an event */
    Overlapped.hEvent = NULL;
    Result = NULL;
    Error = GetAddrInfoExW(L"127.0.0.1", L"443", NS_DNS, NULL, &Hints, &Result, NULL, &Overlapped, LookupCompleted, NULL);
    ok_long(Error, WSA_IO_PENDING);
    for (i = 0; i < 100 && !CompletionCalls; i++)
        Sleep(100);
    ok_long(CompletionCalls, 1);
    ok_long(CompletionError, 0);
    ok(ResultHasLoopback(Result), "No 127.0.0.1:443 in the result\n");
    FreeAddrInfoExW(Result);

    Overlapped.hEvent = (HANDLE)1;
    ok_long(GetAddrInfoExW(L"127.0.0.1", NULL, NS_DNS, NULL, NULL, &Result, NULL, &Overlapped, LookupCompleted, NULL),
            WSAEINVAL);

    WSACleanup();
}

/*
 * Chromium's crash handler builds its pipe's descriptor this way: an SDDL
 * base with SYSTEM, AppContainers and an untrusted label, plus full access
 * for CURRENT_USER. The browser creates the first instance with it; the
 * handler (the same user) then creates more instances and the browser
 * connects to them.
 */
static void test_build_security_descriptor(void)
{
    static const WCHAR PipeName[] = L"\\\\.\\pipe\\reactos_chromeapi_test";
    PSECURITY_DESCRIPTOR Base, Built;
    EXPLICIT_ACCESSW Access;
    SECURITY_ATTRIBUTES Attributes;
    WCHAR User[] = L"CURRENT_USER";
    BYTE UserBuffer[128];
    PTOKEN_USER UserInfo = (PTOKEN_USER)UserBuffer;
    BOOL Present, Defaulted, UserFound = FALSE;
    PACL Dacl, Sacl;
    ACCESS_ALLOWED_ACE *Ace;
    HANDLE Token, First, Second, Client;
    TRUSTEEW Owner;
    PSID OwnerSid;
    ULONG Size;
    DWORD Length, i;

    ok(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token), "OpenProcessToken failed\n");
    ok(GetTokenInformation(Token, TokenUser, UserInfo, sizeof(UserBuffer), &Length), "TokenUser failed\n");
    CloseHandle(Token);

    ok(ConvertStringSecurityDescriptorToSecurityDescriptorW(
           L"D:(A;;GA;;;SY)(A;;GWGR;;;S-1-15-2-1)S:(ML;;;;;S-1-16-0)", SDDL_REVISION_1, &Base, NULL),
       "SDDL conversion failed: %lu\n", GetLastError());

    BuildExplicitAccessWithNameW(&Access, User, GENERIC_ALL, GRANT_ACCESS, NO_INHERITANCE);
    Built = NULL;
    ok_long(BuildSecurityDescriptorW(NULL, NULL, 1, &Access, 0, NULL, Base, &Size, &Built), ERROR_SUCCESS);
    ok(Built != NULL && Size == GetSecurityDescriptorLength(Built), "Wrong size %lu\n", Size);
    if (!Built)
        return;

    /* The user's entry joins the two of the base */
    ok(GetSecurityDescriptorDacl(Built, &Present, &Dacl, &Defaulted) && Present && Dacl,
       "No DACL\n");
    ok_long(Dacl->AceCount, 3);
    for (i = 0; i < Dacl->AceCount; i++)
    {
        if (GetAce(Dacl, i, (PVOID *)&Ace) && Ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
            EqualSid(&Ace->SidStart, UserInfo->User.Sid))
        {
            UserFound = TRUE;
        }
    }
    ok(UserFound, "No entry for the current user\n");

    /* The label of the base stays */
    ok(GetSecurityDescriptorSacl(Built, &Present, &Sacl, &Defaulted) && Present && Sacl &&
       Sacl->AceCount == 1, "Label lost\n");

    Attributes.nLength = sizeof(Attributes);
    Attributes.lpSecurityDescriptor = Built;
    Attributes.bInheritHandle = FALSE;
    First = CreateNamedPipeW(PipeName, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                             PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 2, 512, 512, 0, &Attributes);
    ok(First != INVALID_HANDLE_VALUE, "First instance: %lu\n", GetLastError());
    Second = CreateNamedPipeW(PipeName, PIPE_ACCESS_DUPLEX,
                              PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 2, 512, 512, 0, NULL);
    ok(Second != INVALID_HANDLE_VALUE, "Second instance: %lu\n", GetLastError());
    Client = CreateFileW(PipeName, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                         SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
    ok(Client != INVALID_HANDLE_VALUE, "Client: %lu\n", GetLastError());
    if (Client != INVALID_HANDLE_VALUE) CloseHandle(Client);
    if (Second != INVALID_HANDLE_VALUE) CloseHandle(Second);
    if (First != INVALID_HANDLE_VALUE) CloseHandle(First);
    LocalFree(Built);

    /* An owner by SID, on an empty descriptor */
    BuildTrusteeWithSidW(&Owner, UserInfo->User.Sid);
    Built = NULL;
    ok_long(BuildSecurityDescriptorW(&Owner, NULL, 0, NULL, 0, NULL, NULL, &Size, &Built), ERROR_SUCCESS);
    if (Built)
    {
        ok(GetSecurityDescriptorOwner(Built, &OwnerSid, &Defaulted) && OwnerSid &&
           EqualSid(OwnerSid, UserInfo->User.Sid), "Wrong owner\n");
        ok(GetSecurityDescriptorDacl(Built, &Present, &Dacl, &Defaulted) && !Present, "Unexpected DACL\n");
        LocalFree(Built);
    }

    LocalFree(Base);
}

static void test_compare_and_time(void)
{
    HANDLE Event, Copy, Other;
    ULONGLONG Before, Precise, After;

    Event = CreateEventW(NULL, TRUE, FALSE, NULL);
    Other = CreateEventW(NULL, TRUE, FALSE, NULL);
    ok(DuplicateHandle(GetCurrentProcess(), Event, GetCurrentProcess(), &Copy, 0, FALSE, DUPLICATE_SAME_ACCESS),
       "DuplicateHandle failed\n");
    ok(CompareObjectHandles(Event, Copy), "Duplicates differ\n");
    SetLastError(0xdeadbeef);
    ok(!CompareObjectHandles(Event, Other), "Different events compare equal\n");
    ok_long(GetLastError(), ERROR_NOT_SAME_OBJECT);
    ok(!CompareObjectHandles(Event, NULL), "NULL handle compares equal\n");
    ok(CompareObjectHandles(GetCurrentProcess(), GetCurrentProcess()), "Process differs from itself\n");
    CloseHandle(Copy);
    CloseHandle(Other);
    CloseHandle(Event);

    QueryInterruptTime(&Before);
    QueryInterruptTimePrecise(&Precise);
    Sleep(50);
    QueryInterruptTime(&After);
    ok(Before && Precise >= Before && After > Precise, "Not monotonic: %I64u %I64u %I64u\n", Before, Precise, After);
    ok(After - Before >= 400000 && After - Before < 50000000, "50 ms took %I64u\n", After - Before);
}

static void test_shell_integration(void)
{
    HRESULT (WINAPI *pNetGetAadJoinInformation)(LPCWSTR, PVOID *);
    VOID (WINAPI *pNetFreeAadJoinInformation)(PVOID);
    HRESULT (WINAPI *pUiaDisconnectAllProviders)(void);
    PVOID (WINAPI *pRegisterSuspendResumeNotification)(HANDLE, DWORD);
    BOOL (WINAPI *pUnregisterSuspendResumeNotification)(PVOID);
    BOOL (WINAPI *pIsWindowArranged)(HWND);
    BOOL (WINAPI *pGetPointerDevice)(HANDLE, PVOID);
    HMODULE Netapi = LoadLibraryW(L"netapi32.dll"), Uia = LoadLibraryW(L"uiautomationcore.dll");
    HMODULE User = GetModuleHandleW(L"user32.dll");
    PVOID Info = (PVOID)0xdeadbeef, Registration;
    BYTE Device[1024];
    HWND Window;

    pNetGetAadJoinInformation = (PVOID)GetProcAddress(Netapi, "NetGetAadJoinInformation");
    pNetFreeAadJoinInformation = (PVOID)GetProcAddress(Netapi, "NetFreeAadJoinInformation");
    ok(pNetGetAadJoinInformation && pNetFreeAadJoinInformation, "No AAD join functions\n");
    if (pNetGetAadJoinInformation && pNetFreeAadJoinInformation)
    {
        /* Not joined */
        ok_hex(pNetGetAadJoinInformation(NULL, &Info), S_OK);
        ok(Info == NULL, "Join information %p\n", Info);
        pNetFreeAadJoinInformation(Info);
    }

    pUiaDisconnectAllProviders = (PVOID)GetProcAddress(Uia, "UiaDisconnectAllProviders");
    ok(pUiaDisconnectAllProviders != NULL, "No UiaDisconnectAllProviders\n");
    if (pUiaDisconnectAllProviders)
        ok_hex(pUiaDisconnectAllProviders(), S_OK);

    pRegisterSuspendResumeNotification = (PVOID)GetProcAddress(User, "RegisterSuspendResumeNotification");
    pUnregisterSuspendResumeNotification = (PVOID)GetProcAddress(User, "UnregisterSuspendResumeNotification");
    pIsWindowArranged = (PVOID)GetProcAddress(User, "IsWindowArranged");
    pGetPointerDevice = (PVOID)GetProcAddress(User, "GetPointerDevice");
    ok(pRegisterSuspendResumeNotification && pUnregisterSuspendResumeNotification && pIsWindowArranged && pGetPointerDevice,
       "Missing user32 functions\n");
    if (!pRegisterSuspendResumeNotification || !pUnregisterSuspendResumeNotification || !pIsWindowArranged || !pGetPointerDevice)
        return;

    Window = CreateWindowExW(0, L"STATIC", L"chromeapi", WS_OVERLAPPEDWINDOW, 10, 10, 200, 100, NULL, NULL, NULL, NULL);
    ok(Window != NULL, "CreateWindowEx failed\n");

    /* Chromium's power monitor registers its message window */
    Registration = pRegisterSuspendResumeNotification(Window, DEVICE_NOTIFY_WINDOW_HANDLE);
    ok(Registration != NULL, "Registration failed: %lu\n", GetLastError());
    ok(pUnregisterSuspendResumeNotification(Registration), "Unregistration failed\n");
    SetLastError(0xdeadbeef);
    ok(!pUnregisterSuspendResumeNotification(Registration), "Unregistered twice\n");
    ok_long(GetLastError(), ERROR_INVALID_HANDLE);
    ok(pRegisterSuspendResumeNotification((HANDLE)0x1234, DEVICE_NOTIFY_WINDOW_HANDLE) == NULL,
       "Registered a bogus window\n");

    ok(!pIsWindowArranged(Window), "A new window is arranged\n");
    ok(!pIsWindowArranged(NULL), "NULL is arranged\n");

    ok(!pGetPointerDevice((HANDLE)0x1234, Device), "A pointer device without devices\n");

    DestroyWindow(Window);
    FreeLibrary(Uia);
    FreeLibrary(Netapi);
}

/*
 * Chromium hands shared memory to its child processes as section handles
 * and checks them before mapping: the object type must be "Section" (asked
 * with a buffer for a short name), NtQuerySection must work, and a handle
 * meant to be read-only must not be duplicable with write access.
 */
typedef struct
{
    USHORT Length, MaximumLength;
    PWSTR Buffer;
    ULONG Reserved[22];
} TEST_PUBLIC_OBJECT_TYPE_INFORMATION;

typedef struct
{
    PVOID BaseAddress;
    ULONG Attributes;
    LARGE_INTEGER Size;
} TEST_SECTION_BASIC_INFORMATION;

static void test_section_handles(void)
{
    LONG (NTAPI *pNtQueryObject)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    LONG (NTAPI *pNtQuerySection)(HANDLE, ULONG, PVOID, SIZE_T, PSIZE_T);
    HMODULE Ntdll = GetModuleHandleW(L"ntdll.dll");
    BYTE Buffer[sizeof(TEST_PUBLIC_OBJECT_TYPE_INFORMATION) + 32 * sizeof(WCHAR)];
    TEST_PUBLIC_OBJECT_TYPE_INFORMATION *TypeInfo = (PVOID)Buffer;
    TEST_SECTION_BASIC_INFORMATION Basic = { 0 };
    HANDLE Mapping, Writable, ReadOnly, Duplicate;
    ULONG Length = 0;
    LONG Status;
    ACL Dacl;
    SECURITY_DESCRIPTOR Sd;
    SECURITY_ATTRIBUTES Sa = { sizeof(Sa), &Sd, FALSE };

    pNtQueryObject = (PVOID)GetProcAddress(Ntdll, "NtQueryObject");
    pNtQuerySection = (PVOID)GetProcAddress(Ntdll, "NtQuerySection");

    /* As Chromium creates it: an empty DACL, so no access beyond the handle's */
    ok(InitializeAcl(&Dacl, sizeof(Dacl), ACL_REVISION), "InitializeAcl failed\n");
    ok(InitializeSecurityDescriptor(&Sd, SECURITY_DESCRIPTOR_REVISION), "InitializeSecurityDescriptor failed\n");
    ok(SetSecurityDescriptorDacl(&Sd, TRUE, &Dacl, FALSE), "SetSecurityDescriptorDacl failed\n");
    Mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &Sa, PAGE_READWRITE, 0, 0x10000, NULL);
    ok(Mapping != NULL, "CreateFileMapping failed: %lu\n", GetLastError());
    ok(DuplicateHandle(GetCurrentProcess(), Mapping, GetCurrentProcess(), &Writable,
                       FILE_MAP_READ | FILE_MAP_WRITE | SECTION_QUERY | READ_CONTROL, FALSE, 0),
       "Writable duplicate failed: %lu\n", GetLastError());
    CloseHandle(Mapping);
    ok(DuplicateHandle(GetCurrentProcess(), Writable, GetCurrentProcess(), &ReadOnly,
                       FILE_MAP_READ | SECTION_QUERY, TRUE, 0),
       "Read-only duplicate failed: %lu\n", GetLastError());

    memset(Buffer, 0xcc, sizeof(Buffer));
    Status = pNtQueryObject(ReadOnly, 2 /* ObjectTypeInformation */, TypeInfo, sizeof(Buffer), &Length);
    ok_hex(Status, 0);
    if (!Status)
    {
        ok(TypeInfo->Length == 7 * sizeof(WCHAR) && !memcmp(TypeInfo->Buffer, L"Section", TypeInfo->Length),
           "Type %.*ls\n", TypeInfo->Length / 2, TypeInfo->Buffer);
    }
    else
    {
        trace("NtQueryObject wants %lu bytes, given %u\n", Length, (unsigned)sizeof(Buffer));
    }

    ok_hex(pNtQuerySection(ReadOnly, 0 /* SectionBasicInformation */, &Basic, sizeof(Basic), NULL), 0);
    ok(!(Basic.Attributes & SEC_IMAGE), "Attributes 0x%lx\n", Basic.Attributes);
    ok(Basic.Size.QuadPart == 0x10000, "Size 0x%I64x\n", Basic.Size.QuadPart);

    /* Write access cannot be gained through a read-only handle */
    SetLastError(0xdeadbeef);
    ok(!DuplicateHandle(GetCurrentProcess(), ReadOnly, GetCurrentProcess(), &Duplicate, FILE_MAP_WRITE, FALSE, 0),
       "Write access through a read-only handle\n");
    ok_long(GetLastError(), ERROR_ACCESS_DENIED);
    ok(DuplicateHandle(GetCurrentProcess(), Writable, GetCurrentProcess(), &Duplicate, FILE_MAP_WRITE, FALSE, 0),
       "No write access through the writable handle: %lu\n", GetLastError());
    CloseHandle(Duplicate);

    CloseHandle(ReadOnly);
    CloseHandle(Writable);
}

/*
 * Mojo, Chromium's IPC, connects processes with a byte-mode named pipe pair
 * opened for overlapped I/O, both ends bound to an I/O completion port. A
 * read or write that completes at once still queues a completion packet.
 */
static BOOL GetPacket(HANDLE Port, ULONG_PTR *Key, LPOVERLAPPED *Overlapped, DWORD *Bytes)
{
    *Key = 0;
    *Overlapped = NULL;
    *Bytes = 0;
    return GetQueuedCompletionStatus(Port, Bytes, Key, Overlapped, 3000) || *Overlapped;
}

static void test_mojo_pipe(void)
{
    static const WCHAR Name[] = L"\\\\.\\pipe\\mojo.reactos.chromeapi";
    SECURITY_ATTRIBUTES Sa = { sizeof(Sa), NULL, TRUE };
    OVERLAPPED ReadOv = { 0 }, WriteOv = { 0 };
    HANDLE Server, Client, Port;
    LPOVERLAPPED Overlapped;
    ULONG_PTR Key;
    DWORD Bytes, i;
    char Buffer[64];
    BOOL Ok, GotRead = FALSE, GotWrite = FALSE;

    Server = CreateNamedPipeW(Name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                              PIPE_TYPE_BYTE | PIPE_READMODE_BYTE, 1, 4096, 4096, 5000, NULL);
    ok(Server != INVALID_HANDLE_VALUE, "CreateNamedPipe failed: %lu\n", GetLastError());
    Client = CreateFileW(Name, (FILE_GENERIC_READ | FILE_GENERIC_WRITE) & ~FILE_APPEND_DATA, 0, &Sa, OPEN_EXISTING,
                         SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS | FILE_FLAG_OVERLAPPED, NULL);
    ok(Client != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
    if (Server == INVALID_HANDLE_VALUE || Client == INVALID_HANDLE_VALUE)
        return;
    SetLastError(0xdeadbeef);
    ok(!ConnectNamedPipe(Server, NULL), "ConnectNamedPipe succeeded\n");
    ok_long(GetLastError(), ERROR_PIPE_CONNECTED);

    Port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
    ok(CreateIoCompletionPort(Server, Port, 1, 0) == Port, "Binding the server failed\n");
    ok(CreateIoCompletionPort(Client, Port, 2, 0) == Port, "Binding the client failed\n");

    /* A read waiting for data, then a write that satisfies it */
    Ok = ReadFile(Server, Buffer, sizeof(Buffer), NULL, &ReadOv);
    ok(!Ok && GetLastError() == ERROR_IO_PENDING, "Read: %d %lu\n", Ok, GetLastError());
    Ok = WriteFile(Client, "hello", 5, NULL, &WriteOv);
    ok(Ok || GetLastError() == ERROR_IO_PENDING, "Write: %d %lu\n", Ok, GetLastError());
    for (i = 0; i < 2; i++)
    {
        if (!GetPacket(Port, &Key, &Overlapped, &Bytes))
            break;
        if (Overlapped == &ReadOv) { GotRead = (Key == 1 && Bytes == 5); }
        if (Overlapped == &WriteOv) { GotWrite = (Key == 2 && Bytes == 5); }
    }
    ok(GotRead, "No completion for the pending read\n");
    ok(GotWrite, "No completion for the write\n");
    ok(!memcmp(Buffer, "hello", 5), "Wrong data\n");

    /* Data already there: the read completes at once, and still queues a packet */
    Ok = WriteFile(Client, "again", 5, NULL, &WriteOv);
    ok(GetPacket(Port, &Key, &Overlapped, &Bytes) && Overlapped == &WriteOv, "No packet for the second write\n");
    memset(&ReadOv, 0, sizeof(ReadOv));
    Ok = ReadFile(Server, Buffer, sizeof(Buffer), NULL, &ReadOv);
    ok(Ok || GetLastError() == ERROR_IO_PENDING, "Second read: %d %lu\n", Ok, GetLastError());
    ok(GetPacket(Port, &Key, &Overlapped, &Bytes) && Overlapped == &ReadOv && Key == 1 && Bytes == 5,
       "No packet for the immediate read (%p %Iu %lu)\n", Overlapped, Key, Bytes);

    /* The other end going away completes a pending read as a broken pipe */
    memset(&ReadOv, 0, sizeof(ReadOv));
    Ok = ReadFile(Server, Buffer, sizeof(Buffer), NULL, &ReadOv);
    ok(!Ok && GetLastError() == ERROR_IO_PENDING, "Third read: %d %lu\n", Ok, GetLastError());
    CloseHandle(Client);
    SetLastError(0xdeadbeef);
    Ok = GetQueuedCompletionStatus(Port, &Bytes, &Key, &Overlapped, 3000);
    ok(!Ok && Overlapped == &ReadOv && GetLastError() == ERROR_BROKEN_PIPE,
       "Pending read on close: %d %p %lu\n", Ok, Overlapped, GetLastError());

    CloseHandle(Server);
    CloseHandle(Port);
}

/*
 * Crashpad lists a crashed process's unloaded modules by reading, in that
 * process, what RtlGetUnloadEventTraceEx points to in its own ntdll.
 */
typedef struct
{
    PVOID BaseAddress;
    SIZE_T SizeOfImage;
    ULONG Sequence;
    ULONG TimeDateStamp;
    ULONG CheckSum;
    WCHAR ImageName[32];
    ULONG Version[2];
} TEST_UNLOAD_EVENT;

static void test_unload_event_trace(void)
{
    VOID (NTAPI *pRtlGetUnloadEventTraceEx)(PULONG *, PULONG *, PVOID *);
    PULONG Size = NULL, Count = NULL;
    PVOID Trace = NULL;
    TEST_UNLOAD_EVENT *Events;
    HMODULE Module;
    ULONG i;
    BOOL Found = FALSE;

    pRtlGetUnloadEventTraceEx = (PVOID)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetUnloadEventTraceEx");
    ok(pRtlGetUnloadEventTraceEx != NULL, "No RtlGetUnloadEventTraceEx\n");
    if (!pRtlGetUnloadEventTraceEx)
        return;

    Module = LoadLibraryW(L"cards.dll");
    ok(Module != NULL, "LoadLibrary failed\n");
    FreeLibrary(Module);

    pRtlGetUnloadEventTraceEx(&Size, &Count, &Trace);
    ok(Size && Count && Trace, "Missing pointers\n");
    if (!Size || !Count || !Trace)
        return;
    ok_long(*Size, sizeof(TEST_UNLOAD_EVENT));
    ok(*Count >= 16, "Count %lu\n", *Count);
    Events = *(TEST_UNLOAD_EVENT **)Trace;
    ok(Events != NULL, "No events\n");
    for (i = 0; Events && i < *Count; i++)
    {
        if (!_wcsicmp(Events[i].ImageName, L"cards.dll"))
        {
            Found = TRUE;
            ok(Events[i].BaseAddress == (PVOID)Module, "Base %p, not %p\n", Events[i].BaseAddress, Module);
            ok(Events[i].SizeOfImage != 0 && Events[i].TimeDateStamp != 0, "Missing image data\n");
            ok(Events[i].Version[0] != 0, "No file version\n");
        }
    }
    ok(Found, "cards.dll not recorded\n");
}

/* Chromium (and Python's platform module) read the OS version from kernel32 */
static void test_kernel32_version(void)
{
    LONG (NTAPI *pRtlGetVersion)(PRTL_OSVERSIONINFOW);
    RTL_OSVERSIONINFOW Os = { sizeof(Os) };
    VS_FIXEDFILEINFO *Fixed;
    DWORD Size, Dummy;
    UINT Length;
    PVOID Data;

    pRtlGetVersion = (PVOID)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    ok_long(pRtlGetVersion(&Os), 0);

    Size = GetFileVersionInfoSizeW(L"kernel32.dll", &Dummy);
    ok(Size != 0, "No version information\n");
    Data = HeapAlloc(GetProcessHeap(), 0, Size);
    ok(GetFileVersionInfoW(L"kernel32.dll", 0, Size, Data), "GetFileVersionInfo failed\n");
    ok(VerQueryValueW(Data, L"\\", (PVOID *)&Fixed, &Length) && Length >= sizeof(*Fixed), "No fixed info\n");
    ok_long(HIWORD(Fixed->dwFileVersionMS), Os.dwMajorVersion);
    ok_long(LOWORD(Fixed->dwFileVersionMS), Os.dwMinorVersion);
    ok_long(HIWORD(Fixed->dwFileVersionLS), Os.dwBuildNumber & 0xFFFF);
    HeapFree(GetProcessHeap(), 0, Data);
}

/*
 * Chromium's ObjectWatcher stops a wait with UnregisterWaitEx and an event,
 * then waits for that event: it is signaled once no callback runs, at once
 * if none does.
 */
static LONG WaitCallbacks;

static VOID CALLBACK WaitFired(PVOID Context, BOOLEAN TimedOut)
{
    InterlockedIncrement(&WaitCallbacks);
}

static void test_unregister_wait(void)
{
    HANDLE Object, Done, Wait;
    unsigned i;

    Object = CreateEventW(NULL, TRUE, FALSE, NULL);
    Done = CreateEventW(NULL, TRUE, FALSE, NULL);

    /* No callback running */
    ok(RegisterWaitForSingleObject(&Wait, Object, WaitFired, NULL, INFINITE, WT_EXECUTEONLYONCE),
       "RegisterWaitForSingleObject failed\n");
    ok(UnregisterWaitEx(Wait, Done), "UnregisterWaitEx failed: %lu\n", GetLastError());
    ok_long(WaitForSingleObject(Done, 5000), WAIT_OBJECT_0);

    /* The callback already ran and the wait is over */
    ResetEvent(Done);
    WaitCallbacks = 0;
    ok(RegisterWaitForSingleObject(&Wait, Object, WaitFired, NULL, INFINITE, WT_EXECUTEONLYONCE),
       "RegisterWaitForSingleObject failed\n");
    SetEvent(Object);
    for (i = 0; i < 50 && !WaitCallbacks; i++)
        Sleep(100);
    ok_long(WaitCallbacks, 1);
    Sleep(200);
    ok(UnregisterWaitEx(Wait, Done), "UnregisterWaitEx failed: %lu\n", GetLastError());
    ok_long(WaitForSingleObject(Done, 5000), WAIT_OBJECT_0);

    /* Blocking until callbacks are done */
    ResetEvent(Object);
    ok(RegisterWaitForSingleObject(&Wait, Object, WaitFired, NULL, INFINITE, 0),
       "RegisterWaitForSingleObject failed\n");
    ok(UnregisterWaitEx(Wait, INVALID_HANDLE_VALUE), "Blocking UnregisterWaitEx failed: %lu\n", GetLastError());

    CloseHandle(Done);
    CloseHandle(Object);
}

/*
 * The same across processes, as Mojo connects a child: the child inherits
 * the client end through a handle list and both sides do overlapped I/O
 * through their completion ports, each way.
 */
static BOOL PipeTransfer(HANDLE Pipe, HANDLE Port, BOOL Write, char *Buffer, DWORD Length, DWORD *Done)
{
    OVERLAPPED Ov = { 0 };
    LPOVERLAPPED Overlapped;
    ULONG_PTR Key;
    BOOL Ok;

    if (Write)
        Ok = WriteFile(Pipe, Buffer, Length, NULL, &Ov);
    else
        Ok = ReadFile(Pipe, Buffer, Length, NULL, &Ov);
    if (!Ok && GetLastError() != ERROR_IO_PENDING)
        return FALSE;
    Ok = GetQueuedCompletionStatus(Port, Done, &Key, &Overlapped, 10000);
    return Ok && Overlapped == &Ov;
}

START_TEST(chromepipechild)
{
    WCHAR Value[32];
    HANDLE Pipe, Port;
    char Buffer[16];
    DWORD Done;
    WCHAR Handles[128], *Next;

    /* For test_handle_list_attribute: bit i of the exit code is set if
     * handle i of the list is an inherited, signaled event */
    if (GetEnvironmentVariableW(L"CHROMEAPI_HANDLES", Handles, ARRAYSIZE(Handles)))
    {
        DWORD Mask = 0, Flags, i;

        for (Next = Handles, i = 0; *Next; i++)
        {
            HANDLE Handle = (HANDLE)(ULONG_PTR)wcstoul(Next, &Next, 16);

            if (GetHandleInformation(Handle, &Flags) && (WaitForSingleObject(Handle, 0) == WAIT_OBJECT_0))
                Mask |= 1 << i;
            while (*Next == L' ')
                Next++;
        }
        ExitProcess(Mask);
    }

    if (!GetEnvironmentVariableW(L"CHROMEAPI_PIPE", Value, ARRAYSIZE(Value)) ||
        !(Pipe = (HANDLE)(ULONG_PTR)wcstoul(Value, NULL, 16)))
    {
        skip("Run by chromeapi\n");
        return;
    }
    Port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
    if (CreateIoCompletionPort(Pipe, Port, 7, 0) != Port)
        ExitProcess(10);
    if (!PipeTransfer(Pipe, Port, FALSE, Buffer, sizeof(Buffer), &Done) || Done != 4 || memcmp(Buffer, "ping", 4))
        ExitProcess(11);
    if (!PipeTransfer(Pipe, Port, TRUE, "pong", 4, &Done) || Done != 4)
        ExitProcess(12);
    ExitProcess(42);
}

static void test_mojo_pipe_child(void)
{
    static const WCHAR Name[] = L"\\\\.\\pipe\\mojo.reactos.chromeapi.child";
    SECURITY_ATTRIBUTES Sa = { sizeof(Sa), NULL, TRUE };
    STARTUPINFOEXW Si = { { sizeof(Si) } };
    PROCESS_INFORMATION Pi;
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 64], Value[32];
    HANDLE Server, Client, Port;
    SIZE_T Size = 0;
    char Buffer[16];
    DWORD Done, Code = 0;
    OVERLAPPED Ov = { 0 };
    LPOVERLAPPED Overlapped;
    ULONG_PTR Key;
    BOOL Ok;

    Server = CreateNamedPipeW(Name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                              PIPE_TYPE_BYTE | PIPE_READMODE_BYTE, 1, 4096, 4096, 5000, NULL);
    Client = CreateFileW(Name, (FILE_GENERIC_READ | FILE_GENERIC_WRITE) & ~FILE_APPEND_DATA, 0, &Sa, OPEN_EXISTING,
                         SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS | FILE_FLAG_OVERLAPPED, NULL);
    ok(Server != INVALID_HANDLE_VALUE && Client != INVALID_HANDLE_VALUE, "Pipe pair failed: %lu\n", GetLastError());
    if (Server == INVALID_HANDLE_VALUE || Client == INVALID_HANDLE_VALUE)
        return;
    Port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
    CreateIoCompletionPort(Server, Port, 1, 0);

    InitializeProcThreadAttributeList(NULL, 1, 0, &Size);
    Si.lpAttributeList = HeapAlloc(GetProcessHeap(), 0, Size);
    ok(InitializeProcThreadAttributeList(Si.lpAttributeList, 1, 0, &Size), "Attribute list failed\n");
    ok(UpdateProcThreadAttribute(Si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &Client, sizeof(Client), NULL, NULL),
       "Handle list failed: %lu\n", GetLastError());
    GetModuleFileNameW(NULL, Path, MAX_PATH);
    _snwprintf(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" chromepipechild", Path);
    _snwprintf(Value, ARRAYSIZE(Value), L"%Ix", (ULONG_PTR)Client);
    SetEnvironmentVariableW(L"CHROMEAPI_PIPE", Value);
    Ok = CreateProcessW(Path, CommandLine, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT, NULL, NULL, &Si.StartupInfo, &Pi);
    SetEnvironmentVariableW(L"CHROMEAPI_PIPE", NULL);
    ok(Ok, "CreateProcess failed: %lu\n", GetLastError());
    DeleteProcThreadAttributeList(Si.lpAttributeList);
    HeapFree(GetProcessHeap(), 0, Si.lpAttributeList);
    CloseHandle(Client);
    if (!Ok)
        return;

    ok(PipeTransfer(Server, Port, TRUE, "ping", 4, &Done) && Done == 4, "Writing to the child failed\n");
    ok(PipeTransfer(Server, Port, FALSE, Buffer, sizeof(Buffer), &Done) && Done == 4 && !memcmp(Buffer, "pong", 4),
       "No reply from the child\n");

    /* Its exit closes its end: a pending read completes as a broken pipe */
    Ok = ReadFile(Server, Buffer, sizeof(Buffer), NULL, &Ov);
    ok(Ok || GetLastError() == ERROR_IO_PENDING || GetLastError() == ERROR_BROKEN_PIPE, "Read: %lu\n", GetLastError());
    if (!Ok && GetLastError() == ERROR_IO_PENDING)
    {
        SetLastError(0xdeadbeef);
        Ok = GetQueuedCompletionStatus(Port, &Done, &Key, &Overlapped, 10000);
        ok(!Ok && Overlapped == &Ov && GetLastError() == ERROR_BROKEN_PIPE,
           "Read after the child's exit: %d %p %lu\n", Ok, Overlapped, GetLastError());
    }
    ok_long(WaitForSingleObject(Pi.hProcess, 10000), WAIT_OBJECT_0);
    GetExitCodeProcess(Pi.hProcess, &Code);
    ok_long(Code, 42);
    CloseHandle(Pi.hProcess);
    CloseHandle(Pi.hThread);
    CloseHandle(Server);
    CloseHandle(Port);
}

/*
 * Chromium's software compositor draws into a DIB section created on a
 * shared memory section, then BitBlts it to the window.
 */
static void test_dib_on_section(void)
{
    BITMAPINFO Bmi = { { sizeof(BITMAPINFOHEADER), 64, -32, 1, 32, BI_RGB } };
    ACL Dacl;
    SECURITY_DESCRIPTOR Sd;
    SECURITY_ATTRIBUTES Sa = { sizeof(Sa), &Sd, FALSE };
    HANDLE Section;
    PULONG Bits = NULL, View;
    HBITMAP Dib, Target;
    HDC DibDc, TargetDc, ScreenDc;
    PVOID TargetBits;
    ULONG i;

    InitializeAcl(&Dacl, sizeof(Dacl), ACL_REVISION);
    InitializeSecurityDescriptor(&Sd, SECURITY_DESCRIPTOR_REVISION);
    SetSecurityDescriptorDacl(&Sd, TRUE, &Dacl, FALSE);
    Section = CreateFileMappingW(INVALID_HANDLE_VALUE, &Sa, PAGE_READWRITE, 0, 64 * 32 * 4, NULL);
    ok(Section != NULL, "CreateFileMapping failed: %lu\n", GetLastError());
    View = MapViewOfFile(Section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
    ok(View != NULL, "MapViewOfFile failed: %lu\n", GetLastError());

    ScreenDc = GetDC(NULL);
    Dib = CreateDIBSection(ScreenDc, &Bmi, DIB_RGB_COLORS, (PVOID *)&Bits, Section, 0);
    ok(Dib != NULL && Bits != NULL, "CreateDIBSection on a section failed: %lu\n", GetLastError());
    if (!Dib || !Bits || !View)
        goto Cleanup;

    /* The bitmap's bits are the section's memory */
    for (i = 0; i < 64 * 32; i++)
        Bits[i] = 0x00336699;
    ok(View[100] == 0x00336699, "Bits do not alias the section: %08lx\n", View[100]);
    View[0] = 0x00ff0000;

    /* GDI sees what was written through the pointer */
    DibDc = CreateCompatibleDC(ScreenDc);
    SelectObject(DibDc, Dib);
    GdiFlush();
    ok(GetPixel(DibDc, 10, 10) == RGB(0x33, 0x66, 0x99), "GetPixel 0x%08lx\n", GetPixel(DibDc, 10, 10));
    ok(GetPixel(DibDc, 0, 0) == RGB(0xff, 0, 0), "GetPixel (0,0) 0x%08lx\n", GetPixel(DibDc, 0, 0));

    /* And BitBlts it */
    Target = CreateDIBSection(ScreenDc, &Bmi, DIB_RGB_COLORS, &TargetBits, NULL, 0);
    TargetDc = CreateCompatibleDC(ScreenDc);
    SelectObject(TargetDc, Target);
    ok(BitBlt(TargetDc, 0, 0, 64, 32, DibDc, 0, 0, SRCCOPY), "BitBlt failed\n");
    GdiFlush();
    ok(((PULONG)TargetBits)[200] == 0x00336699, "Blitted 0x%08lx\n", ((PULONG)TargetBits)[200]);
    ok(((PULONG)TargetBits)[0] == 0x00ff0000, "Blitted (0,0) 0x%08lx\n", ((PULONG)TargetBits)[0]);

    DeleteDC(TargetDc);
    DeleteObject(Target);
    DeleteDC(DibDc);
    DeleteObject(Dib);
Cleanup:
    ReleaseDC(NULL, ScreenDc);
    if (View) UnmapViewOfFile(View);
    CloseHandle(Section);
}

static volatile LONG TimerStop;

static DWORD WINAPI TimerPeriodThread(PVOID Param)
{
    while (!TimerStop)
    {
        timeBeginPeriod(1);
        timeEndPeriod(1);
    }
    return 0;
}

/* Chromium raises and lowers the timer resolution on one thread while others
 * read timeGetTime: the value must not change clocks or fault under them */
static void test_time_get_time(void)
{
    HANDLE Thread;
    DWORD Previous, Now, Start, Backwards = 0, i;

    Thread = CreateThread(NULL, 0, TimerPeriodThread, NULL, 0, NULL);
    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    Start = Previous = timeGetTime();
    for (i = 0; i < 2000000; i++)
    {
        Now = timeGetTime();
        if ((LONG)(Now - Previous) < 0)
            Backwards++;
        Previous = Now;
    }
    InterlockedExchange(&TimerStop, 1);
    WaitForSingleObject(Thread, INFINITE);
    CloseHandle(Thread);
    ok_long(Backwards, 0);

    /* Milliseconds since boot, like GetTickCount */
    Now = timeGetTime();
    ok((LONG)(Now - Start) >= 0, "Time went backwards: %lu -> %lu\n", Start, Now);
    ok(abs((LONG)(Now - GetTickCount())) < 1000, "timeGetTime %lu, GetTickCount %lu\n", Now, GetTickCount());
    Start = timeGetTime();
    Sleep(100);
    Now = timeGetTime() - Start;
    ok(Now >= 80 && Now < 1000, "Slept 100 ms, timeGetTime advanced %lu\n", Now);
}

/* Chromium's databases write a few pages here and there and flush: what
 * FlushFileBuffers returns for must be on the disk, read back past the cache */
static void test_flush_scattered_writes(void)
{
    static const LONG Offsets[] = { 0, 300 * 1024, 1024 * 1024 + 4096, 5 * 1024 * 1024 };
    char Path[MAX_PATH], *Buffer;
    HANDLE File, Raw;
    DWORD Done, i;
    BOOL Ok;

    GetTempPathA(sizeof(Path), Path);
    lstrcatA(Path, "chromeapi_flush.tmp");
    File = CreateFileA(Path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;
    Buffer = VirtualAlloc(NULL, 4096, MEM_COMMIT, PAGE_READWRITE);

    /* A clean file first, so the writes below dirty separate cache views */
    SetFilePointer(File, 6 * 1024 * 1024, NULL, FILE_BEGIN);
    SetEndOfFile(File);
    ok(FlushFileBuffers(File), "FlushFileBuffers failed: %lu\n", GetLastError());
    for (i = 0; i < ARRAYSIZE(Offsets); i++)
    {
        memset(Buffer, 'a' + i, 4096);
        SetFilePointer(File, Offsets[i], NULL, FILE_BEGIN);
        Ok = WriteFile(File, Buffer, 4096, &Done, NULL);
        ok(Ok && Done == 4096, "WriteFile %lu failed: %lu\n", i, GetLastError());
    }
    ok(FlushFileBuffers(File), "FlushFileBuffers failed: %lu\n", GetLastError());

    Raw = CreateFileA(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                      FILE_FLAG_NO_BUFFERING, NULL);
    ok(Raw != INVALID_HANDLE_VALUE, "CreateFile (no buffering) failed: %lu\n", GetLastError());
    for (i = 0; Raw != INVALID_HANDLE_VALUE && i < ARRAYSIZE(Offsets); i++)
    {
        memset(Buffer, 0, 4096);
        SetFilePointer(Raw, Offsets[i], NULL, FILE_BEGIN);
        Ok = ReadFile(Raw, Buffer, 4096, &Done, NULL);
        ok(Ok && Done == 4096, "ReadFile %lu failed: %lu\n", i, GetLastError());
        ok(Buffer[0] == 'a' + i && Buffer[4095] == 'a' + i, "Data at %ld: %c %c\n", Offsets[i], Buffer[0], Buffer[4095]);
    }
    if (Raw != INVALID_HANDLE_VALUE)
        CloseHandle(Raw);
    VirtualFree(Buffer, 0, MEM_RELEASE);
    CloseHandle(File);
    DeleteFileA(Path);
}

static HANDLE CloseTestFile, CloseTestDuplicate;

static DWORD WINAPI CloseTestLocker(PVOID Param)
{
    OVERLAPPED Ov = { 0 };

    Ov.Offset = 100;
    return LockFileEx(CloseTestFile, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &Ov) ? 1 : 2;
}

static DWORD WINAPI CloseTestReader(PVOID Param)
{
    char Byte;
    DWORD Done;

    return ReadFile(CloseTestFile, &Byte, 1, &Done, NULL);
}

static DWORD WINAPI CloseTestCloser(PVOID Param)
{
    return DuplicateHandle((HANDLE)Param, CloseTestDuplicate, NULL, NULL, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
}

/* Crashpad duplicates a client's file handles into its own process and closes
 * them while the client is suspended, possibly inside a synchronous I/O that
 * holds the file object's lock. As on Windows, closing a handle that is not
 * the last one must not wait for that lock, nor disturb the waiting I/O. */
static void test_close_during_synchronous_io(void)
{
    STARTUPINFOW Si = { sizeof(Si) };
    PROCESS_INFORMATION Pi;
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 32], FileName[MAX_PATH];
    HANDLE Other, Locker, Reader, Closer;
    DWORD Code;

    GetTempPathW(ARRAYSIZE(FileName), FileName);
    wcscat(FileName, L"chromeapi_close.bin");
    CloseTestFile = CreateFileW(FileName, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(CloseTestFile != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
    Other = CreateFileW(FileName, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        NULL, OPEN_EXISTING, 0, NULL);
    ok(Other != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
    if (CloseTestFile == INVALID_HANDLE_VALUE || Other == INVALID_HANDLE_VALUE)
        return;
    ok(LockFile(CloseTestFile, 0, 0, 1, 0), "LockFile failed: %lu\n", GetLastError());
    ok(LockFile(Other, 100, 0, 1, 0), "LockFile failed: %lu\n", GetLastError());

    /* The locker waits for the other handle's lock, inside the file object's lock */
    Locker = CreateThread(NULL, 0, CloseTestLocker, NULL, 0, NULL);
    ok_long(WaitForSingleObject(Locker, 300), WAIT_TIMEOUT);
    Reader = CreateThread(NULL, 0, CloseTestReader, NULL, 0, NULL);
    ok_long(WaitForSingleObject(Reader, 300), WAIT_TIMEOUT);
    ok_long(SuspendThread(Locker), 0);

    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    _snwprintf(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" chromepipechild", Path);
    if (CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, CREATE_SUSPENDED, NULL, NULL, &Si, &Pi))
    {
        ok(DuplicateHandle(GetCurrentProcess(), CloseTestFile, Pi.hProcess, &CloseTestDuplicate, 0, FALSE,
                           DUPLICATE_SAME_ACCESS), "DuplicateHandle failed: %lu\n", GetLastError());
        Closer = CreateThread(NULL, 0, CloseTestCloser, Pi.hProcess, 0, NULL);
        ok_long(WaitForSingleObject(Closer, 3000), WAIT_OBJECT_0);
        ok(GetExitCodeThread(Closer, &Code) && Code == TRUE, "The close failed\n");
        CloseHandle(Closer);
        TerminateProcess(Pi.hProcess, 0);
        CloseHandle(Pi.hThread);
        CloseHandle(Pi.hProcess);
    }
    else
    {
        ok(0, "CreateProcess failed: %lu\n", GetLastError());
    }

    /* The waiting lock request is still pending, and is granted once possible */
    ResumeThread(Locker);
    ok_long(WaitForSingleObject(Locker, 300), WAIT_TIMEOUT);
    ok(UnlockFile(Other, 100, 0, 1, 0), "UnlockFile failed: %lu\n", GetLastError());
    ok_long(WaitForSingleObject(Locker, 3000), WAIT_OBJECT_0);
    ok(GetExitCodeThread(Locker, &Code) && Code == 1, "LockFileEx failed\n");
    ok_long(WaitForSingleObject(Reader, 3000), WAIT_OBJECT_0);
    CloseHandle(Locker);
    CloseHandle(Reader);
    CloseHandle(Other);
    CloseHandle(CloseTestFile);
}

/* The sandbox gives each target only the handles it lists in
 * PROC_THREAD_ATTRIBUTE_HANDLE_LIST */
static DWORD HandleListChild(BOOL Inherit, HANDLE *List, SIZE_T ListCount, DWORD *Error)
{
    STARTUPINFOEXW Si = { { sizeof(Si) } };
    PROCESS_INFORMATION Pi;
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 32];
    SIZE_T Size = 0;
    DWORD Code = 0xffffffff;

    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    _snwprintf(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" chromepipechild", Path);
    InitializeProcThreadAttributeList(NULL, 1, 0, &Size);
    Si.lpAttributeList = HeapAlloc(GetProcessHeap(), 0, Size);
    InitializeProcThreadAttributeList(Si.lpAttributeList, 1, 0, &Size);
    ok(UpdateProcThreadAttribute(Si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, List,
                                 ListCount * sizeof(HANDLE), NULL, NULL), "Update failed: %lu\n", GetLastError());
    SetLastError(0xdeadbeef);
    if (CreateProcessW(Path, CommandLine, NULL, NULL, Inherit, EXTENDED_STARTUPINFO_PRESENT, NULL, NULL,
                       &Si.StartupInfo, &Pi))
    {
        *Error = 0;
        WaitForSingleObject(Pi.hProcess, INFINITE);
        GetExitCodeProcess(Pi.hProcess, &Code);
        CloseHandle(Pi.hThread);
        CloseHandle(Pi.hProcess);
    }
    else
    {
        *Error = GetLastError();
    }
    DeleteProcThreadAttributeList(Si.lpAttributeList);
    HeapFree(GetProcessHeap(), 0, Si.lpAttributeList);
    return Code;
}

static void test_handle_list_attribute(void)
{
    HANDLE A, B, C, List[2], Thread;
    WCHAR Handles[128];
    LPPROC_THREAD_ATTRIBUTE_LIST AttributeList;
    SIZE_T Size = 0;
    DWORD Error;

    A = CreateEventW(NULL, TRUE, TRUE, NULL);
    B = CreateEventW(NULL, TRUE, TRUE, NULL);
    C = CreateEventW(NULL, TRUE, TRUE, NULL);
    SetHandleInformation(A, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    SetHandleInformation(B, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    _snwprintf(Handles, ARRAYSIZE(Handles), L"%Ix %Ix %Ix", (ULONG_PTR)A, (ULONG_PTR)B, (ULONG_PTR)C);
    SetEnvironmentVariableW(L"CHROMEAPI_HANDLES", Handles);

    /* Only the listed handles are inherited */
    List[0] = A;
    ok_hex(HandleListChild(TRUE, List, 1, &Error), 1);
    ok_long(Error, 0);
    List[1] = B;
    ok_hex(HandleListChild(TRUE, List, 2, &Error), 3);
    ok_long(Error, 0);
    Thread = OpenThread(SYNCHRONIZE, TRUE, GetCurrentThreadId());
    List[1] = Thread;
    ok_hex(HandleListChild(TRUE, List, 2, &Error), 1);
    ok_long(Error, 0);
    CloseHandle(Thread);

    /* A NULL entry leaves the process without any handle */
    List[0] = NULL;
    List[1] = A;
    ok_hex(HandleListChild(TRUE, List, 2, &Error), 0);
    ok_long(Error, 0);

    /* The list must name distinct inheritable handles, and the process must inherit */
    List[0] = A;
    ok_hex(HandleListChild(FALSE, List, 1, &Error), 0xffffffff);
    ok_long(Error, ERROR_INVALID_PARAMETER);
    List[0] = C;
    ok_hex(HandleListChild(TRUE, List, 1, &Error), 0xffffffff);
    ok_long(Error, ERROR_INVALID_PARAMETER);
    List[0] = A;
    List[1] = A;
    ok_hex(HandleListChild(TRUE, List, 2, &Error), 0xffffffff);
    ok_long(Error, ERROR_INVALID_PARAMETER);
    List[1] = (HANDLE)(ULONG_PTR)0x1234;
    ok_hex(HandleListChild(TRUE, List, 2, &Error), 0xffffffff);
    ok_long(Error, ERROR_INVALID_PARAMETER);
    List[1] = GetCurrentProcess();
    ok_hex(HandleListChild(TRUE, List, 2, &Error), 0xffffffff);
    ok_long(Error, ERROR_INVALID_PARAMETER);

    /* An empty list is refused */
    InitializeProcThreadAttributeList(NULL, 1, 0, &Size);
    AttributeList = HeapAlloc(GetProcessHeap(), 0, Size);
    InitializeProcThreadAttributeList(AttributeList, 1, 0, &Size);
    SetLastError(0xdeadbeef);
    ok(!UpdateProcThreadAttribute(AttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, List, 0, NULL, NULL),
       "An empty list was accepted\n");
    ok_long(GetLastError(), ERROR_BAD_LENGTH);
    DeleteProcThreadAttributeList(AttributeList);
    HeapFree(GetProcessHeap(), 0, AttributeList);

    /* Without a list, every inheritable handle is inherited */
    {
        STARTUPINFOW Si = { sizeof(Si) };
        PROCESS_INFORMATION Pi;
        WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 32];
        DWORD Code = 0;

        GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
        _snwprintf(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" chromepipechild", Path);
        ok(CreateProcessW(Path, CommandLine, NULL, NULL, TRUE, 0, NULL, NULL, &Si, &Pi), "CreateProcess failed: %lu\n", GetLastError());
        WaitForSingleObject(Pi.hProcess, INFINITE);
        GetExitCodeProcess(Pi.hProcess, &Code);
        ok_hex(Code, 3);
        CloseHandle(Pi.hThread);
        CloseHandle(Pi.hProcess);
    }

    SetEnvironmentVariableW(L"CHROMEAPI_HANDLES", NULL);
    CloseHandle(A);
    CloseHandle(B);
    CloseHandle(C);
}

/* The sandbox starts its targets with PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY */
static BOOL MitigationChild(DWORD64 Policy, DWORD64 Policy2, PROCESS_INFORMATION *Pi)
{
    STARTUPINFOEXW Si = { { sizeof(Si) } };
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 32];
    DWORD64 Value[2];
    SIZE_T Size = 0;
    BOOL Ok;

    Value[0] = Policy;
    Value[1] = Policy2;
    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    _snwprintf(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" chromepipechild", Path);
    InitializeProcThreadAttributeList(NULL, 1, 0, &Size);
    Si.lpAttributeList = HeapAlloc(GetProcessHeap(), 0, Size);
    InitializeProcThreadAttributeList(Si.lpAttributeList, 1, 0, &Size);
    ok(UpdateProcThreadAttribute(Si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, Value,
                                 Policy2 ? sizeof(Value) : sizeof(Value[0]), NULL, NULL),
       "Update failed: %lu\n", GetLastError());
    SetLastError(0xdeadbeef);
    Ok = CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                        NULL, NULL, &Si.StartupInfo, Pi);
    DeleteProcThreadAttributeList(Si.lpAttributeList);
    HeapFree(GetProcessHeap(), 0, Si.lpAttributeList);
    return Ok;
}

static void test_mitigation_policy_attribute(void)
{
    static const struct
    {
        DWORD64 Policy;
        PROCESS_MITIGATION_POLICY Queried;
        DWORD Flags;
    } Tests[] =
    {
        { PROCESS_CREATION_MITIGATION_POLICY_STRICT_HANDLE_CHECKS_ALWAYS_ON, ProcessStrictHandleCheckPolicy, 3 },
        { PROCESS_CREATION_MITIGATION_POLICY_WIN32K_SYSTEM_CALL_DISABLE_ALWAYS_ON, ProcessSystemCallDisablePolicy, 1 },
        { PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON, ProcessExtensionPointDisablePolicy, 1 },
        { PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_ALWAYS_ON, ProcessDynamicCodePolicy, 1 },
        { PROCESS_CREATION_MITIGATION_POLICY_FONT_DISABLE_ALWAYS_ON, ProcessFontDisablePolicy, 1 },
        { PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON |
          PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON |
          PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_PREFER_SYSTEM32_ALWAYS_ON, ProcessImageLoadPolicy, 7 },
        { PROCESS_CREATION_MITIGATION_POLICY_BOTTOM_UP_ASLR_ALWAYS_ON |
          PROCESS_CREATION_MITIGATION_POLICY_HIGH_ENTROPY_ASLR_ALWAYS_ON |
          PROCESS_CREATION_MITIGATION_POLICY_FORCE_RELOCATE_IMAGES_ALWAYS_ON_REQ_RELOCS, ProcessASLRPolicy, 0xF },
    };
    static const DWORD64 Invalid[][2] =
    {
        { 0x10, 0 }, { 0x400, 0 }, { 0x4000000000000000ULL, 0 }, { 0, 0x1 }, { 0, 0x40 }, { 0, 0x0400000000000000ULL },
    };
    PROCESS_INFORMATION Pi;
    DWORD Flags, i;

    for (i = 0; i < ARRAYSIZE(Tests); i++)
    {
        if (!MitigationChild(Tests[i].Policy, 0, &Pi))
        {
            ok(0, "%lu: CreateProcess failed: %lu\n", i, GetLastError());
            continue;
        }
        Flags = 0;
        ok(GetProcessMitigationPolicy(Pi.hProcess, Tests[i].Queried, &Flags, sizeof(Flags)),
           "%lu: GetProcessMitigationPolicy failed: %lu\n", i, GetLastError());
        ok(Flags == Tests[i].Flags, "%lu: flags %lx, not %lx\n", i, Flags, Tests[i].Flags);
        TerminateProcess(Pi.hProcess, 0);
        CloseHandle(Pi.hThread);
        CloseHandle(Pi.hProcess);
    }

    /* Options Windows defines but doesn't report are accepted */
    ok(MitigationChild(PROCESS_CREATION_MITIGATION_POLICY_DEP_ENABLE | PROCESS_CREATION_MITIGATION_POLICY_SEHOP_ENABLE |
                       PROCESS_CREATION_MITIGATION_POLICY_HEAP_TERMINATE_ALWAYS_ON,
                       PROCESS_CREATION_MITIGATION_POLICY2_RESTRICT_INDIRECT_BRANCH_PREDICTION_ALWAYS_ON, &Pi),
       "CreateProcess failed: %lu\n", GetLastError());
    TerminateProcess(Pi.hProcess, 0);
    CloseHandle(Pi.hThread);
    CloseHandle(Pi.hProcess);

    /* Others fail creation */
    for (i = 0; i < ARRAYSIZE(Invalid); i++)
    {
        ok(!MitigationChild(Invalid[i][0], Invalid[i][1], &Pi), "%lu: CreateProcess succeeded\n", i);
        ok(GetLastError() == ERROR_INVALID_PARAMETER, "%lu: error %lu\n", i, GetLastError());
    }
}

/* An interrupt's DPC runs when the interrupt ends, not on the next clock
 * tick: a disk read the device answers from its cache takes well under a
 * tick (15.6 ms) */
static void test_disk_read_latency(void)
{
    HANDLE Disk;
    PVOID Buffer;
    LARGE_INTEGER Frequency, Start, End, Offset;
    DWORD Done, i;
    double Average;

    Disk = CreateFileW(L"\\\\.\\PhysicalDrive0", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
    if (Disk == INVALID_HANDLE_VALUE)
    {
        skip("Cannot open the disk: %lu\n", GetLastError());
        return;
    }
    Buffer = VirtualAlloc(NULL, 4096, MEM_COMMIT, PAGE_READWRITE);
    QueryPerformanceFrequency(&Frequency);
    Offset.QuadPart = 0;
    ok(SetFilePointerEx(Disk, Offset, NULL, FILE_BEGIN), "SetFilePointerEx failed: %lu\n", GetLastError());
    ok(ReadFile(Disk, Buffer, 4096, &Done, NULL), "ReadFile failed: %lu\n", GetLastError());
    QueryPerformanceCounter(&Start);
    for (i = 0; i < 50; i++)
    {
        SetFilePointerEx(Disk, Offset, NULL, FILE_BEGIN);
        if (!ReadFile(Disk, Buffer, 4096, &Done, NULL))
            break;
    }
    QueryPerformanceCounter(&End);
    ok_long(i, 50);
    Average = (End.QuadPart - Start.QuadPart) * 1000.0 / Frequency.QuadPart / 50;
    ok(Average < 5.0, "A disk read took %.2f ms on average\n", Average);
    trace("A disk read took %.2f ms on average\n", Average);
    VirtualFree(Buffer, 0, MEM_RELEASE);
    CloseHandle(Disk);
}

/* Chromium prefetches the mapped files it is about to read with
 * PrefetchVirtualMemory (NtSetInformationVirtualMemory) */
static void test_prefetch_virtual_memory(void)
{
    LONG (NTAPI *pNtSetInformationVirtualMemory)(HANDLE, ULONG, ULONG_PTR, PVOID, PVOID, ULONG);
    BOOL (WINAPI *pPrefetchVirtualMemory)(HANDLE, ULONG_PTR, PVOID, ULONG);
    struct { PVOID VirtualAddress; SIZE_T NumberOfBytes; } Ranges[2], Range;
    WCHAR Path[MAX_PATH];
    HANDLE File, Mapping, Process;
    PBYTE View;
    ULONG Flags = 0, i, Sum = 0;

    pPrefetchVirtualMemory = (void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "PrefetchVirtualMemory");
    pNtSetInformationVirtualMemory = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetInformationVirtualMemory");
    ok(pPrefetchVirtualMemory != NULL, "No PrefetchVirtualMemory\n");
    ok(pNtSetInformationVirtualMemory != NULL, "No NtSetInformationVirtualMemory\n");
    if (!pPrefetchVirtualMemory || !pNtSetInformationVirtualMemory)
        return;

    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    Mapping = CreateFileMappingW(File, NULL, PAGE_READONLY, 0, 0, NULL);
    View = MapViewOfFile(Mapping, FILE_MAP_READ, 0, 0, 0);
    ok(View != NULL, "MapViewOfFile failed: %lu\n", GetLastError());
    if (!View)
        return;
    Ranges[0].VirtualAddress = View;
    Ranges[0].NumberOfBytes = 8192;
    Ranges[1].VirtualAddress = GetModuleHandleW(NULL);
    Ranges[1].NumberOfBytes = 4096;

    /* File views and images are brought in; the pages read as before */
    ok(pPrefetchVirtualMemory(GetCurrentProcess(), 2, Ranges, 0), "Prefetch failed: %lu\n", GetLastError());
    ok(View[0] == 'M' && View[1] == 'Z', "Wrong data in the view\n");
    for (i = 0; i < 8192; i++)
        Sum += View[i];
    ok(Sum != 0, "The view reads as zero\n");
    ok(pPrefetchVirtualMemory(GetCurrentProcess(), 1, Ranges, 1), "Prefetch with flag 1 failed: %lu\n", GetLastError());

    /* Ranges with nothing to bring in are accepted */
    Range.VirtualAddress = (PVOID)0x10000;
    Range.NumberOfBytes = 4096;
    ok(pPrefetchVirtualMemory(GetCurrentProcess(), 1, &Range, 0), "Prefetch of free memory failed: %lu\n", GetLastError());
    Range.VirtualAddress = VirtualAlloc(NULL, 65536, MEM_COMMIT, PAGE_READWRITE);
    Range.NumberOfBytes = 65536;
    ok(pPrefetchVirtualMemory(GetCurrentProcess(), 1, &Range, 0), "Prefetch of private memory failed: %lu\n", GetLastError());
    VirtualFree(Range.VirtualAddress, 0, MEM_RELEASE);

    /* Invalid ranges, flags and handles */
    SetLastError(0xdeadbeef);
    ok(!pPrefetchVirtualMemory(GetCurrentProcess(), 0, Ranges, 0), "Prefetch of no range succeeded\n");
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);
    SetLastError(0xdeadbeef);
    ok(!pPrefetchVirtualMemory(GetCurrentProcess(), 1, NULL, 0), "Prefetch of NULL ranges succeeded\n");
    ok_long(GetLastError(), ERROR_NOACCESS);
    Range.VirtualAddress = View;
    Range.NumberOfBytes = 0;
    SetLastError(0xdeadbeef);
    ok(!pPrefetchVirtualMemory(GetCurrentProcess(), 1, &Range, 0), "Prefetch of 0 bytes succeeded\n");
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);
    Range.VirtualAddress = (PVOID)(ULONG_PTR)0xFFFF800000000000ULL;
    Range.NumberOfBytes = 4096;
    SetLastError(0xdeadbeef);
    ok(!pPrefetchVirtualMemory(GetCurrentProcess(), 1, &Range, 0), "Prefetch of kernel memory succeeded\n");
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);
    SetLastError(0xdeadbeef);
    ok(!pPrefetchVirtualMemory(GetCurrentProcess(), 1, Ranges, 2), "Prefetch with flag 2 succeeded\n");
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);
    SetLastError(0xdeadbeef);
    ok(!pPrefetchVirtualMemory(NULL, 1, Ranges, 0), "Prefetch with no process succeeded\n");
    ok_long(GetLastError(), ERROR_INVALID_HANDLE);
    Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION, FALSE, GetCurrentProcessId());
    SetLastError(0xdeadbeef);
    ok(!pPrefetchVirtualMemory(Process, 1, Ranges, 0), "Prefetch without PROCESS_VM_OPERATION succeeded\n");
    ok_long(GetLastError(), ERROR_ACCESS_DENIED);
    CloseHandle(Process);
    Process = OpenProcess(PROCESS_VM_OPERATION, FALSE, GetCurrentProcessId());
    ok(pPrefetchVirtualMemory(Process, 1, Ranges, 0), "Prefetch with PROCESS_VM_OPERATION failed: %lu\n", GetLastError());
    CloseHandle(Process);

    /* The native call takes one ULONG of flags for the prefetch class only */
    ok_hex(pNtSetInformationVirtualMemory(GetCurrentProcess(), 0, 1, Ranges, &Flags, sizeof(Flags)), 0);
    ok_hex(pNtSetInformationVirtualMemory(GetCurrentProcess(), 99, 1, Ranges, &Flags, sizeof(Flags)), 0xC00000F0);
    ok_hex(pNtSetInformationVirtualMemory(GetCurrentProcess(), 0, 0, Ranges, &Flags, sizeof(Flags)), 0xC00000F1);
    ok_hex(pNtSetInformationVirtualMemory(GetCurrentProcess(), 0, 1, Ranges, NULL, sizeof(Flags)), 0xC00000F3);
    ok_hex(pNtSetInformationVirtualMemory(GetCurrentProcess(), 0, 1, Ranges, &Flags, 8), 0xC00000F4);
    ok_hex(pNtSetInformationVirtualMemory(GetCurrentProcess(), 0, 1, Ranges, &Flags, 0), 0xC00000F4);

    UnmapViewOfFile(View);
    CloseHandle(Mapping);
    CloseHandle(File);
}

/* A fault in a mapped data file reads ahead, but never past the valid data:
 * what lies beyond reads as zero, and data written through the cache later
 * shows in the view */
static void test_mapped_file_read_ahead(void)
{
    WCHAR Path[MAX_PATH];
    HANDLE File, Mapping;
    PBYTE View, Buffer;
    DWORD Done, i;
    BOOL Same;

    GetTempPathW(ARRAYSIZE(Path), Path);
    wcscat(Path, L"chromeapi_readahead.bin");
    File = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;
    Buffer = HeapAlloc(GetProcessHeap(), 0, 65536);
    memset(Buffer, 0x11, 8192);
    ok(WriteFile(File, Buffer, 8192, &Done, NULL) && Done == 8192, "WriteFile failed: %lu\n", GetLastError());

    /* The section makes the file 256K long; only its first 8K hold data */
    Mapping = CreateFileMappingW(File, NULL, PAGE_READWRITE, 0, 262144, NULL);
    ok(Mapping != NULL, "CreateFileMapping failed: %lu\n", GetLastError());
    View = MapViewOfFile(Mapping, FILE_MAP_READ, 0, 0, 0);
    ok(View != NULL, "MapViewOfFile failed: %lu\n", GetLastError());
    if (!View)
        goto Cleanup;

    ok(View[0] == 0x11 && View[8191] == 0x11, "Wrong data %x %x\n", View[0], View[8191]);
    for (i = 8192, Same = TRUE; i < 65536; i++)
        Same &= (View[i] == 0);
    ok(Same, "The view isn't zero past the data\n");

    /* Data written through the cache past the old end shows in the view */
    memset(Buffer, 0x22, 4096);
    SetFilePointer(File, 12288, NULL, FILE_BEGIN);
    ok(WriteFile(File, Buffer, 4096, &Done, NULL) && Done == 4096, "WriteFile failed: %lu\n", GetLastError());
    for (i = 12288, Same = TRUE; i < 16384; i++)
        Same &= (View[i] == 0x22);
    ok(Same, "The view doesn't show the written data\n");
    for (i = 8192, Same = TRUE; i < 12288; i++)
        Same &= (View[i] == 0);
    ok(Same, "The view isn't zero before the written data\n");
    for (i = 16384, Same = TRUE; i < 262144; i++)
        Same &= (View[i] == 0);
    ok(Same, "The view isn't zero after the written data\n");

    /* Data written far past the faulted pages, too */
    memset(Buffer, 0x33, 65536);
    SetFilePointer(File, 131072, NULL, FILE_BEGIN);
    ok(WriteFile(File, Buffer, 65536, &Done, NULL) && Done == 65536, "WriteFile failed: %lu\n", GetLastError());
    for (i = 131072, Same = TRUE; i < 196608; i++)
        Same &= (View[i] == 0x33);
    ok(Same, "The view doesn't show the data written far ahead\n");

    /* And the file reads as the view does */
    SetFilePointer(File, 8192, NULL, FILE_BEGIN);
    ok(ReadFile(File, Buffer, 8192, &Done, NULL) && Done == 8192, "ReadFile failed: %lu\n", GetLastError());
    ok(Buffer[0] == 0 && Buffer[4095] == 0 && Buffer[4096] == 0x22 && Buffer[8191] == 0x22,
       "Wrong file data %x %x %x %x\n", Buffer[0], Buffer[4095], Buffer[4096], Buffer[8191]);

    UnmapViewOfFile(View);
Cleanup:
    CloseHandle(Mapping);
    CloseHandle(File);
    HeapFree(GetProcessHeap(), 0, Buffer);
}

/* The sandbox puts its targets in their job with PROC_THREAD_ATTRIBUTE_JOB_LIST:
 * the process is in the job before any of its code runs */
static void test_job_list_attribute(void)
{
    STARTUPINFOEXW Si = { { sizeof(Si) } };
    PROCESS_INFORMATION Pi;
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 32];
    HANDLE Job;
    SIZE_T Size = 0;
    BOOL InJob;

    Job = CreateJobObjectW(NULL, NULL);
    ok(Job != NULL, "CreateJobObject failed: %lu\n", GetLastError());
    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    _snwprintf(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" chromepipechild", Path);

    InitializeProcThreadAttributeList(NULL, 1, 0, &Size);
    Si.lpAttributeList = HeapAlloc(GetProcessHeap(), 0, Size);
    ok(InitializeProcThreadAttributeList(Si.lpAttributeList, 1, 0, &Size), "Initialize failed: %lu\n", GetLastError());
    ok(UpdateProcThreadAttribute(Si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &Job, sizeof(Job), NULL, NULL),
       "Update failed: %lu\n", GetLastError());
    if (CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                       NULL, NULL, &Si.StartupInfo, &Pi))
    {
        InJob = FALSE;
        ok(IsProcessInJob(Pi.hProcess, Job, &InJob), "IsProcessInJob failed: %lu\n", GetLastError());
        ok(InJob, "The process is not in the job\n");
        TerminateProcess(Pi.hProcess, 0);
        CloseHandle(Pi.hThread);
        CloseHandle(Pi.hProcess);
    }
    else
    {
        ok(0, "CreateProcess failed: %lu\n", GetLastError());
    }

    /* Without the attribute the process is in no job */
    if (CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, CREATE_SUSPENDED, NULL, NULL, &Si.StartupInfo, &Pi))
    {
        InJob = TRUE;
        ok(IsProcessInJob(Pi.hProcess, Job, &InJob), "IsProcessInJob failed: %lu\n", GetLastError());
        ok(!InJob, "The process is in the job\n");
        TerminateProcess(Pi.hProcess, 0);
        CloseHandle(Pi.hThread);
        CloseHandle(Pi.hProcess);
    }
    DeleteProcThreadAttributeList(Si.lpAttributeList);
    HeapFree(GetProcessHeap(), 0, Si.lpAttributeList);
    CloseHandle(Job);
}

/* Chromium's media router maps interface GUIDs to MAC addresses with
 * GetIfTable2: the table must be returned, one row per interface */
static void test_if_table2(void)
{
    PMIB_IF_TABLE2 Table = NULL;
    PMIB_IFTABLE OldTable;
    MIB_IF_ROW2 Row;
    ULONG Size = 0, i;
    NET_IFINDEX Index;
    BOOL Loopback = FALSE;

    ok_long(GetIfTable2(&Table), NO_ERROR);
    ok(Table != NULL, "No table\n");
    if (!Table)
        return;
    ok_long(GetIfTable(NULL, &Size, FALSE), ERROR_INSUFFICIENT_BUFFER);
    OldTable = HeapAlloc(GetProcessHeap(), 0, Size);
    ok_long(GetIfTable(OldTable, &Size, FALSE), NO_ERROR);
    ok_long(Table->NumEntries, OldTable->dwNumEntries);
    for (i = 0; i < Table->NumEntries; i++)
    {
        ok(Table->Table[i].InterfaceLuid.Value != 0, "Row %lu has no LUID\n", i);
        Index = 0;
        ok_long(ConvertInterfaceLuidToIndex(&Table->Table[i].InterfaceLuid, &Index), NO_ERROR);
        ok_long(Index, Table->Table[i].InterfaceIndex);
        if (Table->Table[i].Type == IF_TYPE_SOFTWARE_LOOPBACK)
            Loopback = TRUE;
        else
            ok(Table->Table[i].PhysicalAddressLength != 0, "Row %lu has no MAC address\n", i);
    }
    ok(Loopback, "No loopback interface\n");

    /* One row, by index */
    ZeroMemory(&Row, sizeof(Row));
    Row.InterfaceLuid = Table->Table[0].InterfaceLuid;
    ok_long(GetIfEntry2(&Row), NO_ERROR);
    ok_long(Row.InterfaceIndex, Table->Table[0].InterfaceIndex);
    if (Table->Table[0].InterfaceIndex != 0)
    {
        ZeroMemory(&Row, sizeof(Row));
        Row.InterfaceIndex = Table->Table[0].InterfaceIndex;
        ok_long(GetIfEntry2(&Row), NO_ERROR);
        ok(Row.InterfaceLuid.Value == Table->Table[0].InterfaceLuid.Value, "Wrong row\n");
    }
    trace("First interface: index %lu, type %lu, %S\n", Table->Table[0].InterfaceIndex,
          Table->Table[0].Type, Table->Table[0].Alias);
    ZeroMemory(&Row, sizeof(Row));
    Row.InterfaceIndex = 0xfffffff0;
    ok_long(GetIfEntry2(&Row), ERROR_FILE_NOT_FOUND);
    ok_long(GetIfTable2(NULL), ERROR_INVALID_PARAMETER);

    HeapFree(GetProcessHeap(), 0, OldTable);
    FreeMibTable(Table);
}

/* Chromium asks which programs handle http and its files at startup */
static void test_association_registration(void)
{
    HRESULT (WINAPI *pSHCreateAssociationRegistration)(REFIID, void **);
    IApplicationAssociationRegistration *Registration = NULL;
    LPWSTR Association;
    HRESULT hr;

    pSHCreateAssociationRegistration = (void *)GetProcAddress(LoadLibraryW(L"shell32.dll"),
                                                              "SHCreateAssociationRegistration");
    ok(pSHCreateAssociationRegistration != NULL, "No SHCreateAssociationRegistration\n");
    if (!pSHCreateAssociationRegistration)
        return;
    hr = pSHCreateAssociationRegistration(&IID_IApplicationAssociationRegistration, (void **)&Registration);
    ok_hex(hr, S_OK);
    if (FAILED(hr))
        return;

    Association = NULL;
    hr = IApplicationAssociationRegistration_QueryCurrentDefault(Registration, L".txt", AT_FILEEXTENSION,
                                                                 AL_EFFECTIVE, &Association);
    ok_hex(hr, S_OK);
    ok(Association && Association[0], "No association for .txt\n");
    CoTaskMemFree(Association);

    Association = (LPWSTR)0xdeadbeef;
    hr = IApplicationAssociationRegistration_QueryCurrentDefault(Registration, L"http", AT_URLPROTOCOL,
                                                                 AL_EFFECTIVE, &Association);
    ok(hr == S_OK || hr == HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION), "hr %lx\n", hr);
    if (hr == S_OK)
        CoTaskMemFree(Association);
    else
        ok(Association == NULL, "Association %p\n", Association);

    hr = IApplicationAssociationRegistration_QueryCurrentDefault(Registration, L"txt", AT_FILEEXTENSION,
                                                                 AL_EFFECTIVE, &Association);
    ok_hex(hr, E_INVALIDARG);
    ok_long(IApplicationAssociationRegistration_Release(Registration), 0);
}

/* The sandbox writes into a suspended target's PEB, and sets the protection it
 * already has */
static void test_protect_peb(void)
{
    struct
    {
        LONG ExitStatus;
        PVOID PebBaseAddress;
        ULONG_PTR Reserved[4];
    } Basic;
    struct
    {
        LONG ExitStatus;
        PVOID TebBaseAddress;
        ULONG_PTR Reserved[4];
    } ThreadBasic;
    LONG (NTAPI *pNtQueryInformationProcess)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    LONG (NTAPI *pNtQueryInformationThread)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    STARTUPINFOW Si = { sizeof(Si) };
    PROCESS_INFORMATION Pi;
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 32];
    static const DWORD Others[] = { PAGE_READONLY, PAGE_EXECUTE_READWRITE, PAGE_WRITECOPY, PAGE_NOACCESS };
    static const DWORD Allocated[] = { PAGE_READONLY, PAGE_NOACCESS, PAGE_EXECUTE_READ };
    MEMORY_BASIC_INFORMATION Info;
    char Bytes[8] = { 0 };
    SIZE_T Done;
    PVOID Addresses[2];
    DWORD Old, i, j;
    LONG Status;

    pNtQueryInformationProcess = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
    pNtQueryInformationThread = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    _snwprintf(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" chromepipechild", Path);
    if (!CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, CREATE_SUSPENDED, NULL, NULL, &Si, &Pi))
    {
        ok(0, "CreateProcess failed: %lu\n", GetLastError());
        return;
    }
    Status = pNtQueryInformationProcess(Pi.hProcess, 0 /* ProcessBasicInformation */, &Basic, sizeof(Basic), NULL);
    ok_hex(Status, 0);
    Status = pNtQueryInformationThread(Pi.hThread, 0 /* ThreadBasicInformation */, &ThreadBasic, sizeof(ThreadBasic), NULL);
    ok_hex(Status, 0);
    Addresses[0] = Basic.PebBaseAddress;
    Addresses[1] = ThreadBasic.TebBaseAddress;
    /* It writes there, which needs no change of protection */
    for (i = 0; i < ARRAYSIZE(Addresses); i++)
    {
        ok(ReadProcessMemory(Pi.hProcess, Addresses[i], Bytes, sizeof(Bytes), NULL), "Read failed: %lu\n", GetLastError());
        Done = 0;
        ok(WriteProcessMemory(Pi.hProcess, Addresses[i], Bytes, sizeof(Bytes), &Done),
           "WriteProcessMemory(%p) failed: %lu\n", Addresses[i], GetLastError());
        ok_size_t(Done, sizeof(Bytes));
        ok(VirtualQueryEx(Pi.hProcess, Addresses[i], &Info, sizeof(Info)) && Info.Protect == PAGE_READWRITE,
           "Protection %lx\n", Info.Protect);
    }
    for (i = 0; i < ARRAYSIZE(Allocated); i++)
    {
        PVOID Memory = VirtualAllocEx(Pi.hProcess, NULL, 4096, MEM_COMMIT, Allocated[i]);

        ok(Memory != NULL, "VirtualAllocEx failed: %lu\n", GetLastError());
        SetLastError(0xdeadbeef);
        Done = 0;
        if (Allocated[i] == PAGE_EXECUTE_READ)
        {
            ok(WriteProcessMemory(Pi.hProcess, Memory, Bytes, sizeof(Bytes), &Done), "WriteProcessMemory failed: %lu\n", GetLastError());
            ok_size_t(Done, sizeof(Bytes));
        }
        else
        {
            ok_long(WriteProcessMemory(Pi.hProcess, Memory, Bytes, sizeof(Bytes), &Done), FALSE);
            ok_long(GetLastError(), ERROR_NOACCESS);
        }
        ok(VirtualQueryEx(Pi.hProcess, Memory, &Info, sizeof(Info)) && Info.Protect == Allocated[i],
           "Protection %lx, not %lx\n", Info.Protect, Allocated[i]);
    }

    for (i = 0; i < ARRAYSIZE(Addresses); i++)
    {
        Old = 0;
        ok(VirtualProtectEx(Pi.hProcess, Addresses[i], 1, PAGE_READWRITE, &Old),
           "VirtualProtectEx(%p) failed: %lu\n", Addresses[i], GetLastError());
        ok_long(Old, PAGE_READWRITE);
        for (j = 0; j < ARRAYSIZE(Others); j++)
        {
            SetLastError(0xdeadbeef);
            ok(!VirtualProtectEx(Pi.hProcess, Addresses[i], 1, Others[j], &Old),
               "VirtualProtectEx(%p, %lx) succeeded\n", Addresses[i], Others[j]);
            ok_long(GetLastError(), ERROR_INVALID_PARAMETER);
        }
    }
    TerminateProcess(Pi.hProcess, 0);
    CloseHandle(Pi.hThread);
    CloseHandle(Pi.hProcess);
}

/* Chromium's sampling profiler unwinds a copy of a thread's stack, so a frame
 * can have saved an XMM register at an address that is not 16 aligned */
#ifdef _M_AMD64
/* Unwinding a frame that saved an XMM register at an address that is not 16 aligned */
static void test_unwind_unaligned_xmm(void)
{
    BYTE *Base;
    RUNTIME_FUNCTION *Function;
    BYTE *Info;
    CONTEXT Context;
    PVOID HandlerData;
    ULONG64 EstablisherFrame;
    ULONG Offset = 0x28, i;

    Base = VirtualAlloc(NULL, 0x2000, MEM_COMMIT, PAGE_READWRITE);
    ok(Base != NULL, "VirtualAlloc failed: %lu\n", GetLastError());
    if (!Base)
        return;
    memset(Base + 0x100, 0xCC, 0x100);
    Function = (RUNTIME_FUNCTION *)(Base + 0x40);
    Function->BeginAddress = 0x100;
    Function->EndAddress = 0x200;
    Function->UnwindData = 0x60;
    Info = Base + 0x60;
    Info[0] = 1;            /* Version 1, no flags */
    Info[1] = 0x10;         /* SizeOfProlog */
    Info[2] = 3;            /* CountOfCodes */
    Info[3] = 0;            /* No frame register */
    Info[4] = 0x10;         /* CodeOffset */
    Info[5] = 9 | (6 << 4); /* UWOP_SAVE_XMM128_FAR, xmm6 */
    memcpy(Info + 6, &Offset, sizeof(Offset));

    *(ULONG64 *)(Base + 0x1000) = 0x1234;
    for (i = 0; i < 16; i++)
        Base[0x1000 + Offset + i] = (BYTE)(0xA0 + i);

    memset(&Context, 0, sizeof(Context));
    Context.Rip = (ULONG64)Base + 0x150;
    Context.Rsp = (ULONG64)Base + 0x1000;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, (ULONG64)Base, Context.Rip, Function, &Context,
                     &HandlerData, &EstablisherFrame, NULL);
    ok(!memcmp(&Context.Xmm6, Base + 0x1000 + Offset, 16), "Xmm6 not restored\n");
    ok(Context.Rip == 0x1234, "Rip %I64x\n", Context.Rip);
    ok(Context.Rsp == (ULONG64)Base + 0x1008, "Rsp %I64x\n", Context.Rsp);
    VirtualFree(Base, 0, MEM_RELEASE);
}
#endif

/* base::FileEnumerator, which leveldb lists its directories with, asks for
 * large fetches */
static void test_find_large_fetch(void)
{
    WCHAR Directory[MAX_PATH], Pattern[MAX_PATH];
    WIN32_FIND_DATAW Data;
    HANDLE Find;
    BOOL SawDot = FALSE;

    GetTempPathW(ARRAYSIZE(Directory), Directory);
    wcscat(Directory, L"chromeapi_find");
    RemoveDirectoryW(Directory);
    ok(CreateDirectoryW(Directory, NULL), "CreateDirectory failed: %lu\n", GetLastError());
    _snwprintf(Pattern, ARRAYSIZE(Pattern), L"%s\\*", Directory);

    Find = FindFirstFileExW(Pattern, FindExInfoBasic, &Data, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    ok(Find != INVALID_HANDLE_VALUE, "FindFirstFileEx failed: %lu\n", GetLastError());
    if (Find != INVALID_HANDLE_VALUE)
    {
        do
            SawDot |= !wcscmp(Data.cFileName, L".");
        while (FindNextFileW(Find, &Data));
        ok_long(GetLastError(), ERROR_NO_MORE_FILES);
        FindClose(Find);
    }
    ok(SawDot, "No . entry\n");

    Find = FindFirstFileExW(Pattern, FindExInfoStandard, &Data, FindExSearchNameMatch, NULL,
                            FIND_FIRST_EX_CASE_SENSITIVE | FIND_FIRST_EX_LARGE_FETCH | 4 /* ON_DISK_ENTRIES_ONLY */);
    ok(Find != INVALID_HANDLE_VALUE, "FindFirstFileEx failed: %lu\n", GetLastError());
    if (Find != INVALID_HANDLE_VALUE)
        FindClose(Find);

    SetLastError(0xdeadbeef);
    Find = FindFirstFileExW(Pattern, FindExInfoBasic, &Data, FindExSearchNameMatch, NULL, 8);
    ok(Find == INVALID_HANDLE_VALUE, "FindFirstFileEx accepted an unknown flag\n");
    ok_long(GetLastError(), ERROR_INVALID_PARAMETER);
    if (Find != INVALID_HANDLE_VALUE)
        FindClose(Find);
    RemoveDirectoryW(Directory);
}

START_TEST(chromeapi)
{
    test_mapped_file_read_ahead();
    test_prefetch_virtual_memory();
    test_disk_read_latency();
    test_mitigation_policy_attribute();
    test_handle_list_attribute();
#ifdef _M_AMD64
    test_unwind_unaligned_xmm();
#endif
    test_protect_peb();
    test_find_large_fetch();
    test_close_during_synchronous_io();
    test_association_registration();
    test_if_table2();
    test_job_list_attribute();
    test_flush_scattered_writes();
    test_time_get_time();
    test_dib_on_section();
    test_mojo_pipe_child();
    test_unregister_wait();
    test_kernel32_version();
    test_unload_event_trace();
    test_mojo_pipe();
    test_section_handles();
    test_compare_and_time();
    test_shell_integration();
    test_process_information();
    test_discard_memory();
    test_packages();
    test_getaddrinfoex();
    test_build_security_descriptor();
}

#else /* DLL_EXPORT_VERSION < 0xA00 */

START_TEST(chromepipechild)
{
}

START_TEST(chromeapi)
{
    skip("The APIs Chromium relies on require the NT 10 exports\n");
}

#endif /* DLL_EXPORT_VERSION >= 0xA00 */
