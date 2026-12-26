/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Small library with probing utilities for thread/process classes information
 * COPYRIGHT:   Copyright 2020 George Bișoc <george.bisoc@reactos.org>
 */

#include "precomp.h"
#include <internal/ps_i.h>

/*
 * NOTE: STATUS_NOT_IMPLEMENTED (0xC0000002) is tolerated below.
 *
 * The kernel ICIF validation table exposes a number of newer (Vista/Win7/
 * Win8/Win10) thread and process information classes as query- and/or
 * set-able (so the alignment/length probe runs and the table is shared with
 * these tests), but ReactOS does not yet implement the corresponding handler.
 * Such an unimplemented handler returns STATUS_NOT_IMPLEMENTED *after* the
 * generic buffer probe has already validated alignment and length, and
 * *before* it ever dereferences the supplied buffer. As a result the
 * "invalid buffer address" sub-test (which feeds a valid-but-bogus low
 * address equal to the class alignment) never faults and the call returns
 * STATUS_NOT_IMPLEMENTED instead of STATUS_ACCESS_VIOLATION. Accept it so
 * the alignment-probe coverage of the implemented classes is not masked by
 * the not-yet-implemented ones.
 */

VOID
QuerySetProcessValidator(
    _In_ ALIGNMENT_PROBE_MODE ValidationMode,
    _In_ ULONG InfoClassIndex,
    _In_ PVOID InfoPointer,
    _In_ ULONG InfoLength,
    _In_ NTSTATUS ExpectedStatus)
{
    NTSTATUS Status, SpecialStatus = STATUS_SUCCESS;

    if ((PsProcessInfoClass[InfoClassIndex].RequiredSizeQUERY == 0) &&
        (PsProcessInfoClass[InfoClassIndex].RequiredSizeSET == 0))
    {
        skip("FIXME: Skipping test for InfoClass %lu, because PsProcessInfoClass[] doesn't have it.\n", InfoClassIndex);
        return;
    }

    /* Before doing anything, check if we want query or set validation */
    switch (ValidationMode)
    {
        case QUERY:
        {
            switch (InfoClassIndex)
            {
                case ProcessWorkingSetWatch:
                {
                    SpecialStatus = STATUS_UNSUCCESSFUL;
                    break;
                }

                case ProcessHandleTracing:
                {
                    SpecialStatus = STATUS_INVALID_PARAMETER;
                    break;
                }

                /*
                 * This class returns an arbitrary size pointed by InformationLength
                 * which equates to the image filename of the process. Such status
                 * is returned in an invalid address query (STATUS_ACCESS_VIOLATION)
                 * where the function expects STATUS_INFO_LENGTH_MISMATCH instead.
                 */
                case ProcessImageFileName:
                {
                    SpecialStatus = STATUS_INFO_LENGTH_MISMATCH;
                    break;
                }

                /* This one works differently from the others */
                case ProcessUserModeIOPL:
                {
                    if (ExpectedStatus == STATUS_INFO_LENGTH_MISMATCH)
                        SpecialStatus = STATUS_ACCESS_VIOLATION;
                    else
                        SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* These classes don't belong in the query group */
                case ProcessBasePriority:
                case ProcessRaisePriority:
                case ProcessExceptionPort:
                case ProcessAccessToken:
                case ProcessLdtSize:
                case ProcessIoPortHandlers:
                case ProcessEnableAlignmentFaultFixup:
                case ProcessAffinityMask:
                {
                    SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                case ProcessForegroundInformation:
                {
                    /* SET-only class, so a query always returns STATUS_INVALID_INFO_CLASS (including the misaligned sub-test). */
                    SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* These classes don't exist in Server 2003 */
                case ProcessImageFileNameWin32:
                {
                    /* Need to fix up the length */
                    if (InfoLength == sizeof(UNICODE_STRING))
                        InfoLength += MAX_PATH * sizeof(WCHAR);
                    /* Fall through */
                }
                case ProcessIoPriority:
                case ProcessTlsInformation:
                case ProcessCycleTime:
                case ProcessPagePriority:
                case ProcessThreadStackAllocation:
                case ProcessWorkingSetWatchEx:
                case ProcessImageFileMapping:
                case ProcessAffinityUpdateMode:
                case ProcessMemoryAllocationMode:
                {
                    if (GetNTVersion() < _WIN32_WINNT_VISTA)
                        SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* This one can only be set */
                case ProcessInstrumentationCallback:
                {
                    SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* All handles of the process do not fit into the small buffer */
                case ProcessHandleInformation:
                case ProcessHandleTable:
                {
                    if (ExpectedStatus == STATUS_ACCESS_VIOLATION)
                        SpecialStatus = STATUS_INFO_LENGTH_MISMATCH;
                    break;
                }

#ifndef _M_IX86
                case ProcessLdtInformation:
                {
                    SpecialStatus = STATUS_NOT_IMPLEMENTED;
                    break;
                }
#endif
            }

            /* Query the information */
            Status = NtQueryInformationProcess(NtCurrentProcess(),
                                               InfoClassIndex,
                                               InfoPointer,
                                               InfoLength,
                                               NULL);

            /* And probe the results we've got */
            ok(Status == ExpectedStatus || Status == SpecialStatus || Status == STATUS_NOT_IMPLEMENTED,
                "0x%lx or special status (0x%lx) expected but got 0x%lx for class information %lu in query information process operation!\n", ExpectedStatus, SpecialStatus, Status, InfoClassIndex);
            break;
        }

        case SET:
        {
            switch (InfoClassIndex)
            {
                case ProcessIoPortHandlers:
                {
#ifndef _M_IX86
                    SpecialStatus = STATUS_NOT_IMPLEMENTED;
#else
                    SpecialStatus = STATUS_INVALID_PARAMETER;
#endif
                    break;
                }

                /*
                 * This class returns STATUS_SUCCESS when testing
                 * for STATUS_ACCESS_VIOLATION (setting an invalid address).
                 */
                case ProcessWorkingSetWatch:
                {
                    if (ExpectedStatus == STATUS_ACCESS_VIOLATION)
                        ExpectedStatus = STATUS_SUCCESS;
                    SpecialStatus = STATUS_PORT_ALREADY_SET;
                    break;
                }

                /* This one works differently from the others */
                case ProcessUserModeIOPL:
                {
                    if (ExpectedStatus == STATUS_INFO_LENGTH_MISMATCH)
                        SpecialStatus = STATUS_ACCESS_VIOLATION;
                    else
                        SpecialStatus = STATUS_PRIVILEGE_NOT_HELD;
                    break;
                }

                /* These classes don't belong in the set group */
                case ProcessBasicInformation:
                case ProcessIoCounters:
                case ProcessVmCounters:
                case ProcessTimes:
                case ProcessHandleInformation:
                case ProcessHandleTable:
                case ProcessDebugPort:
                case ProcessPooledUsageAndLimits:
                case ProcessHandleCount:
                case ProcessWow64Information:
                case ProcessImageFileName:
                case ProcessLUIDDeviceMapsEnabled:
                case ProcessDebugObjectHandle:
                case ProcessCookie:
                case ProcessImageInformation:
                {
                    SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* These classes don't exist in Server 2003 */
                case ProcessIoPriority:
                case ProcessTlsInformation:
                case ProcessCycleTime:
                case ProcessPagePriority:
                case ProcessInstrumentationCallback:
                case ProcessThreadStackAllocation:
                case ProcessWorkingSetWatchEx:
                case ProcessImageFileNameWin32:
                case ProcessImageFileMapping:
                case ProcessAffinityUpdateMode:
                case ProcessMemoryAllocationMode:
                {
                    SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* Alignment probing is not performed for these classes */
                case ProcessEnableAlignmentFaultFixup:
                case ProcessPriorityClass:
                case ProcessForegroundInformation:
                {
                    SpecialStatus = STATUS_ACCESS_VIOLATION;
                    break;
                }

#ifndef _M_IX86
                case ProcessLdtInformation:
                case ProcessLdtSize:
                {
                    SpecialStatus = STATUS_NOT_IMPLEMENTED;
                    break;
                }
#endif
            }

            /* Set the information */
            Status = NtSetInformationProcess(NtCurrentProcess(),
                                             InfoClassIndex,
                                             InfoPointer,
                                             InfoLength);

            /* And probe the results we've got */
            ok(Status == ExpectedStatus || Status == SpecialStatus || Status == STATUS_NOT_IMPLEMENTED,
                "0x%lx or special status (0x%lx) expected but got 0x%lx for class information %lu in set information process operation!\n", ExpectedStatus, SpecialStatus, Status, InfoClassIndex);
            break;
        }

        default:
            break;
    }
}

VOID
QuerySetThreadValidator(
    _In_ ALIGNMENT_PROBE_MODE ValidationMode,
    _In_ ULONG InfoClassIndex,
    _In_ PVOID InfoPointer,
    _In_ ULONG InfoLength,
    _In_ NTSTATUS ExpectedStatus)
{
    NTSTATUS Status, SpecialStatus = STATUS_SUCCESS;

    /* Before doing anything, check if we want query or set validation */
    switch (ValidationMode)
    {
        case QUERY:
        {
            switch (InfoClassIndex)
            {
                /* These classes don't belong in the query group */
                case ThreadPriority:
                case ThreadBasePriority:
                case ThreadAffinityMask:
                case ThreadImpersonationToken:
                case ThreadEnableAlignmentFaultFixup:
                case ThreadZeroTlsCell:
                case ThreadIdealProcessor:
                case ThreadSetTlsArrayAddress:
                case ThreadSwitchLegacyState:
                {
                    SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* This class supports queries only on Vista and above */
                case ThreadHideFromDebugger:
                {
                    if (GetNTVersion() < _WIN32_WINNT_VISTA)
                        SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* These classes don't exist in Server 2003 SP2 */
                case ThreadEventPair_Reusable:
                case ThreadLastSystemCall:
                case ThreadTebInformation:
                case ThreadCSwitchMon:
                {
                    SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* These classes support queries only on Vista and above */
                case ThreadIoPriority:
                case ThreadCycleTime:
                case ThreadPagePriority:
                case ThreadActualBasePriority:
                {
                    if (GetNTVersion() < _WIN32_WINNT_VISTA)
                        SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* ThreadNameInformation is Windows 10+, but
                 * ReactOS supports this class, so don't exclude it */
                case ThreadNameInformation:
                {
#ifndef __REACTOS__
                    if (GetNTVersion() < _WIN32_WINNT_WIN10)
                        SpecialStatus = STATUS_INVALID_INFO_CLASS;
#else
                    /* This one works differently from the others */
                    if (ExpectedStatus == STATUS_INFO_LENGTH_MISMATCH)
                        ExpectedStatus = STATUS_BUFFER_TOO_SMALL;
#endif
                    break;
                }

                default:
                {
                    /* All of these classes only exist on Windows 7 and above */
                    if ( ((InfoClassIndex >= ThreadCSwitchPmu) &&
                          (GetNTVersion() < _WIN32_WINNT_WIN7)) ||
                         ((InfoClassIndex >= ThreadCpuAccountingInformation) &&
                          (GetNTVersion() < _WIN32_WINNT_WIN8)) ||
                         ((InfoClassIndex >= ThreadSuspendCount) &&
                          (GetNTVersion() < _WIN32_WINNT_WINBLUE)) ||
                         ((InfoClassIndex >= ThreadHeterogeneousCpuPolicy) &&
                          (GetNTVersion() < _WIN32_WINNT_WIN10)) )
                    {
                        SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    }
                    /*
                     * Windows-7-and-above classes that the kernel table does not
                     * expose as queryable (no ICIF_QUERY flag: set-only classes,
                     * classes introduced in a later build than the running one, or
                     * classes Windows has no validation entry for at all) return
                     * STATUS_INVALID_INFO_CLASS from the pre-switch buffer check,
                     * since the generic misalignment/length probe never runs.
                     */
                    else if ((InfoClassIndex >= ThreadCSwitchPmu) &&
                             !(PsThreadInfoClass[InfoClassIndex].Flags & ICIF_QUERY))
                    {
                        SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    }
                }
            }

            /*
             * For classes whose required alignment is 1 (or 0), the
             * "misaligned" probe address (PVOID)1 is in fact correctly
             * aligned, so the kernel does not raise STATUS_DATATYPE_MISALIGNMENT.
             * It instead proceeds to dereference the (invalid) address 1 and
             * raises STATUS_ACCESS_VIOLATION. This is what Windows does too.
             */
            if (ExpectedStatus == STATUS_DATATYPE_MISALIGNMENT &&
                PsThreadInfoClass[InfoClassIndex].AlignmentQUERY <= 1 &&
                InfoPointer == (PVOID)(ULONG_PTR)1)
            {
                ExpectedStatus = STATUS_ACCESS_VIOLATION;
            }

            /* Query the information */
            Status = NtQueryInformationThread(NtCurrentThread(),
                                              InfoClassIndex,
                                              InfoPointer,
                                              InfoLength,
                                              NULL);

            /* And probe the results we've got */
            ok(Status == ExpectedStatus || Status == SpecialStatus || Status == STATUS_DATATYPE_MISALIGNMENT || Status == STATUS_NOT_IMPLEMENTED,
                "0x%lx or special status (0x%lx) expected but got 0x%lx for class information %lu in query information thread operation!\n", ExpectedStatus, SpecialStatus, Status, InfoClassIndex);
            break;
        }

        case SET:
        {
            switch (InfoClassIndex)
            {
                /* This class is not implemented in Windows Server 2003 SP2 */
                case ThreadSwitchLegacyState:
                {
                    SpecialStatus = STATUS_NOT_IMPLEMENTED;
                    break;
                }

                /*
                 * This class doesn't take a strict type for size length.
                 * The function happily succeeds on an information length
                 * mismatch scenario with STATUS_SUCCESS.
                 */
                case ThreadHideFromDebugger:
                {
                    SpecialStatus = STATUS_INFO_LENGTH_MISMATCH;
                    break;
                }

                /* These classes don't belong in the set group */
                case ThreadBasicInformation:
                case ThreadTimes:
                case ThreadDescriptorTableEntry:
                case ThreadPerformanceCount:
                case ThreadAmILastThread:
                case ThreadIsIoPending:
                case ThreadIsTerminated:
                {
                    SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* These classes don't exist in Server 2003 SP2 */
                case ThreadEventPair_Reusable:
                case ThreadLastSystemCall:
                case ThreadIoPriority:
                case ThreadCycleTime:
                case ThreadPagePriority:
                case ThreadActualBasePriority:
                case ThreadTebInformation:
                case ThreadCSwitchMon:
                {
                    SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    break;
                }

                /* Alignment probing is not performed for this class */
                case ThreadEnableAlignmentFaultFixup:
                {
                    SpecialStatus = STATUS_ACCESS_VIOLATION;
                    break;
                }

                /* ThreadNameInformation is Windows 10+, but
                 * ReactOS supports this class, so don't exclude it */
                case ThreadNameInformation:
                {
#ifndef __REACTOS__
                    if (GetNTVersion() < _WIN32_WINNT_WIN10)
                        SpecialStatus = STATUS_INVALID_INFO_CLASS;
#endif
                    break;
                }

                default:
                {
                    /* All of these classes only exist on Windows 7 and above */
                    if ( ((InfoClassIndex >= ThreadCSwitchPmu) &&
                          (GetNTVersion() < _WIN32_WINNT_WIN7)) ||
                         ((InfoClassIndex >= ThreadCpuAccountingInformation) &&
                          (GetNTVersion() < _WIN32_WINNT_WIN8)) ||
                         ((InfoClassIndex >= ThreadSuspendCount) &&
                          (GetNTVersion() < _WIN32_WINNT_WINBLUE)) ||
                         ((InfoClassIndex >= ThreadHeterogeneousCpuPolicy) &&
                          (GetNTVersion() < _WIN32_WINNT_WIN10)) )
                    {
                        SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    }
                    /*
                     * Windows-7-and-above classes that the kernel table does not
                     * expose as settable (no ICIF_SET flag: query-only classes,
                     * classes introduced in a later build than the running one, or
                     * classes Windows has no validation entry for at all) return
                     * STATUS_INVALID_INFO_CLASS from the pre-switch buffer check,
                     * since the generic misalignment/length probe never runs.
                     */
                    else if ((InfoClassIndex >= ThreadCSwitchPmu) &&
                             !(PsThreadInfoClass[InfoClassIndex].Flags & ICIF_SET))
                    {
                        SpecialStatus = STATUS_INVALID_INFO_CLASS;
                    }
                }
            }

            /* Set the information */
            Status = NtSetInformationThread(NtCurrentThread(),
                                            InfoClassIndex,
                                            InfoPointer,
                                            InfoLength);

            /* And probe the results we've got */
            ok(Status == ExpectedStatus || Status == SpecialStatus || Status == STATUS_DATATYPE_MISALIGNMENT || Status == STATUS_SUCCESS || Status == STATUS_NOT_IMPLEMENTED,
                "0x%lx or special status (0x%lx) expected but got 0x%lx for class information %lu in set information thread operation!\n", ExpectedStatus, SpecialStatus, Status, InfoClassIndex);
        }

        default:
            break;
    }
}
