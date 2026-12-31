/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for RegLoadAppKey: application hives under \REGISTRY\A
 */

#include "precomp.h"

#include <ndk/cmfuncs.h>
#include <ndk/obfuncs.h>

#ifndef REG_PROCESS_APPKEY
#define REG_PROCESS_APPKEY 0x00000001
#endif

typedef LSTATUS (WINAPI *PFN_REGLOADAPPKEYW)(LPCWSTR, PHKEY, REGSAM, DWORD, DWORD);

static PFN_REGLOADAPPKEYW pRegLoadAppKeyW;
static WCHAR HiveFile[MAX_PATH];

/* The name of a key, as the kernel has it: \REGISTRY\A\{GUID} for the root
   of an application hive */
static
BOOL
GetKeyName(
    _In_ HKEY hKey,
    _Out_writes_(cchName) PWSTR Name,
    _In_ ULONG cchName)
{
    UCHAR Buffer[sizeof(KEY_NAME_INFORMATION) + 512 * sizeof(WCHAR)];
    PKEY_NAME_INFORMATION Info = (PKEY_NAME_INFORMATION)Buffer;
    ULONG Length;
    NTSTATUS Status;

    Status = NtQueryKey(hKey, KeyNameInformation, Info, sizeof(Buffer) - sizeof(WCHAR), &Length);
    ok(Status == STATUS_SUCCESS, "NtQueryKey(KeyNameInformation) returned 0x%lx\n", Status);
    if (!NT_SUCCESS(Status) || Info->NameLength / sizeof(WCHAR) >= cchName)
        return FALSE;

    RtlCopyMemory(Name, Info->Name, Info->NameLength);
    Name[Info->NameLength / sizeof(WCHAR)] = UNICODE_NULL;
    return TRUE;
}

/* The hive of the last key closed goes in a work item: wait for it */
static
LSTATUS
LoadAgain(
    _Out_ PHKEY phKey,
    _In_ REGSAM samDesired,
    _In_ DWORD dwOptions)
{
    LSTATUS Error;
    ULONG Attempt;

    for (Attempt = 0; Attempt < 50; Attempt++)
    {
        *phKey = NULL;
        Error = pRegLoadAppKeyW(HiveFile, phKey, samDesired, dwOptions, 0);
        if (Error != ERROR_SHARING_VIOLATION)
            break;
        Sleep(100);
    }
    return Error;
}

static
void
Test_NameAccess(void)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING KeyName;
    WCHAR Name[512], SubName[600];
    HANDLE Handle;
    HKEY hApp, hSub;
    LSTATUS Error;
    NTSTATUS Status;

    Error = LoadAgain(&hApp, KEY_ALL_ACCESS, 0);
    ok(Error == ERROR_SUCCESS, "RegLoadAppKeyW returned %ld\n", Error);
    if (Error != ERROR_SUCCESS)
        return;

    /* A subkey is reached through the key of the hive */
    Error = RegCreateKeyExW(hApp, L"Sub", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &hSub, NULL);
    ok(Error == ERROR_SUCCESS, "RegCreateKeyExW(Sub) returned %ld\n", Error);
    if (Error == ERROR_SUCCESS)
        RegCloseKey(hSub);

    if (!GetKeyName(hApp, Name, _countof(Name)))
    {
        RegCloseKey(hApp);
        return;
    }
    ok(_wcsnicmp(Name, L"\\REGISTRY\\A\\", 12) == 0, "Name is '%S'\n", Name);

    /* Not by name from user mode, though: neither the root ... */
    RtlInitUnicodeString(&KeyName, Name);
    InitializeObjectAttributes(&ObjectAttributes, &KeyName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Handle = NULL;
    Status = NtOpenKey(&Handle, KEY_READ, &ObjectAttributes);
    ok(Status == STATUS_ACCESS_DENIED, "NtOpenKey(%S) returned 0x%lx\n", Name, Status);
    if (NT_SUCCESS(Status))
        NtClose(Handle);

    /* ... nor a key under it, opened or created */
    StringCchPrintfW(SubName, _countof(SubName), L"%s\\Sub", Name);
    RtlInitUnicodeString(&KeyName, SubName);
    Handle = NULL;
    Status = NtOpenKey(&Handle, KEY_READ, &ObjectAttributes);
    ok(Status == STATUS_ACCESS_DENIED, "NtOpenKey(%S) returned 0x%lx\n", SubName, Status);
    if (NT_SUCCESS(Status))
        NtClose(Handle);

    StringCchPrintfW(SubName, _countof(SubName), L"%s\\New", Name);
    RtlInitUnicodeString(&KeyName, SubName);
    Handle = NULL;
    Status = NtCreateKey(&Handle, KEY_ALL_ACCESS, &ObjectAttributes, 0, NULL, 0, NULL);
    ok(Status == STATUS_ACCESS_DENIED, "NtCreateKey(%S) returned 0x%lx\n", SubName, Status);
    if (NT_SUCCESS(Status))
    {
        NtDeleteKey(Handle);
        NtClose(Handle);
    }

    /* Through the key of the hive, by a relative name, it is fine */
    RtlInitUnicodeString(&KeyName, L"Sub");
    InitializeObjectAttributes(&ObjectAttributes, &KeyName, OBJ_CASE_INSENSITIVE, hApp, NULL);
    Handle = NULL;
    Status = NtOpenKey(&Handle, KEY_READ, &ObjectAttributes);
    ok(Status == STATUS_SUCCESS, "NtOpenKey(Sub) returned 0x%lx\n", Status);
    if (NT_SUCCESS(Status))
        NtClose(Handle);

    Error = RegDeleteKeyW(hApp, L"Sub");
    ok(Error == ERROR_SUCCESS, "RegDeleteKeyW(Sub) returned %ld\n", Error);
    RegCloseKey(hApp);
}

static
void
Test_Shared(void)
{
    WCHAR Name1[512], Name2[512];
    HKEY hApp1, hApp2;
    DWORD Data, Size, Type;
    LSTATUS Error;

    Error = LoadAgain(&hApp1, KEY_ALL_ACCESS, 0);
    ok(Error == ERROR_SUCCESS, "RegLoadAppKeyW returned %ld\n", Error);
    if (Error != ERROR_SUCCESS)
        return;

    Data = 0x1859;
    Error = RegSetValueExW(hApp1, L"Value", 0, REG_DWORD, (PBYTE)&Data, sizeof(Data));
    ok(Error == ERROR_SUCCESS, "RegSetValueExW returned %ld\n", Error);

    /* The file is loaded as an application hive already: that hive is shared */
    hApp2 = NULL;
    Error = pRegLoadAppKeyW(HiveFile, &hApp2, KEY_READ, 0, 0);
    ok(Error == ERROR_SUCCESS, "Second RegLoadAppKeyW returned %ld\n", Error);
    if (Error == ERROR_SUCCESS)
    {
        Data = 0;
        Size = sizeof(Data);
        Error = RegQueryValueExW(hApp2, L"Value", NULL, &Type, (PBYTE)&Data, &Size);
        ok(Error == ERROR_SUCCESS, "RegQueryValueExW returned %ld\n", Error);
        ok(Type == REG_DWORD && Data == 0x1859, "Type %lu, Data 0x%lx\n", Type, Data);

        if (GetKeyName(hApp1, Name1, _countof(Name1)) &&
            GetKeyName(hApp2, Name2, _countof(Name2)))
        {
            ok(_wcsicmp(Name1, Name2) == 0, "Name1 '%S', Name2 '%S'\n", Name1, Name2);
        }

        /* The hive stays with the first key closed */
        RegCloseKey(hApp1);
        hApp1 = NULL;
        Data = 0;
        Size = sizeof(Data);
        Error = RegQueryValueExW(hApp2, L"Value", NULL, NULL, (PBYTE)&Data, &Size);
        ok(Error == ERROR_SUCCESS && Data == 0x1859, "RegQueryValueExW returned %ld, Data 0x%lx\n", Error, Data);

        RegCloseKey(hApp2);
    }

    if (hApp1)
        RegCloseKey(hApp1);
}

static
void
Test_ProcessPrivate(void)
{
    HKEY hApp1, hApp2;
    LSTATUS Error;

    Error = LoadAgain(&hApp1, KEY_ALL_ACCESS, REG_PROCESS_APPKEY);
    ok(Error == ERROR_SUCCESS, "RegLoadAppKeyW(REG_PROCESS_APPKEY) returned %ld\n", Error);
    if (Error != ERROR_SUCCESS)
        return;

    /* A private hive cannot be loaded again while it is loaded */
    hApp2 = NULL;
    Error = pRegLoadAppKeyW(HiveFile, &hApp2, KEY_READ, 0, 0);
    ok(Error == ERROR_SHARING_VIOLATION, "RegLoadAppKeyW returned %ld\n", Error);
    if (Error == ERROR_SUCCESS)
        RegCloseKey(hApp2);

    hApp2 = NULL;
    Error = pRegLoadAppKeyW(HiveFile, &hApp2, KEY_READ, REG_PROCESS_APPKEY, 0);
    ok(Error == ERROR_SHARING_VIOLATION, "RegLoadAppKeyW(REG_PROCESS_APPKEY) returned %ld\n", Error);
    if (Error == ERROR_SUCCESS)
        RegCloseKey(hApp2);

    RegCloseKey(hApp1);

    /* Nor may a shared one be loaded privately */
    Error = LoadAgain(&hApp1, KEY_READ, 0);
    ok(Error == ERROR_SUCCESS, "RegLoadAppKeyW returned %ld\n", Error);
    if (Error != ERROR_SUCCESS)
        return;

    hApp2 = NULL;
    Error = pRegLoadAppKeyW(HiveFile, &hApp2, KEY_READ, REG_PROCESS_APPKEY, 0);
    ok(Error == ERROR_SHARING_VIOLATION, "RegLoadAppKeyW(REG_PROCESS_APPKEY) returned %ld\n", Error);
    if (Error == ERROR_SUCCESS)
        RegCloseKey(hApp2);

    RegCloseKey(hApp1);

    /* Once it is gone, it loads again */
    Error = LoadAgain(&hApp1, KEY_READ, 0);
    ok(Error == ERROR_SUCCESS, "RegLoadAppKeyW returned %ld\n", Error);
    if (Error == ERROR_SUCCESS)
        RegCloseKey(hApp1);
}

/* Leave memory of the nonpaged pool that is not zero behind: the data in a
   pipe is kept there */
static
void
DirtyNonPagedPool(void)
{
    static UCHAR Buffer[0x2000];
    HANDLE hRead, hWrite;
    DWORD Size, Done, i;

    if (!CreatePipe(&hRead, &hWrite, NULL, 0x20000))
    {
        skip("CreatePipe failed with %lu\n", GetLastError());
        return;
    }

    for (Size = 0x200; Size <= sizeof(Buffer); Size += 0x20)
    {
        FillMemory(Buffer, sizeof(Buffer), 0x41);
        for (i = 0; i < 4; i++)
            WriteFile(hWrite, Buffer, Size, &Done, NULL);
        for (i = 0; i < 4; i++)
            ReadFile(hRead, Buffer, Size, &Done, NULL);
    }

    CloseHandle(hRead);
    CloseHandle(hWrite);
}

/* The hive goes with its last key each time, whatever was in the memory it
   is described in */
static
void
Test_Unload(void)
{
    HANDLE hFile;
    HKEY hApp;
    LSTATUS Error;
    ULONG Round, Attempt;

    for (Round = 0; Round < 20; Round++)
    {
        DirtyNonPagedPool();

        Error = LoadAgain(&hApp, KEY_READ, 0);
        ok(Error == ERROR_SUCCESS, "Round %lu: RegLoadAppKeyW returned %ld\n", Round, Error);
        if (Error != ERROR_SUCCESS)
            return;
        RegCloseKey(hApp);

        for (Attempt = 0; Attempt < 50; Attempt++)
        {
            hFile = CreateFileW(HiveFile, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (hFile != INVALID_HANDLE_VALUE)
                break;
            Sleep(100);
        }
        ok(hFile != INVALID_HANDLE_VALUE, "Round %lu: the hive is still loaded, error %lu\n",
           Round, GetLastError());
        if (hFile == INVALID_HANDLE_VALUE)
            return;
        CloseHandle(hFile);
    }
}

START_TEST(RegLoadAppKey)
{
    static const PCWSTR LogSuffix[] = { L".LOG", L".LOG1", L".LOG2" };
    WCHAR TempPath[MAX_PATH], LogFile[MAX_PATH + 8];
    HKEY hApp;
    LSTATUS Error;
    ULONG Attempt;

    pRegLoadAppKeyW = (PFN_REGLOADAPPKEYW)GetProcAddress(GetModuleHandleW(L"advapi32.dll"),
                                                         "RegLoadAppKeyW");
    if (!pRegLoadAppKeyW)
    {
        skip("RegLoadAppKeyW is not available (Vista+)\n");
        return;
    }

    GetTempPathW(_countof(TempPath), TempPath);
    StringCchPrintfW(HiveFile, _countof(HiveFile), L"%sRegLoadAppKey_%lu.dat",
                     TempPath, GetCurrentProcessId());
    DeleteFileW(HiveFile);

    /* The file is created as an empty hive */
    hApp = NULL;
    Error = pRegLoadAppKeyW(HiveFile, &hApp, KEY_ALL_ACCESS, 0, 0);
    ok(Error == ERROR_SUCCESS, "RegLoadAppKeyW returned %ld\n", Error);
    if (Error != ERROR_SUCCESS)
        return;
    RegCloseKey(hApp);

    Test_NameAccess();
    Test_Shared();
    Test_ProcessPrivate();
    Test_Unload();

    /* The file is free once the hive is unloaded */
    for (Attempt = 0; Attempt < 50; Attempt++)
    {
        if (DeleteFileW(HiveFile))
            break;
        Sleep(100);
    }
    ok(Attempt < 50, "DeleteFileW(%S) failed with %lu\n", HiveFile, GetLastError());
    for (Attempt = 0; Attempt < _countof(LogSuffix); Attempt++)
    {
        StringCchPrintfW(LogFile, _countof(LogFile), L"%s%s", HiveFile, LogSuffix[Attempt]);
        DeleteFileW(LogFile);
    }
}
