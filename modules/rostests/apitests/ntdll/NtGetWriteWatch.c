/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test NtGetWriteWatch and NtResetWriteWatch on memory without write watch
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

START_TEST(NtGetWriteWatch)
{
    PVOID Base = NULL, Pages[4];
    SIZE_T Size = 4 * PAGE_SIZE;
    ULONG_PTR Count;
    ULONG Granularity;
    NTSTATUS Status;

    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size,
                                     MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    *(volatile CHAR *)Base = 1;

    /* It must not claim that nobody wrote to the memory */
    Count = RTL_NUMBER_OF(Pages);
    Status = NtGetWriteWatch(NtCurrentProcess(), 0, Base, Size, Pages, &Count, &Granularity);
    ok_ntstatus(Status, STATUS_INVALID_PARAMETER_1);
    ok(Count == RTL_NUMBER_OF(Pages), "Count %Iu\n", Count);

    Count = RTL_NUMBER_OF(Pages);
    Status = NtGetWriteWatch(NtCurrentProcess(), 0xdeadbeef, Base, Size, Pages, &Count, &Granularity);
    ok(!NT_SUCCESS(Status), "Success with invalid flags\n");

    Status = NtResetWriteWatch(NtCurrentProcess(), Base, Size);
    ok_ntstatus(Status, STATUS_INVALID_PARAMETER_1);

    Size = 0;
    NtFreeVirtualMemory(NtCurrentProcess(), &Base, &Size, MEM_RELEASE);
}
