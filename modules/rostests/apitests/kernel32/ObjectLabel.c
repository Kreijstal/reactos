/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests objects with a mandatory label in their SACL
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */
#include "precomp.h"

typedef BOOL (WINAPI *FN_ConvertStringSecurityDescriptorToSecurityDescriptorW)(LPCWSTR, DWORD, PSECURITY_DESCRIPTOR *, PULONG);
typedef BOOL (WINAPI *FN_OpenProcessToken)(HANDLE, DWORD, PHANDLE);
typedef BOOL (WINAPI *FN_LookupPrivilegeValueW)(LPCWSTR, LPCWSTR, PLUID);
typedef BOOL (WINAPI *FN_AdjustTokenPrivileges)(HANDLE, BOOL, PTOKEN_PRIVILEGES, DWORD, PTOKEN_PRIVILEGES, PDWORD);
typedef NTSTATUS (NTAPI *FN_NtQuerySecurityObject)(HANDLE, SECURITY_INFORMATION, PSECURITY_DESCRIPTOR, ULONG, PULONG);
typedef NTSTATUS (NTAPI *FN_NtSetSecurityObject)(HANDLE, SECURITY_INFORMATION, PSECURITY_DESCRIPTOR);

static FN_ConvertStringSecurityDescriptorToSecurityDescriptorW pConvertSd;

/* Create a mutex with the given SDDL; returns the error, closes the mutex */
static DWORD
CreateLabelledMutex(PCWSTR Sddl, PCWSTR Name)
{
    SECURITY_ATTRIBUTES Sa = { sizeof(Sa), NULL, FALSE };
    HANDLE Mutex;
    DWORD Error;

    if (!pConvertSd(Sddl, 1 /* SDDL_REVISION_1 */, &Sa.lpSecurityDescriptor, NULL))
    {
        skip("Cannot convert %ls: %lu\n", Sddl, GetLastError());
        return 0xdeadbeef;
    }

    SetLastError(0xdeadbeef);
    Mutex = CreateMutexW(&Sa, FALSE, Name);
    Error = Mutex ? ERROR_SUCCESS : GetLastError();
    if (Mutex)
        CloseHandle(Mutex);
    LocalFree(Sa.lpSecurityDescriptor);
    return Error;
}

/* The integrity level and policy of the label LABEL_SECURITY_INFORMATION returns */
static NTSTATUS
QueryLabel(FN_NtQuerySecurityObject pQuery, HANDLE Handle, PULONG Rid, PULONG Policy, PULONG AceCount)
{
    UCHAR Buffer[512];
    PSECURITY_DESCRIPTOR Sd = (PSECURITY_DESCRIPTOR)Buffer;
    SYSTEM_MANDATORY_LABEL_ACE *Ace;
    BOOLEAN Present, Defaulted;
    ULONG Length;
    NTSTATUS Status;
    PACL Sacl;

    *Rid = *Policy = *AceCount = 0xdeadbeef;
    Status = pQuery(Handle, LABEL_SECURITY_INFORMATION, Sd, sizeof(Buffer), &Length);
    if (!NT_SUCCESS(Status))
        return Status;
    if (!NT_SUCCESS(RtlGetSaclSecurityDescriptor(Sd, &Present, &Sacl, &Defaulted)) || !Present || !Sacl)
    {
        *AceCount = 0;
        return Status;
    }
    *AceCount = Sacl->AceCount;
    if (Sacl->AceCount && NT_SUCCESS(RtlGetAce(Sacl, 0, (PVOID *)&Ace)) &&
        Ace->Header.AceType == SYSTEM_MANDATORY_LABEL_ACE_TYPE)
    {
        *Rid = *RtlSubAuthoritySid((PSID)&Ace->SidStart, 0);
        *Policy = Ace->Mask;
    }
    return Status;
}

static NTSTATUS
SetLabel(FN_NtSetSecurityObject pSet, HANDLE Handle, PCWSTR Sddl)
{
    PSECURITY_DESCRIPTOR Sd;
    NTSTATUS Status;

    if (!pConvertSd(Sddl, 1 /* SDDL_REVISION_1 */, &Sd, NULL))
        return 0xdeadbeef;
    Status = pSet(Handle, LABEL_SECURITY_INFORMATION, Sd);
    LocalFree(Sd);
    return Status;
}

static void
Test_LabelSecurityInformation(void)
{
    HMODULE Ntdll = GetModuleHandleW(L"ntdll.dll");
    FN_NtQuerySecurityObject pQuery = (FN_NtQuerySecurityObject)GetProcAddress(Ntdll, "NtQuerySecurityObject");
    FN_NtSetSecurityObject pSet = (FN_NtSetSecurityObject)GetProcAddress(Ntdll, "NtSetSecurityObject");
    SECURITY_ATTRIBUTES Sa = { sizeof(Sa), NULL, FALSE };
    ULONG Rid, Policy, AceCount;
    HANDLE Mutex, Limited;
    NTSTATUS Status;
    WCHAR Name[64];

    if (GetNTVersion() < _WIN32_WINNT_VISTA)
    {
        /* LABEL_SECURITY_INFORMATION appeared with Vista */
        return;
    }

    ok(pConvertSd(L"D:(A;;GA;;;WD)S:(ML;;NW;;;LW)", 1, &Sa.lpSecurityDescriptor, NULL),
       "Cannot convert the descriptor: %lu\n", GetLastError());
    /* A named object gets the descriptor it is created with on every version */
    StringCchPrintfW(Name, ARRAYSIZE(Name), L"ObjectLabelTest%lu", GetCurrentProcessId());
    Mutex = CreateMutexW(&Sa, FALSE, Name);
    LocalFree(Sa.lpSecurityDescriptor);
    ok(Mutex != NULL, "CreateMutexW failed with %lu\n", GetLastError());
    if (!Mutex)
        return;

    /* The label is returned in the SACL, without ACCESS_SYSTEM_SECURITY */
    Status = QueryLabel(pQuery, Mutex, &Rid, &Policy, &AceCount);
    ok_hex(Status, STATUS_SUCCESS);
    ok_long(AceCount, 1);
    ok_long(Rid, SECURITY_MANDATORY_LOW_RID);
    ok_long(Policy, SYSTEM_MANDATORY_LABEL_NO_WRITE_UP);

    /* Querying the label needs READ_CONTROL, setting it WRITE_OWNER */
    ok(DuplicateHandle(GetCurrentProcess(), Mutex, GetCurrentProcess(), &Limited,
                       SYNCHRONIZE, FALSE, 0), "DuplicateHandle failed with %lu\n", GetLastError());
    Status = QueryLabel(pQuery, Limited, &Rid, &Policy, &AceCount);
    ok_hex(Status, STATUS_ACCESS_DENIED);
    Status = SetLabel(pSet, Limited, L"S:(ML;;NW;;;ME)");
    ok_hex(Status, STATUS_ACCESS_DENIED);
    CloseHandle(Limited);

    /* The label can be changed... */
    Status = SetLabel(pSet, Mutex, L"S:(ML;;NWNR;;;ME)");
    ok_hex(Status, STATUS_SUCCESS);
    Status = QueryLabel(pQuery, Mutex, &Rid, &Policy, &AceCount);
    ok_hex(Status, STATUS_SUCCESS);
    ok_long(AceCount, 1);
    ok_long(Rid, SECURITY_MANDATORY_MEDIUM_RID);
    ok_long(Policy, SYSTEM_MANDATORY_LABEL_NO_WRITE_UP | SYSTEM_MANDATORY_LABEL_NO_READ_UP);

    /* ...but not above the integrity level of the caller */
    Status = SetLabel(pSet, Mutex, L"S:(ML;;NW;;;SI)");
    ok_hex(Status, STATUS_INVALID_LABEL);
    /* Win32 callers see ERROR_INVALID_LABEL */
    ok_long(RtlNtStatusToDosError(Status), ERROR_INVALID_LABEL);
    Status = QueryLabel(pQuery, Mutex, &Rid, &Policy, &AceCount);
    ok_hex(Status, STATUS_SUCCESS);
    ok_long(Rid, SECURITY_MANDATORY_MEDIUM_RID);

    CloseHandle(Mutex);
}

/* Windows 8 and later give an unnamed object the descriptor it is created
 * with. Before, an unnamed object of a type that doesn't require security
 * had none: setting its security failed. */
static void
Test_UnnamedDescriptor(void)
{
    HMODULE Ntdll = GetModuleHandleW(L"ntdll.dll");
    FN_NtQuerySecurityObject pQuery = (FN_NtQuerySecurityObject)GetProcAddress(Ntdll, "NtQuerySecurityObject");
    FN_NtSetSecurityObject pSet = (FN_NtSetSecurityObject)GetProcAddress(Ntdll, "NtSetSecurityObject");
    SECURITY_ATTRIBUTES Sa = { sizeof(Sa), NULL, FALSE };
    UCHAR Buffer[512];
    PSECURITY_DESCRIPTOR Sd = (PSECURITY_DESCRIPTOR)Buffer;
    SECURITY_DESCRIPTOR_CONTROL Control;
    BOOLEAN Present, Defaulted;
    ULONG Length, Revision, Rid, Policy, AceCount;
    NTSTATUS Status;
    HANDLE Event;
    PACL Dacl;

    if (!pConvertSd(L"D:P(A;;GA;;;WD)(A;;GA;;;BA)S:(ML;;NW;;;LW)", 1, &Sa.lpSecurityDescriptor, NULL))
    {
        skip("Cannot convert the descriptor: %lu\n", GetLastError());
        return;
    }
    Event = CreateEventW(&Sa, TRUE, FALSE, NULL);
    ok(Event != NULL, "CreateEventW failed with %lu\n", GetLastError());
    if (!Event)
    {
        LocalFree(Sa.lpSecurityDescriptor);
        return;
    }

    if (GetNTVersion() >= _WIN32_WINNT_WIN8)
    {
        /* The DACL and the label are the ones it was created with */
        Status = pQuery(Event, DACL_SECURITY_INFORMATION, Sd, sizeof(Buffer), &Length);
        ok_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            ok(NT_SUCCESS(RtlGetControlSecurityDescriptor(Sd, &Control, &Revision)), "No control\n");
            ok(Control & SE_DACL_PROTECTED, "Control %#x\n", Control);
            ok(NT_SUCCESS(RtlGetDaclSecurityDescriptor(Sd, &Present, &Dacl, &Defaulted)), "No DACL\n");
            ok(Present && Dacl != NULL, "DACL present %u, %p\n", Present, Dacl);
            if (Present && Dacl)
                ok_long(Dacl->AceCount, 2);
        }
        Status = QueryLabel(pQuery, Event, &Rid, &Policy, &AceCount);
        ok_hex(Status, STATUS_SUCCESS);
        ok_long(AceCount, 1);
        ok_long(Rid, SECURITY_MANDATORY_LOW_RID);
        ok_long(Policy, SYSTEM_MANDATORY_LABEL_NO_WRITE_UP);

        /* And it can be changed */
        Status = pSet(Event, DACL_SECURITY_INFORMATION, Sa.lpSecurityDescriptor);
        ok_hex(Status, STATUS_SUCCESS);
    }
    else
    {
        Status = pSet(Event, DACL_SECURITY_INFORMATION, Sa.lpSecurityDescriptor);
        ok_hex(Status, STATUS_NO_SECURITY_ON_OBJECT);
    }

    CloseHandle(Event);
    LocalFree(Sa.lpSecurityDescriptor);
}

START_TEST(ObjectLabel)
{
    HMODULE Advapi32 = LoadLibraryW(L"advapi32.dll");
    FN_OpenProcessToken pOpenProcessToken;
    FN_LookupPrivilegeValueW pLookupPrivilegeValueW;
    FN_AdjustTokenPrivileges pAdjustTokenPrivileges;
    TOKEN_PRIVILEGES Privileges = { 1 };
    WCHAR Name[64];
    HANDLE Token;
    DWORD Error;

    pConvertSd = (FN_ConvertStringSecurityDescriptorToSecurityDescriptorW)
        GetProcAddress(Advapi32, "ConvertStringSecurityDescriptorToSecurityDescriptorW");
    pOpenProcessToken = (FN_OpenProcessToken)GetProcAddress(Advapi32, "OpenProcessToken");
    pLookupPrivilegeValueW = (FN_LookupPrivilegeValueW)GetProcAddress(Advapi32, "LookupPrivilegeValueW");
    pAdjustTokenPrivileges = (FN_AdjustTokenPrivileges)GetProcAddress(Advapi32, "AdjustTokenPrivileges");
    if (!pConvertSd || !pOpenProcessToken || !pLookupPrivilegeValueW || !pAdjustTokenPrivileges)
    {
        skip("advapi32 functions are missing\n");
        return;
    }

    /* Make sure SeSecurityPrivilege is not enabled, whoever runs the test */
    if (pOpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &Token))
    {
        if (pLookupPrivilegeValueW(NULL, L"SeSecurityPrivilege", &Privileges.Privileges[0].Luid))
        {
            Privileges.Privileges[0].Attributes = 0;
            pAdjustTokenPrivileges(Token, FALSE, &Privileges, 0, NULL, NULL);
        }
        CloseHandle(Token);
    }

    /* A SACL with only a mandatory label needs no privilege */
    swprintf(Name, _countof(Name), L"ObjectLabelApitest-%lu-Label", GetCurrentProcessId());
    Error = CreateLabelledMutex(L"D:(A;;GA;;;WD)S:(ML;;NW;;;LW)", Name);
    ok(Error == ERROR_SUCCESS, "Labelled mutex: error %lu\n", Error);

    /* Neither does an unnamed object */
    Error = CreateLabelledMutex(L"D:(A;;GA;;;WD)S:(ML;;NWNRNX;;;LW)", NULL);
    ok(Error == ERROR_SUCCESS, "Unnamed labelled mutex: error %lu\n", Error);

    /* Auditing settings do need SeSecurityPrivilege */
    swprintf(Name, _countof(Name), L"ObjectLabelApitest-%lu-Audit", GetCurrentProcessId());
    Error = CreateLabelledMutex(L"D:(A;;GA;;;WD)S:(AU;SA;GA;;;WD)", Name);
    ok(Error == ERROR_PRIVILEGE_NOT_HELD, "Audited mutex: error %lu\n", Error);

    /* And so does a label next to an audit ACE */
    swprintf(Name, _countof(Name), L"ObjectLabelApitest-%lu-Both", GetCurrentProcessId());
    Error = CreateLabelledMutex(L"D:(A;;GA;;;WD)S:(ML;;NW;;;LW)(AU;SA;GA;;;WD)", Name);
    ok(Error == ERROR_PRIVILEGE_NOT_HELD, "Labelled and audited mutex: error %lu\n", Error);

    Test_LabelSecurityInformation();
    Test_UnnamedDescriptor();
}
