/*
 * COPYRIGHT:         See COPYING in the top level directory
 * PROJECT:           ReactOS system libraries
 * PURPOSE:           Rtl user thread functions
 * FILE:              lib/rtl/thread.c
 * PROGRAMERS:
 *                    Alex Ionescu (alex@relsoft.net)
 *                    Eric Kohl
 *                    KJK::Hyperion
 */

/* INCLUDES *****************************************************************/

#include <rtl.h>

#define NDEBUG
#include <debug.h>

/* PRIVATE FUNCTIONS *******************************************************/

VOID
NTAPI
RtlpFreeUserStack(IN HANDLE ProcessHandle,
                  IN PINITIAL_TEB InitialTeb)
{
    SIZE_T Dummy = 0;

    /* Free the Stack */
    ZwFreeVirtualMemory(ProcessHandle,
                        &InitialTeb->AllocatedStackBase,
                        &Dummy,
                        MEM_RELEASE);

    /* Clear the initial TEB */
    RtlZeroMemory(InitialTeb, sizeof(*InitialTeb));
}

NTSTATUS
NTAPI
RtlpCreateUserStack(IN HANDLE ProcessHandle,
                    IN SIZE_T StackReserve OPTIONAL,
                    IN SIZE_T StackCommit OPTIONAL,
                    IN ULONG StackZeroBits OPTIONAL,
                    IN SIZE_T StackCommitAlign,
                    IN SIZE_T StackReserveAlign,
                    OUT PINITIAL_TEB InitialTeb)
{
    NTSTATUS Status;
    SYSTEM_BASIC_INFORMATION SystemBasicInfo;
    PIMAGE_NT_HEADERS Headers;
    ULONG_PTR Stack;
    BOOLEAN UseGuard;
    ULONG Dummy;
    SIZE_T MinimumStackCommit, GuardPageSize;

    /* Get some memory information */
    Status = ZwQuerySystemInformation(SystemBasicInformation,
                                      &SystemBasicInfo,
                                      sizeof(SYSTEM_BASIC_INFORMATION),
                                      NULL);
    if (!NT_SUCCESS(Status)) return Status;

    if (!StackCommitAlign || !StackReserveAlign ||
        (StackCommitAlign & (StackCommitAlign - 1)) ||
        (StackReserveAlign & (StackReserveAlign - 1)))
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (StackCommitAlign < SystemBasicInfo.PageSize)
        StackCommitAlign = SystemBasicInfo.PageSize;
    if (StackReserveAlign < SystemBasicInfo.AllocationGranularity)
        StackReserveAlign = SystemBasicInfo.AllocationGranularity;

    /* Use the Image Settings if we are dealing with the current Process */
    if (ProcessHandle == NtCurrentProcess())
    {
        /* Get the Image Headers */
        Headers = RtlImageNtHeader(NtCurrentPeb()->ImageBaseAddress);
        if (!Headers) return STATUS_INVALID_IMAGE_FORMAT;

        /* If we didn't get the parameters, find them ourselves */
        if (StackReserve == 0)
            StackReserve = Headers->OptionalHeader.SizeOfStackReserve;
        if (StackCommit == 0)
            StackCommit = Headers->OptionalHeader.SizeOfStackCommit;

        MinimumStackCommit = NtCurrentPeb()->MinimumStackCommit;
        if ((MinimumStackCommit != 0) && (StackCommit < MinimumStackCommit))
        {
            StackCommit = MinimumStackCommit;
        }
    }
    else
    {
        /* Use the System Settings if needed */
        if (StackReserve == 0)
            StackReserve = SystemBasicInfo.AllocationGranularity;
        if (StackCommit == 0)
            StackCommit = SystemBasicInfo.PageSize;
    }

    /* Check if the commit is higher than the reserve */
    if (StackCommit >= StackReserve)
    {
        /* Grow the reserve beyond the commit, up to 1MB alignment */
        StackReserve = ROUND_UP(StackCommit, 1024 * 1024);
    }

    /* Apply the caller's requested alignments, bounded by system granularity. */
    StackCommit = ROUND_UP(StackCommit, StackCommitAlign);
    StackReserve = ROUND_UP(StackReserve, StackReserveAlign);

    /* Reserve memory for the stack */
    Stack = 0;
    Status = ZwAllocateVirtualMemory(ProcessHandle,
                                     (PVOID*)&Stack,
                                     StackZeroBits,
                                     &StackReserve,
                                     MEM_RESERVE,
                                     PAGE_READWRITE);
    if (!NT_SUCCESS(Status)) return Status;

    /* Now set up some basic Initial TEB Parameters */
    InitialTeb->AllocatedStackBase = (PVOID)Stack;
    InitialTeb->StackBase = (PVOID)(Stack + StackReserve);
    InitialTeb->PreviousStackBase = NULL;
    InitialTeb->PreviousStackLimit = NULL;

    /* Update the stack position */
    Stack += StackReserve - StackCommit;

    /* Check if we can add the guard region: Windows x64 RtlCreateUserStack
     * uses three pages, x86 keeps a single guard page */
#ifdef _WIN64
    GuardPageSize = 3 * SystemBasicInfo.PageSize;
#else
    GuardPageSize = SystemBasicInfo.PageSize;
#endif
    if (StackReserve >= StackCommit + GuardPageSize)
    {
        Stack -= GuardPageSize;
        StackCommit += GuardPageSize;
        UseGuard = TRUE;
    }
    else
    {
        UseGuard = FALSE;
    }

    /* Allocate memory for the stack */
    Status = ZwAllocateVirtualMemory(ProcessHandle,
                                     (PVOID*)&Stack,
                                     0,
                                     &StackCommit,
                                     MEM_COMMIT,
                                     PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
    {
        /* The commit moved Stack, so free the reservation by its base */
        RtlpFreeUserStack(ProcessHandle, InitialTeb);
        return Status;
    }

    /* Now set the current Stack Limit */
    InitialTeb->StackLimit = (PVOID)Stack;

    /* Create a guard page if needed */
    if (UseGuard)
    {
        Status = ZwProtectVirtualMemory(ProcessHandle,
                                        (PVOID*)&Stack,
                                        &GuardPageSize,
                                        PAGE_GUARD | PAGE_READWRITE,
                                        &Dummy);
        if (!NT_SUCCESS(Status))
        {
            RtlpFreeUserStack(ProcessHandle, InitialTeb);
            return Status;
        }

        /* Update the Stack Limit keeping in mind the Guard Page */
        InitialTeb->StackLimit = (PVOID)((ULONG_PTR)InitialTeb->StackLimit +
                                         GuardPageSize);
    }

    /* We are done! */
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
RtlCreateUserStack(IN SIZE_T StackCommit OPTIONAL,
                   IN SIZE_T StackReserve OPTIONAL,
                   IN ULONG StackZeroBits OPTIONAL,
                   IN SIZE_T StackCommitAlign,
                   IN SIZE_T StackReserveAlign,
                   OUT PINITIAL_TEB InitialTeb)
{
    return RtlpCreateUserStack(NtCurrentProcess(),
                               StackReserve,
                               StackCommit,
                               StackZeroBits,
                               StackCommitAlign,
                               StackReserveAlign,
                               InitialTeb);
}

VOID
NTAPI
RtlFreeUserStack(IN PVOID AllocationBase)
{
    SIZE_T RegionSize = 0;

    ZwFreeVirtualMemory(NtCurrentProcess(),
                        &AllocationBase,
                        &RegionSize,
                        MEM_RELEASE);
}

/* FUNCTIONS ***************************************************************/

#if !defined(_M_ARM64)
static
LONG
RtlpUserThreadExceptionFilter(IN PEXCEPTION_POINTERS ExceptionInfo)
{
    PRTLP_UNHANDLED_EXCEPTION_FILTER Filter;

    /* A native process has no kernel32 to set a filter. The variable is not an
     * encoded pointer then, and must not be decoded. */
    if (!RtlpUnhandledExceptionFilter)
        return EXCEPTION_EXECUTE_HANDLER;

    /* kernel32 sets its UnhandledExceptionFilter here */
    Filter = RtlDecodePointer(RtlpUnhandledExceptionFilter);
    if (Filter)
        return Filter(ExceptionInfo);
    return EXCEPTION_EXECUTE_HANDLER;
}

DECLSPEC_NORETURN
VOID
NTAPI
RtlUserThreadStart(IN PTHREAD_START_ROUTINE StartAddress,
                   IN PVOID Parameter)
{
    _SEH2_TRY
    {
        RtlExitUserThread(StartAddress(Parameter));
    }
    _SEH2_EXCEPT(RtlpUserThreadExceptionFilter(_SEH2_GetExceptionInformation()))
    {
        /* Nobody handled the exception: it ends the process */
        ZwTerminateProcess(NtCurrentProcess(), _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    for (;;)
        ;
}
#endif


/*
 * @implemented
 */
NTSTATUS
__cdecl
RtlSetThreadIsCritical(IN BOOLEAN NewValue,
                       OUT PBOOLEAN OldValue OPTIONAL,
                       IN BOOLEAN NeedBreaks)
{
    ULONG BreakOnTermination;

    /* Initialize to FALSE */
    if (OldValue) *OldValue = FALSE;

    /* Fail, if the critical breaks flag is required but is not set */
    if ((NeedBreaks) &&
        !(NtCurrentPeb()->NtGlobalFlag & FLG_ENABLE_SYSTEM_CRIT_BREAKS))
    {
        return STATUS_UNSUCCESSFUL;
    }

    /* Check if the caller wants the old value */
    if (OldValue)
    {
        /* Query and return the old break on termination flag for the process */
        ZwQueryInformationThread(NtCurrentThread(),
                                 ThreadBreakOnTermination,
                                 &BreakOnTermination,
                                 sizeof(ULONG),
                                 NULL);
        *OldValue = (BOOLEAN)BreakOnTermination;
    }

    /* Set the break on termination flag for the process */
    BreakOnTermination = NewValue;
    return ZwSetInformationThread(NtCurrentThread(),
                                  ThreadBreakOnTermination,
                                  &BreakOnTermination,
                                  sizeof(ULONG));
}

/*
 @implemented
*/
NTSTATUS
NTAPI
RtlCreateUserThread(IN HANDLE ProcessHandle,
                    IN PSECURITY_DESCRIPTOR SecurityDescriptor OPTIONAL,
                    IN BOOLEAN CreateSuspended,
                    IN ULONG StackZeroBits OPTIONAL,
                    IN SIZE_T StackReserve OPTIONAL,
                    IN SIZE_T StackCommit OPTIONAL,
                    IN PTHREAD_START_ROUTINE StartAddress,
                    IN PVOID Parameter OPTIONAL,
                    OUT PHANDLE ThreadHandle OPTIONAL,
                    OUT PCLIENT_ID ClientId OPTIONAL)
{
    NTSTATUS Status;
    HANDLE Handle;
    CLIENT_ID ThreadCid;
    INITIAL_TEB InitialTeb;
    OBJECT_ATTRIBUTES ObjectAttributes;
    CONTEXT Context;

    /* First, we'll create the Stack */
    Status = RtlpCreateUserStack(ProcessHandle,
                                 StackReserve,
                                 StackCommit,
                                 StackZeroBits,
                                 1,
                                 1,
                                 &InitialTeb);
    if (!NT_SUCCESS(Status)) return Status;

    /* Next, we'll set up the Initial Context */
#ifdef _M_AMD64
    if (RtlpGetMode() == UserMode)
    {
        /* The thread starts in RtlUserThreadStart, which expects the user
           entry point in Rcx and its argument in Rdx, so the real StartAddress
           travels through the ThreadStartParam slot (-> Rcx) and the wrapper
           through the ThreadStartAddress slot (-> Rip). The casts express that
           deliberate indirection. */
        RtlInitializeContext(ProcessHandle,
                             &Context,
                             (PVOID)StartAddress,
                             (PTHREAD_START_ROUTINE)RtlUserThreadStart,
                             InitialTeb.StackBase);
        Context.Rdx = (ULONG_PTR)Parameter;
    }
    else
    {
        /* The kernel's own copy of RtlUserThreadStart is a kernel address
           the new user thread cannot execute. A kernel-mode caller (the
           initial process, created through RtlCreateUserProcess at NT 5.2)
           starts the thread at its entry point directly, as NT 5.2 does and
           as NtCreateUserProcess starts the first thread of a process. */
        RtlInitializeContext(ProcessHandle,
                             &Context,
                             Parameter,
                             StartAddress,
                             InitialTeb.StackBase);
    }
#elif defined(_M_IX86)
    if (RtlpGetMode() == UserMode)
    {
        /* The same with the arguments on the stack: the parameter is there
           already, the start address goes below it and above the return address */
        RtlInitializeContext(ProcessHandle,
                             &Context,
                             Parameter,
                             (PTHREAD_START_ROUTINE)RtlUserThreadStart,
                             InitialTeb.StackBase);
        Status = ZwWriteVirtualMemory(ProcessHandle,
                                      (PVOID)Context.Esp,
                                      &StartAddress,
                                      sizeof(StartAddress),
                                      NULL);
        if (!NT_SUCCESS(Status))
        {
            RtlpFreeUserStack(ProcessHandle, &InitialTeb);
            return Status;
        }
        Context.Esp -= sizeof(PVOID);

        /* The kernel takes the Win32 start address from here */
        Context.Eax = (ULONG)StartAddress;
        Context.Ebx = (ULONG)Parameter;
    }
    else
    {
        RtlInitializeContext(ProcessHandle,
                             &Context,
                             Parameter,
                             StartAddress,
                             InitialTeb.StackBase);
    }
#else
    RtlInitializeContext(ProcessHandle,
                         &Context,
                         Parameter,
                         StartAddress,
                         InitialTeb.StackBase);
#endif

    /* We are now ready to create the Kernel Thread Object */
    InitializeObjectAttributes(&ObjectAttributes,
                               NULL,
                               0,
                               NULL,
                               SecurityDescriptor);
    Status = ZwCreateThread(&Handle,
                            THREAD_ALL_ACCESS,
                            &ObjectAttributes,
                            ProcessHandle,
                            &ThreadCid,
                            &Context,
                            &InitialTeb,
                            CreateSuspended);
    if (!NT_SUCCESS(Status))
    {
        /* Free the stack */
        RtlpFreeUserStack(ProcessHandle, &InitialTeb);
    }
    else
    {
        /* Return thread data */
        if (ThreadHandle)
            *ThreadHandle = Handle;
        else
            NtClose(Handle);
        if (ClientId) *ClientId = ThreadCid;
    }

    /* Return success or the previous failure */
    return Status;
}

/*
 * @implemented
 */
VOID
NTAPI
RtlExitUserThread(NTSTATUS Status)
{
    /* Call the Loader and tell him to notify the DLLs */
    LdrShutdownThread();

#if (NTDDI_VERSION < NTDDI_LONGHORN)
    /* Shut us down */
    NtCurrentTeb()->FreeStackOnTermination = TRUE;
#endif
    NtTerminateThread(NtCurrentThread(), Status);

    /* NtTerminateThread does not return for the current thread.  Say so
     * explicitly: this is DECLSPEC_NORETURN, and control falling off the end
     * of a noreturn function is undefined, which GCC rejects outright. */
    for (;;)
        ;
}

/*
 @implemented
*/
VOID
NTAPI
RtlFreeUserThreadStack(HANDLE ProcessHandle,
                       HANDLE ThreadHandle)
{
    NTSTATUS Status;
    THREAD_BASIC_INFORMATION ThreadBasicInfo;
    SIZE_T Dummy, Size = 0;
    PVOID StackLocation;

    /* Query the Basic Info */
    Status = NtQueryInformationThread(ThreadHandle,
                                      ThreadBasicInformation,
                                      &ThreadBasicInfo,
                                      sizeof(THREAD_BASIC_INFORMATION),
                                      NULL);
    if (!NT_SUCCESS(Status) || !ThreadBasicInfo.TebBaseAddress) return;

    /* Get the deallocation stack */
    Status = NtReadVirtualMemory(ProcessHandle,
                                 &((PTEB)ThreadBasicInfo.TebBaseAddress)->
                                 DeallocationStack,
                                 &StackLocation,
                                 sizeof(PVOID),
                                 &Dummy);
    if (!NT_SUCCESS(Status) || !StackLocation) return;

    /* Free it */
    NtFreeVirtualMemory(ProcessHandle, &StackLocation, &Size, MEM_RELEASE);
}

PTEB
NTAPI
_NtCurrentTeb(VOID)
{
    /* Return the TEB */
    return NtCurrentTeb();
}

NTSTATUS
NTAPI
RtlRemoteCall(IN HANDLE Process,
              IN HANDLE Thread,
              IN PVOID CallSite,
              IN ULONG ArgumentCount,
              IN PULONG Arguments,
              IN BOOLEAN PassContext,
              IN BOOLEAN AlreadySuspended)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}
