/*
 * COPYRIGHT:       GPL - See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel
 * FILE:            ntoskrnl/ke/profobj.c
 * PURPOSE:         Kernel Profiling
 * PROGRAMMERS:     Alex Ionescu (alex@relsoft.net)
 */

/* INCLUDES *****************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

KIRQL KiProfileIrql = PROFILE_LEVEL;
LIST_ENTRY KiProfileListHead;
LIST_ENTRY KiProfileSourceListHead;
KSPIN_LOCK KiProfileLock;
ULONG KiProfileTimeInterval = 39063; /* 3.9 ms, as on Windows */
ULONG KiProfileAlignmentFixupInterval;

/* The routine KeStartProfileSampling registered, see there */
PKPROFILE_SAMPLE_ROUTINE KiProfileSampleRoutine;
PVOID KiProfileSampleContext;
KPROFILE_SOURCE KiProfileSampleSource;
KPROFILE KiProfileSampleObject;
LONG KiProfileSampling;

/*
 * Profile interrupts walk the profile lists on every processor without a
 * lock. KiProfileLock (held at profile IRQL) serializes the writers, which
 * only publish a profile object once it is complete. A stopped one may still
 * be walked by an interrupt in progress on another processor, until the IPI
 * KeStopProfile sends: no processor takes it while in a profile interrupt.
 */

/* FUNCTIONS *****************************************************************/

static
VOID
KiInsertProfileList(
    _In_ PLIST_ENTRY ListHead,
    _In_ PLIST_ENTRY Entry)
{
    PLIST_ENTRY Last = ListHead->Blink;

    /* Link the entry first, so that a reader following Flink finds a whole one */
    Entry->Flink = ListHead;
    Entry->Blink = Last;
    KeMemoryBarrier();
    *(volatile PLIST_ENTRY *)&Last->Flink = Entry;
    ListHead->Blink = Entry;
}

static
PKPROFILE_SOURCE_OBJECT
KiFindProfileSource(
    _In_ KPROFILE_SOURCE Source)
{
    PLIST_ENTRY NextEntry;
    PKPROFILE_SOURCE_OBJECT SourceObject;

    for (NextEntry = KiProfileSourceListHead.Flink;
         NextEntry != &KiProfileSourceListHead;
         NextEntry = NextEntry->Flink)
    {
        SourceObject = CONTAINING_RECORD(NextEntry, KPROFILE_SOURCE_OBJECT, ListEntry);
        if (SourceObject->Source == Source)
            return SourceObject;
    }

    return NULL;
}

/*
 * Runs on every processor at IPI level: start the HAL interrupt of each
 * source that has started profile objects for this processor, and stop the
 * ones that have none left. Each processor works out its own state under the
 * lock, so start and stop requests may reach it in any order.
 */
static
ULONG_PTR
NTAPI
KiUpdateProfileInterrupts(
    _In_ ULONG_PTR Context)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    PLIST_ENTRY NextEntry;
    PKPROFILE_SOURCE_OBJECT SourceObject;
    BOOLEAN Wanted, Active;

    UNREFERENCED_PARAMETER(Context);

    KeAcquireSpinLockAtDpcLevel(&KiProfileLock);

    for (NextEntry = KiProfileSourceListHead.Flink;
         NextEntry != &KiProfileSourceListHead;
         NextEntry = NextEntry->Flink)
    {
        SourceObject = CONTAINING_RECORD(NextEntry, KPROFILE_SOURCE_OBJECT, ListEntry);
        Wanted = (SourceObject->ProcessorCount[Prcb->Number] != 0);
        Active = ((SourceObject->ActiveSet & Prcb->SetMember) != 0);

        if (Wanted && !Active)
        {
            HalStartProfileInterrupt(SourceObject->Source);
            SourceObject->ActiveSet |= Prcb->SetMember;
        }
        else if (!Wanted && Active)
        {
            HalStopProfileInterrupt(SourceObject->Source);
            SourceObject->ActiveSet &= ~Prcb->SetMember;
        }
    }

    KeReleaseSpinLockFromDpcLevel(&KiProfileLock);
    return 0;
}

static
VOID
KiUpdateProfileCounts(
    _In_ PKPROFILE_SOURCE_OBJECT SourceObject,
    _In_ KAFFINITY Affinity,
    _In_ LONG Delta)
{
    ULONG i;

    for (i = 0; i < (ULONG)KeNumberProcessors; i++)
    {
        if (Affinity & AFFINITY_MASK(i))
            SourceObject->ProcessorCount[i] += Delta;
    }
}

VOID
NTAPI
KeInitializeProfile(PKPROFILE Profile,
                    PKPROCESS Process,
                    PVOID ImageBase,
                    SIZE_T ImageSize,
                    ULONG BucketSize,
                    KPROFILE_SOURCE ProfileSource,
                    KAFFINITY Affinity)
{
    /* Initialize the Header */
    Profile->Type = ProfileObject;
    Profile->Size = sizeof(KPROFILE);

    /* Copy all the settings we were given */
    Profile->Process = Process;
    Profile->RangeBase = ImageBase;
    Profile->BucketShift = BucketSize - 2; /* See ntinternals.net -- Alex */
    Profile->RangeLimit = (PVOID)((ULONG_PTR)ImageBase + ImageSize);
    Profile->Segment = 0;
    Profile->Started = FALSE;
    Profile->Source = ProfileSource;
    Profile->Affinity = Affinity ? Affinity : KeActiveProcessors;
}

BOOLEAN
NTAPI
KeStartProfile(IN PKPROFILE Profile,
               IN PVOID Buffer)
{
    KIRQL OldIrql;
    PKPROFILE_SOURCE_OBJECT SourceBuffer;
    PKPROFILE_SOURCE_OBJECT CurrentSource;
    BOOLEAN StartedProfile = FALSE;

    /* Allocate a buffer first, before we raise IRQL */
    SourceBuffer = ExAllocatePoolZero(NonPagedPool,
                                      sizeof(KPROFILE_SOURCE_OBJECT),
                                      'forP');
    if (!SourceBuffer) return FALSE;

    /* Raise to profile IRQL and acquire the profile lock */
    KeRaiseIrql(KiProfileIrql, &OldIrql);
    KeAcquireSpinLockAtDpcLevel(&KiProfileLock);

    /* Make sure it's not running */
    if (!Profile->Started)
    {
        /* Set it as Started */
        Profile->Buffer = Buffer;
        Profile->Started = TRUE;
        StartedProfile = TRUE;

        /* Find the source object, or use our allocated buffer for it */
        CurrentSource = KiFindProfileSource(Profile->Source);
        if (!CurrentSource)
        {
            CurrentSource = SourceBuffer;
            SourceBuffer = NULL;
            CurrentSource->Source = Profile->Source;
            InsertHeadList(&KiProfileSourceListHead, &CurrentSource->ListEntry);
        }

        /* Count it on the processors it profiles */
        KiUpdateProfileCounts(CurrentSource, Profile->Affinity, 1);

        /* Insert it into the list of its process, or the system-wide one */
        KiInsertProfileList(Profile->Process ? &Profile->Process->ProfileListHead :
                                               &KiProfileListHead,
                            &Profile->ProfileListEntry);
    }

    /* Release the profile lock */
    KeReleaseSpinLockFromDpcLevel(&KiProfileLock);
    KeLowerIrql(OldIrql);

    /* Free the pool */
    if (SourceBuffer) ExFreePoolWithTag(SourceBuffer, 'forP');

    /* Start the profile interrupt where it does not run yet */
    if (StartedProfile)
        KeIpiGenericCall(KiUpdateProfileInterrupts, 0);

    /* Return whether we could start the profile */
    return StartedProfile;
}

BOOLEAN
NTAPI
KeStopProfile(IN PKPROFILE Profile)
{
    KIRQL OldIrql;
    PKPROFILE_SOURCE_OBJECT CurrentSource;
    BOOLEAN StoppedProfile = FALSE;
    ULONG i;

    /* Raise to profile IRQL and acquire the profile lock */
    KeRaiseIrql(KiProfileIrql, &OldIrql);
    KeAcquireSpinLockAtDpcLevel(&KiProfileLock);

    /* Make sure it's running */
    if (Profile->Started)
    {
        /* Unlink it. An interrupt walking the list now still finds the rest */
        RemoveEntryList(&Profile->ProfileListEntry);
        Profile->Started = FALSE;
        StoppedProfile = TRUE;

        CurrentSource = KiFindProfileSource(Profile->Source);
        ASSERT(CurrentSource != NULL);
        KiUpdateProfileCounts(CurrentSource, Profile->Affinity, -1);
    }

    /* Release the profile lock */
    KeReleaseSpinLockFromDpcLevel(&KiProfileLock);
    KeLowerIrql(OldIrql);

    if (!StoppedProfile)
        return FALSE;

    /*
     * Stop the profile interrupt where nothing uses it anymore. Once every
     * processor has taken this IPI, none of them still counts into this
     * profile object, and the caller may free its buffer.
     */
    KeIpiGenericCall(KiUpdateProfileInterrupts, 0);

    /* Free the source object once it is unused everywhere */
    KeRaiseIrql(KiProfileIrql, &OldIrql);
    KeAcquireSpinLockAtDpcLevel(&KiProfileLock);
    CurrentSource = KiFindProfileSource(Profile->Source);
    if (CurrentSource && !CurrentSource->ActiveSet)
    {
        for (i = 0; i < (ULONG)KeNumberProcessors; i++)
        {
            if (CurrentSource->ProcessorCount[i]) break;
        }

        if (i == (ULONG)KeNumberProcessors)
            RemoveEntryList(&CurrentSource->ListEntry);
        else
            CurrentSource = NULL;
    }
    else
    {
        CurrentSource = NULL;
    }
    KeReleaseSpinLockFromDpcLevel(&KiProfileLock);
    KeLowerIrql(OldIrql);

    if (CurrentSource) ExFreePoolWithTag(CurrentSource, 'forP');

    /* Return whether we could stop the profile */
    return TRUE;
}

ULONG
NTAPI
KeQueryIntervalProfile(IN KPROFILE_SOURCE ProfileSource)
{
    HAL_PROFILE_SOURCE_INFORMATION ProfileSourceInformation;
    ULONG ReturnLength;
    NTSTATUS Status;

    /* The kernel keeps the alignment fixup interval */
    if (ProfileSource == ProfileAlignmentFixup)
        return KiProfileAlignmentFixupInterval;

    /* Ask the HAL for any other source, the timer included: it knows the
     * interval it really uses, and whether the source exists at all */
    ProfileSourceInformation.Source = ProfileSource;
    Status = HalQuerySystemInformation(HalProfileSourceInformation,
                                       sizeof(HAL_PROFILE_SOURCE_INFORMATION),
                                       &ProfileSourceInformation,
                                       &ReturnLength);
    if (NT_SUCCESS(Status) && ProfileSourceInformation.Supported)
        return ProfileSourceInformation.Interval;

    /* Unsupported source */
    return 0;
}

static
ULONG_PTR
NTAPI
KiSetProfileIntervalTarget(
    _In_ ULONG_PTR Interval)
{
    return HalSetProfileInterval(Interval);
}

VOID
NTAPI
KeSetIntervalProfile(IN ULONG Interval,
                     IN KPROFILE_SOURCE ProfileSource)
{
    HAL_PROFILE_SOURCE_INTERVAL ProfileSourceInterval;

    /* Check what profile this is */
    if (ProfileSource == ProfileTime)
    {
        /* Each processor programs its own profile timer */
        KiProfileTimeInterval = (ULONG)KeIpiGenericCall(KiSetProfileIntervalTarget, Interval);
    }
    else if (ProfileSource == ProfileAlignmentFixup)
    {
        /* Set the alignment interval */
        KiProfileAlignmentFixupInterval = Interval;
    }
    else
    {
        /* HAL handles any other interval */
        ProfileSourceInterval.Source = ProfileSource;
        ProfileSourceInterval.Interval = Interval;
        HalSetSystemInformation(HalProfileSourceInterval,
                                sizeof(HAL_PROFILE_SOURCE_INTERVAL),
                                &ProfileSourceInterval);
    }
}

/*
 * @implemented
 */
VOID
NTAPI
KeProfileInterrupt(IN PKTRAP_FRAME TrapFrame)
{
    /* Called from HAL for Timer Profiling */
    KeProfileInterruptWithSource(TrapFrame, ProfileTime);
}

VOID
NTAPI
KiParseProfileList(IN PKTRAP_FRAME TrapFrame,
                   IN KPROFILE_SOURCE Source,
                   IN PLIST_ENTRY ListHead)
{
    PULONG BucketValue;
    PKPROFILE Profile;
    PLIST_ENTRY NextEntry;
    ULONG_PTR ProgramCounter;
    KAFFINITY SetMember = KeGetCurrentPrcb()->SetMember;

    /* Get the Program Counter */
    ProgramCounter = KeGetTrapFramePc(TrapFrame);

    /* Loop the List */
    for (NextEntry = *(volatile PLIST_ENTRY *)&ListHead->Flink;
         NextEntry != ListHead;
         NextEntry = *(volatile PLIST_ENTRY *)&NextEntry->Flink)
    {
        /* Get the entry */
        Profile = CONTAINING_RECORD(NextEntry, KPROFILE, ProfileListEntry);

        /* Check the source, the processor, and that the PC is in the range */
        if ((Profile->Source != Source) ||
            !(Profile->Affinity & SetMember) ||
            (ProgramCounter < (ULONG_PTR)Profile->RangeBase) ||
            (ProgramCounter >= (ULONG_PTR)Profile->RangeLimit))
        {
            continue;
        }

        /* Get the Pointer to the Bucket Value representing this Program Counter */
        BucketValue = (PULONG)((ULONG_PTR)Profile->Buffer +
                               (((ProgramCounter - (ULONG_PTR)Profile->RangeBase)
                                >> Profile->BucketShift) &~ 0x3));

        /* Increment the value */
        (*BucketValue)++;
    }
}

/*
 * @implemented
 *
 * Remarks:
 *         Called from HAL, this function looks up the process
 *         entries, finds the proper source object, verifies the
 *         ranges with the trapframe data, and inserts the information
 *         from the trap frame into the buffer, while using buckets and
 *         shifting like we specified. -- Alex
 */
VOID
NTAPI
KeProfileInterruptWithSource(IN PKTRAP_FRAME TrapFrame,
                             IN KPROFILE_SOURCE Source)
{
    PKPROCESS Process = KeGetCurrentThread()->ApcState.Process;
    PKPROFILE_SAMPLE_ROUTINE SampleRoutine;

    /* We have to parse 2 lists. Per-Process and System-Wide */
    KiParseProfileList(TrapFrame, Source, &Process->ProfileListHead);
    KiParseProfileList(TrapFrame, Source, &KiProfileListHead);

    /* Let the sampling routine look at the interrupted context */
    SampleRoutine = *(volatile PKPROFILE_SAMPLE_ROUTINE *)&KiProfileSampleRoutine;
    if (SampleRoutine && (Source == KiProfileSampleSource))
    {
        SampleRoutine(TrapFrame, Source, KiProfileSampleContext);
    }
}

/*
 * ReactOS extension. Run the profile interrupt of Source on the processors in
 * Affinity, and call Routine on each of them, at profile IRQL. Only one
 * routine can be registered at a time.
 */
NTSTATUS
NTAPI
KeStartProfileSampling(
    _In_ PKPROFILE_SAMPLE_ROUTINE Routine,
    _In_opt_ PVOID Context,
    _In_ KPROFILE_SOURCE Source,
    _In_ KAFFINITY Affinity)
{
    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);

    Affinity &= KeActiveProcessors;
    if (!Routine || !Affinity)
        return STATUS_INVALID_PARAMETER;

    if (InterlockedCompareExchange(&KiProfileSampling, 1, 0) != 0)
        return STATUS_PROFILING_NOT_STOPPED;

    /* Publish the routine before the interrupt can run it */
    KiProfileSampleContext = Context;
    KiProfileSampleSource = Source;
    KeMemoryBarrier();
    KiProfileSampleRoutine = Routine;

    /* A profile object over an empty range keeps the interrupt running */
    KeInitializeProfile(&KiProfileSampleObject, NULL, NULL, 0, 2, Source, Affinity);
    if (!KeStartProfile(&KiProfileSampleObject, NULL))
    {
        KiProfileSampleRoutine = NULL;
        InterlockedExchange(&KiProfileSampling, 0);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    return STATUS_SUCCESS;
}

/*
 * ReactOS extension. Once this returns, no processor runs the routine anymore.
 */
VOID
NTAPI
KeStopProfileSampling(VOID)
{
    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);

    if (!KiProfileSampling)
        return;

    /* The IPI KeStopProfile sends waits out the interrupts still running it */
    KiProfileSampleRoutine = NULL;
    KeStopProfile(&KiProfileSampleObject);
    InterlockedExchange(&KiProfileSampling, 0);
}

/*
 * @implemented
 */
VOID
NTAPI
KeSetProfileIrql(IN KIRQL ProfileIrql)
{
    /* Set the IRQL at which Profiling will run */
    KiProfileIrql = ProfileIrql;
}
