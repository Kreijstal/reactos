/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that RtlCreateUserProcess leaves no handle to the image behind
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * Once the process RtlCreateUserProcess created is gone and its handles are
 * closed, nothing may hold the image file open: it must be possible to open
 * it exclusively, delete it, and create a file of the same name right away
 * (smss starts BootExecute programs this way, and an updater replaces them).
 * The caller's handle count must not grow either.
 */

#include "precomp.h"

static
VOID
CreateAndKill(
    _In_ PCWSTR ImagePath)
{
    UNICODE_STRING NtPath;
    PRTL_USER_PROCESS_PARAMETERS Params = NULL;
    RTL_USER_PROCESS_INFORMATION Info;
    NTSTATUS Status;
    DWORD Before = 0, After = 0;

    ok(RtlDosPathNameToNtPathName_U(ImagePath, &NtPath, NULL, NULL), "RtlDosPathNameToNtPathName_U failed\n");
    Status = RtlCreateProcessParameters(&Params, &NtPath, NULL, NULL, &NtPath, NULL, NULL, NULL, NULL, NULL);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        RtlFreeUnicodeString(&NtPath);
        return;
    }

    ok(GetProcessHandleCount(GetCurrentProcess(), &Before), "GetProcessHandleCount failed: %lu\n", GetLastError());

    RtlZeroMemory(&Info, sizeof(Info));
    Info.Size = sizeof(Info);
    Status = RtlCreateUserProcess(&NtPath, OBJ_CASE_INSENSITIVE, Params, NULL, NULL, NULL, FALSE, NULL, NULL, &Info);
    ok_ntstatus(Status, STATUS_SUCCESS);
    RtlDestroyProcessParameters(Params);
    RtlFreeUnicodeString(&NtPath);
    if (!NT_SUCCESS(Status))
        return;

    /* The initial thread never ran */
    Status = NtTerminateProcess(Info.ProcessHandle, 0x1234);
    ok_ntstatus(Status, STATUS_SUCCESS);
    ok_long(WaitForSingleObject(Info.ProcessHandle, 10000), WAIT_OBJECT_0);
    NtClose(Info.ThreadHandle);
    NtClose(Info.ProcessHandle);

    ok(GetProcessHandleCount(GetCurrentProcess(), &After), "GetProcessHandleCount failed: %lu\n", GetLastError());
    ok(After == Before, "Handle count %lu after RtlCreateUserProcess, %lu before\n", After, Before);
}

START_TEST(RtlCreateUserProcess)
{
    WCHAR Self[MAX_PATH], Image[MAX_PATH];
    HANDLE File;
    DWORD Error;
    BOOL Ret;

    ok(GetModuleFileNameW(NULL, Self, _countof(Self)) != 0, "GetModuleFileNameW failed: %lu\n", GetLastError());
    ok(GetTempPathW(_countof(Image), Image) != 0, "GetTempPathW failed: %lu\n", GetLastError());
    /* A fresh profile (LiveImage) may not have its temporary directory yet */
    CreateDirectoryW(Image, NULL);
    wcscat(Image, L"RtlCreateUserProcess_image.exe");
    SetFileAttributesW(Image, FILE_ATTRIBUTE_NORMAL);
    DeleteFileW(Image);
    if (!CopyFileW(Self, Image, FALSE))
    {
        skip("Cannot copy %ls to %ls: %lu\n", Self, Image, GetLastError());
        return;
    }
    /* The copy keeps the attributes of the source, which may be read-only (CD) */
    ok(SetFileAttributesW(Image, FILE_ATTRIBUTE_NORMAL), "SetFileAttributesW failed: %lu\n", GetLastError());

    CreateAndKill(Image);

    /* Nobody else may have the image open now */
    File = CreateFileW(Image, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    Error = GetLastError();
    ok(File != INVALID_HANDLE_VALUE, "Exclusive open of the image failed: %lu\n", Error);
    if (File != INVALID_HANDLE_VALUE)
        CloseHandle(File);

    /* Delete it and create the name anew at once: no delete is left pending */
    Ret = DeleteFileW(Image);
    Error = GetLastError();
    ok(Ret, "DeleteFileW failed: %lu\n", Error);
    File = CreateFileW(Image, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    Error = GetLastError();
    ok(File != INVALID_HANDLE_VALUE, "Creating the deleted image name failed: %lu\n", Error);
    if (File != INVALID_HANDLE_VALUE)
        CloseHandle(File);
    DeleteFileW(Image);
}
