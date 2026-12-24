/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for the length that a query of the security of a file returns
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <kmt_test.h>
#include "IoSecurity.h"

static
VOID
TestQuery(
    _In_ ULONG Options)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\Kmtest-IoSecurity\\File");
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    ULONG Buffer[4], Length, i;
    NTSTATUS Status, ExpectedStatus;
    HANDLE Handle;

    /* With a name: the I/O manager answers for a device itself */
    InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(&Handle, READ_CONTROL | SYNCHRONIZE, &ObjectAttributes, &IoStatus,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, Options);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    for (i = 0; i < RTL_NUMBER_OF(SecurityCases); i++)
    {
        ExpectedStatus = SecurityCases[i].Status;
        if (ExpectedStatus == STATUS_BUFFER_OVERFLOW)
            ExpectedStatus = STATUS_BUFFER_TOO_SMALL;

        Length = 0x55555555;
        Status = NtQuerySecurityObject(Handle, DACL_SECURITY_INFORMATION, (PSECURITY_DESCRIPTOR)Buffer, i, &Length);
        ok(Status == ExpectedStatus, "Options 0x%lx, case %lu: status 0x%lx\n", Options, i, Status);
        /* With an error, the length of the driver can get lost, but nothing else may come back */
        ok(Length == SECURITY_LENGTH || (NT_ERROR(SecurityCases[i].Status) && Length == 0),
           "Options 0x%lx, case %lu: length 0x%lx\n", Options, i, Length);
    }

    NtClose(Handle);
}

START_TEST(IoSecurity)
{
    DWORD Error = KmtLoadAndOpenDriver(L"IoSecurity", FALSE);

    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error)
        return;

    TestQuery(FILE_SYNCHRONOUS_IO_NONALERT);
    TestQuery(0);

    KmtCloseDriver();
    KmtUnloadDriver();
}
