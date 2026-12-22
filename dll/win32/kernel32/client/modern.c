/*
 * PROJECT:     ReactOS Kernel32
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Modern process, topology and power API entry points
 */

#include <k32.h>

BOOL WINAPI QueryUnbiasedInterruptTime(PULONGLONG Time);

BOOL
WINAPI
GetProcessMitigationPolicy(HANDLE Process, PROCESS_MITIGATION_POLICY Policy,
                           PVOID Buffer, SIZE_T Length)
{
    DWORD Flags;
    BOOL Permanent;
    PPROCESS_MITIGATION_DEP_POLICY Dep;

    if (!Buffer || Policy >= MaxProcessMitigationPolicy)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (Policy == ProcessDEPPolicy)
    {
        if (Length != sizeof(*Dep))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        if (!GetProcessDEPPolicy(Process, &Flags, &Permanent))
            return FALSE;
        Dep = Buffer;
        RtlZeroMemory(Dep, sizeof(*Dep));
        Dep->Enable = !!(Flags & PROCESS_DEP_ENABLE);
        Dep->DisableAtlThunkEmulation = !!(Flags & PROCESS_DEP_DISABLE_ATL_THUNK_EMULATION);
        Dep->Permanent = Permanent;
        return TRUE;
    }
    if (Policy == ProcessMitigationOptionsMask)
    {
        if (Length != sizeof(ULONGLONG) && Length != 2 * sizeof(ULONGLONG))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        /* Only advertise the DEP options the kernel can actually enforce. */
        RtlZeroMemory(Buffer, Length);
        *(PULONGLONG)Buffer = 3;
        return TRUE;
    }

    /* The other policies are one ULONG of flags each, kept by the kernel */
    if (Length != sizeof(ULONG))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    else
    {
        PROCESS_MITIGATION_POLICY_INFORMATION Info;
        NTSTATUS Status;

        Info.Policy = Policy;
        Info.Flags = 0;
        Status = NtQueryInformationProcess(Process, ProcessMitigationPolicy,
                                           &Info, sizeof(Info), NULL);
        if (!NT_SUCCESS(Status))
        {
            BaseSetLastNTError(Status);
            return FALSE;
        }
        *(PULONG)Buffer = Info.Flags;
        return TRUE;
    }
}

BOOL
WINAPI
SetProcessMitigationPolicy(PROCESS_MITIGATION_POLICY Policy, PVOID Buffer, SIZE_T Length)
{
    PPROCESS_MITIGATION_DEP_POLICY Dep = Buffer;
    DWORD Flags = 0;

    if (!Buffer || Policy >= MaxProcessMitigationPolicy)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (Policy == ProcessMitigationOptionsMask)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (Policy != ProcessDEPPolicy)
    {
        PROCESS_MITIGATION_POLICY_INFORMATION Info;
        NTSTATUS Status;

        /*
         * The other policies are one ULONG of flags each. The kernel records
         * them for the process (they can only be turned on) and reports them,
         * but only DEP is enforced: the options mask says so.
         */
        if (Length != sizeof(ULONG))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }

        Info.Policy = Policy;
        Info.Flags = *(PULONG)Buffer;
        Status = NtSetInformationProcess(NtCurrentProcess(), ProcessMitigationPolicy,
                                         &Info, sizeof(Info));
        if (!NT_SUCCESS(Status))
        {
            BaseSetLastNTError(Status);
            return FALSE;
        }
        return TRUE;
    }
    if (Length != sizeof(*Dep) || (Dep->Flags & ~3u))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (Dep->Enable) Flags |= PROCESS_DEP_ENABLE;
    if (Dep->DisableAtlThunkEmulation) Flags |= PROCESS_DEP_DISABLE_ATL_THUNK_EMULATION;
    return SetProcessDEPPolicy(Flags);
}

#if (NTDDI_VERSION >= NTDDI_WIN10)
BOOL
WINAPI
GetSystemCpuSetInformation(PSYSTEM_CPU_SET_INFORMATION Information,
                          ULONG BufferLength, PULONG ReturnedLength,
                          HANDLE Process, ULONG Flags)
{
    NTSTATUS Status;

    if (!ReturnedLength || Flags)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *ReturnedLength = 0;
    Status = NtQuerySystemInformationEx(SystemCpuSetInformation,
                                       &Process, sizeof(Process),
                                       Information, BufferLength, ReturnedLength);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
    return TRUE;
}
#endif

LONG
WINAPI
GetCurrentApplicationUserModelId(UINT32 *Length, PWSTR AppId)
{
    UNREFERENCED_PARAMETER(AppId);
    if (!Length)
        return ERROR_INVALID_PARAMETER;
    /* ReactOS desktop processes have no package application identity. */
    return APPMODEL_ERROR_NO_APPLICATION;
}

LONG
WINAPI
GetApplicationUserModelId(HANDLE Process, UINT32 *Length, PWSTR AppId)
{
    if (!GetProcessId(Process))
        return GetLastError();
    return GetCurrentApplicationUserModelId(Length, AppId);
}

VOID
WINAPI
QueryUnbiasedInterruptTimePrecise(PULONGLONG Time)
{
    /* Use the kernel's interrupt clock; suspend-time accounting is not yet available. */
    QueryUnbiasedInterruptTime(Time);
}

/* The time since boot, in 100 ns units, including time spent asleep */
VOID
WINAPI
QueryInterruptTime(PULONGLONG Time)
{
    ULONG High;
    ULONG Low;

    /* The shared page updates High2Time, LowPart, High1Time in that order */
    do
    {
        High = SharedUserData->InterruptTime.High1Time;
        Low = SharedUserData->InterruptTime.LowPart;
    } while (High != SharedUserData->InterruptTime.High2Time);

    *Time = ((ULONGLONG)High << 32) | Low;
}

VOID
WINAPI
QueryInterruptTimePrecise(PULONGLONG Time)
{
    /* The interrupt clock is the precise source the kernel keeps */
    QueryInterruptTime(Time);
}

#if (DLL_EXPORT_VERSION >= 0xA00)
BOOL
WINAPI
CompareObjectHandles(HANDLE FirstObjectHandle,
                     HANDLE SecondObjectHandle)
{
    NTSTATUS Status;

    Status = NtCompareObjects(FirstObjectHandle, SecondObjectHandle);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
    return TRUE;
}
#endif

HANDLE
WINAPI
PowerCreateRequest(PREASON_CONTEXT Context)
{
    if (!Context || Context->Version != 0 || (Context->Flags != 1 && Context->Flags != 2))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    /* There is no kernel power-request object support yet. */
    SetLastError(ERROR_NOT_SUPPORTED);
    return INVALID_HANDLE_VALUE;
}

BOOL
WINAPI
PowerSetRequest(HANDLE Request, ULONG Type)
{
    if (Type > 3)
        SetLastError(ERROR_INVALID_PARAMETER);
    else if (!Request || Request == INVALID_HANDLE_VALUE)
        SetLastError(ERROR_INVALID_HANDLE);
    else
        SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

BOOL
WINAPI
PowerClearRequest(HANDLE Request, ULONG Type)
{
    return PowerSetRequest(Request, Type);
}

#if (DLL_EXPORT_VERSION >= 0x600)
/*
 * @implemented
 */
BOOL
WINAPI
OpenProcessToken(IN HANDLE ProcessHandle,
                 IN DWORD DesiredAccess,
                 OUT PHANDLE TokenHandle)
{
    NTSTATUS Status;

    Status = NtOpenProcessToken(ProcessHandle, DesiredAccess, TokenHandle);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
    return TRUE;
}
#endif

/* The kernel class of a process information class, and its size */
static
BOOL
BasepProcessInformationClass(PROCESS_INFORMATION_CLASS Class,
                             PROCESSINFOCLASS *NtClass,
                             DWORD *Size)
{
    switch (Class)
    {
        case ProcessMemoryPriority:
            *NtClass = ProcessPagePriority;
            *Size = sizeof(MEMORY_PRIORITY_INFORMATION);
            return TRUE;

        case ProcessPowerThrottling:
            *NtClass = ProcessPowerThrottlingState;
            *Size = sizeof(PROCESS_POWER_THROTTLING_STATE);
            return TRUE;

        default:
            return FALSE;
    }
}

BOOL
WINAPI
GetProcessInformation(HANDLE Process,
                      PROCESS_INFORMATION_CLASS ProcessInformationClass,
                      LPVOID ProcessInformation,
                      DWORD ProcessInformationSize)
{
    PROCESSINFOCLASS NtClass;
    NTSTATUS Status;
    DWORD Size;

    if (!BasepProcessInformationClass(ProcessInformationClass, &NtClass, &Size) ||
        ProcessInformationSize != Size)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    Status = NtQueryInformationProcess(Process, NtClass, ProcessInformation, Size, NULL);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
    return TRUE;
}

BOOL
WINAPI
SetProcessInformation(HANDLE Process,
                      PROCESS_INFORMATION_CLASS ProcessInformationClass,
                      LPVOID ProcessInformation,
                      DWORD ProcessInformationSize)
{
    PROCESSINFOCLASS NtClass;
    NTSTATUS Status;
    DWORD Size;

    if (!BasepProcessInformationClass(ProcessInformationClass, &NtClass, &Size) ||
        ProcessInformationSize != Size || !ProcessInformation)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    /* Applications choose among the priorities up to normal */
    if (ProcessInformationClass == ProcessMemoryPriority &&
        ((PMEMORY_PRIORITY_INFORMATION)ProcessInformation)->MemoryPriority > MEMORY_PRIORITY_NORMAL)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    Status = NtSetInformationProcess(Process, NtClass, ProcessInformation, Size);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
    return TRUE;
}
