/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test data execution prevention in new and in older programs
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <pseh/pseh2.h>
#include <stdio.h>

#if defined(_M_IX86) || defined(_M_AMD64)

#define NX_COMPAT 0x0100    /* IMAGE_DLLCHARACTERISTICS_NX_COMPAT */
#define DEP_ENABLED 1       /* PROCESS_DEP_ENABLE */
#define POLICY_OPTOUT 3
#define POLICY_OPTIN 2      /* DEP_SYSTEM_POLICY_TYPE OptIn */

/* What the child process found, in its exit code */
#define RAN_ALLOCATED       0x01
#define RAN_MAPPED          0x02
#define RAN_IMAGE           0x04
#define FLAG_DEP            0x08
#define FLAG_PERMANENT      0x10
#define CAN_ENABLE          0x20
#define RAN_AFTER_ENABLE    0x40
#define CAN_DISABLE_AGAIN   0x80
#define CHILD_DONE          0x100

/* mov eax, 0x12345678; ret */
static const BYTE Code[] = { 0xB8, 0x78, 0x56, 0x34, 0x12, 0xC3 };
static BYTE ImageData[64] = { 1 };

static BOOL (WINAPI *pGetProcessDEPPolicy)(HANDLE, PDWORD, PBOOL);
static BOOL (WINAPI *pSetProcessDEPPolicy)(DWORD);
static DWORD (WINAPI *pGetSystemDEPPolicy)(VOID);

static BOOL RunCode(PVOID Memory)
{
    ULONG Result = 0;

    CopyMemory(Memory, Code, sizeof(Code));
    _SEH2_TRY
    {
        Result = ((ULONG (*)(VOID))Memory)();
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Result = 0;
    }
    _SEH2_END;

    return Result == 0x12345678;
}

static PVOID Allocate(VOID)
{
    return VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

static DWORD Child(VOID)
{
    DWORD Result = CHILD_DONE, Flags = 0;
    BOOL Permanent = FALSE;
    HANDLE Mapping;

    if (RunCode(Allocate()))
        Result |= RAN_ALLOCATED;

    Mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, NULL);
    if (RunCode(MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, 0)))
        Result |= RAN_MAPPED;

    if (RunCode(ImageData))
        Result |= RAN_IMAGE;

    pGetProcessDEPPolicy(GetCurrentProcess(), &Flags, &Permanent);
    if (Flags & DEP_ENABLED)
        Result |= FLAG_DEP;
    if (Permanent)
        Result |= FLAG_PERMANENT;

    if (pSetProcessDEPPolicy(DEP_ENABLED))
        Result |= CAN_ENABLE;
    if (RunCode(Allocate()))
        Result |= RAN_AFTER_ENABLE;
    if (pSetProcessDEPPolicy(0))
        Result |= CAN_DISABLE_AGAIN;

    return Result;
}

/* Copy this program, and make the copy one that does or doesn't support DEP */
static BOOL MakeProgram(PWSTR Path, BOOL Compatible)
{
    WCHAR Self[MAX_PATH], Temp[MAX_PATH];
    IMAGE_DOS_HEADER Dos;
    IMAGE_NT_HEADERS Nt;
    HANDLE File;
    DWORD Bytes;
    BOOL Success;

    GetModuleFileNameW(NULL, Self, _countof(Self));
    GetTempPathW(_countof(Temp), Temp);
    _snwprintf(Path, MAX_PATH, L"%sdep%lu%u.exe", Temp, GetCurrentProcessId(), Compatible);
    if (!CopyFileW(Self, Path, FALSE))
        return FALSE;
    SetFileAttributesW(Path, FILE_ATTRIBUTE_NORMAL);

    File = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (File == INVALID_HANDLE_VALUE)
        return FALSE;

    Success = ReadFile(File, &Dos, sizeof(Dos), &Bytes, NULL) &&
              SetFilePointer(File, Dos.e_lfanew, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
              ReadFile(File, &Nt, sizeof(Nt), &Bytes, NULL);
    if (Compatible)
        Nt.OptionalHeader.DllCharacteristics |= NX_COMPAT;
    else
        Nt.OptionalHeader.DllCharacteristics &= ~NX_COMPAT;
    Success = Success &&
              SetFilePointer(File, Dos.e_lfanew, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
              WriteFile(File, &Nt, sizeof(Nt), &Bytes, NULL);
    CloseHandle(File);
    return Success;
}

static DWORD RunProgram(BOOL Compatible)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 32];
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION ProcessInfo;
    DWORD ExitCode = 0;
    BOOL Success;

    Success = MakeProgram(Path, Compatible);
    ok(Success, "Can't make the program: %lu\n", GetLastError());
    if (!Success)
        return 0;

    _snwprintf(CommandLine, _countof(CommandLine), L"\"%s\" DepPolicy child", Path);
    Success = CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo);
    ok(Success, "CreateProcess failed: %lu\n", GetLastError());
    if (Success)
    {
        ok(WaitForSingleObject(ProcessInfo.hProcess, 30000) == WAIT_OBJECT_0, "The child hangs\n");
        GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode);
        CloseHandle(ProcessInfo.hThread);
        CloseHandle(ProcessInfo.hProcess);
    }
    DeleteFileW(Path);
    return ExitCode;
}

#endif

START_TEST(DepPolicy)
{
#if defined(_M_IX86) || defined(_M_AMD64)
    HMODULE Kernel32 = GetModuleHandleW(L"kernel32.dll");
    DWORD Result, Policy;
    char **Arguments;

    pGetProcessDEPPolicy = (PVOID)GetProcAddress(Kernel32, "GetProcessDEPPolicy");
    pSetProcessDEPPolicy = (PVOID)GetProcAddress(Kernel32, "SetProcessDEPPolicy");
    pGetSystemDEPPolicy = (PVOID)GetProcAddress(Kernel32, "GetSystemDEPPolicy");
    if (!pGetProcessDEPPolicy || !pSetProcessDEPPolicy || !pGetSystemDEPPolicy)
    {
        skip("No functions for the DEP policy\n");
        return;
    }

    if (winetest_get_mainargs(&Arguments) >= 3)
        ExitProcess(Child());

    Policy = pGetSystemDEPPolicy();
    if (Policy == POLICY_OPTOUT)
    {
        skip("The policy is opt-out, as on a server\n");
        return;
    }
    ok(Policy == POLICY_OPTIN, "The policy is %lu\n", Policy);

    /* A program that supports DEP gets it for good, and so does every 64-bit program */
    Result = RunProgram(TRUE);
    ok(Result == (CHILD_DONE | FLAG_DEP | FLAG_PERMANENT), "Got 0x%lx\n", Result);

    Result = RunProgram(FALSE);
#ifdef _WIN64
    ok(Result == (CHILD_DONE | FLAG_DEP | FLAG_PERMANENT), "Got 0x%lx\n", Result);
#else
    /* It can run code anywhere until it asks for DEP, which it can't undo */
    ok(Result == (CHILD_DONE | RAN_ALLOCATED | RAN_MAPPED | RAN_IMAGE | CAN_ENABLE), "Got 0x%lx\n", Result);
#endif
#else
    skip("Not for this architecture\n");
#endif
}
