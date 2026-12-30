/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for NtCreateUserProcess
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#define CHILD_EXIT_CODE 0x1234

typedef NTSTATUS (NTAPI *FN_NtCreateUserProcess)(PHANDLE, PHANDLE, ACCESS_MASK, ACCESS_MASK,
                                                 POBJECT_ATTRIBUTES, POBJECT_ATTRIBUTES, ULONG, ULONG,
                                                 PRTL_USER_PROCESS_PARAMETERS, PPS_CREATE_INFO,
                                                 PPS_ATTRIBUTE_LIST);

static FN_NtCreateUserProcess pNtCreateUserProcess;
static UNICODE_STRING ImagePath;
/* One more attribute for the next child */
static PS_ATTRIBUTE Extra;

typedef struct _ATTRIBUTE_BUFFER
{
    PS_ATTRIBUTE_LIST List;
    PS_ATTRIBUTE More[4];
} ATTRIBUTE_BUFFER;

static
NTSTATUS
CreateSelf(
    _In_opt_ PRTL_USER_PROCESS_PARAMETERS Params,
    _Out_ PHANDLE Process,
    _Out_ PHANDLE Thread,
    _Out_opt_ PCLIENT_ID ClientId,
    _Out_opt_ PTEB *Teb,
    _Out_opt_ PSECTION_IMAGE_INFORMATION ImageInfo)
{
    ATTRIBUTE_BUFFER Buffer;
    PPS_ATTRIBUTE Attribute = Buffer.List.Attributes;
    PS_CREATE_INFO CreateInfo;
    NTSTATUS Status;

    RtlZeroMemory(&Buffer, sizeof(Buffer));
    Attribute->Attribute = PS_ATTRIBUTE_IMAGE_NAME;
    Attribute->Size = ImagePath.Length;
    Attribute->ValuePtr = ImagePath.Buffer;
    Attribute++;
    if (ClientId)
    {
        Attribute->Attribute = PS_ATTRIBUTE_CLIENT_ID;
        Attribute->Size = sizeof(*ClientId);
        Attribute->ValuePtr = ClientId;
        Attribute++;
    }
    if (Teb)
    {
        Attribute->Attribute = PS_ATTRIBUTE_TEB_ADDRESS;
        Attribute->Size = sizeof(*Teb);
        Attribute->ValuePtr = Teb;
        Attribute++;
    }
    if (ImageInfo)
    {
        Attribute->Attribute = PS_ATTRIBUTE_IMAGE_INFO;
        Attribute->Size = sizeof(*ImageInfo);
        Attribute->ValuePtr = ImageInfo;
        Attribute++;
    }
    if (Extra.Attribute)
        *Attribute++ = Extra;
    Buffer.List.TotalLength = (ULONG_PTR)Attribute - (ULONG_PTR)&Buffer;

    RtlZeroMemory(&CreateInfo, sizeof(CreateInfo));
    CreateInfo.Size = sizeof(CreateInfo);
    CreateInfo.State = PsCreateInitialState;

    *Process = *Thread = NULL;
    Status = pNtCreateUserProcess(Process, Thread, PROCESS_ALL_ACCESS, THREAD_ALL_ACCESS, NULL, NULL,
                                  0, THREAD_CREATE_FLAGS_CREATE_SUSPENDED, Params, &CreateInfo, &Buffer.List);
    if (NT_SUCCESS(Status))
    {
        ok_int(CreateInfo.State, PsCreateSuccess);
        if (CreateInfo.State == PsCreateSuccess)
        {
            ok(NT_SUCCESS(NtClose(CreateInfo.SuccessState.FileHandle)), "No file handle\n");
            ok(NT_SUCCESS(NtClose(CreateInfo.SuccessState.SectionHandle)), "No section handle\n");
        }
    }
    return Status;
}

static
VOID
KillAndClose(
    _In_ HANDLE Process,
    _In_ HANDLE Thread)
{
    if (!Process)
        return;
    NtTerminateProcess(Process, 0);
    NtClose(Thread);
    NtClose(Process);
}

/* The child is in its jobs from the start, or it is not created */
static
VOID
TestJobList(
    _In_ PRTL_USER_PROCESS_PARAMETERS Params)
{
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION Info;
    HANDLE Process, Thread, Jobs[2];
    NTSTATUS Status;
    BOOL InJob = FALSE;

    Jobs[0] = CreateJobObjectW(NULL, NULL);
    ok(Jobs[0] != NULL, "CreateJobObjectW failed: %lu\n", GetLastError());

    Extra.Attribute = PS_ATTRIBUTE_JOB_LIST;
    Extra.Size = sizeof(HANDLE);
    Extra.ValuePtr = Jobs;
    Status = CreateSelf(Params, &Process, &Thread, NULL, NULL, NULL);
    ok_ntstatus(Status, STATUS_SUCCESS);
    ok(IsProcessInJob(Process, Jobs[0], &InJob), "IsProcessInJob failed: %lu\n", GetLastError());
    ok(InJob, "The child is not in the job\n");
    KillAndClose(Process, Thread);

    /* The second one is no job */
    Jobs[1] = GetCurrentProcess();
    Extra.Size = 2 * sizeof(HANDLE);
    Status = CreateSelf(Params, &Process, &Thread, NULL, NULL, NULL);
    ok_ntstatus(Status, STATUS_OBJECT_TYPE_MISMATCH);
    KillAndClose(Process, Thread);
    Jobs[1] = NULL;
    Status = CreateSelf(Params, &Process, &Thread, NULL, NULL, NULL);
    ok_ntstatus(Status, STATUS_INVALID_HANDLE);
    KillAndClose(Process, Thread);
    Extra.Size = sizeof(HANDLE) - 1;
    Status = CreateSelf(Params, &Process, &Thread, NULL, NULL, NULL);
    ok_ntstatus(Status, STATUS_INVALID_PARAMETER);
    KillAndClose(Process, Thread);
    RtlZeroMemory(&Extra, sizeof(Extra));

    ok(QueryInformationJobObject(Jobs[0], JobObjectBasicAccountingInformation, &Info, sizeof(Info), NULL),
       "QueryInformationJobObject failed: %lu\n", GetLastError());
    ok_long(Info.TotalProcesses, 1);
    CloseHandle(Jobs[0]);
}

static
ULONG
CountPrivileges(
    _In_ HANDLE Token)
{
    union { TOKEN_PRIVILEGES Privileges; UCHAR Bytes[1024]; } Buffer = { { 0 } };
    DWORD Length;

    ok(GetTokenInformation(Token, TokenPrivileges, &Buffer, sizeof(Buffer), &Length),
       "GetTokenInformation failed: %lu\n", GetLastError());
    return Buffer.Privileges.PrivilegeCount;
}

/* The child runs with the token it was given, not with that of its parent */
static
VOID
TestToken(
    _In_ PRTL_USER_PROCESS_PARAMETERS Params)
{
    HANDLE Process, Thread, Token, Restricted = NULL, ChildToken;
    NTSTATUS Status;

    ok(OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &Token), "Error %lu\n", GetLastError());
    ok(CreateRestrictedToken(Token, DISABLE_MAX_PRIVILEGE, 0, NULL, 0, NULL, 0, NULL, &Restricted),
       "CreateRestrictedToken failed: %lu\n", GetLastError());
    ok(CountPrivileges(Token) > CountPrivileges(Restricted), "The token is not restricted\n");

    Extra.Attribute = PS_ATTRIBUTE_TOKEN;
    Extra.Size = sizeof(HANDLE);
    Extra.ValuePtr = Restricted;
    Status = CreateSelf(Params, &Process, &Thread, NULL, NULL, NULL);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (OpenProcessToken(Process, TOKEN_QUERY, &ChildToken))
    {
        ok_long(CountPrivileges(ChildToken), CountPrivileges(Restricted));
        CloseHandle(ChildToken);
    }
    else
    {
        ok(FALSE, "OpenProcessToken failed: %lu\n", GetLastError());
    }
    KillAndClose(Process, Thread);

    /* No token */
    Extra.ValuePtr = GetCurrentProcess();
    Status = CreateSelf(Params, &Process, &Thread, NULL, NULL, NULL);
    ok_ntstatus(Status, STATUS_OBJECT_TYPE_MISMATCH);
    KillAndClose(Process, Thread);
    RtlZeroMemory(&Extra, sizeof(Extra));

    CloseHandle(Restricted);
    CloseHandle(Token);
}

/* What the child finds: offsets in the parameters, and a copy of the environment */
static
VOID
CheckParameters(
    _In_ HANDLE Process,
    _In_ PPEB Peb,
    _In_ PCWSTR CommandLine)
{
    static const WCHAR Expected[] = L"NCUP_VALUE=okay";
    PRTL_USER_PROCESS_PARAMETERS Address = NULL;
    RTL_USER_PROCESS_PARAMETERS Params;
    WCHAR Text[MAX_PATH + 40];
    BOOL Wow64 = FALSE;

    /* The 32-bit parameters are made by the new process itself */
    if (IsWow64Process(GetCurrentProcess(), &Wow64) && Wow64)
        return;

    ok(ReadProcessMemory(Process, &Peb->ProcessParameters, &Address, sizeof(Address), NULL) && Address,
       "No parameters in the PEB\n");
    RtlZeroMemory(&Params, sizeof(Params));
    ok(ReadProcessMemory(Process, Address, &Params, sizeof(Params), NULL), "Parameters not readable\n");
    ok(!(Params.Flags & RTL_USER_PROCESS_PARAMETERS_NORMALIZED), "Flags 0x%lx\n", Params.Flags);

    RtlZeroMemory(Text, sizeof(Text));
    ok_int(Params.CommandLine.Length, (int)(wcslen(CommandLine) * sizeof(WCHAR)));
    if (Params.CommandLine.Length < sizeof(Text))
    {
        ok(ReadProcessMemory(Process, (PUCHAR)Address + (ULONG_PTR)Params.CommandLine.Buffer,
                             Text, Params.CommandLine.Length, NULL), "Command line not readable\n");
        ok_wstr(Text, CommandLine);
    }

    RtlZeroMemory(Text, sizeof(Text));
    ok(ReadProcessMemory(Process, Params.Environment, Text, sizeof(Expected), NULL), "Environment not readable\n");
    ok_wstr(Text, Expected);
}

static
VOID
TestChild(VOID)
{
    WCHAR Value[16];

    if (GetEnvironmentVariableW(L"NCUP_VALUE", Value, _countof(Value)) != 4 || wcscmp(Value, L"okay"))
        ExitProcess(1);
    if (!wcsstr(GetCommandLineW(), L"NtCreateUserProcess child"))
        ExitProcess(2);
    ExitProcess(CHILD_EXIT_CODE);
}

START_TEST(NtCreateUserProcess)
{
    static WCHAR Environment[] = L"NCUP_VALUE=okay";
    WCHAR Self[MAX_PATH], SystemRoot[MAX_PATH], CommandLine[MAX_PATH + 40];
    WCHAR EnvironmentBuffer[MAX_PATH + 40];
    UNICODE_STRING CommandLineString;
    PRTL_USER_PROCESS_PARAMETERS Params = NULL, Copy;
    PROCESS_BASIC_INFORMATION BasicInfo;
    SECTION_IMAGE_INFORMATION ImageInfo;
    THREAD_BASIC_INFORMATION ThreadInfo;
    HANDLE Process, Thread;
    CLIENT_ID ClientId;
    PWSTR SavedEnvironment, Page;
    NTSTATUS Status;
    DWORD Code = 0, OldProtect;
    PTEB Teb;
    char **argv;
    ULONG Used;

    if (winetest_get_mainargs(&argv) >= 3 && !strcmp(argv[2], "child"))
        TestChild();

    pNtCreateUserProcess = (FN_NtCreateUserProcess)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                                                                  "NtCreateUserProcess");
    if (!pNtCreateUserProcess)
    {
        skip("NtCreateUserProcess is not available\n");
        return;
    }

    ok(GetModuleFileNameW(NULL, Self, _countof(Self)) != 0, "GetModuleFileNameW failed: %lu\n", GetLastError());
    ok(RtlDosPathNameToNtPathName_U(Self, &ImagePath, NULL, NULL), "RtlDosPathNameToNtPathName_U failed\n");
    StringCbPrintfW(CommandLine, sizeof(CommandLine), L"\"%ls\" NtCreateUserProcess child", Self);
    RtlInitUnicodeString(&CommandLineString, CommandLine);

    /* The loader of the child needs the system directory */
    GetEnvironmentVariableW(L"SystemRoot", SystemRoot, _countof(SystemRoot));
    RtlZeroMemory(EnvironmentBuffer, sizeof(EnvironmentBuffer));
    Used = (ULONG)wcslen(Environment) + 1;
    RtlCopyMemory(EnvironmentBuffer, Environment, Used * sizeof(WCHAR));
    StringCbPrintfW(EnvironmentBuffer + Used, sizeof(EnvironmentBuffer) - Used * sizeof(WCHAR),
                    L"SystemRoot=%ls", SystemRoot);

    Status = RtlCreateProcessParameters(&Params, &ImagePath, NULL, NULL, &CommandLineString,
                                        EnvironmentBuffer, NULL, NULL, NULL, NULL);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    RtlNormalizeProcessParams(Params);

    /* A child that runs, with everything it was given */
    RtlFillMemory(&ClientId, sizeof(ClientId), 0xCC);
    RtlFillMemory(&ImageInfo, sizeof(ImageInfo), 0xCC);
    Teb = (PTEB)(ULONG_PTR)0xCCCCCCCC;
    Status = CreateSelf(Params, &Process, &Thread, &ClientId, &Teb, NULL);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        ok(HandleToUlong(ClientId.UniqueProcess) == GetProcessId(Process), "Wrong process id %p\n",
           ClientId.UniqueProcess);

        Status = NtQueryInformationThread(Thread, ThreadBasicInformation, &ThreadInfo, sizeof(ThreadInfo), NULL);
        ok_ntstatus(Status, STATUS_SUCCESS);
        ok(ClientId.UniqueThread == ThreadInfo.ClientId.UniqueThread, "Wrong thread id %p\n", ClientId.UniqueThread);
        ok(Teb == ThreadInfo.TebBaseAddress, "TEB address %p, expected %p\n", Teb, ThreadInfo.TebBaseAddress);

        Status = NtQueryInformationProcess(Process, ProcessBasicInformation, &BasicInfo, sizeof(BasicInfo), NULL);
        ok_ntstatus(Status, STATUS_SUCCESS);
        ok(BasicInfo.PebBaseAddress != NULL, "No PEB\n");
        CheckParameters(Process, BasicInfo.PebBaseAddress, CommandLine);

        ok(ResumeThread(Thread) == 1, "ResumeThread failed: %lu\n", GetLastError());
        ok_long(WaitForSingleObject(Process, 20000), WAIT_OBJECT_0);
        ok(GetExitCodeProcess(Process, &Code), "GetExitCodeProcess failed: %lu\n", GetLastError());
        /*
         * It is CreateProcess that registers a new process with CSRSS, which
         * may refuse the connection of one it does not know. The loader of
         * the child did its work by then.
         */
        ok(Code == CHILD_EXIT_CODE || Code == STATUS_PORT_CONNECTION_REFUSED, "Exit code 0x%lx\n", Code);
    }
    KillAndClose(Process, Thread);

    Status = CreateSelf(Params, &Process, &Thread, NULL, NULL, &ImageInfo);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
        ok_int(ImageInfo.SubSystemType, IMAGE_SUBSYSTEM_WINDOWS_CUI);
    KillAndClose(Process, Thread);

    TestJobList(Params);
    TestToken(Params);

    /* The parameters of the caller are only read */
    Copy = VirtualAlloc(NULL, Params->Length, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    ok(Copy != NULL, "VirtualAlloc failed: %lu\n", GetLastError());
    if (Copy)
    {
        RtlDeNormalizeProcessParams(Params);
        RtlCopyMemory(Copy, Params, Params->Length);
        RtlNormalizeProcessParams(Params);
        RtlNormalizeProcessParams(Copy);
        ok(VirtualProtect(Copy, Params->Length, PAGE_READONLY, &OldProtect), "VirtualProtect failed\n");
        Status = CreateSelf(Copy, &Process, &Thread, NULL, NULL, NULL);
        ok_ntstatus(Status, STATUS_SUCCESS);
        KillAndClose(Process, Thread);
        VirtualFree(Copy, 0, MEM_RELEASE);
    }

    /* An environment that has no end within the memory of the caller */
    Page = VirtualAlloc(NULL, 2 * 0x1000, MEM_RESERVE, PAGE_READWRITE);
    ok(Page != NULL, "VirtualAlloc failed: %lu\n", GetLastError());
    if (Page && VirtualAlloc(Page, 0x1000, MEM_COMMIT, PAGE_READWRITE))
    {
        RtlFillMemory(Page, 0x1000, 'x');
        SavedEnvironment = Params->Environment;
        Params->Environment = Page;
        Status = CreateSelf(Params, &Process, &Thread, NULL, NULL, NULL);
        ok_ntstatus(Status, STATUS_ACCESS_VIOLATION);
        KillAndClose(Process, Thread);
        Params->Environment = SavedEnvironment;
    }
    if (Page)
        VirtualFree(Page, 0, MEM_RELEASE);

    /* Parameters that are not there */
    Status = CreateSelf((PRTL_USER_PROCESS_PARAMETERS)(ULONG_PTR)0x10000 - 1, &Process, &Thread, NULL, NULL, NULL);
    ok(Status == STATUS_ACCESS_VIOLATION || Status == STATUS_DATATYPE_MISALIGNMENT, "Status 0x%lx\n", Status);
    KillAndClose(Process, Thread);

    RtlDestroyProcessParameters(Params);
    RtlFreeUnicodeString(&ImagePath);
}
