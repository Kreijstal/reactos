/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Kernel-Mode Test Suite lazy-write refusal test user-mode part
 * COPYRIGHT:   Copyright 2026 ReactOS Developers
 */

#include <kmt_test.h>

static
HANDLE
OpenTestFile(
    _In_ PCWSTR Name)
{
    UNICODE_STRING FileName;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    HANDLE Handle = NULL;
    NTSTATUS Status;

    RtlInitUnicodeString(&FileName, Name);
    InitializeObjectAttributes(&ObjectAttributes, &FileName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(&Handle, FILE_ALL_ACCESS, &ObjectAttributes, &IoStatusBlock, 0,
                        FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    ok_eq_hex(Status, STATUS_SUCCESS);
    return NT_SUCCESS(Status) ? Handle : NULL;
}

START_TEST(CcLazyWriteRefuse)
{
    HANDLE First, Second;
    NTSTATUS Status;
    LARGE_INTEGER ByteOffset;
    IO_STATUS_BLOCK IoStatusBlock;
    UCHAR Buffer[512];
    DWORD Error;

    RtlFillMemory(Buffer, sizeof(Buffer), 0x42);

    Error = KmtLoadAndOpenDriver(L"CcLazyWriteRefuse", FALSE);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error)
        return;

    First = OpenTestFile(L"\\Device\\Kmtest-CcLazyWriteRefuse\\First");
    Second = OpenTestFile(L"\\Device\\Kmtest-CcLazyWriteRefuse\\Second");
    if (First && Second)
    {
        /* First's view is dirtied first, so the lazy writer comes to it first */
        ByteOffset.QuadPart = 0;
        Status = NtWriteFile(First, NULL, NULL, NULL, &IoStatusBlock, Buffer, sizeof(Buffer), &ByteOffset, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);
        Status = NtWriteFile(Second, NULL, NULL, NULL, &IoStatusBlock, Buffer, sizeof(Buffer), &ByteOffset, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);

        /* Let the lazy writer come by, be refused, and come back */
        Sleep(8000);
    }

    /* The driver checks what was written back when the files are cleaned up */
    if (First)
        NtClose(First);
    if (Second)
        NtClose(Second);

    KmtCloseDriver();
    KmtUnloadDriver();
}
