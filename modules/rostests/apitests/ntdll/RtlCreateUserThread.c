/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test the start of RtlCreateUserThread threads
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#include <winbase.h>

static PVOID ThreadParameter;

static
ULONG
NTAPI
ParameterThread(PVOID Parameter)
{
    ThreadParameter = Parameter;
    return 0x1234;
}

static
VOID
TestParameter(SIZE_T StackReserve, SIZE_T StackCommit)
{
    THREAD_BASIC_INFORMATION Info;
    NTSTATUS Status;
    HANDLE Thread;

    ThreadParameter = NULL;
    Status = RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, StackReserve, StackCommit,
                                 ParameterThread, UlongToPtr(0x5678), &Thread, NULL);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    ok_long(WaitForSingleObject(Thread, 10000), WAIT_OBJECT_0);
    ok_ptr(ThreadParameter, UlongToPtr(0x5678));
    Status = NtQueryInformationThread(Thread, ThreadBasicInformation, &Info, sizeof(Info), NULL);
    ok_hex(Status, STATUS_SUCCESS);
    ok_hex(Info.ExitStatus, 0x1234);
    NtClose(Thread);
}

START_TEST(RtlCreateUserThread)
{
    TestParameter(0, 0);
    TestParameter(0x200000, 0x1000);
}
