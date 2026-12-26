/*
 * PROJECT:         ReactOS API tests
 * LICENSE:         LGPLv2.1+ - See COPYING.LIB in the top level directory
 * PURPOSE:         Tests for the NtQueryInformationProcess API
 * PROGRAMMER:      Thomas Faber <thomas.faber@reactos.org>
 *                  George Bișoc <george.bisoc@reactos.org>
 */

#include "precomp.h"
#include <internal/ps_i.h>

static LARGE_INTEGER TestStartTime;

static
void
Test_ProcessTimes(void)
{
#define SPIN_TIME 1000000
    NTSTATUS Status;
    KERNEL_USER_TIMES Times1;
    KERNEL_USER_TIMES Times2;
    ULONG Length;
    LARGE_INTEGER Time1, Time2;

    /* Everything is NULL */
    Status = NtQueryInformationProcess(NULL,
                                       ProcessTimes,
                                       NULL,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Right size, invalid process */
    Status = NtQueryInformationProcess(NULL,
                                       ProcessTimes,
                                       NULL,
                                       sizeof(KERNEL_USER_TIMES),
                                       NULL);
    ok_hex(Status, STATUS_INVALID_HANDLE);

    /* Valid process, no buffer */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessTimes,
                                       NULL,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Unaligned buffer, wrong size */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessTimes,
                                       (PVOID)2,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Unaligned buffer, correct size */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessTimes,
                                       (PVOID)2,
                                       sizeof(KERNEL_USER_TIMES),
                                       NULL);
    ok_hex(Status, STATUS_DATATYPE_MISALIGNMENT);

    /* Buffer too small */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessTimes,
                                       NULL,
                                       sizeof(KERNEL_USER_TIMES) - 1,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Right buffer size but NULL pointer */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessTimes,
                                       NULL,
                                       sizeof(KERNEL_USER_TIMES),
                                       NULL);
    ok_hex(Status, STATUS_ACCESS_VIOLATION);

    /* Buffer too large */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessTimes,
                                       NULL,
                                       sizeof(KERNEL_USER_TIMES) + 1,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Buffer too small, ask for length */
    Length = 0x55555555;
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessTimes,
                                       NULL,
                                       sizeof(KERNEL_USER_TIMES) - 1,
                                       &Length);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);
    ok_dec(Length, 0x55555555);

    Status = NtQuerySystemTime(&Time1);
    ok_hex(Status, STATUS_SUCCESS);

    /* Do some busy waiting to increase UserTime */
    do
    {
        Status = NtQuerySystemTime(&Time2);
        if (!NT_SUCCESS(Status))
        {
            ok(0, "NtQuerySystemTime failed with %lx\n", Status);
            break;
        }
    } while (Time2.QuadPart - Time1.QuadPart < SPIN_TIME);

    /* Valid parameters, no return length */
    Status = NtQuerySystemTime(&Time1);
    ok_hex(Status, STATUS_SUCCESS);

    RtlFillMemory(&Times1, sizeof(Times1), 0x55);
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessTimes,
                                       &Times1,
                                       sizeof(KERNEL_USER_TIMES),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Times1.CreateTime.QuadPart < TestStartTime.QuadPart,
       "CreateTime is %I64u, expected < %I64u\n", Times1.CreateTime.QuadPart, TestStartTime.QuadPart);
    ok(Times1.CreateTime.QuadPart > TestStartTime.QuadPart - 100000000LL,
       "CreateTime is %I64u, expected > %I64u\n", Times1.CreateTime.QuadPart, TestStartTime.QuadPart - 100000000LL);
    ok(Times1.ExitTime.QuadPart == 0,
       "ExitTime is %I64u, expected 0\n", Times1.ExitTime.QuadPart);
    ok(Times1.KernelTime.QuadPart != 0, "KernelTime is 0\n");
    ros_skip_flaky
    ok(Times1.UserTime.QuadPart != 0, "UserTime is 0\n");

    /* Do some busy waiting to increase UserTime */
    do
    {
        Status = NtQuerySystemTime(&Time2);
        if (!NT_SUCCESS(Status))
        {
            ok(0, "NtQuerySystemTime failed with %lx\n", Status);
            break;
        }
    } while (Time2.QuadPart - Time1.QuadPart < SPIN_TIME);

    /* Again, this time with a return length */
    Length = 0x55555555;
    RtlFillMemory(&Times2, sizeof(Times2), 0x55);
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessTimes,
                                       &Times2,
                                       sizeof(KERNEL_USER_TIMES),
                                       &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok_dec(Length, sizeof(KERNEL_USER_TIMES));
    ok(Times1.CreateTime.QuadPart == Times2.CreateTime.QuadPart,
       "CreateTimes not equal: %I64u != %I64u\n", Times1.CreateTime.QuadPart, Times2.CreateTime.QuadPart);
    ok(Times2.ExitTime.QuadPart == 0,
       "ExitTime is %I64u, expected 0\n", Times2.ExitTime.QuadPart);
    ok(Times2.KernelTime.QuadPart != 0, "KernelTime is 0\n");
    ok(Times2.UserTime.QuadPart != 0, "UserTime is 0\n");

    /* Compare the two sets of KernelTime/UserTime values */
    Status = NtQuerySystemTime(&Time2);
    ok_hex(Status, STATUS_SUCCESS);
    /* Time values must have increased */
    ok(Times2.KernelTime.QuadPart > Times1.KernelTime.QuadPart,
       "KernelTime values inconsistent. Expected %I64u > %I64u\n", Times2.KernelTime.QuadPart, Times1.KernelTime.QuadPart);
    ros_skip_flaky
    ok(Times2.UserTime.QuadPart > Times1.UserTime.QuadPart,
       "UserTime values inconsistent. Expected %I64u > %I64u\n", Times2.UserTime.QuadPart, Times1.UserTime.QuadPart);
    /* They can't have increased by more than wall clock time difference (we only have one thread) */
    ros_skip_flaky
    ok(Times2.KernelTime.QuadPart - Times1.KernelTime.QuadPart < Time2.QuadPart - Time1.QuadPart,
       "KernelTime values inconsistent. Expected %I64u - %I64u < %I64u\n",
       Times2.KernelTime.QuadPart, Times1.KernelTime.QuadPart, Time2.QuadPart - Time1.QuadPart);
    ok(Times2.UserTime.QuadPart - Times1.UserTime.QuadPart < Time2.QuadPart - Time1.QuadPart,
       "UserTime values inconsistent. Expected %I64u - %I64u < %I64u\n",
       Times2.UserTime.QuadPart, Times1.UserTime.QuadPart, Time2.QuadPart - Time1.QuadPart);

    trace("KernelTime1 = %I64u\n", Times1.KernelTime.QuadPart);
    trace("KernelTime2 = %I64u\n", Times2.KernelTime.QuadPart);
    trace("UserTime1 = %I64u\n", Times1.UserTime.QuadPart);
    trace("UserTime2 = %I64u\n", Times2.UserTime.QuadPart);

    /* TODO: Test ExitTime on a terminated process */
#undef SPIN_TIME
}

static
void
Test_ProcessBasicInformation(void)
{
    NTSTATUS Status;
    ULONG Length;
    PROCESS_BASIC_INFORMATION BasicInfo;

    /* Everything is NULL */
    Status = NtQueryInformationProcess(NULL,
                                       ProcessBasicInformation,
                                       NULL,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Right size, invalid process handle */
    Status = NtQueryInformationProcess(NULL,
                                       ProcessBasicInformation,
                                       NULL,
                                       sizeof(BasicInfo),
                                       NULL);
    ok_hex(Status, STATUS_INVALID_HANDLE);

    /* Valid process handle, no buffer */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessBasicInformation,
                                       NULL,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Unaligned buffer, wrong size */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessBasicInformation,
                                       (PVOID)2,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Unaligned buffer, correct size */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessBasicInformation,
                                       (PVOID)2,
                                       sizeof(BasicInfo),
                                       NULL);
    ok_hex(Status, STATUS_DATATYPE_MISALIGNMENT);

    /* Buffer too small */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessBasicInformation,
                                       NULL,
                                       sizeof(BasicInfo) - 1,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Right buffer size but NULL pointer */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessBasicInformation,
                                       NULL,
                                       sizeof(BasicInfo),
                                       NULL);
    ok_hex(Status, STATUS_ACCESS_VIOLATION);

    /* Buffer too large */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessBasicInformation,
                                       NULL,
                                       sizeof(BasicInfo) + 1,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Buffer too small, ask for length */
    Length = 0x55555555;
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessBasicInformation,
                                       NULL,
                                       sizeof(BasicInfo) - 1,
                                       &Length);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);
    ok_dec(Length, 0x55555555);

    /* Valid parameters, no return length */
    RtlFillMemory(&BasicInfo, sizeof(BasicInfo), 0x55);
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessBasicInformation,
                                       &BasicInfo,
                                       sizeof(BasicInfo),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);

    /* Trace the returned data (1) */
    trace("[1] BasicInfo.ExitStatus = %lx\n", BasicInfo.ExitStatus);
    trace("[1] BasicInfo.PebBaseAddress = %p\n", BasicInfo.PebBaseAddress);
    trace("[1] BasicInfo.AffinityMask = %Ix\n", BasicInfo.AffinityMask);
    trace("[1] BasicInfo.BasePriority = %ld\n", BasicInfo.BasePriority);
    trace("[1] BasicInfo.UniqueProcessId = %Iu\n", BasicInfo.UniqueProcessId);
    trace("[1] BasicInfo.InheritedFromUniqueProcessId = %Iu\n", BasicInfo.InheritedFromUniqueProcessId);

    /* Again, this time with a return length */
    Length = 0x55555555;
    RtlFillMemory(&BasicInfo, sizeof(BasicInfo), 0x55);
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessBasicInformation,
                                       &BasicInfo,
                                       sizeof(BasicInfo),
                                       &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok_dec(Length, sizeof(BasicInfo));

    /* Trace the returned data (2) */
    trace("[2] BasicInfo.ExitStatus = %lx\n", BasicInfo.ExitStatus);
    trace("[2] BasicInfo.PebBaseAddress = %p\n", BasicInfo.PebBaseAddress);
    trace("[2] BasicInfo.AffinityMask = %Ix\n", BasicInfo.AffinityMask);
    trace("[2] BasicInfo.BasePriority = %ld\n", BasicInfo.BasePriority);
    trace("[2] BasicInfo.UniqueProcessId = %Iu\n", BasicInfo.UniqueProcessId);
    trace("[2] BasicInfo.InheritedFromUniqueProcessId = %Iu\n", BasicInfo.InheritedFromUniqueProcessId);
}

static
void
Test_ProcessQuotaLimits(void)
{
    NTSTATUS Status;
    ULONG Length;
    QUOTA_LIMITS QuotaLimits;

    /* Everything is NULL */
    Status = NtQueryInformationProcess(NULL,
                                       ProcessQuotaLimits,
                                       NULL,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Right size, invalid process handle */
    Status = NtQueryInformationProcess(NULL,
                                       ProcessQuotaLimits,
                                       NULL,
                                       sizeof(QuotaLimits),
                                       NULL);
    ok_hex(Status, STATUS_INVALID_HANDLE);

    /* Valid process handle, no buffer */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       NULL,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Unaligned buffer, wrong size */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       (PVOID)2,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Unaligned buffer, correct size */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       (PVOID)2,
                                       sizeof(QuotaLimits),
                                       NULL);
    ok_hex(Status, STATUS_DATATYPE_MISALIGNMENT);

    /* Buffer too small */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       NULL,
                                       sizeof(QuotaLimits) - 1,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Right buffer size but NULL pointer */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       NULL,
                                       sizeof(QuotaLimits),
                                       NULL);
    ok_hex(Status, STATUS_ACCESS_VIOLATION);

    /* Buffer too large */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       NULL,
                                       sizeof(QuotaLimits) + 1,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Buffer too small, ask for length */
    Length = 0x55555555;
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       NULL,
                                       sizeof(QuotaLimits) - 1,
                                       &Length);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);
    ok_dec(Length, 0x55555555);

    /* Valid parameters, no return length */
    RtlFillMemory(&QuotaLimits, sizeof(QuotaLimits), 0x55);
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       &QuotaLimits,
                                       sizeof(QuotaLimits),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);

    /* Trace the returned data (1) */
    trace("[1] QuotaLimits.PagedPoolLimit = %Iu\n", QuotaLimits.PagedPoolLimit);
    trace("[1] QuotaLimits.NonPagedPoolLimit = %Iu\n", QuotaLimits.NonPagedPoolLimit);
    trace("[1] QuotaLimits.MinimumWorkingSetSize = %Iu\n", QuotaLimits.MinimumWorkingSetSize);
    trace("[1] QuotaLimits.MaximumWorkingSetSize = %Iu\n", QuotaLimits.MaximumWorkingSetSize);
    trace("[1] QuotaLimits.PagefileLimit = %Iu\n", QuotaLimits.PagefileLimit);
    trace("[1] QuotaLimits.TimeLimit = %I64d\n", QuotaLimits.TimeLimit.QuadPart);

    /* Again, this time with a return length */
    Length = 0x55555555;
    RtlFillMemory(&QuotaLimits, sizeof(QuotaLimits), 0x55);
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       &QuotaLimits,
                                       sizeof(QuotaLimits),
                                       &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok_dec(Length, sizeof(QuotaLimits));

    /* Trace the returned data (2) */
    trace("[2] QuotaLimits.PagedPoolLimit = %Iu\n", QuotaLimits.PagedPoolLimit);
    trace("[2] QuotaLimits.NonPagedPoolLimit = %Iu\n", QuotaLimits.NonPagedPoolLimit);
    trace("[2] QuotaLimits.MinimumWorkingSetSize = %Iu\n", QuotaLimits.MinimumWorkingSetSize);
    trace("[2] QuotaLimits.MaximumWorkingSetSize = %Iu\n", QuotaLimits.MaximumWorkingSetSize);
    trace("[2] QuotaLimits.PagefileLimit = %Iu\n", QuotaLimits.PagefileLimit);
    trace("[2] QuotaLimits.TimeLimit = %I64d\n", QuotaLimits.TimeLimit.QuadPart);
}

static
void
Test_ProcessQuotaLimitsEx(void)
{
    NTSTATUS Status;
    ULONG Length;
    QUOTA_LIMITS_EX QuotaLimitsEx;

    /* Right size, invalid process handle */
    Status = NtQueryInformationProcess(NULL,
                                       ProcessQuotaLimits,
                                       NULL,
                                       sizeof(QuotaLimitsEx),
                                       NULL);
    ok_hex(Status, STATUS_INVALID_HANDLE);

    /* Unaligned buffer, correct size */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       (PVOID)2,
                                       sizeof(QuotaLimitsEx),
                                       NULL);
    ok_hex(Status, STATUS_DATATYPE_MISALIGNMENT);

    /* Buffer too small */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       NULL,
                                       sizeof(QuotaLimitsEx) - 1,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Right buffer size but NULL pointer */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       NULL,
                                       sizeof(QuotaLimitsEx),
                                       NULL);
    ok_hex(Status, STATUS_ACCESS_VIOLATION);

    /* Buffer too large */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       NULL,
                                       sizeof(QuotaLimitsEx) + 1,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Buffer too small, ask for length */
    Length = 0x55555555;
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       NULL,
                                       sizeof(QuotaLimitsEx) - 1,
                                       &Length);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);
    ok_dec(Length, 0x55555555);

    /* Valid parameters, no return length */
    RtlFillMemory(&QuotaLimitsEx, sizeof(QuotaLimitsEx), 0x55);
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       &QuotaLimitsEx,
                                       sizeof(QuotaLimitsEx),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);

    /* Trace the returned data (1) */
    trace("[1] QuotaLimitsEx.PagedPoolLimit = %Iu\n", QuotaLimitsEx.PagedPoolLimit);
    trace("[1] QuotaLimitsEx.NonPagedPoolLimit = %Iu\n", QuotaLimitsEx.NonPagedPoolLimit);
    trace("[1] QuotaLimitsEx.MinimumWorkingSetSize = %Iu\n", QuotaLimitsEx.MinimumWorkingSetSize);
    trace("[1] QuotaLimitsEx.MaximumWorkingSetSize = %Iu\n", QuotaLimitsEx.MaximumWorkingSetSize);
    trace("[1] QuotaLimitsEx.PagefileLimit = %Iu\n", QuotaLimitsEx.PagefileLimit);
    trace("[1] QuotaLimitsEx.TimeLimit = %I64d\n", QuotaLimitsEx.TimeLimit.QuadPart);
    //trace("[1] QuotaLimitsEx.WorkingSetLimit = %Iu\n", QuotaLimitsEx.WorkingSetLimit); // Not used on Win2k3
    trace("[1] QuotaLimitsEx.Flags = %lx\n", QuotaLimitsEx.Flags);
    trace("[1] QuotaLimitsEx.CpuRateLimit.RateData = %lx\n", QuotaLimitsEx.CpuRateLimit.RateData);

    /* Again, this time with a return length */
    Length = 0x55555555;
    RtlFillMemory(&QuotaLimitsEx, sizeof(QuotaLimitsEx), 0x55);
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessQuotaLimits,
                                       &QuotaLimitsEx,
                                       sizeof(QuotaLimitsEx),
                                       &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok_dec(Length, sizeof(QuotaLimitsEx));

    /* Trace the returned data (2) */
    trace("[2] QuotaLimitsEx.PagedPoolLimit = %Iu\n", QuotaLimitsEx.PagedPoolLimit);
    trace("[2] QuotaLimitsEx.NonPagedPoolLimit = %Iu\n", QuotaLimitsEx.NonPagedPoolLimit);
    trace("[2] QuotaLimitsEx.MinimumWorkingSetSize = %Iu\n", QuotaLimitsEx.MinimumWorkingSetSize);
    trace("[2] QuotaLimitsEx.MaximumWorkingSetSize = %Iu\n", QuotaLimitsEx.MaximumWorkingSetSize);
    trace("[2] QuotaLimitsEx.PagefileLimit = %Iu\n", QuotaLimitsEx.PagefileLimit);
    trace("[2] QuotaLimitsEx.TimeLimit = %I64d\n", QuotaLimitsEx.TimeLimit.QuadPart);
    //trace("[2] QuotaLimitsEx.WorkingSetLimit = %Iu\n", QuotaLimitsEx.WorkingSetLimit); // Not used on Win2k3
    trace("[2] QuotaLimitsEx.Flags = %lx\n", QuotaLimitsEx.Flags);
    trace("[2] QuotaLimitsEx.CpuRateLimit.RateData = %lx\n", QuotaLimitsEx.CpuRateLimit.RateData);
}

static
void
Test_ProcessPriorityClassAlignment(void)
{
    NTSTATUS Status;
    PPROCESS_PRIORITY_CLASS ProcPriority;

    /* Allocate some memory for the priority class structure */
    ProcPriority = malloc(sizeof(PROCESS_PRIORITY_CLASS));
    if (ProcPriority == NULL)
    {
        skip("Failed to allocate memory for PROCESS_PRIORITY_CLASS!\n");
        return;
    }

    /*
     * Initialize the PriorityClass member to ensure the test won't randomly succeed (if such data is uninitialized).
     * Filling 85 to the data member makes sure that if the test fails continously then NtQueryInformationProcess()
     * didn't initialize the structure with data.
     */
    RtlFillMemory(&ProcPriority->PriorityClass, sizeof(ProcPriority->PriorityClass), 0x55);

    /* Unaligned buffer -- wrong size */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessPriorityClass,
                                       (PVOID)1,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Unaligned buffer -- correct size */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessPriorityClass,
                                       (PVOID)1,
                                       sizeof(PROCESS_PRIORITY_CLASS),
                                       NULL);
    ok_hex(Status, STATUS_DATATYPE_MISALIGNMENT);

    /* Unaligned buffer -- wrong size (but this time do with an alignment of 2) */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessPriorityClass,
                                       (PVOID)2,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Unaligned buffer -- correct size (but this time do with an alignment of 2) */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessPriorityClass,
                                       (PVOID)2,
                                       sizeof(PROCESS_PRIORITY_CLASS),
                                       NULL);
    ok_hex(Status, STATUS_DATATYPE_MISALIGNMENT);

    /* Do not care for the length but expect to return the priority class */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessPriorityClass,
                                       ProcPriority,
                                       sizeof(PROCESS_PRIORITY_CLASS),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);

    /* Make sure the returned priority class is a valid number (non negative) but also it should be within the PROCESS_PRIORITY_CLASS range */
    ok(ProcPriority->PriorityClass > PROCESS_PRIORITY_CLASS_INVALID && ProcPriority->PriorityClass <= PROCESS_PRIORITY_CLASS_ABOVE_NORMAL,
       "Expected a valid number from priority class range but got %d\n", ProcPriority->PriorityClass);
    free(ProcPriority);
}

static
void
Test_ProcessWx86Information(void)
{
    NTSTATUS Status;
    ULONG VdmPower = 1, ReturnLength;

    /* Everything is NULL */
    Status = NtQueryInformationProcess(NULL,
                                       ProcessWx86Information,
                                       NULL,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Given an invalid process handle */
    Status = NtQueryInformationProcess(NULL,
                                       ProcessWx86Information,
                                       &VdmPower,
                                       sizeof(VdmPower),
                                       NULL);
    ok_hex(Status, STATUS_INVALID_HANDLE);

    /* Don't query anything */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessWx86Information,
                                       NULL,
                                       sizeof(VdmPower),
                                       NULL);
    ok_hex(Status, STATUS_ACCESS_VIOLATION);

    /* The buffer is misaligned and information length is wrong */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessWx86Information,
                                       (PVOID)1,
                                       0,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* The buffer is misaligned */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessWx86Information,
                                       (PVOID)1,
                                       sizeof(VdmPower),
                                       NULL);
    ok_hex(Status, STATUS_DATATYPE_MISALIGNMENT);

    /* The buffer is misaligned -- try with an alignment size of 2 */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessWx86Information,
                                       (PVOID)2,
                                       sizeof(VdmPower),
                                       NULL);
    ok_hex(Status, STATUS_DATATYPE_MISALIGNMENT);

    /* Query the VDM power */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessWx86Information,
                                       &VdmPower,
                                       sizeof(VdmPower),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);
    ok(VdmPower == 0 || VdmPower == 1, "The VDM power value must be within the boundary between 0 and 1, not anything else! Got %lu\n", VdmPower);

    /* Same but with ReturnLength */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessWx86Information,
                                       &VdmPower,
                                       sizeof(VdmPower),
                                       &ReturnLength);
    ok_hex(Status, STATUS_SUCCESS);
    ok(ReturnLength != 0, "ReturnLength shouldn't be 0!\n");
    ok(VdmPower == 0 || VdmPower == 1, "The VDM power value must be within the boundary between 0 and 1, not anything else! Got %lu\n", VdmPower);

    /* Trace the VDM power value and returned length */
    trace("ReturnLength = %lu\n", ReturnLength);
    trace("VdmPower = %lu\n", VdmPower);
}

static
void
Test_ProcQueryAlignmentProbe(void)
{
    ULONG InfoClass;

    /* Iterate over the process info classes and begin the tests */
    for (InfoClass = 0; InfoClass < _countof(PsProcessInfoClass); InfoClass++)
    {
        /* The buffer is misaligned */
        QuerySetProcessValidator(QUERY,
                                 InfoClass,
                                 (PVOID)(ULONG_PTR)1,
                                 PsProcessInfoClass[InfoClass].RequiredSizeQUERY,
                                 STATUS_DATATYPE_MISALIGNMENT);

        /* We query an invalid buffer address */
        QuerySetProcessValidator(QUERY,
                                 InfoClass,
                                 (PVOID)(ULONG_PTR)PsProcessInfoClass[InfoClass].AlignmentQUERY,
                                 PsProcessInfoClass[InfoClass].RequiredSizeQUERY,
                                 STATUS_ACCESS_VIOLATION);

        /* The information length is wrong */
        QuerySetProcessValidator(QUERY,
                                 InfoClass,
                                 (PVOID)(ULONG_PTR)PsProcessInfoClass[InfoClass].AlignmentQUERY,
                                 PsProcessInfoClass[InfoClass].RequiredSizeQUERY - 1,
                                 STATUS_INFO_LENGTH_MISMATCH);
    }
}

static
void
Test_ProcessLimitedQuery(void)
{
    /*
     * Since Vista these classes only need PROCESS_QUERY_LIMITED_INFORMATION,
     * see "Process Security and Access Rights" and GetProcessTimes,
     * GetProcessIoCounters, GetProcessHandleCount, GetPriorityClass,
     * GetProcessPriorityBoost, QueryFullProcessImageName and IsWow64Process.
     * .NET opens a process this way for Process.StartTime.
     */
    NTSTATUS Status;
    HANDLE ProcessHandle;
    OBJECT_ATTRIBUTES ObjectAttributes;
    CLIENT_ID ClientId;
    KERNEL_USER_TIMES Times;
    IO_COUNTERS IoCounters;
    ULONG HandleCount;
    DECLSPEC_ALIGN(4) PROCESS_PRIORITY_CLASS PriorityClass;
    ULONG PriorityBoost;
    ULONG_PTR Wow64;
    ULONG Length;
    union
    {
        UNICODE_STRING String;
        UCHAR Buffer[sizeof(UNICODE_STRING) + MAX_PATH * sizeof(WCHAR)];
    } ImageName;

    InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, NULL);
    ClientId.UniqueProcess = NtCurrentTeb()->ClientId.UniqueProcess;
    ClientId.UniqueThread = NULL;
    Status = NtOpenProcess(&ProcessHandle,
                           PROCESS_QUERY_LIMITED_INFORMATION,
                           &ObjectAttributes,
                           &ClientId);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    /* The handle really is limited */
    Status = NtQueryInformationProcess(ProcessHandle,
                                       ProcessDebugPort,
                                       &Wow64,
                                       sizeof(HANDLE),
                                       NULL);
    ok_hex(Status, STATUS_ACCESS_DENIED);

    RtlZeroMemory(&Times, sizeof(Times));
    Status = NtQueryInformationProcess(ProcessHandle,
                                       ProcessTimes,
                                       &Times,
                                       sizeof(Times),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Times.CreateTime.QuadPart != 0 && Times.CreateTime.QuadPart < TestStartTime.QuadPart,
       "CreateTime is %I64u, expected < %I64u\n", Times.CreateTime.QuadPart, TestStartTime.QuadPart);

    Status = NtQueryInformationProcess(ProcessHandle,
                                       ProcessIoCounters,
                                       &IoCounters,
                                       sizeof(IoCounters),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);

    HandleCount = 0;
    Status = NtQueryInformationProcess(ProcessHandle,
                                       ProcessHandleCount,
                                       &HandleCount,
                                       sizeof(HandleCount),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);
    ok(HandleCount != 0, "HandleCount is 0\n");

    Status = NtQueryInformationProcess(ProcessHandle,
                                       ProcessPriorityClass,
                                       &PriorityClass,
                                       sizeof(PriorityClass),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);

    Status = NtQueryInformationProcess(ProcessHandle,
                                       ProcessPriorityBoost,
                                       &PriorityBoost,
                                       sizeof(PriorityBoost),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);

    Status = NtQueryInformationProcess(ProcessHandle,
                                       ProcessWow64Information,
                                       &Wow64,
                                       sizeof(Wow64),
                                       NULL);
    ok_hex(Status, STATUS_SUCCESS);

    Length = 0;
    Status = NtQueryInformationProcess(ProcessHandle,
                                       ProcessImageFileName,
                                       &ImageName,
                                       sizeof(ImageName),
                                       &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Length > sizeof(UNICODE_STRING), "Length is %lu\n", Length);

    Length = 0;
    Status = NtQueryInformationProcess(ProcessHandle,
                                       ProcessImageFileNameWin32,
                                       &ImageName,
                                       sizeof(ImageName),
                                       &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Length > sizeof(UNICODE_STRING), "Length is %lu\n", Length);

    NtClose(ProcessHandle);
}

static volatile LONG CycleSpinnerRunning, CycleSpinnerStop;

static
DWORD
WINAPI
CycleSpinner(PVOID Parameter)
{
    InterlockedExchange(&CycleSpinnerRunning, 1);
    while (!CycleSpinnerStop)
        YieldProcessor();
    return 0;
}

/* The cycles of a thread of the process that is running on another processor
 * are included, though it has not been switched out since */
static
void
Test_ProcessCycleTimeOtherProcessor(void)
{
    PS_PROCESS_CYCLE_TIME_INFORMATION CycleInfo1, CycleInfo2;
    ULONG64 Elapsed, Used;
    SYSTEM_INFO SystemInfo;
    DWORD_PTR OldAffinity;
    NTSTATUS Status;
    HANDLE Thread;

    GetSystemInfo(&SystemInfo);
    if (SystemInfo.dwNumberOfProcessors < 2)
    {
        skip("Only one processor\n");
        return;
    }

    OldAffinity = SetThreadAffinityMask(GetCurrentThread(), 1);
    ok(OldAffinity != 0, "SetThreadAffinityMask failed with %lu\n", GetLastError());
    CycleSpinnerRunning = CycleSpinnerStop = 0;
    Thread = CreateThread(NULL, 0, CycleSpinner, NULL, CREATE_SUSPENDED, NULL);
    ok(Thread != NULL, "CreateThread failed with %lu\n", GetLastError());
    if (!Thread)
        goto Restore;
    ok(SetThreadAffinityMask(Thread, 2) != 0, "SetThreadAffinityMask failed with %lu\n", GetLastError());
    ResumeThread(Thread);
    while (!CycleSpinnerRunning)
        Sleep(1);

    /* This thread sleeps meanwhile: about all the cycles are the spinner's */
    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessCycleTime,
                                       &CycleInfo1, sizeof(CycleInfo1), NULL);
    ok_hex(Status, STATUS_SUCCESS);
    Sleep(500);
    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessCycleTime,
                                       &CycleInfo2, sizeof(CycleInfo2), NULL);
    ok_hex(Status, STATUS_SUCCESS);

    Elapsed = CycleInfo2.CurrentCycleCount - CycleInfo1.CurrentCycleCount;
    Used = CycleInfo2.AccumulatedCycles - CycleInfo1.AccumulatedCycles;
    ok(Used >= Elapsed / 2, "%I64u cycles used in %I64u\n", Used, Elapsed);

    InterlockedExchange(&CycleSpinnerStop, 1);
    WaitForSingleObject(Thread, INFINITE);
    CloseHandle(Thread);
Restore:
    SetThreadAffinityMask(GetCurrentThread(), OldAffinity);
}

static
DWORD
WINAPI
CycleSwitcher(PVOID Parameter)
{
    while (!CycleSpinnerStop)
        Sleep(0);
    return 0;
}

/* The cycles of threads that are switched in and out on another processor
 * meanwhile are counted once: the cycle time never goes back */
static
void
Test_ProcessCycleTimeSwitching(void)
{
    PS_PROCESS_CYCLE_TIME_INFORMATION CycleInfo;
    ULONG64 Last = 0, Decreases = 0;
    SYSTEM_INFO SystemInfo;
    DWORD_PTR OldAffinity;
    NTSTATUS Status;
    HANDLE Threads[2];
    ULONG i, Created = 0;

    GetSystemInfo(&SystemInfo);
    if (SystemInfo.dwNumberOfProcessors < 2)
    {
        skip("Only one processor\n");
        return;
    }

    OldAffinity = SetThreadAffinityMask(GetCurrentThread(), 1);
    ok(OldAffinity != 0, "SetThreadAffinityMask failed with %lu\n", GetLastError());
    CycleSpinnerStop = 0;
    /* Two threads that yield to each other on the second processor */
    for (Created = 0; Created < RTL_NUMBER_OF(Threads); Created++)
    {
        Threads[Created] = CreateThread(NULL, 0, CycleSwitcher, NULL, CREATE_SUSPENDED, NULL);
        ok(Threads[Created] != NULL, "CreateThread failed with %lu\n", GetLastError());
        if (!Threads[Created])
            goto Stop;
        ok(SetThreadAffinityMask(Threads[Created], 2) != 0, "SetThreadAffinityMask failed with %lu\n", GetLastError());
        ResumeThread(Threads[Created]);
    }

    for (i = 0; i < 200000; i++)
    {
        Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessCycleTime,
                                           &CycleInfo, sizeof(CycleInfo), NULL);
        if (Status != STATUS_SUCCESS)
        {
            ok_hex(Status, STATUS_SUCCESS);
            break;
        }
        if (CycleInfo.AccumulatedCycles < Last)
            Decreases++;
        Last = CycleInfo.AccumulatedCycles;
    }
    ok(Decreases == 0, "The cycle time went back %I64u times\n", Decreases);

Stop:
    InterlockedExchange(&CycleSpinnerStop, 1);
    for (i = 0; i < Created; i++)
    {
        WaitForSingleObject(Threads[i], INFINITE);
        CloseHandle(Threads[i]);
    }
    SetThreadAffinityMask(GetCurrentThread(), OldAffinity);
}

static
void
Test_ProcessCycleTime(void)
{
    PS_PROCESS_CYCLE_TIME_INFORMATION CycleInfo1, CycleInfo2;
    NTSTATUS Status;
    ULONG Length;
    volatile ULONG Spin;

    if (GetNTVersion() < _WIN32_WINNT_VISTA)
    {
        Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessCycleTime,
                                           &CycleInfo1, sizeof(CycleInfo1), NULL);
        ok_hex(Status, STATUS_INVALID_INFO_CLASS);
        return;
    }

    /* The structure is the only accepted length */
    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessCycleTime,
                                       &CycleInfo1, sizeof(CycleInfo1) - 1, NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);
    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessCycleTime,
                                       &CycleInfo1, sizeof(CycleInfo1) + 1, NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    Length = 0xdeadbeef;
    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessCycleTime,
                                       &CycleInfo1, sizeof(CycleInfo1), &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok_long(Length, sizeof(CycleInfo1));

    /* The cycles of the running thread are included */
    for (Spin = 0; Spin < 10000000; Spin++);
    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessCycleTime,
                                       &CycleInfo2, sizeof(CycleInfo2), NULL);
    ok_hex(Status, STATUS_SUCCESS);
    ok(CycleInfo2.AccumulatedCycles > CycleInfo1.AccumulatedCycles,
       "Cycles did not advance: %I64u -> %I64u\n",
       CycleInfo1.AccumulatedCycles, CycleInfo2.AccumulatedCycles);
    ok(CycleInfo2.CurrentCycleCount > CycleInfo1.CurrentCycleCount,
       "Cycle count did not advance: %I64u -> %I64u\n",
       CycleInfo1.CurrentCycleCount, CycleInfo2.CurrentCycleCount);

    Status = NtQueryInformationProcess(NULL, ProcessCycleTime,
                                       &CycleInfo1, sizeof(CycleInfo1), NULL);
    ok_hex(Status, STATUS_INVALID_HANDLE);
    Test_ProcessCycleTimeOtherProcessor();
    Test_ProcessCycleTimeSwitching();
}

static
void
Test_ProcessDeviceMap(void)
{
    struct
    {
        PROCESS_DEVICEMAP_INFORMATION Info;
        ULONG Guard[4];
    } Buffer;
    const ULONG QuerySize = RTL_FIELD_SIZE(PROCESS_DEVICEMAP_INFORMATION, Query);
    PUCHAR Bytes = (PUCHAR)&Buffer;
    NTSTATUS Status;
    ULONG Length, i;

    /* Only the bytes that the caller has room for are written */
    RtlFillMemory(&Buffer, sizeof(Buffer), 0xA5);
    Length = 0xdeadbeef;
    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessDeviceMap,
                                       &Buffer, QuerySize, &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok_long(Length, QuerySize);
    ok(Buffer.Info.Query.DriveMap != 0xA5A5A5A5, "No drive map\n");
    for (i = QuerySize; i < sizeof(Buffer); i++)
    {
        ok(Bytes[i] == 0xA5, "Byte %lu behind a buffer of %lu was set to 0x%x\n", i, QuerySize, Bytes[i]);
    }
}

/* All handles of the process, in the layout of the caller */
static
void
Test_ProcessHandleInformation(void)
{
    PROCESS_HANDLE_SNAPSHOT_INFORMATION *Snapshot;
    ULONG Size = 0x10000, Length = 0, Found = 0;
    HANDLE Event, Copy = NULL;
    NTSTATUS Status;
    ULONG_PTR i;

    if (GetNTVersion() < _WIN32_WINNT_WIN8)
    {
        skip("ProcessHandleInformation is new in Windows 8\n");
        return;
    }

    Event = CreateEventW(NULL, TRUE, FALSE, NULL);
    DuplicateHandle(GetCurrentProcess(), Event, GetCurrentProcess(), &Copy, SYNCHRONIZE, FALSE, 0);
    Snapshot = malloc(Size);
    if (!Event || !Copy || !Snapshot)
    {
        skip("No event or no memory\n");
        goto Exit;
    }

    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessHandleInformation, Snapshot, Size, &Length);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Exit;

    ok(Snapshot->NumberOfHandles != 0 &&
       FIELD_OFFSET(PROCESS_HANDLE_SNAPSHOT_INFORMATION, Handles[Snapshot->NumberOfHandles]) <= Length,
       "%Iu handles in %lu bytes\n", Snapshot->NumberOfHandles, Length);
    for (i = 0; i < Snapshot->NumberOfHandles && i < Size / sizeof(Snapshot->Handles[0]) - 1; i++)
    {
        if (Snapshot->Handles[i].HandleValue == Event)
            ok_hex(Snapshot->Handles[i].GrantedAccess, EVENT_ALL_ACCESS);
        else if (Snapshot->Handles[i].HandleValue == Copy)
            ok_hex(Snapshot->Handles[i].GrantedAccess, SYNCHRONIZE);
        else
            continue;
        ok(Snapshot->Handles[i].HandleCount == 2, "HandleCount %Iu\n", Snapshot->Handles[i].HandleCount);
        Found++;
    }
    ok_long(Found, 2);

    /* Too small: the length for all of them */
    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessHandleInformation,
                                       Snapshot, sizeof(*Snapshot), &Length);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);
    ok(Length > sizeof(*Snapshot), "Length %lu\n", Length);

Exit:
    free(Snapshot);
    CloseHandle(Copy);
    CloseHandle(Event);
}

START_TEST(NtQueryInformationProcess)
{
    NTSTATUS Status;

    if (!is_reactos() && GetNTVersion() <= _WIN32_WINNT_WINBLUE)
    {
        skip("Skipping on Windows NT 6.3 and earlier\n");
        return;
    }

    /* Make sure that some time has passed since process creation, even if the resolution of our NtQuerySystemTime is low. */
    Sleep(1);

    Status = NtQuerySystemTime(&TestStartTime);
    ok_hex(Status, STATUS_SUCCESS);

    Test_ProcessTimes();
    Test_ProcessLimitedQuery();
    Test_ProcessBasicInformation();
    Test_ProcessQuotaLimits();
    Test_ProcessQuotaLimitsEx();
    Test_ProcessPriorityClassAlignment();
    Test_ProcessWx86Information();
    Test_ProcQueryAlignmentProbe();
    Test_ProcessCycleTime();
    Test_ProcessDeviceMap();
    Test_ProcessHandleInformation();
}
