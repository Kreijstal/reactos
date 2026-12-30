/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            ntoskrnl/ps/query.c
 * PURPOSE:         Process Manager: Thread/Process Query/Set Information
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 *                  Thomas Weidenmueller (w3seek@reactos.org)
 *                  Eric Kohl
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* PROCESS_MITIGATION_POLICY values with their own interfaces */
#define PS_MITIGATION_DEP_POLICY    0   /* ProcessDEPPolicy */
#define PS_MITIGATION_OPTIONS_MASK  5   /* ProcessMitigationOptionsMask */

/* Debugging Level */
ULONG PspTraceLevel = 0;

/* PRIVATE FUNCTIONS *********************************************************/

NTSTATUS
NTAPI
PsReferenceProcessFilePointer(
    _In_ PEPROCESS Process,
    _Outptr_ PFILE_OBJECT *FileObject)
{
    PSECTION Section;
    PAGED_CODE();

    /* Lock the process */
    if (!ExAcquireRundownProtection(&Process->RundownProtect))
    {
        return STATUS_PROCESS_IS_TERMINATING;
    }

    /* Get the section */
    Section = Process->SectionObject;
    if (Section)
    {
        /* Get the file object and reference it */
        *FileObject = MmGetFileObjectForSection((PVOID)Section);
        ObReferenceObject(*FileObject);
    }

    /* Release the protection */
    ExReleaseRundownProtection(&Process->RundownProtect);

    /* Return status */
    return Section ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

#if DBG
static
PCSTR
PspDumpProcessInfoClassName(
    _In_ PROCESSINFOCLASS ProcessInformationClass)
{
    static CHAR UnknownClassName[11];

#define DBG_PROCESS_INFO_CLASS(InfoClass)   [InfoClass] = #InfoClass
    static const PCSTR ProcessInfoClasses[] =
    {
        DBG_PROCESS_INFO_CLASS(ProcessBasicInformation),
        DBG_PROCESS_INFO_CLASS(ProcessQuotaLimits),
        DBG_PROCESS_INFO_CLASS(ProcessVmCounters),
        DBG_PROCESS_INFO_CLASS(ProcessTimes),
        DBG_PROCESS_INFO_CLASS(ProcessBasePriority),
        DBG_PROCESS_INFO_CLASS(ProcessRaisePriority),
        DBG_PROCESS_INFO_CLASS(ProcessDebugPort),
        DBG_PROCESS_INFO_CLASS(ProcessExceptionPort),
        DBG_PROCESS_INFO_CLASS(ProcessAccessToken),
        DBG_PROCESS_INFO_CLASS(ProcessLdtInformation),
        DBG_PROCESS_INFO_CLASS(ProcessLdtSize),
        DBG_PROCESS_INFO_CLASS(ProcessDefaultHardErrorMode),
        DBG_PROCESS_INFO_CLASS(ProcessIoPortHandlers),
        DBG_PROCESS_INFO_CLASS(ProcessPooledUsageAndLimits),
        DBG_PROCESS_INFO_CLASS(ProcessWorkingSetWatch),
        DBG_PROCESS_INFO_CLASS(ProcessUserModeIOPL),
        DBG_PROCESS_INFO_CLASS(ProcessEnableAlignmentFaultFixup),
        DBG_PROCESS_INFO_CLASS(ProcessPriorityClass),
        DBG_PROCESS_INFO_CLASS(ProcessWx86Information),
        DBG_PROCESS_INFO_CLASS(ProcessHandleCount),
        DBG_PROCESS_INFO_CLASS(ProcessAffinityMask),
        DBG_PROCESS_INFO_CLASS(ProcessPriorityBoost),
        DBG_PROCESS_INFO_CLASS(ProcessDeviceMap),
        DBG_PROCESS_INFO_CLASS(ProcessSessionInformation),
        DBG_PROCESS_INFO_CLASS(ProcessForegroundInformation),
        DBG_PROCESS_INFO_CLASS(ProcessWow64Information),
        DBG_PROCESS_INFO_CLASS(ProcessImageFileName),
        DBG_PROCESS_INFO_CLASS(ProcessLUIDDeviceMapsEnabled),
        DBG_PROCESS_INFO_CLASS(ProcessBreakOnTermination),
        DBG_PROCESS_INFO_CLASS(ProcessDebugObjectHandle),
        DBG_PROCESS_INFO_CLASS(ProcessDebugFlags),
        DBG_PROCESS_INFO_CLASS(ProcessHandleTracing),
        DBG_PROCESS_INFO_CLASS(ProcessIoPriority),
        DBG_PROCESS_INFO_CLASS(ProcessExecuteFlags),
        DBG_PROCESS_INFO_CLASS(ProcessTlsInformation),
        DBG_PROCESS_INFO_CLASS(ProcessCookie),
        DBG_PROCESS_INFO_CLASS(ProcessImageInformation),
        DBG_PROCESS_INFO_CLASS(ProcessCycleTime),
        DBG_PROCESS_INFO_CLASS(ProcessPagePriority),
        DBG_PROCESS_INFO_CLASS(ProcessInstrumentationCallback),
        DBG_PROCESS_INFO_CLASS(ProcessThreadStackAllocation),
        DBG_PROCESS_INFO_CLASS(ProcessWorkingSetWatchEx),
        DBG_PROCESS_INFO_CLASS(ProcessImageFileNameWin32),
        DBG_PROCESS_INFO_CLASS(ProcessImageFileMapping),
        DBG_PROCESS_INFO_CLASS(ProcessAffinityUpdateMode),
        DBG_PROCESS_INFO_CLASS(ProcessMemoryAllocationMode),
        DBG_PROCESS_INFO_CLASS(ProcessGroupInformation),
        DBG_PROCESS_INFO_CLASS(ProcessConsoleHostProcess),
        DBG_PROCESS_INFO_CLASS(ProcessWindowInformation),
        DBG_PROCESS_INFO_CLASS(ProcessHandleInformation),
        DBG_PROCESS_INFO_CLASS(ProcessMitigationPolicy),
        DBG_PROCESS_INFO_CLASS(ProcessDynamicFunctionTableInformation),
        DBG_PROCESS_INFO_CLASS(ProcessHandleCheckingMode),
        DBG_PROCESS_INFO_CLASS(ProcessKeepAliveCount),
        DBG_PROCESS_INFO_CLASS(ProcessRevokeFileHandles),
        DBG_PROCESS_INFO_CLASS(ProcessWorkingSetControl),
        DBG_PROCESS_INFO_CLASS(ProcessHandleTable),
        DBG_PROCESS_INFO_CLASS(ProcessCheckStackExtentsMode),
        DBG_PROCESS_INFO_CLASS(ProcessCommandLineInformation),
        DBG_PROCESS_INFO_CLASS(ProcessProtectionInformation),
        DBG_PROCESS_INFO_CLASS(ProcessMemoryExhaustion),
        DBG_PROCESS_INFO_CLASS(ProcessFaultInformation),
        DBG_PROCESS_INFO_CLASS(ProcessTelemetryIdInformation),
        DBG_PROCESS_INFO_CLASS(ProcessCommitReleaseInformation),
        DBG_PROCESS_INFO_CLASS(ProcessDefaultCpuSetsInformation),
        DBG_PROCESS_INFO_CLASS(ProcessAllowedCpuSetsInformation),
        DBG_PROCESS_INFO_CLASS(ProcessSubsystemProcess),
        DBG_PROCESS_INFO_CLASS(ProcessJobMemoryInformation),
        DBG_PROCESS_INFO_CLASS(ProcessInPrivate),
        DBG_PROCESS_INFO_CLASS(ProcessRaiseUMExceptionOnInvalidHandleClose),
        DBG_PROCESS_INFO_CLASS(ProcessIumChallengeResponse),
        DBG_PROCESS_INFO_CLASS(ProcessChildProcessInformation),
        DBG_PROCESS_INFO_CLASS(ProcessHighGraphicsPriorityInformation),
        DBG_PROCESS_INFO_CLASS(ProcessSubsystemInformation),
        DBG_PROCESS_INFO_CLASS(ProcessEnergyValues),
        DBG_PROCESS_INFO_CLASS(ProcessPowerThrottlingState),
    };
#undef DBG_PROCESS_INFO_CLASS

    if (ProcessInformationClass < RTL_NUMBER_OF(ProcessInfoClasses))
    {
        return ProcessInfoClasses[ProcessInformationClass];
    }

    sprintf(UnknownClassName, "%lu", ProcessInformationClass);
    return UnknownClassName;
}

static
PCSTR
PspDumpThreadInfoClassName(
    _In_ THREADINFOCLASS ThreadInformationClass)
{
    static CHAR UnknownClassName[11];

#define DBG_THREAD_INFO_CLASS(InfoClass)   [InfoClass] = #InfoClass
    static const PCSTR ThreadInfoClasses[] =
    {
        DBG_THREAD_INFO_CLASS(ThreadBasicInformation),
        DBG_THREAD_INFO_CLASS(ThreadTimes),
        DBG_THREAD_INFO_CLASS(ThreadPriority),
        DBG_THREAD_INFO_CLASS(ThreadBasePriority),
        DBG_THREAD_INFO_CLASS(ThreadAffinityMask),
        DBG_THREAD_INFO_CLASS(ThreadImpersonationToken),
        DBG_THREAD_INFO_CLASS(ThreadDescriptorTableEntry),
        DBG_THREAD_INFO_CLASS(ThreadEnableAlignmentFaultFixup),
        DBG_THREAD_INFO_CLASS(ThreadEventPair_Reusable),
        DBG_THREAD_INFO_CLASS(ThreadQuerySetWin32StartAddress),
        DBG_THREAD_INFO_CLASS(ThreadZeroTlsCell),
        DBG_THREAD_INFO_CLASS(ThreadPerformanceCount),
        DBG_THREAD_INFO_CLASS(ThreadAmILastThread),
        DBG_THREAD_INFO_CLASS(ThreadIdealProcessor),
        DBG_THREAD_INFO_CLASS(ThreadPriorityBoost),
        DBG_THREAD_INFO_CLASS(ThreadSetTlsArrayAddress),
        DBG_THREAD_INFO_CLASS(ThreadIsIoPending),
        DBG_THREAD_INFO_CLASS(ThreadHideFromDebugger),
        DBG_THREAD_INFO_CLASS(ThreadBreakOnTermination),
        DBG_THREAD_INFO_CLASS(ThreadSwitchLegacyState),
        DBG_THREAD_INFO_CLASS(ThreadIsTerminated),
        DBG_THREAD_INFO_CLASS(ThreadLastSystemCall),
        DBG_THREAD_INFO_CLASS(ThreadIoPriority),
        DBG_THREAD_INFO_CLASS(ThreadCycleTime),
        DBG_THREAD_INFO_CLASS(ThreadPagePriority),
        DBG_THREAD_INFO_CLASS(ThreadActualBasePriority),
        DBG_THREAD_INFO_CLASS(ThreadTebInformation),
        DBG_THREAD_INFO_CLASS(ThreadCSwitchMon),
        DBG_THREAD_INFO_CLASS(ThreadCSwitchPmu),
        DBG_THREAD_INFO_CLASS(ThreadWow64Context),
        DBG_THREAD_INFO_CLASS(ThreadGroupInformation),
        DBG_THREAD_INFO_CLASS(ThreadUmsInformation),
        DBG_THREAD_INFO_CLASS(ThreadCounterProfiling),
        DBG_THREAD_INFO_CLASS(ThreadIdealProcessorEx),
        DBG_THREAD_INFO_CLASS(ThreadCpuAccountingInformation),
        DBG_THREAD_INFO_CLASS(ThreadSuspendCount),
        DBG_THREAD_INFO_CLASS(ThreadHeterogeneousCpuPolicy),
        DBG_THREAD_INFO_CLASS(ThreadContainerId),
        DBG_THREAD_INFO_CLASS(ThreadNameInformation),
        DBG_THREAD_INFO_CLASS(ThreadSelectedCpuSets),
        DBG_THREAD_INFO_CLASS(ThreadSystemThreadInformation),
        DBG_THREAD_INFO_CLASS(ThreadActualGroupAffinity),
        DBG_THREAD_INFO_CLASS(ThreadDynamicCodePolicyInfo),
        DBG_THREAD_INFO_CLASS(ThreadExplicitCaseSensitivity),
        DBG_THREAD_INFO_CLASS(ThreadWorkOnBehalfTicket),
        DBG_THREAD_INFO_CLASS(ThreadSubsystemInformation),
        DBG_THREAD_INFO_CLASS(ThreadDbgkWerReportActive),
        DBG_THREAD_INFO_CLASS(ThreadAttachContainer),
        DBG_THREAD_INFO_CLASS(ThreadManageWritesToExecutableMemory),
        DBG_THREAD_INFO_CLASS(ThreadPowerThrottlingState),
        DBG_THREAD_INFO_CLASS(ThreadWorkloadClass),
        DBG_THREAD_INFO_CLASS(ThreadCreateStateChange),
        DBG_THREAD_INFO_CLASS(ThreadApplyStateChange),
        DBG_THREAD_INFO_CLASS(ThreadStrongerBadHandleChecks),
        DBG_THREAD_INFO_CLASS(ThreadEffectiveIoPriority),
        DBG_THREAD_INFO_CLASS(ThreadEffectivePagePriority),
    };
#undef DBG_THREAD_INFO_CLASS

    if (ThreadInformationClass < RTL_NUMBER_OF(ThreadInfoClasses))
    {
        return ThreadInfoClasses[ThreadInformationClass];
    }

    sprintf(UnknownClassName, "%lu", ThreadInformationClass);
    return UnknownClassName;
}
#endif // #if DBG

/* PUBLIC FUNCTIONS **********************************************************/

/*
 * @implemented
 */
NTSTATUS
NTAPI
NtQueryInformationProcess(
    _In_ HANDLE ProcessHandle,
    _In_ PROCESSINFOCLASS ProcessInformationClass,
    _Out_writes_bytes_to_opt_(ProcessInformationLength, *ReturnLength)
        PVOID ProcessInformation,
    _In_ ULONG ProcessInformationLength,
    _Out_opt_ PULONG ReturnLength)
{
    PEPROCESS Process;
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    NTSTATUS Status;
    ULONG Length = 0;

    PAGED_CODE();

    /* Validate the information class */
    Status = DefaultQueryInfoBufferCheck(ProcessInformationClass,
                                         PsProcessInfoClass,
                                         RTL_NUMBER_OF(PsProcessInfoClass),
                                         ICIF_PROBE_READ,
                                         ProcessInformation,
                                         ProcessInformationLength,
                                         ReturnLength,
                                         NULL,
                                         PreviousMode);
    if (!NT_SUCCESS(Status))
    {
#if DBG
        DPRINT1("NtQueryInformationProcess(ProcessInformationClass: %s): Class validation failed! (Status: 0x%lx)\n",
                PspDumpProcessInfoClassName(ProcessInformationClass), Status);
#endif
        return Status;
    }

    if (((ProcessInformationClass == ProcessCookie)
#if (NTDDI_VERSION < NTDDI_VISTA)
         || (ProcessInformationClass == ProcessImageInformation)
#endif
        ) &&
        (ProcessHandle != NtCurrentProcess()))
    {
        /*
         * Retrieving the process cookie is only allowed for the calling process
         * itself! XP only allows NtCurrentProcess() as process handles even if
         * a real handle actually represents the current process. The same
         * restriction applied to ProcessImageInformation before Vista, which
         * relaxed it to accept any process handle.
         */
        return STATUS_INVALID_PARAMETER;
    }

    /* Check the information class */
    switch (ProcessInformationClass)
    {
        /* Basic process information */
        case ProcessBasicInformation:
        {
            PPROCESS_BASIC_INFORMATION ProcessBasicInfo = (PPROCESS_BASIC_INFORMATION)ProcessInformation;

            if (ProcessInformationLength != sizeof(PROCESS_BASIC_INFORMATION))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length */
            Length = sizeof(PROCESS_BASIC_INFORMATION);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                               PROCESS_QUERY_LIMITED_INFORMATION,
#else
                                               PROCESS_QUERY_INFORMATION,
#endif
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Protect writes with SEH */
            _SEH2_TRY
            {
                /* Write all the information from the EPROCESS/KPROCESS */
                ProcessBasicInfo->ExitStatus = Process->ExitStatus;
                ProcessBasicInfo->PebBaseAddress = Process->Peb;
                ProcessBasicInfo->AffinityMask = Process->Pcb.Affinity;
                ProcessBasicInfo->UniqueProcessId = (ULONG_PTR)Process->
                                                    UniqueProcessId;
                ProcessBasicInfo->InheritedFromUniqueProcessId =
                    (ULONG_PTR)Process->InheritedFromUniqueProcessId;
                ProcessBasicInfo->BasePriority = Process->Pcb.BasePriority;

            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;
        }

        /* Process quota limits */
        case ProcessQuotaLimits:
        {
            QUOTA_LIMITS_EX QuotaLimits;
            BOOLEAN Extended;

            if (ProcessInformationLength != sizeof(QUOTA_LIMITS) &&
                ProcessInformationLength != sizeof(QUOTA_LIMITS_EX))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length */
            Length = ProcessInformationLength;
            Extended = (Length == sizeof(QUOTA_LIMITS_EX));

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Indicate success */
            Status = STATUS_SUCCESS;

            RtlZeroMemory(&QuotaLimits, sizeof(QuotaLimits));

            /* Get max/min working set sizes */
            QuotaLimits.MaximumWorkingSetSize =
                Process->Vm.MaximumWorkingSetSize << PAGE_SHIFT;
            QuotaLimits.MinimumWorkingSetSize =
                Process->Vm.MinimumWorkingSetSize << PAGE_SHIFT;

            /* Get default time limits */
            QuotaLimits.TimeLimit.QuadPart = -1LL;

            /* Is quota block a default one? */
            if (Process->QuotaBlock == &PspDefaultQuotaBlock)
            {
                /* Get default pools and pagefile limits */
                QuotaLimits.PagedPoolLimit = (SIZE_T)-1;
                QuotaLimits.NonPagedPoolLimit = (SIZE_T)-1;
                QuotaLimits.PagefileLimit = (SIZE_T)-1;
            }
            else
            {
                /* Get limits from non-default quota block */
                QuotaLimits.PagedPoolLimit =
                    Process->QuotaBlock->QuotaEntry[PsPagedPool].Limit;
                QuotaLimits.NonPagedPoolLimit =
                    Process->QuotaBlock->QuotaEntry[PsNonPagedPool].Limit;
                QuotaLimits.PagefileLimit =
                    Process->QuotaBlock->QuotaEntry[PsPageFile].Limit;
            }

            /* Get additional information, if needed */
            if (Extended)
            {
                QuotaLimits.Flags |= (Process->Vm.Flags.MaximumWorkingSetHard ?
                    QUOTA_LIMITS_HARDWS_MAX_ENABLE : QUOTA_LIMITS_HARDWS_MAX_DISABLE);
                QuotaLimits.Flags |= (Process->Vm.Flags.MinimumWorkingSetHard ?
                    QUOTA_LIMITS_HARDWS_MIN_ENABLE : QUOTA_LIMITS_HARDWS_MIN_DISABLE);

                /* FIXME: Get the correct information */
                //QuotaLimits.WorkingSetLimit = (SIZE_T)-1; // Not used on Win2k3, it is set to 0
                QuotaLimits.CpuRateLimit.RateData = 0;
            }

            /* Protect writes with SEH */
            _SEH2_TRY
            {
                RtlCopyMemory(ProcessInformation, &QuotaLimits, Length);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;
        }

        case ProcessIoCounters:
        {
            PIO_COUNTERS IoCounters = (PIO_COUNTERS)ProcessInformation;
            PROCESS_VALUES ProcessValues;

            if (ProcessInformationLength != sizeof(IO_COUNTERS))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            Length = sizeof(IO_COUNTERS);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                               PROCESS_QUERY_LIMITED_INFORMATION,
#else
                                               PROCESS_QUERY_INFORMATION,
#endif
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Query IO counters from the process */
            KeQueryValuesProcess(&Process->Pcb, &ProcessValues);

            _SEH2_TRY
            {
                RtlCopyMemory(IoCounters, &ProcessValues.IoInfo, sizeof(IO_COUNTERS));
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Ignore exception */
            }
            _SEH2_END;

            /* Set status to success in any case */
            Status = STATUS_SUCCESS;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;
        }

        /* Timing */
        case ProcessTimes:
        {
            PKERNEL_USER_TIMES ProcessTime = (PKERNEL_USER_TIMES)ProcessInformation;
            ULONG UserTime, KernelTime;

            /* Set the return length */
            if (ProcessInformationLength != sizeof(KERNEL_USER_TIMES))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            Length = sizeof(KERNEL_USER_TIMES);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                               PROCESS_QUERY_LIMITED_INFORMATION,
#else
                                               PROCESS_QUERY_INFORMATION,
#endif
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Protect writes with SEH */
            _SEH2_TRY
            {
                /* Copy time information from EPROCESS/KPROCESS */
                KernelTime = KeQueryRuntimeProcess(&Process->Pcb, &UserTime);
                ProcessTime->CreateTime = Process->CreateTime;
                ProcessTime->UserTime.QuadPart = (LONGLONG)UserTime * KeMaximumIncrement;
                ProcessTime->KernelTime.QuadPart = (LONGLONG)KernelTime * KeMaximumIncrement;
                ProcessTime->ExitTime = Process->ExitTime;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;
        }

        /* Process Debug Port */
        case ProcessDebugPort:

            if (ProcessInformationLength != sizeof(HANDLE))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Protect write with SEH */
            _SEH2_TRY
            {
                /* Return whether or not we have a debug port */
                *(PHANDLE)ProcessInformation = (Process->DebugPort ?
                                                (HANDLE)-1 : NULL);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            if (NT_SUCCESS(Status))
                Length = sizeof(HANDLE);

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;

        case ProcessHandleCount:
        {
            ULONG HandleCount;

            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length*/
            Length = sizeof(ULONG);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                               PROCESS_QUERY_LIMITED_INFORMATION,
#else
                                               PROCESS_QUERY_INFORMATION,
#endif
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Count the number of handles this process has */
            HandleCount = ObGetProcessHandleCount(Process);

            /* Protect write in SEH */
            _SEH2_TRY
            {
                /* Return the count of handles */
                *(PULONG)ProcessInformation = HandleCount;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;
        }

        case ProcessHandleInformation:
        {
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_LIMITED_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            _SEH2_TRY
            {
                Status = ObQueryProcessHandleInformation(Process,
                                                         ProcessInformation,
                                                         ProcessInformationLength,
                                                         ReturnLength);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            ObDereferenceObject(Process);
            break;
        }

        /* The handle values of the process, as ULONGs */
        case ProcessHandleTable:
        {
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            _SEH2_TRY
            {
                Status = ObQueryProcessHandleTable(Process,
                                                   ProcessInformation,
                                                   ProcessInformationLength,
                                                   &Length);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            ObDereferenceObject(Process);
            break;
        }

        /* Session ID for the process */
        case ProcessSessionInformation:
        {
            PPROCESS_SESSION_INFORMATION SessionInfo = (PPROCESS_SESSION_INFORMATION)ProcessInformation;

            if (ProcessInformationLength != sizeof(PROCESS_SESSION_INFORMATION))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length*/
            Length = sizeof(PROCESS_SESSION_INFORMATION);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Enter SEH for write safety */
            _SEH2_TRY
            {
                /* Write back the Session ID */
                SessionInfo->SessionId = PsGetProcessSessionId(Process);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;
        }

        /* Virtual Memory Statistics */
        case ProcessVmCounters:
        {
            PVM_COUNTERS VmCounters = (PVM_COUNTERS)ProcessInformation;

            /* Validate the input length */
            if ((ProcessInformationLength != sizeof(VM_COUNTERS)) &&
                (ProcessInformationLength != sizeof(VM_COUNTERS_EX)))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                               PROCESS_QUERY_LIMITED_INFORMATION,
#else
                                               PROCESS_QUERY_INFORMATION,
#endif
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
#if (NTDDI_VERSION >= NTDDI_VISTA)
            if (Status == STATUS_ACCESS_DENIED)
            {
                Status = ObReferenceObjectByHandle(ProcessHandle,
                                                   PROCESS_QUERY_INFORMATION,
                                                   PsProcessType,
                                                   PreviousMode,
                                                   (PVOID*)&Process,
                                                   NULL);
            }
#endif
            if (!NT_SUCCESS(Status)) break;

            /* Enter SEH for write safety */
            _SEH2_TRY
            {
                /* Return data from EPROCESS */
                VmCounters->PeakVirtualSize = Process->PeakVirtualSize;
                VmCounters->VirtualSize = Process->VirtualSize;
                VmCounters->PageFaultCount = Process->Vm.PageFaultCount;
                VmCounters->PeakWorkingSetSize = Process->Vm.PeakWorkingSetSize;
                VmCounters->WorkingSetSize = Process->Vm.WorkingSetSize;
                VmCounters->QuotaPeakPagedPoolUsage = Process->QuotaPeak[PsPagedPool];
                VmCounters->QuotaPagedPoolUsage = Process->QuotaUsage[PsPagedPool];
                VmCounters->QuotaPeakNonPagedPoolUsage = Process->QuotaPeak[PsNonPagedPool];
                VmCounters->QuotaNonPagedPoolUsage = Process->QuotaUsage[PsNonPagedPool];
                VmCounters->PagefileUsage = Process->CommitCharge << PAGE_SHIFT;
                VmCounters->PeakPagefileUsage = Process->CommitChargePeak << PAGE_SHIFT;
                if (ProcessInformationLength == sizeof(VM_COUNTERS_EX))
                {
                    ((PVM_COUNTERS_EX)VmCounters)->PrivateUsage =
                        VmCounters->PagefileUsage;
                }

                /* Set the return length */
                Length = ProcessInformationLength;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;
        }

        /* Hard Error Processing Mode */
        case ProcessDefaultHardErrorMode:

            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length*/
            Length = sizeof(ULONG);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Enter SEH for writing back data */
            _SEH2_TRY
            {
                /* Write the current processing mode */
                *(PULONG)ProcessInformation = Process->
                                              DefaultHardErrorProcessing;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;

        /* Priority Boosting status */
        case ProcessPriorityBoost:

            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length */
            Length = sizeof(ULONG);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                               PROCESS_QUERY_LIMITED_INFORMATION,
#else
                                               PROCESS_QUERY_INFORMATION,
#endif
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Enter SEH for writing back data */
            _SEH2_TRY
            {
                /* Return boost status */
                *(PULONG)ProcessInformation = Process->Pcb.DisableBoost ?
                                              TRUE : FALSE;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;

        /* DOS Device Map */
        case ProcessDeviceMap:
        {
            ULONG Flags;

            if (ProcessInformationLength == sizeof(PROCESS_DEVICEMAP_INFORMATION_EX))
            {
                /* Protect read in SEH */
                _SEH2_TRY
                {
                    PPROCESS_DEVICEMAP_INFORMATION_EX DeviceMapEx = ProcessInformation;

                    Flags = DeviceMapEx->Flags;
                }
                _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
                {
                    /* Get the exception code */
                    Status = _SEH2_GetExceptionCode();
                    _SEH2_YIELD(break);
                }
                _SEH2_END;

                /* Only one flag is supported and it needs LUID mappings */
                if ((Flags & ~PROCESS_LUID_DOSDEVICES_ONLY) != 0 ||
                    !ObIsLUIDDeviceMapsEnabled())
                {
                    Status = STATUS_INVALID_PARAMETER;
                    break;
                }
            }
            else
            {
                /* This has to be the size of the Query union field for x64 compatibility! */
                if (ProcessInformationLength != RTL_FIELD_SIZE(PROCESS_DEVICEMAP_INFORMATION, Query))
                {
                    Status = STATUS_INFO_LENGTH_MISMATCH;
                    break;
                }

                /* No flags for standard call */
                Flags = 0;
            }

            /* Set the return length */
            Length = ProcessInformationLength;

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Query the device map information */
            Status = ObQueryDeviceMapInformation(Process,
                                                 ProcessInformation,
                                                 Flags);

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;
        }

        /* Priority class */
        case ProcessPriorityClass:
        {
            PPROCESS_PRIORITY_CLASS PsPriorityClass = (PPROCESS_PRIORITY_CLASS)ProcessInformation;

            if (ProcessInformationLength != sizeof(PROCESS_PRIORITY_CLASS))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length*/
            Length = sizeof(PROCESS_PRIORITY_CLASS);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                               PROCESS_QUERY_LIMITED_INFORMATION,
#else
                                               PROCESS_QUERY_INFORMATION,
#endif
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Enter SEH for writing back data */
            _SEH2_TRY
            {
                /* Return current priority class */
                PsPriorityClass->PriorityClass = Process->PriorityClass;
                PsPriorityClass->Foreground = FALSE;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;
        }

        case ProcessImageFileName:
        {
            PUNICODE_STRING ImageName;

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                               PROCESS_QUERY_LIMITED_INFORMATION,
#else
                                               PROCESS_QUERY_INFORMATION,
#endif
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Get the image path */
            Status = SeLocateProcessImageName(Process, &ImageName);
            if (NT_SUCCESS(Status))
            {
                /* Set the return length */
                Length = ImageName->MaximumLength +
                         sizeof(OBJECT_NAME_INFORMATION);

                /* Make sure it's large enough */
                if (Length <= ProcessInformationLength)
                {
                    /* Enter SEH to protect write */
                    _SEH2_TRY
                    {
                        /* Copy it */
                        RtlCopyMemory(ProcessInformation,
                                      ImageName,
                                      Length);

                        /* Update pointer */
                        ((PUNICODE_STRING)ProcessInformation)->Buffer =
                            (PWSTR)((PUNICODE_STRING)ProcessInformation + 1);
                    }
                    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
                    {
                        /* Get the exception code */
                        Status = _SEH2_GetExceptionCode();
                    }
                    _SEH2_END;
                }
                else
                {
                    /* Buffer too small */
                    Status = STATUS_INFO_LENGTH_MISMATCH;
                }

                /* Free the image path */
                ExFreePoolWithTag(ImageName, TAG_SEPA);
            }
            /* Dereference the process */
            ObDereferenceObject(Process);
            break;
        }

#if (NTDDI_VERSION >= NTDDI_VISTA) || (DLL_EXPORT_VERSION >= _WIN32_WINNT_VISTA)
        case ProcessImageFileNameWin32:
        {
            PFILE_OBJECT FileObject;
            POBJECT_NAME_INFORMATION ObjectNameInformation;

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                               PROCESS_QUERY_LIMITED_INFORMATION,
#else
                                               PROCESS_QUERY_INFORMATION,
#endif
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status))
            {
                break;
            }

            /* Get the image path */
            Status = PsReferenceProcessFilePointer(Process, &FileObject);
            ObDereferenceObject(Process);
            if (!NT_SUCCESS(Status))
            {
                break;
            }
            Status = IoQueryFileDosDeviceName(FileObject, &ObjectNameInformation);
            ObDereferenceObject(FileObject);
            if (!NT_SUCCESS(Status))
            {
                break;
            }

            /* Determine return length and output */
            Length = sizeof(UNICODE_STRING) + ObjectNameInformation->Name.MaximumLength;
            if (Length <= ProcessInformationLength)
            {
                _SEH2_TRY
                {
                    PUNICODE_STRING ImageName = (PUNICODE_STRING)ProcessInformation;
                    ImageName->Length = ObjectNameInformation->Name.Length;
                    ImageName->MaximumLength = ObjectNameInformation->Name.MaximumLength;
                    if (ObjectNameInformation->Name.MaximumLength)
                    {
                        ImageName->Buffer = (PWSTR)(ImageName + 1);
                        RtlCopyMemory(ImageName->Buffer,
                                      ObjectNameInformation->Name.Buffer,
                                      ObjectNameInformation->Name.MaximumLength);
                    }
                    else
                    {
                        ASSERT(ImageName->Length == 0);
                        ImageName->Buffer = NULL;
                    }
                }
                _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
                {
                    Status = _SEH2_GetExceptionCode();
                }
                _SEH2_END;
            }
            else
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
            }
            ExFreePool(ObjectNameInformation);

            break;
        }
#endif /* (NTDDI_VERSION >= NTDDI_VISTA) || (DLL_EXPORT_VERSION >= _WIN32_WINNT_VISTA) */

        case ProcessMitigationPolicy:
        {
            PROCESS_MITIGATION_POLICY_INFORMATION MitigationInfo;

            if (ProcessInformationLength != sizeof(MitigationInfo))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            Length = sizeof(MitigationInfo);

            _SEH2_TRY
            {
                MitigationInfo = *(PPROCESS_MITIGATION_POLICY_INFORMATION)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* DEP and the options mask have their own interfaces */
            if (MitigationInfo.Policy >= PS_MITIGATION_POLICY_COUNT ||
                MitigationInfo.Policy == PS_MITIGATION_DEP_POLICY ||
                MitigationInfo.Policy == PS_MITIGATION_OPTIONS_MASK)
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            MitigationInfo.Flags = Process->MitigationPolicies[MitigationInfo.Policy];
            ObDereferenceObject(Process);

            _SEH2_TRY
            {
                *(PPROCESS_MITIGATION_POLICY_INFORMATION)ProcessInformation = MitigationInfo;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            break;
        }

        case ProcessDebugFlags:

            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length*/
            Length = sizeof(ULONG);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Enter SEH for writing back data */
            _SEH2_TRY
            {
                /* Return the debug flag state */
                *(PULONG)ProcessInformation = Process->NoDebugInherit ? 0 : 1;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;

        case ProcessBreakOnTermination:

            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length */
            Length = sizeof(ULONG);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Enter SEH for writing back data */
            _SEH2_TRY
            {
                /* Return the BreakOnTermination state */
                *(PULONG)ProcessInformation = Process->BreakOnTermination;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;

        /* Per-process security cookie */
        case ProcessCookie:
        {
            ULONG Cookie;

            if (ProcessInformationLength != sizeof(ULONG))
            {
                /* Length size wrong, bail out */
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Get the current process and cookie */
            Process = PsGetCurrentProcess();
            Cookie = Process->Cookie;
            if (!Cookie)
            {
                LARGE_INTEGER SystemTime;
                ULONG NewCookie;
                PKPRCB Prcb;

                /* Generate a new cookie */
                KeQuerySystemTime(&SystemTime);
                Prcb = KeGetCurrentPrcb();
                NewCookie = Prcb->KeSystemCalls ^ Prcb->InterruptTime ^
                            SystemTime.u.LowPart ^ SystemTime.u.HighPart;

                /* Set the new cookie or return the current one */
                Cookie = InterlockedCompareExchange((LONG*)&Process->Cookie,
                                                    NewCookie,
                                                    Cookie);
                if (!Cookie) Cookie = NewCookie;

                /* Set the return length */
                Length = sizeof(ULONG);
            }

            /* Indicate success */
            Status = STATUS_SUCCESS;

            /* Enter SEH to protect write */
            _SEH2_TRY
            {
                /* Write back the cookie */
                *(PULONG)ProcessInformation = Cookie;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            break;
        }

        case ProcessImageInformation:

            if (ProcessInformationLength != sizeof(SECTION_IMAGE_INFORMATION))
            {
                /* Break out */
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the length required and validate it */
            Length = sizeof(SECTION_IMAGE_INFORMATION);

            /* Reference the target process (Vista+ allows any handle) */
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Enter SEH to protect write */
            _SEH2_TRY
            {
                Status = MmGetImageInformationProcess((PSECTION_IMAGE_INFORMATION)ProcessInformation,
                                                      Process);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Let go of the process */
            ObDereferenceObject(Process);
            break;

        case ProcessDebugObjectHandle:
        {
            HANDLE DebugPort = NULL;

            if (ProcessInformationLength != sizeof(HANDLE))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Get the debug port. Continue even if this fails. */
            Status = DbgkOpenProcessDebugPort(Process, PreviousMode, &DebugPort);

            /* Let go of the process */
            ObDereferenceObject(Process);

            /* Protect write in SEH */
            _SEH2_TRY
            {
                /* Return debug port's handle */
                *(PHANDLE)ProcessInformation = DebugPort;
                Length = sizeof(HANDLE);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                if (DebugPort)
                    ObCloseHandle(DebugPort, PreviousMode);

                /* Get the exception code.
                 * Note: This overwrites any previous failure status. */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            break;
        }

        case ProcessHandleTracing:
            DPRINT1("Handle tracing not implemented: %lu\n", ProcessInformationClass);
            Status = STATUS_NOT_IMPLEMENTED;
            break;

        case ProcessLUIDDeviceMapsEnabled:

            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length */
            Length = sizeof(ULONG);

            /* Indicate success */
            Status = STATUS_SUCCESS;

            /* Protect write in SEH */
            _SEH2_TRY
            {
                /* Query Ob */
                *(PULONG)ProcessInformation = ObIsLUIDDeviceMapsEnabled();
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            break;

        case ProcessWx86Information:

            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length */
            Length = sizeof(ULONG);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Protect write in SEH */
            _SEH2_TRY
            {
                /* Return if the flag is set */
                *(PULONG)ProcessInformation = (ULONG)Process->VdmAllowed;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the process */
            ObDereferenceObject(Process);
            break;

        case ProcessWow64Information:
        {
            ULONG_PTR Wow64 = 0;

            if (ProcessInformationLength != sizeof(ULONG_PTR))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length */
            Length = sizeof(ULONG_PTR);

            /* Reference the process */
            Status = ObReferenceObjectByHandle(ProcessHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                               PROCESS_QUERY_LIMITED_INFORMATION,
#else
                                               PROCESS_QUERY_INFORMATION,
#endif
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

#if defined(_WIN64) && defined(BUILD_WOW64_ENABLED)
            /* Make sure the process isn't dying */
            if (ExAcquireRundownProtection(&Process->RundownProtect))
            {
                /* FIXME: A two-part hack: delay setting Process->Wow64Process,
                   so 64-bit NTDLL can use IO to init stuff. */
                if (IS_WOW64_PROCESS_INITIALIZING(Process))
                {
                    PsChargeProcessNonPagedPoolQuota(Process, sizeof(WOW64_PROCESS));
                    Process->Wow64Process = ExAllocatePoolWithTag(NonPagedPool, sizeof(WOW64_PROCESS), TAG_PS_WOW64);
                    if (!Process->Wow64Process)
                    {
                        PsReturnProcessNonPagedPoolQuota(Process, sizeof(WOW64_PROCESS));

                        Status = STATUS_NO_MEMORY;
                        Process->Wow64Process = UlongToPtr(1);
                    }
                    else
                    {
                        Process->Wow64Process->Wow64 = (PVOID)((ULONG_PTR)(Process->Peb) + ROUND_TO_PAGES(sizeof(PEB)));
                    }
                }

                /* Get the WOW64 process structure */
                if (Process->Wow64Process == NULL)
                {
                    Wow64 = 0;
                }
                /* FIXME */
                else if (IS_WOW64_PROCESS_INITIALIZING(Process))
                {
                    Wow64 = TRUE;
                }
                else
                {
                    Wow64 = (ULONG_PTR)Process->Wow64Process->Wow64;
                }

                /* Release the lock */
                ExReleaseRundownProtection(&Process->RundownProtect);
            }
#endif

            /* Dereference the process */
            ObDereferenceObject(Process);

            /* Protect write with SEH */
            _SEH2_TRY
            {
                /* Return the Wow64 process information */
                *(PULONG_PTR)ProcessInformation = Wow64;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            break;
        }

        case ProcessExecuteFlags:
        {
            ULONG ExecuteOptions = 0;

            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Set the return length */
            Length = sizeof(ULONG);

            if (ProcessHandle != NtCurrentProcess())
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            /* Get the options */
            Status = MmGetExecuteOptions(&ExecuteOptions);
            if (NT_SUCCESS(Status))
            {
                /* Protect write with SEH */
                _SEH2_TRY
                {
                    /* Return them */
                    *(PULONG)ProcessInformation = ExecuteOptions;
                }
                _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
                {
                    /* Get exception code */
                    Status = _SEH2_GetExceptionCode();
                }
                _SEH2_END;
            }
            break;
        }

        case ProcessLdtInformation:
            DPRINT1("VDM/16-bit not implemented: %lu\n", ProcessInformationClass);
            Status = STATUS_NOT_IMPLEMENTED;
            break;

        case ProcessWorkingSetWatch:
            DPRINT1("WS Watch not implemented: %lu\n", ProcessInformationClass);
            Status = STATUS_NOT_IMPLEMENTED;
            break;

#if (NTDDI_VERSION >= NTDDI_VISTA)
        /* The memory priority new threads of the process start with */
        case ProcessPagePriority:
        {
            PS_PAGE_PRIORITY_INFORMATION PageInfo;

            if (ProcessInformationLength != sizeof(PageInfo))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            Length = sizeof(PageInfo);

            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_LIMITED_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            PageInfo.PagePriority = Process->DefaultPagePriority;
            ObDereferenceObject(Process);

            _SEH2_TRY
            {
                *(PPS_PAGE_PRIORITY_INFORMATION)ProcessInformation = PageInfo;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            break;
        }

        case ProcessCycleTime:
        {
            PS_PROCESS_CYCLE_TIME_INFORMATION CycleInfo;

            if (ProcessInformationLength != sizeof(CycleInfo))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            Length = sizeof(CycleInfo);

            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_LIMITED_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Like Windows, include the cycles of the current quantum */
            CycleInfo.AccumulatedCycles = PsQueryTotalCycleTimeProcess(Process,
                                                                       &CycleInfo.CurrentCycleCount);
            ObDereferenceObject(Process);

            _SEH2_TRY
            {
                *(PPS_PROCESS_CYCLE_TIME_INFORMATION)ProcessInformation = CycleInfo;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            break;
        }
#endif

        case ProcessPowerThrottlingState:
        {
            POWER_THROTTLING_PROCESS_STATE Throttling;

            if (ProcessInformationLength != sizeof(Throttling))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            Length = sizeof(Throttling);

            Status = ObReferenceObjectByHandle(ProcessHandle,
                                               PROCESS_QUERY_LIMITED_INFORMATION,
                                               PsProcessType,
                                               PreviousMode,
                                               (PVOID*)&Process,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            Throttling.Version = POWER_THROTTLING_PROCESS_CURRENT_VERSION;
            Throttling.ControlMask = Process->PowerThrottling & 0xFFFF;
            Throttling.StateMask = Process->PowerThrottling >> 16;
            ObDereferenceObject(Process);

            _SEH2_TRY
            {
                *(PPOWER_THROTTLING_PROCESS_STATE)ProcessInformation = Throttling;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            break;
        }

        case ProcessIoPriority:
        case ProcessTlsInformation:
#if (NTDDI_VERSION < NTDDI_VISTA)
        case ProcessCycleTime:
        case ProcessPagePriority:
#endif
        case ProcessThreadStackAllocation:
        case ProcessWorkingSetWatchEx:
        case ProcessImageFileMapping:
        case ProcessAffinityUpdateMode:
        case ProcessMemoryAllocationMode:
            Status = STATUS_NOT_IMPLEMENTED;
            break;

        case ProcessInstrumentationCallback:
            Status = STATUS_INVALID_INFO_CLASS;
            break;

        case ProcessPooledUsageAndLimits:
            DPRINT1("Pool limits not implemented: %lu\n", ProcessInformationClass);
            Status = STATUS_NOT_IMPLEMENTED;
            break;

        /* Not supported by Server 2003 */
        default:
#if DBG
            DPRINT1("Unsupported info class: %s\n", PspDumpProcessInfoClassName(ProcessInformationClass));
#endif
            Status = STATUS_INVALID_INFO_CLASS;
    }

    /* Check if caller wants the return length and if there is one */
    if (ReturnLength != NULL && Length != 0)
    {
        /* Protect write with SEH */
        _SEH2_TRY
        {
            *ReturnLength = Length;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            /* Get exception code.
             * Note: This overwrites any previous failure status. */
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }

    return Status;
}

/*
 * @implemented
 */
NTSTATUS
NTAPI
NtSetInformationProcess(
    _In_ HANDLE ProcessHandle,
    _In_ PROCESSINFOCLASS ProcessInformationClass,
    _In_reads_bytes_(ProcessInformationLength) PVOID ProcessInformation,
    _In_ ULONG ProcessInformationLength)
{
    PEPROCESS Process;
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    ACCESS_MASK Access;
    NTSTATUS Status;
    HANDLE PortHandle = NULL;
    HANDLE TokenHandle = NULL;
    HANDLE DirectoryHandle = NULL;
    PROCESS_SESSION_INFORMATION SessionInfo = {0};
    PROCESS_PRIORITY_CLASS PriorityClass = {0};
    PROCESS_FOREGROUND_BACKGROUND Foreground = {0};
    PVOID ExceptionPort;
    ULONG Break;
    KAFFINITY ValidAffinity, Affinity = 0;
    KPRIORITY BasePriority = 0;
    UCHAR MemoryPriority = 0;
    BOOLEAN DisableBoost = 0;
    ULONG DefaultHardErrorMode = 0;
    ULONG DebugFlags = 0, EnableFixup = 0, Boost = 0;
    ULONG NoExecute = 0, VdmPower = 0;
    BOOLEAN HasPrivilege;
    PLIST_ENTRY Next;
    PETHREAD Thread;
    PAGED_CODE();

    /* Validate the information class */
    Status = DefaultSetInfoBufferCheck(ProcessInformationClass,
                                       PsProcessInfoClass,
                                       RTL_NUMBER_OF(PsProcessInfoClass),
                                       ProcessInformation,
                                       ProcessInformationLength,
                                       PreviousMode);
    if (!NT_SUCCESS(Status))
    {
#if DBG
        DPRINT1("NtSetInformationProcess(ProcessInformationClass: %s): Class validation failed! (Status: 0x%lx)\n",
                PspDumpProcessInfoClassName(ProcessInformationClass), Status);
#endif
        return Status;
    }

    /* Check what class this is */
    Access = PROCESS_SET_INFORMATION;
    if (ProcessInformationClass == ProcessSessionInformation)
    {
        /* Setting the Session ID needs a special mask */
        Access |= PROCESS_SET_SESSIONID;
    }
    else if (ProcessInformationClass == ProcessExceptionPort)
    {
        /* Setting the exception port needs a special mask */
        Access |= PROCESS_SUSPEND_RESUME;
    }

    /* Reference the process */
    Status = ObReferenceObjectByHandle(ProcessHandle,
                                       Access,
                                       PsProcessType,
                                       PreviousMode,
                                       (PVOID*)&Process,
                                       NULL);
    if (!NT_SUCCESS(Status)) return Status;

    /* Check what kind of information class this is */
    switch (ProcessInformationClass)
    {
        case ProcessWx86Information:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Capture the boolean */
                VdmPower = *(PULONG)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Getting VDM powers requires the SeTcbPrivilege */
            if (!SeSinglePrivilegeCheck(SeTcbPrivilege, PreviousMode))
            {
                /* We don't hold the privilege, bail out */
                Status = STATUS_PRIVILEGE_NOT_HELD;
                DPRINT1("Need TCB privilege\n");
                break;
            }

            /* Set or clear the flag */
            if (VdmPower)
            {
                PspSetProcessFlag(Process, PSF_VDM_ALLOWED_BIT);
            }
            else
            {
                PspClearProcessFlag(Process, PSF_VDM_ALLOWED_BIT);
            }
            break;

        /* Error/Exception Port */
        case ProcessExceptionPort:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(HANDLE))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Capture the handle */
                PortHandle = *(PHANDLE)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Setting the error port requires the SeTcbPrivilege */
            if (!SeSinglePrivilegeCheck(SeTcbPrivilege, PreviousMode))
            {
                /* We don't hold the privilege, bail out */
                Status = STATUS_PRIVILEGE_NOT_HELD;
                break;
            }

            /* Get the LPC Port */
            Status = ObReferenceObjectByHandle(PortHandle,
                                               0,
                                               LpcPortObjectType,
                                               PreviousMode,
                                               (PVOID)&ExceptionPort,
                                               NULL);
            if (!NT_SUCCESS(Status)) break;

            /* Change the pointer */
            if (InterlockedCompareExchangePointer(&Process->ExceptionPort,
                                                  ExceptionPort,
                                                  NULL))
            {
                /* We already had one, fail */
                ObDereferenceObject(ExceptionPort);
                Status = STATUS_PORT_ALREADY_SET;
            }
            break;

        /* Security Token */
        case ProcessAccessToken:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(PROCESS_ACCESS_TOKEN))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Save the token handle */
                TokenHandle = ((PPROCESS_ACCESS_TOKEN)ProcessInformation)->
                               Token;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Assign the actual token */
            Status = PspSetPrimaryToken(Process, TokenHandle, NULL);
            break;

        /* Hard error processing */
        case ProcessDefaultHardErrorMode:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for direct buffer read */
            _SEH2_TRY
            {
                DefaultHardErrorMode = *(PULONG)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Set the mode */
            Process->DefaultHardErrorProcessing = DefaultHardErrorMode;

            /* Call Ke for the update */
            if (DefaultHardErrorMode & SEM_NOALIGNMENTFAULTEXCEPT)
            {
                KeSetAutoAlignmentProcess(&Process->Pcb, TRUE);
            }
            else
            {
                KeSetAutoAlignmentProcess(&Process->Pcb, FALSE);
            }
            Status = STATUS_SUCCESS;
            break;

        /* Session ID */
        case ProcessSessionInformation:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(PROCESS_SESSION_INFORMATION))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for capture */
            _SEH2_TRY
            {
                /* Capture the caller's buffer */
                SessionInfo = *(PPROCESS_SESSION_INFORMATION)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Setting the session id requires the SeTcbPrivilege */
            if (!SeSinglePrivilegeCheck(SeTcbPrivilege, PreviousMode))
            {
                /* We don't hold the privilege, bail out */
                Status = STATUS_PRIVILEGE_NOT_HELD;
                break;
            }

            /*
             * Since we cannot change the session ID of the given
             * process anymore because it is set once and for all
             * at process creation time and because it is stored
             * inside the Process->Session structure managed by MM,
             * we fake changing it: we just return success if the
             * user-defined value is the same as the session ID of
             * the process, and otherwise we fail.
             */
            if (SessionInfo.SessionId == PsGetProcessSessionId(Process))
            {
                Status = STATUS_SUCCESS;
            }
            else
            {
                Status = STATUS_ACCESS_DENIED;
            }

            break;

        case ProcessPriorityClass:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(PROCESS_PRIORITY_CLASS))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for capture */
            _SEH2_TRY
            {
                /* Capture the caller's buffer */
                PriorityClass = *(PPROCESS_PRIORITY_CLASS)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Return the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Check for invalid PriorityClass value */
            if (PriorityClass.PriorityClass > PROCESS_PRIORITY_CLASS_ABOVE_NORMAL)
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            KeEnterCriticalRegion();
            ExAcquirePushLockExclusive(&Process->ProcessLock);

            if ((PriorityClass.PriorityClass != Process->PriorityClass) &&
                (PriorityClass.PriorityClass == PROCESS_PRIORITY_CLASS_REALTIME))
            {
                ExReleasePushLockExclusive(&Process->ProcessLock);
                KeLeaveCriticalRegion();

                /* The privilege check may acquire the process lock */
                HasPrivilege = SeCheckPrivilegedObject(SeIncreaseBasePriorityPrivilege,
                                                       ProcessHandle,
                                                       PROCESS_SET_INFORMATION,
                                                       PreviousMode);

                KeEnterCriticalRegion();
                ExAcquirePushLockExclusive(&Process->ProcessLock);
                if (!HasPrivilege &&
                    (PriorityClass.PriorityClass != Process->PriorityClass))
                {
                    ExReleasePushLockExclusive(&Process->ProcessLock);
                    KeLeaveCriticalRegion();
                    ObDereferenceObject(Process);
                    DPRINT1("Privilege to change priority to realtime lacking\n");
                    return STATUS_PRIVILEGE_NOT_HELD;
                }
            }

            /* Check if we have a job */
            if (Process->Job)
            {
                DPRINT1("Jobs not yet supported\n");
            }

            /* Set process priority class */
            Process->PriorityClass = PriorityClass.PriorityClass;

            /* Set process priority mode (foreground or background) */
            PspSetProcessPriorityAndQuantum(Process,
                                            PriorityClass.Foreground ?
                                            PsProcessPriorityForeground :
                                            PsProcessPriorityBackground);

            ExReleasePushLockExclusive(&Process->ProcessLock);
            KeLeaveCriticalRegion();

            Status = STATUS_SUCCESS;
            break;

        case ProcessForegroundInformation:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(PROCESS_FOREGROUND_BACKGROUND))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for capture */
            _SEH2_TRY
            {
                /* Capture the caller's buffer */
                Foreground = *(PPROCESS_FOREGROUND_BACKGROUND)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Return the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Set process priority mode (foreground or background) */
            PsSetProcessPriorityByClass(Process,
                                        Foreground.Foreground ?
                                        PsProcessPriorityForeground :
                                        PsProcessPriorityBackground);
            Status = STATUS_SUCCESS;
            break;

        case ProcessBasePriority:

            /* Validate input length */
            if (ProcessInformationLength != sizeof(KPRIORITY))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for direct buffer read */
            _SEH2_TRY
            {
                BasePriority = *(KPRIORITY*)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Break = 0;
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Extract the memory priority out of there */
            if (BasePriority & 0x80000000)
            {
                MemoryPriority = MEMORY_PRIORITY_FOREGROUND;
                BasePriority &= ~0x80000000;
            }
            else
            {
                MemoryPriority = MEMORY_PRIORITY_BACKGROUND;
            }

            /* Validate the number */
            if ((BasePriority > HIGH_PRIORITY) || (BasePriority <= LOW_PRIORITY))
            {
                ObDereferenceObject(Process);
                return STATUS_INVALID_PARAMETER;
            }

            /* Check if the new base is higher */
            KeEnterCriticalRegion();
            ExAcquirePushLockExclusive(&Process->ProcessLock);
            if (BasePriority > Process->Pcb.BasePriority)
            {
                ExReleasePushLockExclusive(&Process->ProcessLock);
                KeLeaveCriticalRegion();

                /* The privilege check may acquire the process lock. */
                HasPrivilege = SeCheckPrivilegedObject(SeIncreaseBasePriorityPrivilege,
                                                       ProcessHandle,
                                                       PROCESS_SET_INFORMATION,
                                                       PreviousMode);

                KeEnterCriticalRegion();
                ExAcquirePushLockExclusive(&Process->ProcessLock);
                if (!HasPrivilege && (BasePriority > Process->Pcb.BasePriority))
                {
                    ExReleasePushLockExclusive(&Process->ProcessLock);
                    KeLeaveCriticalRegion();
                    ObDereferenceObject(Process);
                    DPRINT1("Privilege to change priority from %lx to %lx lacking\n", Process->Pcb.BasePriority, BasePriority);
                    return STATUS_PRIVILEGE_NOT_HELD;
                }
            }

            /* Call Ke */
            KeSetPriorityAndQuantumProcess(&Process->Pcb, BasePriority, 0);

            /* Now set the memory priority */
            MmSetMemoryPriorityProcess(Process, MemoryPriority);
            ExReleasePushLockExclusive(&Process->ProcessLock);
            KeLeaveCriticalRegion();
            Status = STATUS_SUCCESS;
            break;

        case ProcessRaisePriority:

            /* Validate input length */
            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for direct buffer read */
            _SEH2_TRY
            {
                Boost = *(PULONG)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Break = 0;
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Make sure the process isn't dying */
            if (ExAcquireRundownProtection(&Process->RundownProtect))
            {
                /* Lock it */
                KeEnterCriticalRegion();
                ExAcquirePushLockShared(&Process->ProcessLock);

                /* Loop the threads */
                for (Next = Process->ThreadListHead.Flink;
                     Next != &Process->ThreadListHead;
                     Next = Next->Flink)
                {
                    /* Call Ke for the thread */
                    Thread = CONTAINING_RECORD(Next, ETHREAD, ThreadListEntry);
                    KeBoostPriorityThread(&Thread->Tcb, Boost);
                }

                /* Release the lock and rundown */
                ExReleasePushLockShared(&Process->ProcessLock);
                KeLeaveCriticalRegion();
                ExReleaseRundownProtection(&Process->RundownProtect);

                /* Set success code */
                Status = STATUS_SUCCESS;
            }
            else
            {
                /* Avoid race conditions */
                Status = STATUS_PROCESS_IS_TERMINATING;
            }
            break;

        case ProcessBreakOnTermination:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for direct buffer read */
            _SEH2_TRY
            {
                Break = *(PULONG)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Break = 0;
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Setting 'break on termination' requires the SeDebugPrivilege */
            if (!SeSinglePrivilegeCheck(SeDebugPrivilege, PreviousMode))
            {
                /* We don't hold the privilege, bail out */
                Status = STATUS_PRIVILEGE_NOT_HELD;
                break;
            }

            /* Set or clear the flag */
            if (Break)
            {
                PspSetProcessFlag(Process, PSF_BREAK_ON_TERMINATION_BIT);
            }
            else
            {
                PspClearProcessFlag(Process, PSF_BREAK_ON_TERMINATION_BIT);
            }

            break;

        case ProcessAffinityMask:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(KAFFINITY))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for direct buffer read */
            _SEH2_TRY
            {
                Affinity = *(PKAFFINITY)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Break = 0;
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Make sure it's valid for the CPUs present */
            ValidAffinity = Affinity & KeActiveProcessors;
            if (!Affinity || (ValidAffinity != Affinity))
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            /* Check if it's within job affinity limits */
            if (Process->Job)
            {
                PEJOB Job = Process->Job;
                ULONG_PTR JobAffinity = 0;

                KeEnterGuardedRegion();
                ExAcquireResourceSharedLite(&Job->JobLock, TRUE);

                if (Job->LimitFlags & JOB_OBJECT_LIMIT_AFFINITY)
                {
                    JobAffinity = Job->Affinity;
                }

                ExReleaseResourceLite(&Job->JobLock);
                KeLeaveGuardedRegion();

                if ((JobAffinity != 0) &&
                    ((Affinity & JobAffinity) != Affinity))
                {
                    Status = STATUS_INVALID_PARAMETER;
                    break;
                }
            }

            /* Make sure the process isn't dying */
            if (ExAcquireRundownProtection(&Process->RundownProtect))
            {
                /* Lock it */
                KeEnterCriticalRegion();
                ExAcquirePushLockShared(&Process->ProcessLock);

                /* Call Ke to do the work */
                KeSetAffinityProcess(&Process->Pcb, ValidAffinity);

                /* Release the lock and rundown */
                ExReleasePushLockShared(&Process->ProcessLock);
                KeLeaveCriticalRegion();
                ExReleaseRundownProtection(&Process->RundownProtect);

                /* Set success code */
                Status = STATUS_SUCCESS;
            }
            else
            {
                /* Avoid race conditions */
                Status = STATUS_PROCESS_IS_TERMINATING;
            }
            break;

        /* Priority Boosting status */
        case ProcessPriorityBoost:

            /* Validate input length */
            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for direct buffer read */
            _SEH2_TRY
            {
                DisableBoost = *(PBOOLEAN)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Break = 0;
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Make sure the process isn't dying */
            if (ExAcquireRundownProtection(&Process->RundownProtect))
            {
                /* Lock it */
                KeEnterCriticalRegion();
                ExAcquirePushLockShared(&Process->ProcessLock);

                /* Call Ke to do the work */
                KeSetDisableBoostProcess(&Process->Pcb, DisableBoost);

                /* Loop the threads too */
                for (Next = Process->ThreadListHead.Flink;
                     Next != &Process->ThreadListHead;
                     Next = Next->Flink)
                {
                    /* Call Ke for the thread */
                    Thread = CONTAINING_RECORD(Next, ETHREAD, ThreadListEntry);
                    KeSetDisableBoostThread(&Thread->Tcb, DisableBoost);
                }

                /* Release the lock and rundown */
                ExReleasePushLockShared(&Process->ProcessLock);
                KeLeaveCriticalRegion();
                ExReleaseRundownProtection(&Process->RundownProtect);

                /* Set success code */
                Status = STATUS_SUCCESS;
            }
            else
            {
                /* Avoid race conditions */
                Status = STATUS_PROCESS_IS_TERMINATING;
            }
            break;

        case ProcessMitigationPolicy:
        {
            PROCESS_MITIGATION_POLICY_INFORMATION MitigationInfo;
            ULONG Current;

            if (ProcessInformationLength != sizeof(MitigationInfo))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            _SEH2_TRY
            {
                MitigationInfo = *(PPROCESS_MITIGATION_POLICY_INFORMATION)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /*
             * A process sets its own policies, and only turns them on. DEP
             * and the options mask have their own interfaces.
             */
            if (Process != PsGetCurrentProcess() ||
                MitigationInfo.Policy >= PS_MITIGATION_POLICY_COUNT ||
                MitigationInfo.Policy == PS_MITIGATION_DEP_POLICY ||
                MitigationInfo.Policy == PS_MITIGATION_OPTIONS_MASK)
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            Current = Process->MitigationPolicies[MitigationInfo.Policy];
            if (Current & ~MitigationInfo.Flags)
            {
                Status = STATUS_ACCESS_DENIED;
                break;
            }

            /*
             * The policies are recorded and reported, but not enforced yet:
             * GetProcessMitigationPolicy(ProcessMitigationOptionsMask) only
             * advertises DEP. Software like the Chromium sandbox sets them
             * on every Windows 10, and treats a failure as fatal.
             */
            if (MitigationInfo.Flags & ~Current)
            {
                DPRINT1("%.16s: mitigation policy %lu flags 0x%lx recorded, not enforced\n",
                        Process->ImageFileName, MitigationInfo.Policy, MitigationInfo.Flags);
                InterlockedOr((PLONG)&Process->MitigationPolicies[MitigationInfo.Policy],
                              MitigationInfo.Flags);
            }
            break;
        }

        case ProcessDebugFlags:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for direct buffer read */
            _SEH2_TRY
            {
                DebugFlags = *(PULONG)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Set the mode */
            if (DebugFlags & ~1)
            {
                Status = STATUS_INVALID_PARAMETER;
            }
            else
            {
                if (DebugFlags & 1)
                {
                    PspClearProcessFlag(Process, PSF_NO_DEBUG_INHERIT_BIT);
                }
                else
                {
                    PspSetProcessFlag(Process, PSF_NO_DEBUG_INHERIT_BIT);
                }
            }

            /* Done */
            Status = STATUS_SUCCESS;
            break;

        case ProcessEnableAlignmentFaultFixup:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(BOOLEAN))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for direct buffer read */
            _SEH2_TRY
            {
                EnableFixup = *(PULONG)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Set the mode */
            if (EnableFixup)
            {
                Process->DefaultHardErrorProcessing |= SEM_NOALIGNMENTFAULTEXCEPT;
            }
            else
            {
                Process->DefaultHardErrorProcessing &= ~SEM_NOALIGNMENTFAULTEXCEPT;
            }

            /* Call Ke for the update */
            KeSetAutoAlignmentProcess(&Process->Pcb, FALSE);
            Status = STATUS_SUCCESS;
            break;

        case ProcessUserModeIOPL:

            /* Only TCB can do this */
            if (!SeSinglePrivilegeCheck(SeTcbPrivilege, PreviousMode))
            {
                /* We don't hold the privilege, bail out */
                DPRINT1("Need TCB to set IOPL\n");
                Status = STATUS_PRIVILEGE_NOT_HELD;
                break;
            }

            /* Only supported on x86 */
#if defined (_X86_)
            Ke386SetIOPL();
#elif defined(_M_AMD64)
            /* On x64 this function isn't implemented.
               On Windows 2003 it returns success.
               On Vista+ it returns STATUS_NOT_IMPLEMENTED. */
            if ((ExGetPreviousMode() != KernelMode) &&
                (RtlRosGetAppcompatVersion() > _WIN32_WINNT_WS03))
            {
                Status = STATUS_NOT_IMPLEMENTED;
            }
#else
            Status = STATUS_NOT_IMPLEMENTED;
#endif
            /* Done */
            break;

        case ProcessExecuteFlags:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            if (ProcessHandle != NtCurrentProcess())
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            /* Enter SEH for direct buffer read */
            _SEH2_TRY
            {
                NoExecute = *(PULONG)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Call Mm for the update */
            Status = MmSetExecuteOptions(NoExecute);
            break;

        case ProcessDeviceMap:

            /* Check buffer length */
            if (ProcessInformationLength != sizeof(HANDLE))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Capture the handle */
                DirectoryHandle = *(PHANDLE)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Call Ob to set the device map */
            Status = ObSetDeviceMap(Process, DirectoryHandle);
            break;


        /* We currently don't implement any of these */
        case ProcessLdtInformation:
        case ProcessLdtSize:
        case ProcessIoPortHandlers:
             DPRINT1("VDM/16-bit Request not implemented: %lu\n", ProcessInformationClass);
             Status = STATUS_NOT_IMPLEMENTED;
             break;

        case ProcessQuotaLimits:

            Status = PspSetQuotaLimits(Process,
                                     1,
                                     ProcessInformation,
                                     ProcessInformationLength,
                                     PreviousMode);
            break;

        case ProcessWorkingSetWatch:
            DPRINT1("WS watch not implemented\n");
            Status = STATUS_NOT_IMPLEMENTED;
            break;

        case ProcessHandleTracing:
            DPRINT1("Handle tracing not implemented\n");
            Status = STATUS_NOT_IMPLEMENTED;
            break;

#if (NTDDI_VERSION >= NTDDI_VISTA)
        /*
         * The memory priority new threads of the process start with. The
         * memory manager does not prioritize pages yet, so it is recorded.
         * Priorities above normal are for the system.
         */
        case ProcessPagePriority:
        {
            PS_PAGE_PRIORITY_INFORMATION PageInfo;
            LONG OldFlags, NewFlags;

            if (ProcessInformationLength != sizeof(PageInfo))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            _SEH2_TRY
            {
                PageInfo = *(PPS_PAGE_PRIORITY_INFORMATION)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            if (PageInfo.PagePriority > (PSF2_DEFAULT_PAGE_PRIORITY_MASK >> PSF2_DEFAULT_PAGE_PRIORITY_SHIFT))
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }
            if (PageInfo.PagePriority > 5 /* MEMORY_PRIORITY_NORMAL */ &&
                !SeSinglePrivilegeCheck(SeIncreaseBasePriorityPrivilege, PreviousMode))
            {
                Status = STATUS_PRIVILEGE_NOT_HELD;
                break;
            }

            /* The other Flags2 bits change concurrently */
            do
            {
                OldFlags = *(volatile LONG *)&Process->Flags2;
                NewFlags = (OldFlags & ~PSF2_DEFAULT_PAGE_PRIORITY_MASK) |
                           (PageInfo.PagePriority << PSF2_DEFAULT_PAGE_PRIORITY_SHIFT);
            } while (InterlockedCompareExchange((PLONG)&Process->Flags2, NewFlags, OldFlags) != OldFlags);
            break;
        }
#endif

        /*
         * Throttling the process asks for (StateMask) of the kinds it
         * controls itself (ControlMask); the others follow the system. It
         * is recorded: there is no power-aware scheduling to apply it to.
         */
        case ProcessPowerThrottlingState:
        {
            POWER_THROTTLING_PROCESS_STATE Throttling;

            if (ProcessInformationLength != sizeof(Throttling))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            _SEH2_TRY
            {
                Throttling = *(PPOWER_THROTTLING_PROCESS_STATE)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            if (Throttling.Version != POWER_THROTTLING_PROCESS_CURRENT_VERSION ||
                (Throttling.ControlMask & ~POWER_THROTTLING_PROCESS_VALID_FLAGS) ||
                (Throttling.StateMask & ~Throttling.ControlMask))
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            InterlockedExchange((PLONG)&Process->PowerThrottling,
                                Throttling.ControlMask | (Throttling.StateMask << 16));
            break;
        }

        case ProcessIoPriority:
        case ProcessTlsInformation:
        case ProcessCycleTime:
#if (NTDDI_VERSION < NTDDI_VISTA)
        case ProcessPagePriority:
#endif
        case ProcessWorkingSetWatchEx:
        case ProcessImageFileMapping:
        case ProcessAffinityUpdateMode:
        case ProcessMemoryAllocationMode:
            Status = STATUS_NOT_IMPLEMENTED;
            break;

        case ProcessThreadStackAllocation:
        {
            PPS_PROCESS_STACK_ALLOCATION_INFORMATION UserStackInfo;
            PS_PROCESS_STACK_ALLOCATION_INFORMATION StackInfo;
            PVOID StackBase = NULL;
            SIZE_T RegionSize, FreeSize;

            if (ProcessInformationLength == sizeof(StackInfo))
            {
                UserStackInfo = ProcessInformation;
            }
            else if (ProcessInformationLength ==
                     sizeof(StackInfo) + 4 * sizeof(ULONG))
            {
                UserStackInfo = (PVOID)((PUCHAR)ProcessInformation +
                                        4 * sizeof(ULONG));
            }
            else
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            _SEH2_TRY
            {
                if (PreviousMode != KernelMode)
                {
                    ProbeForWrite(UserStackInfo,
                                  sizeof(*UserStackInfo),
                                  sizeof(ULONG_PTR));
                }
                StackInfo = *UserStackInfo;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            RegionSize = StackInfo.ReserveSize;
            Status = ZwAllocateVirtualMemory(ProcessHandle,
                                             &StackBase,
                                             StackInfo.ZeroBits,
                                             &RegionSize,
                                             MEM_RESERVE,
                                             PAGE_READWRITE);
            if (!NT_SUCCESS(Status))
                break;

            _SEH2_TRY
            {
                UserStackInfo->StackBase = StackBase;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            if (!NT_SUCCESS(Status))
            {
                FreeSize = 0;
                ZwFreeVirtualMemory(ProcessHandle,
                                    &StackBase,
                                    &FreeSize,
                                    MEM_RELEASE);
            }
            break;
        }

        case ProcessInstrumentationCallback:
        {
#if defined(_M_AMD64)
            PS_PROCESS_INSTRUMENTATION_CALLBACK_INFORMATION CallbackInfo;

            _SEH2_TRY
            {
                CallbackInfo = *(PPS_PROCESS_INSTRUMENTATION_CALLBACK_INFORMATION)ProcessInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            if ((CallbackInfo.Version != 0) ||
                (CallbackInfo.Reserved != 0) ||
                ((CallbackInfo.Callback != NULL) &&
                 ((ULONG_PTR)CallbackInfo.Callback > (ULONG_PTR)MmHighestUserAddress)))
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            InterlockedExchangePointer((PVOID volatile *)&Process->InstrumentationCallback,
                                       CallbackInfo.Callback);
            Status = STATUS_SUCCESS;
#else
            Status = STATUS_NOT_SUPPORTED;
#endif
            break;
        }
        
        /* Anything else is invalid */
        default:
#if DBG
            DPRINT1("Invalid Server 2003 Info Class: %s\n", PspDumpProcessInfoClassName(ProcessInformationClass));
#endif
            Status = STATUS_INVALID_INFO_CLASS;
    }

    /* Dereference and return status */
    ObDereferenceObject(Process);
    return Status;
}

/*
 * @implemented
 */
#if (defined(_M_AMD64) || defined(_M_ARM64)) && defined(BUILD_WOW64_ENABLED)
#ifndef WOW64_CONTEXT_i386
#define WOW64_CONTEXT_i386                 0x00010000
#define WOW64_CONTEXT_CONTROL              (WOW64_CONTEXT_i386 | 0x00000001)
#define WOW64_CONTEXT_INTEGER              (WOW64_CONTEXT_i386 | 0x00000002)
#define WOW64_CONTEXT_SEGMENTS             (WOW64_CONTEXT_i386 | 0x00000004)
#define WOW64_CONTEXT_FLOATING_POINT       (WOW64_CONTEXT_i386 | 0x00000008)
#define WOW64_CONTEXT_DEBUG_REGISTERS      (WOW64_CONTEXT_i386 | 0x00000010)
#define WOW64_CONTEXT_EXTENDED_REGISTERS   (WOW64_CONTEXT_i386 | 0x00000020)

typedef struct _WOW64_FLOATING_SAVE_AREA
{
    ULONG ControlWord;
    ULONG StatusWord;
    ULONG TagWord;
    ULONG ErrorOffset;
    ULONG ErrorSelector;
    ULONG DataOffset;
    ULONG DataSelector;
    UCHAR RegisterArea[80];
    ULONG Cr0NpxState;
} WOW64_FLOATING_SAVE_AREA, *PWOW64_FLOATING_SAVE_AREA;

typedef struct _WOW64_CONTEXT
{
    ULONG ContextFlags;
    ULONG Dr0;
    ULONG Dr1;
    ULONG Dr2;
    ULONG Dr3;
    ULONG Dr6;
    ULONG Dr7;
    WOW64_FLOATING_SAVE_AREA FloatSave;
    ULONG SegGs;
    ULONG SegFs;
    ULONG SegEs;
    ULONG SegDs;
    ULONG Edi;
    ULONG Esi;
    ULONG Ebx;
    ULONG Edx;
    ULONG Ecx;
    ULONG Eax;
    ULONG Ebp;
    ULONG Eip;
    ULONG SegCs;
    ULONG EFlags;
    ULONG Esp;
    ULONG SegSs;
    UCHAR ExtendedRegisters[512];
} WOW64_CONTEXT;
#endif
#endif

#if defined(_M_ARM64) && defined(BUILD_WOW64_ENABLED)
/* FEX synchronizes the JIT state with the i386 CPU area before these calls.
 * Copy only requested groups. The TLS slot and its contents are user data. */
static NTSTATUS
PspArm64Wow64Context(HANDLE Handle, PVOID Buffer, ULONG Size,
                     KPROCESSOR_MODE Mode, BOOLEAN Set)
{
    typedef struct
    {
        USHORT Flags, Machine;
        WOW64_CONTEXT Context;
    } CPU_AREA;
    WOW64_CONTEXT Local;
    CPU_AREA *Area;
    PETHREAD Thread;
    PEPROCESS Process;
    KAPC_STATE State;
    NTSTATUS Status;
    ULONG Flags;
    PTEB Teb;

    C_ASSERT(sizeof(Local) == 716);
    if (Size != sizeof(Local))
        return STATUS_INFO_LENGTH_MISMATCH;

    RtlZeroMemory(&Local, sizeof(Local));
    _SEH2_TRY
    {
        if (Mode != KernelMode)
        {
            ProbeForRead(Buffer, Size, sizeof(ULONG));
            if (!Set)
                ProbeForWrite(Buffer, Size, sizeof(ULONG));
        }
        RtlCopyMemory(&Local, Buffer, Set ? Size : sizeof(ULONG));
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    Flags = Local.ContextFlags;
    if ((Flags & WOW64_CONTEXT_i386) == 0 || (Flags & 0xFFFF) > 0x3f)
        return STATUS_INVALID_PARAMETER;

    Status = ObReferenceObjectByHandle(Handle,
                                       Set ? THREAD_SET_CONTEXT : THREAD_GET_CONTEXT,
                                       PsThreadType, Mode, (PVOID *)&Thread, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    Process = THREAD_TO_PROCESS(Thread);
    if (!Process->Wow64Process || Thread->SystemThread)
        Status = STATUS_INVALID_PARAMETER;
    else if (!ExAcquireRundownProtection(&Thread->RundownProtect))
        Status = STATUS_THREAD_IS_TERMINATING;
    else
    {
        KeStackAttachProcess(&Process->Pcb, &State);
        _SEH2_TRY
        {
            Teb = Thread->Tcb.Teb;
            if (!Teb)
                ExRaiseStatus(STATUS_THREAD_IS_TERMINATING);
            Area = Teb->TlsSlots[1];
            if (!Area)
                ExRaiseStatus(STATUS_INVALID_PARAMETER);
            ProbeForRead(Area, sizeof(*Area), sizeof(ULONG));
            if (Area->Machine != IMAGE_FILE_MACHINE_I386)
                ExRaiseStatus(STATUS_INVALID_PARAMETER);
            if (Set)
                ProbeForWrite(&Area->Context, sizeof(Local), sizeof(ULONG));

#define COPY_GROUP(Group, First, Last) do { \
    if ((Flags & (Group)) == (Group)) { \
        SIZE_T Bytes = RTL_SIZEOF_THROUGH_FIELD(WOW64_CONTEXT, Last) - FIELD_OFFSET(WOW64_CONTEXT, First); \
        if (Set) RtlCopyMemory(&Area->Context.First, &Local.First, Bytes); \
        else RtlCopyMemory(&Local.First, &Area->Context.First, Bytes); \
    } \
} while (0)
            COPY_GROUP(WOW64_CONTEXT_DEBUG_REGISTERS, Dr0, Dr7);
            COPY_GROUP(WOW64_CONTEXT_FLOATING_POINT, FloatSave, FloatSave);
            COPY_GROUP(WOW64_CONTEXT_SEGMENTS, SegGs, SegDs);
            COPY_GROUP(WOW64_CONTEXT_INTEGER, Edi, Eax);
            COPY_GROUP(WOW64_CONTEXT_CONTROL, Ebp, SegSs);
            COPY_GROUP(WOW64_CONTEXT_EXTENDED_REGISTERS, ExtendedRegisters, ExtendedRegisters);
#undef COPY_GROUP
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
        KeUnstackDetachProcess(&State);
        ExReleaseRundownProtection(&Thread->RundownProtect);
    }
    ObDereferenceObject(Thread);

    if (NT_SUCCESS(Status) && !Set)
    {
        _SEH2_TRY
        {
            RtlCopyMemory(Buffer, &Local, Size);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }
    return Status;
}
#elif defined(_M_AMD64) && defined(BUILD_WOW64_ENABLED)
NTSTATUS
NTAPI
PsGetContextThread(
    _In_ PETHREAD Thread,
    _Inout_ PCONTEXT ThreadContext,
    _In_ KPROCESSOR_MODE PreviousMode);

NTSTATUS
NTAPI
PsSetContextThread(
    _In_ PETHREAD Thread,
    _Inout_ PCONTEXT ThreadContext,
    _In_ KPROCESSOR_MODE PreviousMode);

NTSTATUS
NTAPI
PspGetContextThreadInternal(
    _In_ PETHREAD Thread,
    _Inout_ PCONTEXT ThreadContext,
    _In_ KPROCESSOR_MODE PreviousMode,
    _In_ KPROCESSOR_MODE ContextMode);

NTSTATUS
NTAPI
PspSetContextThreadInternal(
    _In_ PETHREAD Thread,
    _Inout_ PCONTEXT ThreadContext,
    _In_ KPROCESSOR_MODE PreviousMode,
    _In_ KPROCESSOR_MODE ContextMode);

static VOID
PspWow64FpuToFxSave(
    _Out_ PXMM_SAVE_AREA32 FxSave,
    _In_ const WOW64_FLOATING_SAVE_AREA *FloatSave)
{
    ULONG Index;

    FxSave->ControlWord = (USHORT)FloatSave->ControlWord;
    FxSave->StatusWord = (USHORT)FloatSave->StatusWord;
    FxSave->ErrorOffset = FloatSave->ErrorOffset;
    FxSave->ErrorSelector = (USHORT)FloatSave->ErrorSelector;
    FxSave->ErrorOpcode = (USHORT)(FloatSave->ErrorSelector >> 16);
    FxSave->DataOffset = FloatSave->DataOffset;
    FxSave->DataSelector = (USHORT)FloatSave->DataSelector;
    FxSave->TagWord = 0;

    for (Index = 0; Index < 8; Index++)
    {
        if (((FloatSave->TagWord >> (Index * 2)) & 3) != 3)
            FxSave->TagWord |= 1 << Index;

        RtlCopyMemory(&FxSave->FloatRegisters[Index],
                      &FloatSave->RegisterArea[10 * Index],
                      10);
    }
}

static VOID
PspFxSaveToWow64Fpu(
    _Out_ PWOW64_FLOATING_SAVE_AREA FloatSave,
    _In_ const XMM_SAVE_AREA32 *FxSave)
{
    ULONG Index, Tag, StackTop;
    const M128A *Register;

    FloatSave->ControlWord = FxSave->ControlWord;
    FloatSave->StatusWord = FxSave->StatusWord;
    FloatSave->ErrorOffset = FxSave->ErrorOffset;
    FloatSave->ErrorSelector = FxSave->ErrorSelector |
                               (FxSave->ErrorOpcode << 16);
    FloatSave->DataOffset = FxSave->DataOffset;
    FloatSave->DataSelector = FxSave->DataSelector;
    FloatSave->Cr0NpxState = FxSave->StatusWord | 0xffff0000;
    FloatSave->TagWord = 0xffff0000;
    StackTop = (FxSave->StatusWord >> 11) & 7;

    for (Index = 0; Index < 8; Index++)
    {
        RtlCopyMemory(&FloatSave->RegisterArea[10 * Index],
                      &FxSave->FloatRegisters[Index],
                      10);

        if (!(FxSave->TagWord & (1 << Index)))
        {
            Tag = 3;
        }
        else
        {
            Register = &FxSave->FloatRegisters[(Index - StackTop) & 7];
            if ((Register->High & 0x7fff) == 0x7fff)
                Tag = 2;
            else if (!(Register->High & 0x7fff))
                Tag = Register->Low ? 2 : 1;
            else
                Tag = (Register->Low >> 63) ? 0 : 2;
        }

        FloatSave->TagWord |= Tag << (2 * Index);
    }
}

static VOID
PspWow64ContextToContext(
    _Out_ PCONTEXT Context,
    _In_ const WOW64_CONTEXT *Wow64Context)
{
    ULONG Flags = Wow64Context->ContextFlags & 0xffff;

    RtlZeroMemory(Context, sizeof(*Context));
    Context->ContextFlags = CONTEXT_AMD64;

    if (Flags & WOW64_CONTEXT_CONTROL)
    {
        Context->ContextFlags |= CONTEXT_CONTROL;
        Context->Rip = Wow64Context->Eip;
        Context->Rsp = Wow64Context->Esp;
        /* 32-bit code runs with these selectors only */
        Context->SegCs = KGDT64_R3_CMCODE | RPL_MASK;
        Context->SegSs = KGDT64_R3_DATA | RPL_MASK;
        Context->EFlags = Wow64Context->EFlags;
    }

    if (Flags & WOW64_CONTEXT_INTEGER)
    {
        Context->ContextFlags |= CONTEXT_INTEGER;
        Context->Rax = Wow64Context->Eax;
        Context->Rbx = Wow64Context->Ebx;
        Context->Rcx = Wow64Context->Ecx;
        Context->Rdx = Wow64Context->Edx;
        Context->Rsi = Wow64Context->Esi;
        Context->Rdi = Wow64Context->Edi;
        Context->Rbp = Wow64Context->Ebp;
    }

    if (Flags & WOW64_CONTEXT_SEGMENTS)
    {
        Context->ContextFlags |= CONTEXT_SEGMENTS;
        Context->SegDs = Wow64Context->SegDs;
        Context->SegEs = Wow64Context->SegEs;
        Context->SegFs = Wow64Context->SegFs;
        Context->SegGs = Wow64Context->SegGs;
    }

    if (Flags & WOW64_CONTEXT_DEBUG_REGISTERS)
    {
        Context->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        Context->Dr0 = Wow64Context->Dr0;
        Context->Dr1 = Wow64Context->Dr1;
        Context->Dr2 = Wow64Context->Dr2;
        Context->Dr3 = Wow64Context->Dr3;
        Context->Dr6 = Wow64Context->Dr6;
        Context->Dr7 = Wow64Context->Dr7;
    }

    if (Flags & WOW64_CONTEXT_EXTENDED_REGISTERS)
    {
        Context->ContextFlags |= CONTEXT_FLOATING_POINT;
        RtlCopyMemory(&Context->FltSave,
                      Wow64Context->ExtendedRegisters,
                      sizeof(Context->FltSave));
    }
    else if (Flags & WOW64_CONTEXT_FLOATING_POINT)
    {
        Context->ContextFlags |= CONTEXT_FLOATING_POINT;
        PspWow64FpuToFxSave(&Context->FltSave, &Wow64Context->FloatSave);
    }
}

/*
 * The 32-bit state a WoW64 thread left when it entered 64-bit code (a system
 * call): wow64.dll keeps it in the thread's CPU area, TEB TlsSlots[1]
 * (WOW64_TLS_CPURESERVED): WOW64_CPURESERVED { USHORT Flags; USHORT Machine; }
 * followed by the WOW64_CONTEXT. Copies the control, integer and segment
 * registers the caller asked for.
 */
static BOOLEAN
PspGetWow64SavedContext(
    _In_ PETHREAD Thread,
    _Inout_ PWOW64_CONTEXT Wow64Context,
    _In_ ULONG Wow64Flags)
{
    struct
    {
        USHORT Flags;
        USHORT Machine;
        WOW64_CONTEXT Context;
    } *CpuArea;
    WOW64_CONTEXT Saved;
    PTEB Teb = Thread->Tcb.Teb;
    KAPC_STATE ApcState;
    BOOLEAN Found = FALSE;

    if (!Teb)
        return FALSE;

    KeStackAttachProcess(&THREAD_TO_PROCESS(Thread)->Pcb, &ApcState);
    _SEH2_TRY
    {
        ProbeForRead(&Teb->TlsSlots[1], sizeof(PVOID), sizeof(PVOID));
        CpuArea = Teb->TlsSlots[1];
        if (CpuArea)
        {
            ProbeForRead(CpuArea, sizeof(*CpuArea), sizeof(ULONG));
            if (CpuArea->Machine == IMAGE_FILE_MACHINE_I386)
            {
                RtlCopyMemory(&Saved, &CpuArea->Context, sizeof(Saved));
                Found = TRUE;
            }
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Found = FALSE;
    }
    _SEH2_END;
    KeUnstackDetachProcess(&ApcState);

    /* Nothing saved yet: the thread has not made a system call */
    if (!Found || (Saved.ContextFlags & WOW64_CONTEXT_i386) != WOW64_CONTEXT_i386)
        return FALSE;

    Wow64Flags &= 0xffff;
    if (Wow64Flags & WOW64_CONTEXT_CONTROL)
    {
        Wow64Context->Eip = Saved.Eip;
        Wow64Context->Esp = Saved.Esp;
        Wow64Context->Ebp = Saved.Ebp;
        Wow64Context->SegCs = Saved.SegCs;
        Wow64Context->SegSs = Saved.SegSs;
        Wow64Context->EFlags = Saved.EFlags;
    }

    if (Wow64Flags & WOW64_CONTEXT_INTEGER)
    {
        Wow64Context->Ebp = Saved.Ebp;
        Wow64Context->Eax = Saved.Eax;
        Wow64Context->Ebx = Saved.Ebx;
        Wow64Context->Ecx = Saved.Ecx;
        Wow64Context->Edx = Saved.Edx;
        Wow64Context->Esi = Saved.Esi;
        Wow64Context->Edi = Saved.Edi;
    }

    if (Wow64Flags & WOW64_CONTEXT_SEGMENTS)
    {
        Wow64Context->SegDs = Saved.SegDs;
        Wow64Context->SegEs = Saved.SegEs;
        Wow64Context->SegFs = Saved.SegFs;
        Wow64Context->SegGs = Saved.SegGs;
    }

    /* A floating point state set while in the call, not loaded yet */
    if ((Saved.ContextFlags & WOW64_CONTEXT_EXTENDED_REGISTERS) == WOW64_CONTEXT_EXTENDED_REGISTERS)
    {
        if (Wow64Flags & (WOW64_CONTEXT_FLOATING_POINT & 0xffff))
            PspFxSaveToWow64Fpu(&Wow64Context->FloatSave, (PXMM_SAVE_AREA32)Saved.ExtendedRegisters);
        if (Wow64Flags & (WOW64_CONTEXT_EXTENDED_REGISTERS & 0xffff))
            RtlCopyMemory(Wow64Context->ExtendedRegisters, Saved.ExtendedRegisters,
                          sizeof(Saved.ExtendedRegisters));
    }

    return TRUE;
}

/* WOW64_CPURESERVED.Flags: the 32-bit context in the CPU area was changed */
#define PSP_WOW64_CPURESERVED_FLAG_RESET_STATE 1
/* ... and its integer registers too: Eax is not the result of the call */
#define PSP_WOW64_CPURESERVED_FLAG_RESET_INTEGER 2

/*
 * Set the 32-bit state of a WoW64 thread that is in 64-bit code (a system
 * call): it goes to the thread's CPU area with the RESET_STATE flag, and
 * KiWow64SystemCall32 (wow64.dll) loads it when the call returns, as on
 * Windows. FxSave, if given, is the new x87/SSE state. Returns FALSE if the
 * thread has no CPU area yet: it has not run any 32-bit code.
 */
static BOOLEAN
PspSetWow64SavedContext(
    _In_ PETHREAD Thread,
    _In_ const WOW64_CONTEXT *Wow64Context,
    _In_opt_ const XMM_SAVE_AREA32 *FxSave)
{
    struct
    {
        USHORT Flags;
        USHORT Machine;
        WOW64_CONTEXT Context;
    } *CpuArea;
    ULONG Flags = Wow64Context->ContextFlags & 0xffff;
    PTEB Teb = Thread->Tcb.Teb;
    KAPC_STATE ApcState;
    BOOLEAN Done = FALSE;

    if (!Teb)
        return FALSE;

    KeStackAttachProcess(&THREAD_TO_PROCESS(Thread)->Pcb, &ApcState);
    _SEH2_TRY
    {
        ProbeForRead(&Teb->TlsSlots[1], sizeof(PVOID), sizeof(PVOID));
        CpuArea = Teb->TlsSlots[1];
        if (CpuArea)
        {
            ProbeForWrite(CpuArea, sizeof(*CpuArea), sizeof(ULONG));
            if (CpuArea->Machine == IMAGE_FILE_MACHINE_I386 &&
                (CpuArea->Context.ContextFlags & WOW64_CONTEXT_i386) == WOW64_CONTEXT_i386)
            {
                if (Flags & WOW64_CONTEXT_CONTROL)
                {
                    CpuArea->Context.Eip = Wow64Context->Eip;
                    CpuArea->Context.Esp = Wow64Context->Esp;
                    CpuArea->Context.Ebp = Wow64Context->Ebp;
                    CpuArea->Context.EFlags = (Wow64Context->EFlags & EFLAGS_USER_SANITIZE) |
                                              EFLAGS_INTERRUPT_MASK;
                }

                if (Flags & WOW64_CONTEXT_INTEGER)
                {
                    CpuArea->Context.Eax = Wow64Context->Eax;
                    CpuArea->Context.Ebx = Wow64Context->Ebx;
                    CpuArea->Context.Ecx = Wow64Context->Ecx;
                    CpuArea->Context.Edx = Wow64Context->Edx;
                    CpuArea->Context.Esi = Wow64Context->Esi;
                    CpuArea->Context.Edi = Wow64Context->Edi;
                    CpuArea->Context.Ebp = Wow64Context->Ebp;
                    CpuArea->Flags |= PSP_WOW64_CPURESERVED_FLAG_RESET_INTEGER;
                }

                /* The selectors of 32-bit code are fixed (CS 0x23, FS 0x53...) */

                if (FxSave)
                {
                    RtlCopyMemory(CpuArea->Context.ExtendedRegisters, FxSave, sizeof(*FxSave));
                    CpuArea->Context.ContextFlags |= WOW64_CONTEXT_EXTENDED_REGISTERS;
                }

                /* The debug registers are not in the CPU area */
                if ((Flags & (WOW64_CONTEXT_CONTROL | WOW64_CONTEXT_INTEGER) & 0xffff) || FxSave)
                    CpuArea->Flags |= PSP_WOW64_CPURESERVED_FLAG_RESET_STATE;
                Done = TRUE;
            }
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Done = FALSE;
    }
    _SEH2_END;
    KeUnstackDetachProcess(&ApcState);

    return Done;
}

/*
 * A new WoW64 thread that starts with a start thunk of the 32-bit kernel32 is
 * at the 64-bit counterpart of the thunk, with the start routine in rcx and its
 * parameter in rdx, until wow64.dll translates that to the thunk, eax and ebx.
 */
static BOOLEAN
PspIsWow64ThreadAtStartThunk(
    _In_ PETHREAD Thread,
    _In_ const CONTEXT *Context)
{
    return (Context->SegCs == (KGDT64_R3_CODE | RPL_MASK)) &&
           (Context->Rip == (ULONG_PTR)Thread->StartAddress);
}

/*
 * Set the 32-bit state of such a thread. NativeContext is its current context,
 * Context the new one. With another eip than the one of the thread, it does not
 * start with the thunk but right there, in 32-bit code.
 */
static VOID
PspSetWow64StartContext(
    _Inout_ PCONTEXT Context,
    _In_ const CONTEXT *NativeContext)
{
    BOOLEAN Control = (Context->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL;
    BOOLEAN Integer = (Context->ContextFlags & CONTEXT_INTEGER) == CONTEXT_INTEGER;

    /* The selectors of 32-bit code are fixed */
    Context->ContextFlags &= ~(CONTEXT_SEGMENTS & ~CONTEXT_AMD64);

    if (!Control || (Context->Rip == (ULONG)NativeContext->Rip))
    {
        if (Control)
        {
            Context->Rip = NativeContext->Rip;
            Context->SegCs = NativeContext->SegCs;
            Context->SegSs = NativeContext->SegSs;
        }

        if (Integer)
        {
            Context->Rcx = Context->Rax;
            Context->Rdx = Context->Rbx;
        }
    }
    else if (!Integer)
    {
        /* Keep the registers, but where 32-bit code expects them */
        Context->ContextFlags |= CONTEXT_INTEGER;
        Context->Rax = NativeContext->Rcx;
        Context->Rbx = NativeContext->Rdx;
        Context->Rcx = 0;
        Context->Rdx = 0;
        Context->Rsi = 0;
        Context->Rdi = 0;
        Context->Rbp = 0;
    }
}

static VOID
PspContextToWow64Context(
    _Out_ PWOW64_CONTEXT Wow64Context,
    _In_ const CONTEXT *Context,
    _In_ ULONG Wow64Flags)
{
    ULONG Flags = Wow64Flags & 0xffff;

    RtlZeroMemory(Wow64Context, sizeof(*Wow64Context));
    Wow64Context->ContextFlags = WOW64_CONTEXT_i386 | Flags;

    if (Flags & WOW64_CONTEXT_CONTROL)
    {
        Wow64Context->Eip = (ULONG)Context->Rip;
        Wow64Context->Esp = (ULONG)Context->Rsp;
        Wow64Context->SegCs = Context->SegCs;
        Wow64Context->SegSs = Context->SegSs;
        Wow64Context->EFlags = Context->EFlags;
    }

    if (Flags & WOW64_CONTEXT_INTEGER)
    {
        Wow64Context->Eax = (ULONG)Context->Rax;
        Wow64Context->Ebx = (ULONG)Context->Rbx;
        Wow64Context->Ecx = (ULONG)Context->Rcx;
        Wow64Context->Edx = (ULONG)Context->Rdx;
        Wow64Context->Esi = (ULONG)Context->Rsi;
        Wow64Context->Edi = (ULONG)Context->Rdi;
        Wow64Context->Ebp = (ULONG)Context->Rbp;
    }

    if (Flags & WOW64_CONTEXT_SEGMENTS)
    {
        Wow64Context->SegDs = Context->SegDs;
        Wow64Context->SegEs = Context->SegEs;
        Wow64Context->SegFs = Context->SegFs;
        Wow64Context->SegGs = Context->SegGs;
    }

    if (Flags & WOW64_CONTEXT_DEBUG_REGISTERS)
    {
        Wow64Context->Dr0 = (ULONG)Context->Dr0;
        Wow64Context->Dr1 = (ULONG)Context->Dr1;
        Wow64Context->Dr2 = (ULONG)Context->Dr2;
        Wow64Context->Dr3 = (ULONG)Context->Dr3;
        Wow64Context->Dr6 = (ULONG)Context->Dr6;
        Wow64Context->Dr7 = (ULONG)Context->Dr7;
    }

    if (Flags & WOW64_CONTEXT_FLOATING_POINT)
        PspFxSaveToWow64Fpu(&Wow64Context->FloatSave, &Context->FltSave);

    if (Flags & WOW64_CONTEXT_EXTENDED_REGISTERS)
        RtlCopyMemory(Wow64Context->ExtendedRegisters,
                      &Context->FltSave,
                      sizeof(Context->FltSave));
}
#endif

/* Clears a TLS cell of a thread. The TEB belongs to the program: it can hold
   any address or can be gone. */
static
VOID
PspZeroTlsCell(
    _In_ PEPROCESS Process,
    _In_ PTEB Teb,
    _In_ ULONG TlsIndex)
{
    if (TlsIndex >= TLS_MINIMUM_AVAILABLE + TLS_EXPANSION_SLOTS)
        return;

    _SEH2_TRY
    {
#ifdef _WIN64
        /* The cells of a 32-bit program are in the 32-bit TEB. WOW64 uses those
           of the 64-bit TEB for itself. */
        if (Process->Wow64Process)
        {
            PTEB32 Teb32 = PS_GET_TEB32_FROM_TEB(Teb);
            PULONG Cell32 = NULL;

            if (TlsIndex < TLS_MINIMUM_AVAILABLE)
                Cell32 = (PULONG)&Teb32->TlsSlots[TlsIndex];
            else if (Teb32->TlsExpansionSlots)
                Cell32 = (PULONG)UlongToPtr(Teb32->TlsExpansionSlots) + (TlsIndex - TLS_MINIMUM_AVAILABLE);

            if (Cell32)
            {
                ProbeForWriteUlong(Cell32);
                *Cell32 = 0;
            }
        }
        else
#endif
        {
            PVOID *Cell = NULL, *ExpansionSlots;

            if (TlsIndex < TLS_MINIMUM_AVAILABLE)
            {
                Cell = &Teb->TlsSlots[TlsIndex];
            }
            else
            {
                ExpansionSlots = Teb->TlsExpansionSlots;
                if (ExpansionSlots)
                    Cell = &ExpansionSlots[TlsIndex - TLS_MINIMUM_AVAILABLE];
            }

            if (Cell)
            {
                ProbeForWritePointer(Cell);
                *Cell = NULL;
            }
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        /* Nothing to clear there */
    }
    _SEH2_END;
}

/*
 * The TEB keeps a copy of the thread's ideal processor that user mode reads
 * directly. The TEB belongs to the thread's process, so attach to it when
 * the request comes from another process.
 */
static
VOID
PspUpdateTebIdealProcessor(
    _In_ PETHREAD Thread)
{
    PEPROCESS Process = THREAD_TO_PROCESS(Thread);
    KAPC_STATE ApcState;
    BOOLEAN Attached = FALSE;
    PTEB Teb;

    Teb = Thread->Tcb.Teb;
    if (!Teb || !ExAcquireRundownProtection(&Thread->RundownProtect))
        return;

    if (Process != PsGetCurrentProcess())
    {
        KeStackAttachProcess(&Process->Pcb, &ApcState);
        Attached = TRUE;
    }

    _SEH2_TRY
    {
#if (NTDDI_VERSION >= NTDDI_WIN7)
        Teb->CurrentIdealProcessor.Group = 0;
        Teb->CurrentIdealProcessor.Number = Thread->Tcb.IdealProcessor;
#endif
        Teb->IdealProcessor = Thread->Tcb.IdealProcessor;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        NOTHING;
    }
    _SEH2_END;

    if (Attached)
        KeUnstackDetachProcess(&ApcState);

    ExReleaseRundownProtection(&Thread->RundownProtect);
}

NTSTATUS
NTAPI
NtSetInformationThread(
    _In_ HANDLE ThreadHandle,
    _In_ THREADINFOCLASS ThreadInformationClass,
    _In_reads_bytes_(ThreadInformationLength) PVOID ThreadInformation,
    _In_ ULONG ThreadInformationLength)
{
    PETHREAD Thread;
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    NTSTATUS Status;
    KPRIORITY Priority = 0;
    PEPROCESS Process;
    PTEB Teb;

    PAGED_CODE();

    /* Validate the information class */
    Status = DefaultSetInfoBufferCheck(ThreadInformationClass,
                                       PsThreadInfoClass,
                                       RTL_NUMBER_OF(PsThreadInfoClass),
                                       ThreadInformation,
                                       ThreadInformationLength,
                                       PreviousMode);
    if (!NT_SUCCESS(Status))
    {
#if DBG
        DPRINT1("NtSetInformationThread(ThreadInformationClass: %s): Class validation failed! (Status: 0x%lx)\n",
                PspDumpThreadInfoClassName(ThreadInformationClass), Status);
#endif
        return Status;
    }

    /* Check what kind of information class this is */
    switch (ThreadInformationClass)
    {
#if defined(_M_ARM64) && defined(BUILD_WOW64_ENABLED)
        case ThreadWow64Context:
            return PspArm64Wow64Context(ThreadHandle, ThreadInformation, ThreadInformationLength, PreviousMode, TRUE);
#elif defined(_M_AMD64) && defined(BUILD_WOW64_ENABLED)
        case ThreadWow64Context:
        {
            WOW64_CONTEXT Wow64Context;
            CONTEXT Context;
            CONTEXT NativeContext;

            if (ThreadInformationLength != sizeof(Wow64Context))
                return STATUS_INFO_LENGTH_MISMATCH;

            _SEH2_TRY
            {
                if (PreviousMode != KernelMode)
                    ProbeForRead(ThreadInformation, sizeof(Wow64Context), sizeof(ULONG));
                RtlCopyMemory(&Wow64Context, ThreadInformation, sizeof(Wow64Context));
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                _SEH2_YIELD(return _SEH2_GetExceptionCode());
            }
            _SEH2_END;

            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_CONTEXT,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                return Status;

            if (Thread->SystemThread)
            {
                Status = STATUS_INVALID_HANDLE;
            }
            else if (!THREAD_TO_PROCESS(Thread)->Wow64Process)
            {
                Status = STATUS_INVALID_PARAMETER;
            }
            else
            {
                RtlZeroMemory(&NativeContext, sizeof(NativeContext));
                NativeContext.ContextFlags = CONTEXT_CONTROL |
                                             CONTEXT_INTEGER |
                                             CONTEXT_FLOATING_POINT;
                Status = PspGetContextThreadInternal(Thread,
                                                     &NativeContext,
                                                     KernelMode,
                                                     UserMode);
                if (NT_SUCCESS(Status))
                {
                    PXMM_SAVE_AREA32 FxSave = NULL;

                    PspWow64ContextToContext(&Context, &Wow64Context);

                    /* The x87 part alone replaces that of the current state */
                    if ((Wow64Context.ContextFlags & WOW64_CONTEXT_EXTENDED_REGISTERS) ==
                        WOW64_CONTEXT_EXTENDED_REGISTERS)
                    {
                        FxSave = &Context.FltSave;
                    }
                    else if ((Wow64Context.ContextFlags & WOW64_CONTEXT_FLOATING_POINT) ==
                             WOW64_CONTEXT_FLOATING_POINT)
                    {
                        FxSave = &Context.FltSave;
                        RtlCopyMemory(FxSave, &NativeContext.FltSave, sizeof(*FxSave));
                        PspWow64FpuToFxSave(FxSave, &Wow64Context.FloatSave);
                    }

                    if (PspIsWow64ThreadAtStartThunk(Thread, &NativeContext))
                    {
                        PspSetWow64StartContext(&Context, &NativeContext);
                    }
                    else if (NativeContext.SegCs == (KGDT64_R3_CODE | RPL_MASK))
                    {
                        /* In 64-bit code: the thread is in a system call. Its
                           32-bit state is in the CPU area until the call returns.
                           Without one it has not run 32-bit code yet. */
                        PspSetWow64SavedContext(Thread, &Wow64Context, FxSave);
                        Context.ContextFlags &= CONTEXT_AMD64 |
                                                CONTEXT_DEBUG_REGISTERS;
                    }

                    if (Context.ContextFlags & ~CONTEXT_AMD64)
                        Status = PspSetContextThreadInternal(Thread,
                                                            &Context,
                                                            KernelMode,
                                                            UserMode);
                }
            }

            ObDereferenceObject(Thread);
            return Status;
        }
#endif

        /* Thread priority */
        case ThreadPriority:
        {
            /* Check buffer length */
            if (ThreadInformationLength != sizeof(KPRIORITY))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Get the priority */
                Priority = *(PLONG)ThreadInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Validate it */
            if ((Priority > HIGH_PRIORITY) ||
                (Priority <= LOW_PRIORITY))
            {
                /* Fail */
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            /* Check for the required privilege */
            if (Priority >= LOW_REALTIME_PRIORITY)
            {
                BOOLEAN HasPrivilege;
                HasPrivilege = SeCheckPrivilegedObject(SeIncreaseBasePriorityPrivilege,
                                                       ThreadHandle,
                                                       THREAD_SET_INFORMATION,
                                                       PreviousMode);
                if (!HasPrivilege)
                {
                    DPRINT1("Privilege to change priority to %lx lacking\n", Priority);
                    return STATUS_PRIVILEGE_NOT_HELD;
                }
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Set the priority */
            KeSetPriorityThread(&Thread->Tcb, Priority);

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadBasePriority:
        {
            /* Check buffer length */
            if (ThreadInformationLength != sizeof(LONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Get the priority */
                Priority = *(PLONG)ThreadInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Validate it */
            if ((Priority > THREAD_BASE_PRIORITY_MAX) ||
                (Priority < THREAD_BASE_PRIORITY_MIN))
            {
                /* These ones are OK */
                if ((Priority != THREAD_BASE_PRIORITY_LOWRT + 1) &&
                    (Priority != THREAD_BASE_PRIORITY_IDLE - 1))
                {
                    /* Check if the process is real time */
                    if (PsGetCurrentProcess()->PriorityClass !=
                        PROCESS_PRIORITY_CLASS_REALTIME)
                    {
                        /* It isn't, fail */
                        Status = STATUS_INVALID_PARAMETER;
                        break;
                    }
                }
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Set the base priority */
            KeSetBasePriorityThread(&Thread->Tcb, Priority);

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadAffinityMask:
        {
            KAFFINITY Affinity = 0, CombinedAffinity;

            /* Check buffer length */
            if (ThreadInformationLength != sizeof(ULONG_PTR))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Get the priority */
                Affinity = *(PULONG_PTR)ThreadInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Validate it */
            if (!Affinity)
            {
                /* Fail */
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Get the process */
            Process = (PEPROCESS)Thread->ThreadsProcess;

            /* Try to acquire rundown */
            if (ExAcquireRundownProtection(&Process->RundownProtect))
            {
                /* Lock it */
                KeEnterCriticalRegion();
                ExAcquirePushLockShared(&Process->ProcessLock);

                if (Affinity == ~(KAFFINITY)0)
                    Affinity = Process->Pcb.Affinity;

                /* Combine masks */
                CombinedAffinity = Affinity & Process->Pcb.Affinity;
                if (CombinedAffinity != Affinity)
                {
                    /* Fail */
                    Status = STATUS_INVALID_PARAMETER;
                }
                else
                {
                    /* Set the affinity */
                    KeSetAffinityThread(&Thread->Tcb, CombinedAffinity);
                }

                /* Release the lock and rundown */
                ExReleasePushLockShared(&Process->ProcessLock);
                KeLeaveCriticalRegion();
                ExReleaseRundownProtection(&Process->RundownProtect);
            }
            else
            {
                /* Too late */
                Status = STATUS_PROCESS_IS_TERMINATING;
            }

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadImpersonationToken:
        {
            HANDLE TokenHandle;

            /* Check buffer length */
            if (ThreadInformationLength != sizeof(HANDLE))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Save the token handle */
                TokenHandle = *(PHANDLE)ThreadInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_THREAD_TOKEN,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Assign the actual token */
            Status = PsAssignImpersonationToken(Thread, TokenHandle);

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadQuerySetWin32StartAddress:
        {
            PVOID Address;

            /* Check buffer length */
            if (ThreadInformationLength != sizeof(ULONG_PTR))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Get the priority */
                Address = *(PVOID*)ThreadInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Set the address */
            Thread->Win32StartAddress = Address;

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadEnableAlignmentFaultFixup:
        {
            BOOLEAN EnableFixup;

            _SEH2_TRY
            {
                EnableFixup = *(PUCHAR)ThreadInformation != 0;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            Thread->Tcb.AutoAlignment = EnableFixup;
            ObDereferenceObject(Thread);
            Status = STATUS_SUCCESS;
            break;
        }

        case ThreadIdealProcessor:
        {
            ULONG IdealProcessor;

            /* Check buffer length */
            if (ThreadInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Get the priority */
                IdealProcessor = *(PULONG)ThreadInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Validate it, MAXIMUM_PROCESSORS only queries the current one */
            if (IdealProcessor > MAXIMUM_PROCESSORS)
            {
                /* Fail */
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Set the ideal, the previous one is returned as the status */
            Status = (NTSTATUS)KeSetIdealProcessorThread(&Thread->Tcb,
                                                         (CCHAR)IdealProcessor);

            /* Update the copy in the TEB */
            PspUpdateTebIdealProcessor(Thread);

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadIdealProcessorEx:
        {
            PROCESSOR_NUMBER ProcessorNumber;
            UCHAR PreviousIdealProcessor;

            /* Check buffer length */
            if (ThreadInformationLength != sizeof(PROCESSOR_NUMBER))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            _SEH2_TRY
            {
                ProcessorNumber = *(PPROCESSOR_NUMBER)ThreadInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            if (ProcessorNumber.Group != 0 ||
                ProcessorNumber.Reserved != 0 ||
                ProcessorNumber.Number >= MAXIMUM_PROCESSORS)
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            PreviousIdealProcessor =
                KeSetIdealProcessorThread(&Thread->Tcb,
                                          (CCHAR)ProcessorNumber.Number);

            /* Keep the TEB copy the thread reads its ideal processor from */
            PspUpdateTebIdealProcessor(Thread);

            ObDereferenceObject(Thread);

            /* Like Windows, return the previous ideal processor in the buffer */
            _SEH2_TRY
            {
                ((PPROCESSOR_NUMBER)ThreadInformation)->Group = 0;
                ((PPROCESSOR_NUMBER)ThreadInformation)->Number = PreviousIdealProcessor;
                ((PPROCESSOR_NUMBER)ThreadInformation)->Reserved = 0;
                Status = STATUS_SUCCESS;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            break;
        }

        case ThreadGroupInformation:
        {
            GROUP_AFFINITY GroupAffinity;

            if (ThreadInformationLength != sizeof(GROUP_AFFINITY))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            _SEH2_TRY
            {
                GroupAffinity = *(PGROUP_AFFINITY)ThreadInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* There is a single processor group. Unlike ThreadAffinityMask,
             * a mask with every bit set does not mean "all processors" here. */
            if (GroupAffinity.Group != 0 ||
                GroupAffinity.Reserved[0] != 0 ||
                GroupAffinity.Reserved[1] != 0 ||
                GroupAffinity.Reserved[2] != 0 ||
                GroupAffinity.Mask == 0)
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            Process = (PEPROCESS)Thread->ThreadsProcess;
            if (ExAcquireRundownProtection(&Process->RundownProtect))
            {
                KeEnterCriticalRegion();
                ExAcquirePushLockShared(&Process->ProcessLock);

                if ((GroupAffinity.Mask & Process->Pcb.Affinity) != GroupAffinity.Mask)
                {
                    Status = STATUS_INVALID_PARAMETER;
                }
                else
                {
                    KeSetAffinityThread(&Thread->Tcb, GroupAffinity.Mask);
                    Status = STATUS_SUCCESS;
                }

                ExReleasePushLockShared(&Process->ProcessLock);
                KeLeaveCriticalRegion();
                ExReleaseRundownProtection(&Process->RundownProtect);
            }
            else
            {
                Status = STATUS_PROCESS_IS_TERMINATING;
            }

            ObDereferenceObject(Thread);
            break;
        }

        case ThreadPriorityBoost:
        {
            ULONG DisableBoost;

            /* Check buffer length: a ULONG, like the query, on every architecture */
            if (ThreadInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Get the priority */
                DisableBoost = *(PULONG)ThreadInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Call the kernel */
            KeSetDisableBoostThread(&Thread->Tcb, (BOOLEAN)DisableBoost);

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadZeroTlsCell:
        {
            ULONG_PTR TlsIndex;
            PETHREAD ProcThread;

            /* Check buffer length */
            if (ThreadInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Use SEH for capture */
            _SEH2_TRY
            {
                /* Get the priority */
                TlsIndex = *(PULONG)ThreadInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get the exception code */
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* This is only valid for the current thread */
            if (Thread != PsGetCurrentThread())
            {
                /* Fail */
                Status = STATUS_INVALID_PARAMETER;
                ObDereferenceObject(Thread);
                break;
            }

            /* Get the process */
            Process = (PEPROCESS)Thread->ThreadsProcess;

            /* Loop the threads */
            ProcThread = PsGetNextProcessThread(Process, NULL);
            while (ProcThread)
            {
                /* Acquire rundown */
                if (ExAcquireRundownProtection(&ProcThread->RundownProtect))
                {
                    /* Get the TEB */
                    Teb = ProcThread->Tcb.Teb;
                    if (Teb)
                        PspZeroTlsCell(Process, Teb, (ULONG)TlsIndex);

                    /* Release rundown */
                    ExReleaseRundownProtection(&ProcThread->RundownProtect);
                }

                /* Go to the next thread */
                ProcThread = PsGetNextProcessThread(Process, ProcThread);
            }

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadBreakOnTermination:
        {
            ULONG Break;

            /* Check buffer length */
            if (ThreadInformationLength != sizeof(ULONG))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Enter SEH for direct buffer read */
            _SEH2_TRY
            {
                Break = *(PULONG)ThreadInformation;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Break = 0;
                Status = _SEH2_GetExceptionCode();
                _SEH2_YIELD(break);
            }
            _SEH2_END;

            /* Setting 'break on termination' requires the SeDebugPrivilege */
            if (!SeSinglePrivilegeCheck(SeDebugPrivilege, PreviousMode))
            {
                /* We don't hold the privilege, bail out */
                Status = STATUS_PRIVILEGE_NOT_HELD;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Set or clear the flag */
            if (Break)
            {
                PspSetCrossThreadFlag(Thread, CT_BREAK_ON_TERMINATION_BIT);
            }
            else
            {
                PspClearCrossThreadFlag(Thread, CT_BREAK_ON_TERMINATION_BIT);
            }

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadHideFromDebugger:
        {
            /* Check buffer length */
            if (ThreadInformationLength != 0)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Set the flag */
            PspSetCrossThreadFlag(Thread, CT_HIDE_FROM_DEBUGGER_BIT);

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

#if (NTDDI_VERSION >= NTDDI_WIN10_RS1) || defined(__REACTOS__)
        case ThreadNameInformation:
        {
            UNICODE_STRING CapturedThreadName;
            PUNICODE_STRING NewThreadName;

            /* Check buffer length */
            if (ThreadInformationLength != sizeof(UNICODE_STRING))
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the thread.
             * NOTE: Win10+ uses THREAD_SET_LIMITED_INFORMATION instead;
             * however some tools misuse thread names to perform suspicious
             * operations; therefore we try to mess with these by requiring
             * a bit more of access rights. */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_SET_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Probe and capture the thread name */
            Status = ProbeAndCaptureUnicodeString(&CapturedThreadName,
                                                  PreviousMode,
                                                  (PUNICODE_STRING)ThreadInformation);
            if (!NT_SUCCESS(Status))
            {
                ObDereferenceObject(Thread);
                break;
            }

            /* Allocate a new buffer only if the thread name isn't empty
             * (REMARK: We only consider Length instead of MaximumLength).
             * If empty, just reset the thread name pointer to NULL instead
             * of allocating an empty UNICODE_STRING. */
            NewThreadName = NULL;
            if (CapturedThreadName.Length > 0)
            {
                ULONG Length = sizeof(UNICODE_STRING) + CapturedThreadName.Length;
                NewThreadName = ExAllocatePoolWithTag(NonPagedPool, // FIXME: NonPagedPoolNx
                                                      Length, TAG_THREAD_NAME);
                if (!NewThreadName)
                {
                    Status = STATUS_INSUFFICIENT_RESOURCES;
                }
                else
                {
                    /* Copy the new thread name */
                    NewThreadName->Length =
                    NewThreadName->MaximumLength = CapturedThreadName.Length;
                    NewThreadName->Buffer = (PWCH)(NewThreadName + 1);
                    RtlCopyMemory(NewThreadName->Buffer,
                                  CapturedThreadName.Buffer,
                                  CapturedThreadName.Length);
                }
            }

            /* Free the captured string */
            ReleaseCapturedUnicodeString(&CapturedThreadName, PreviousMode);

            /* Replace the original thread name with the new one */
            if (NT_SUCCESS(Status))
            {
                PUNICODE_STRING OldThreadName;
                PspLockThreadSecurityExclusive(Thread);
                OldThreadName = Thread->ThreadName;
                Thread->ThreadName = NewThreadName;
                PspUnlockThreadSecurityExclusive(Thread);

                /* Free the old thread name */
                if (OldThreadName)
                    ExFreePoolWithTag(OldThreadName, TAG_THREAD_NAME);
            }

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }
#endif /* (NTDDI_VERSION >= NTDDI_WIN10_RS1) || defined(__REACTOS__) */

        /* Anything else */
        default:
            /* Not yet implemented */
#if DBG
            DPRINT1("Not implemented: %s\n", PspDumpThreadInfoClassName(ThreadInformationClass));
#endif
            Status = STATUS_NOT_IMPLEMENTED;
    }

    return Status;
}

/*
 * @implemented
 */
NTSTATUS
NTAPI
NtQueryInformationThread(
    _In_ HANDLE ThreadHandle,
    _In_ THREADINFOCLASS ThreadInformationClass,
    _Out_writes_bytes_to_opt_(ThreadInformationLength, *ReturnLength)
        PVOID ThreadInformation,
    _In_ ULONG ThreadInformationLength,
    _Out_opt_ PULONG ReturnLength)
{
    PETHREAD Thread;
    PEPROCESS Process;
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    NTSTATUS Status;
    ULONG Length = 0;

    PAGED_CODE();

    /* Validate the information class */
    Status = DefaultQueryInfoBufferCheck(ThreadInformationClass,
                                         PsThreadInfoClass,
                                         RTL_NUMBER_OF(PsThreadInfoClass),
                                         ICIF_PROBE_READ,
                                         ThreadInformation,
                                         ThreadInformationLength,
                                         ReturnLength,
                                         NULL,
                                         PreviousMode);
    if (!NT_SUCCESS(Status))
    {
#if DBG
        DPRINT1("NtQueryInformationThread(ThreadInformationClass: %s): Class validation failed! (Status: 0x%lx)\n",
                PspDumpThreadInfoClassName(ThreadInformationClass), Status);
#endif
        return Status;
    }

    /* Check what kind of information class this is */
    switch (ThreadInformationClass)
    {
#if defined(_M_ARM64) && defined(BUILD_WOW64_ENABLED)
        case ThreadWow64Context:
            Length = sizeof(WOW64_CONTEXT);
            Status = PspArm64Wow64Context(ThreadHandle, ThreadInformation, ThreadInformationLength, PreviousMode, FALSE);
            break;
#elif defined(_M_AMD64) && defined(BUILD_WOW64_ENABLED)
        case ThreadWow64Context:
        {
            WOW64_CONTEXT Wow64Context;
            CONTEXT Context;
            ULONG Wow64Flags;

            Length = sizeof(Wow64Context);
            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            _SEH2_TRY
            {
                if (PreviousMode != KernelMode)
                {
                    ProbeForRead(ThreadInformation, sizeof(ULONG), sizeof(ULONG));
                    ProbeForWrite(ThreadInformation, Length, sizeof(ULONG));
                }
                Wow64Flags = ((PWOW64_CONTEXT)ThreadInformation)->ContextFlags;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                _SEH2_YIELD(return _SEH2_GetExceptionCode());
            }
            _SEH2_END;

            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_GET_CONTEXT,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            if (Thread->SystemThread)
            {
                Status = STATUS_INVALID_HANDLE;
            }
            else if (!THREAD_TO_PROCESS(Thread)->Wow64Process)
            {
                Status = STATUS_INVALID_PARAMETER;
            }
            else
            {
                RtlZeroMemory(&Context, sizeof(Context));
                Context.ContextFlags = CONTEXT_CONTROL |
                    (Wow64Flags & (CONTEXT_INTEGER |
                                   CONTEXT_SEGMENTS |
                                   CONTEXT_DEBUG_REGISTERS));
                if (Wow64Flags & (WOW64_CONTEXT_FLOATING_POINT |
                                  WOW64_CONTEXT_EXTENDED_REGISTERS))
                {
                    Context.ContextFlags |= CONTEXT_FLOATING_POINT;
                }

                Status = PspGetContextThreadInternal(Thread,
                                                     &Context,
                                                     KernelMode,
                                                     UserMode);
                if (NT_SUCCESS(Status))
                {
                    PspContextToWow64Context(&Wow64Context, &Context, Wow64Flags);
                    if (Context.SegCs == (KGDT64_R3_CODE | RPL_MASK) &&
                        PspGetWow64SavedContext(Thread, &Wow64Context, Wow64Flags))
                    {
                        /* In a system call: the 32-bit state it left */
                    }
                    else if (Context.SegCs == (KGDT64_R3_CODE | RPL_MASK))
                    {
                        if (Wow64Flags & WOW64_CONTEXT_CONTROL)
                        {
                            Wow64Context.SegCs = KGDT64_R3_CMCODE | RPL_MASK;
                            Wow64Context.SegSs = KGDT64_R3_DATA | RPL_MASK;
                            Wow64Context.EFlags = 0x202;
                        }

                        if (Wow64Flags & (WOW64_CONTEXT_INTEGER & 0xffff))
                        {
                            if (PspIsWow64ThreadAtStartThunk(Thread, &Context))
                            {
                                Wow64Context.Eax = (ULONG)Context.Rcx;
                                Wow64Context.Ebx = (ULONG)Context.Rdx;

                                /* The first thread gets the PEB: the 32-bit one */
                                if (Context.Rdx == (ULONG_PTR)THREAD_TO_PROCESS(Thread)->Peb)
                                    Wow64Context.Ebx += ROUND_TO_PAGES(sizeof(PEB));
                            }

                            Wow64Context.Ebp = 0;
                            Wow64Context.Ecx = 0;
                            Wow64Context.Edx = 0;
                            Wow64Context.Esi = 0;
                            Wow64Context.Edi = 0;
                        }

                        if (Wow64Flags & WOW64_CONTEXT_SEGMENTS)
                        {
                            Wow64Context.SegDs = KGDT64_R3_DATA | RPL_MASK;
                            Wow64Context.SegEs = KGDT64_R3_DATA | RPL_MASK;
                            Wow64Context.SegFs = KGDT64_R3_CMTEB | RPL_MASK;
                            Wow64Context.SegGs = KGDT64_R3_DATA | RPL_MASK;
                        }

                        if (Wow64Flags & WOW64_CONTEXT_FLOATING_POINT)
                        {
                            RtlZeroMemory(&Wow64Context.FloatSave,
                                          sizeof(Wow64Context.FloatSave));
                            Wow64Context.FloatSave.ControlWord = 0x27f;
                            Wow64Context.FloatSave.TagWord = 0xffff;
                        }

                        if (Wow64Flags & WOW64_CONTEXT_EXTENDED_REGISTERS)
                        {
                            PXMM_SAVE_AREA32 FxSave;

                            RtlZeroMemory(Wow64Context.ExtendedRegisters,
                                          sizeof(Wow64Context.ExtendedRegisters));
                            FxSave = (PXMM_SAVE_AREA32)Wow64Context.ExtendedRegisters;
                            FxSave->ControlWord = 0x27f;
                            FxSave->TagWord = 0xff;
                            FxSave->MxCsr = 0x1f80;
                        }
                    }
                }
            }

            ObDereferenceObject(Thread);
            if (!NT_SUCCESS(Status))
                break;

            _SEH2_TRY
            {
                RtlCopyMemory(ThreadInformation, &Wow64Context, Length);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            break;
        }
#endif

        /* Basic thread information */
        case ThreadBasicInformation:
        {
            PTHREAD_BASIC_INFORMATION ThreadBasicInfo =
                (PTHREAD_BASIC_INFORMATION)ThreadInformation;

            /* Set the return length */
            Length = sizeof(THREAD_BASIC_INFORMATION);

            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the thread */
            if ((ThreadHandle == NtCurrentThread()) ||
                ((ULONG_PTR)ThreadHandle == (ULONG_PTR)(ULONG)-2))
            {
                Thread = PsGetCurrentThread();
                ObReferenceObject(Thread);
                Status = STATUS_SUCCESS;
            }
            else
            {
                Status = ObReferenceObjectByHandle(ThreadHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                                   THREAD_QUERY_LIMITED_INFORMATION,
#else
                                                   THREAD_QUERY_INFORMATION,
#endif
                                                   PsThreadType,
                                                   PreviousMode,
                                                   (PVOID*)&Thread,
                                                   NULL);
            }
            if (!NT_SUCCESS(Status))
                break;

            /* Protect writes with SEH */
            _SEH2_TRY
            {
                /* Write all the information from the ETHREAD/KTHREAD */
                ThreadBasicInfo->ExitStatus = Thread->ExitStatus;
                ThreadBasicInfo->TebBaseAddress = (PVOID)Thread->Tcb.Teb;
                ThreadBasicInfo->ClientId = Thread->Cid;
#if (NTDDI_VERSION >= NTDDI_WIN7)
                ThreadBasicInfo->AffinityMask = Thread->Tcb.Affinity.Mask;
#else
                ThreadBasicInfo->AffinityMask = Thread->Tcb.Affinity;
#endif
                ThreadBasicInfo->Priority = Thread->Tcb.Priority;
                ThreadBasicInfo->BasePriority = KeQueryBasePriorityThread(&Thread->Tcb);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        /* Thread time information */
        case ThreadTimes:
        {
            PKERNEL_USER_TIMES ThreadTime = (PKERNEL_USER_TIMES)ThreadInformation;

            /* Set the return length */
            Length = sizeof(KERNEL_USER_TIMES);

            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_LIMITED_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Protect writes with SEH */
            _SEH2_TRY
            {
                /* Copy time information from ETHREAD/KTHREAD */
                ThreadTime->KernelTime.QuadPart = Thread->Tcb.KernelTime * KeMaximumIncrement;
                ThreadTime->UserTime.QuadPart = Thread->Tcb.UserTime * KeMaximumIncrement;
                ThreadTime->CreateTime = Thread->CreateTime;

                /* Exit time is in a union and only valid on actual exit! */
                if (KeReadStateThread(&Thread->Tcb))
                {
                    ThreadTime->ExitTime = Thread->ExitTime;
                }
                else
                {
                    ThreadTime->ExitTime.QuadPart = 0;
                }
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadQuerySetWin32StartAddress:
        {
            /* Set the return length*/
            Length = sizeof(PVOID);

            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Protect write with SEH */
            _SEH2_TRY
            {
                /* Return the Win32 Start Address */
                *(PVOID*)ThreadInformation = Thread->Win32StartAddress;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadIdealProcessorEx:
        {
            PPROCESSOR_NUMBER ProcessorNumber = ThreadInformation;

            Length = sizeof(*ProcessorNumber);
            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            Status = ObReferenceObjectByHandle(ThreadHandle,
#if (NTDDI_VERSION >= NTDDI_VISTA)
                                               THREAD_QUERY_LIMITED_INFORMATION,
#else
                                               THREAD_QUERY_INFORMATION,
#endif
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            _SEH2_TRY
            {
                ProcessorNumber->Group = 0;
                ProcessorNumber->Number = Thread->Tcb.IdealProcessor;
                ProcessorNumber->Reserved = 0;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            ObDereferenceObject(Thread);
            break;
        }

        case ThreadPerformanceCount:
        {
            /* Set the return length*/
            Length = sizeof(LARGE_INTEGER);

            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Protect write with SEH */
            _SEH2_TRY
            {
                /* FIXME */
                (*(PLARGE_INTEGER)ThreadInformation).QuadPart = 0;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadAmILastThread:
        {
            /* Set the return length*/
            Length = sizeof(ULONG);

            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* This info class always refers to the current thread! */
            Thread = PsGetCurrentThread();
            Process = PsGetThreadProcess(Thread);

            /* Protect write with SEH */
            _SEH2_TRY
            {
                /* Return whether or not we are the last thread */
                *(PULONG)ThreadInformation = Process->ActiveThreads == 1;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            break;
        }

        case ThreadIsIoPending:
        {
            KIRQL OldIrql;

            /* Set the return length*/
            Length = sizeof(ULONG);

            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Raise the IRQL to protect the IRP list */
            KeRaiseIrql(APC_LEVEL, &OldIrql);

            /* Protect write with SEH */
            _SEH2_TRY
            {
                /* Check if the IRP list is empty or not */
                *(PULONG)ThreadInformation = !IsListEmpty(&Thread->IrpList);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Lower IRQL back */
            KeLowerIrql(OldIrql);

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        /* LDT and GDT information */
        case ThreadDescriptorTableEntry:
        {
#if defined(_X86_)
            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Call the worker routine */
            Status = PspQueryDescriptorThread(Thread,
                                              ThreadInformation,
                                              ThreadInformationLength,
                                              ReturnLength);

            /* Dereference the thread */
            ObDereferenceObject(Thread);
#else
            /* Only implemented on x86 */
            Status = STATUS_NOT_IMPLEMENTED;
#endif
            break;
        }

        case ThreadPriorityBoost:
        {
            /* Set the return length*/
            Length = sizeof(ULONG);

            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_LIMITED_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            _SEH2_TRY
            {
                *(PULONG)ThreadInformation = Thread->Tcb.DisableBoost ? 1 : 0;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

#if (NTDDI_VERSION >= NTDDI_VISTA) || defined(__REACTOS__)
        case ThreadHideFromDebugger:
        {
            /* Set the return length */
            Length = sizeof(BOOLEAN);

            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Protect write with SEH */
            _SEH2_TRY
            {
                *(PBOOLEAN)ThreadInformation = Thread->HideFromDebugger;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }
#endif /* (NTDDI_VERSION >= NTDDI_VISTA) */

        case ThreadBreakOnTermination:
        {
            /* Set the return length */
            Length = sizeof(ULONG);

            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            _SEH2_TRY
            {
                *(PULONG)ThreadInformation = Thread->BreakOnTermination;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

        case ThreadIsTerminated:
        {
            ULONG ThreadTerminated;

            /* Set the return length*/
            Length = sizeof(ThreadTerminated);

            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            /* Reference the thread */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_LIMITED_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            ThreadTerminated = PsIsThreadTerminating(Thread);

            _SEH2_TRY
            {
                *(PULONG)ThreadInformation = ThreadTerminated ? 1 : 0;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }

#if (NTDDI_VERSION >= NTDDI_WIN10_RS1) || defined(__REACTOS__)
        case ThreadNameInformation:
        {
            PUNICODE_STRING ThreadName;

            /* Reference the thread. Querying a thread name only requires
             * THREAD_QUERY_LIMITED_INFORMATION on Windows (reading a name is
             * benign), so accept the limited right here. */
            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_LIMITED_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            PspLockThreadSecurityShared(Thread);

            ThreadName = Thread->ThreadName;

            /* Set the return length (REMARK: We only
             * consider Length instead of MaximumLength) */
            Length = sizeof(UNICODE_STRING);
            Length += (ThreadName ? ThreadName->Length : 0);
            if (ThreadInformationLength < Length)
            {
                PspUnlockThreadSecurityShared(Thread);
                ObDereferenceObject(Thread);
                Status = STATUS_BUFFER_TOO_SMALL;
                /* As on Windows, and *not* STATUS_INFO_LENGTH_MISMATCH */
                break;
            }

            /* Protect writes with SEH */
            _SEH2_TRY
            {
                PTHREAD_NAME_INFORMATION NameInfo =
                    (PTHREAD_NAME_INFORMATION)ThreadInformation;
                if (ThreadName && (ThreadName->Length > 0))
                {
                    NameInfo->ThreadName.Length =
                    NameInfo->ThreadName.MaximumLength = ThreadName->Length;
                    NameInfo->ThreadName.Buffer = (PWCH)(&NameInfo->ThreadName + 1);
                    RtlCopyMemory(NameInfo->ThreadName.Buffer,
                                  ThreadName->Buffer,
                                  ThreadName->Length);
                }
                else
                {
                    /* Even for an empty name, Windows points the string buffer
                     * right past the returned UNICODE_STRING (it does not leave
                     * it NULL), so mirror the non-empty branch with a zero length. */
                    NameInfo->ThreadName.Length =
                    NameInfo->ThreadName.MaximumLength = 0;
                    NameInfo->ThreadName.Buffer = (PWCH)(&NameInfo->ThreadName + 1);
                }
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                /* Get exception code */
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            PspUnlockThreadSecurityShared(Thread);

            /* Dereference the thread */
            ObDereferenceObject(Thread);
            break;
        }
#endif /* (NTDDI_VERSION >= NTDDI_WIN10_RS1) || defined(__REACTOS__) */

        /* Single ULONG values */
        case ThreadIoPriority:
        case ThreadPagePriority:
        case ThreadActualBasePriority:
        case ThreadCpuAccountingInformation:
        case ThreadSuspendCount:
        case ThreadHeterogeneousCpuPolicy:
        case ThreadDynamicCodePolicyInfo:
        case ThreadExplicitCaseSensitivity:
        case ThreadSubsystemInformation:
        {
            ULONG Value;

            Length = sizeof(ULONG);
            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               (ThreadInformationClass == ThreadCpuAccountingInformation) ?
                                                   THREAD_QUERY_INFORMATION : THREAD_QUERY_LIMITED_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            switch (ThreadInformationClass)
            {
#if (NTDDI_VERSION >= NTDDI_VISTA)
                case ThreadIoPriority:
                    Value = Thread->ThreadIoPriority;
                    break;

                case ThreadPagePriority:
                    Value = Thread->ThreadPagePriority;
                    break;
#else
                /* The NT 5.2 ETHREAD has no priority fields; every thread
                 * keeps the defaults it would have started with. */
                case ThreadIoPriority:
                    Value = IoPriorityNormal;
                    break;

                case ThreadPagePriority:
                    Value = 5; // MEMORY_PRIORITY_NORMAL
                    break;
#endif

                case ThreadActualBasePriority:
                    Value = Thread->Tcb.BasePriority;
                    break;

                case ThreadSuspendCount:
                    Value = (UCHAR)Thread->Tcb.SuspendCount;
                    break;

                /* No CPU rate accounting, heterogeneous scheduling policy
                 * (KHeteroCpuPolicyAll), dynamic code opt-out or explicit
                 * case sensitivity; every thread is a Win32 thread. */
                default:
                    Value = 0;
                    break;
            }

            _SEH2_TRY
            {
                *(PULONG)ThreadInformation = Value;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            ObDereferenceObject(Thread);
            break;
        }

        case ThreadCycleTime:
        {
            PTHREAD_CYCLE_TIME_INFORMATION CycleTimeInfo = ThreadInformation;
            ULONG64 Accumulated, CycleStamp;

            Length = sizeof(*CycleTimeInfo);
            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_LIMITED_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            /* Like Windows, include the cycles of the current quantum */
            Accumulated = KeQueryTotalCycleTimeThread(&Thread->Tcb, &CycleStamp);

            _SEH2_TRY
            {
                CycleTimeInfo->AccumulatedCycles = Accumulated;
                CycleTimeInfo->CurrentCycleCount = CycleStamp;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            ObDereferenceObject(Thread);
            break;
        }

        case ThreadGroupInformation:
        case ThreadActualGroupAffinity:
        {
            PGROUP_AFFINITY GroupAffinity = ThreadInformation;

            Length = sizeof(*GroupAffinity);
            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_LIMITED_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            _SEH2_TRY
            {
                RtlZeroMemory(GroupAffinity, sizeof(*GroupAffinity));
#if (NTDDI_VERSION >= NTDDI_WIN7)
                GroupAffinity->Mask = Thread->Tcb.Affinity.Mask;
                GroupAffinity->Group = Thread->Tcb.Affinity.Group;
#else
                GroupAffinity->Mask = Thread->Tcb.Affinity;
#endif
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            ObDereferenceObject(Thread);
            break;
        }

        case ThreadSelectedCpuSets:
        {
            /* CPU sets are not supported, so no thread has any selected */
            Length = 0;

            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_LIMITED_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (NT_SUCCESS(Status))
                ObDereferenceObject(Thread);
            break;
        }

        case ThreadSystemThreadInformation:
        {
            PSYSTEM_THREAD_INFORMATION ThreadInfo = ThreadInformation;

            Length = sizeof(*ThreadInfo);
            if (ThreadInformationLength != Length)
            {
                Status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            Status = ObReferenceObjectByHandle(ThreadHandle,
                                               THREAD_QUERY_LIMITED_INFORMATION,
                                               PsThreadType,
                                               PreviousMode,
                                               (PVOID*)&Thread,
                                               NULL);
            if (!NT_SUCCESS(Status))
                break;

            _SEH2_TRY
            {
                RtlZeroMemory(ThreadInfo, sizeof(*ThreadInfo));
                ThreadInfo->KernelTime.QuadPart = UInt32x32To64(Thread->Tcb.KernelTime, KeMaximumIncrement);
                ThreadInfo->UserTime.QuadPart = UInt32x32To64(Thread->Tcb.UserTime, KeMaximumIncrement);
                ThreadInfo->CreateTime.QuadPart = Thread->CreateTime.QuadPart;
                ThreadInfo->WaitTime = Thread->Tcb.WaitTime;
                ThreadInfo->StartAddress = Thread->StartAddress;
                ThreadInfo->ClientId = Thread->Cid;
                ThreadInfo->Priority = Thread->Tcb.Priority;
                ThreadInfo->BasePriority = Thread->Tcb.BasePriority;
                ThreadInfo->ContextSwitches = Thread->Tcb.ContextSwitches;
                ThreadInfo->ThreadState = Thread->Tcb.State;
                ThreadInfo->WaitReason = Thread->Tcb.WaitReason;
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            ObDereferenceObject(Thread);
            break;
        }

        /* Anything else */
        default:
            /* Not yet implemented */
#if DBG
            DPRINT1("Not implemented: %s\n", PspDumpThreadInfoClassName(ThreadInformationClass));
#endif
            Status = STATUS_NOT_IMPLEMENTED;
    }

    /* Protect write with SEH */
    _SEH2_TRY
    {
        /* Check if caller wanted return length */
        if (ReturnLength) *ReturnLength = Length;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        /* Get exception code */
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}

/* EOF */
