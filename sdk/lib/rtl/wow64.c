/*
 * PROJECT:     ReactOS runtime library (RTL)
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Implementation of RtlWow64GetProcessMachines
 * COPYRIGHT:   Copyright 2026 Timo Kreuzer <timo.kreuzer@reactos.org>
 */

/* INCLUDES *****************************************************************/

#include <rtl.h>

#define NDEBUG
#include <debug.h>

/*
 * ProcessMachine is the machine a WoW64 process emulates, and
 * IMAGE_FILE_MACHINE_UNKNOWN for any other process (the current one too),
 * as IsWow64Process2 reports it. NativeMachine is the kernel's.
 */
NTSTATUS
NTAPI
RtlWow64GetProcessMachines(
    _In_ HANDLE ProcessHandle,
    _Out_ PUSHORT ProcessMachine,
    _Out_opt_ PUSHORT NativeMachine)
{
    NTSTATUS Status;
    ULONG_PTR Wow64Info;

    Status = NtQueryInformationProcess(ProcessHandle,
                                       ProcessWow64Information,
                                       &Wow64Info,
                                       sizeof(Wow64Info),
                                       NULL);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    /* x86 is the only machine ReactOS emulates */
    *ProcessMachine = Wow64Info ? IMAGE_FILE_MACHINE_I386 : IMAGE_FILE_MACHINE_UNKNOWN;

    if (NativeMachine != NULL)
    {
        /* The kernel stores its native architecture in this field */
        *NativeMachine = SharedUserData->ImageNumberLow;
    }

    return STATUS_SUCCESS;
}
