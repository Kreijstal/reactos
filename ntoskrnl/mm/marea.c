/*
 * Copyright (C) 1998-2005 ReactOS Team (and the authors from the programmers section)
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 *
 *
 * PROJECT:         ReactOS kernel
 * FILE:            ntoskrnl/mm/marea.c
 * PURPOSE:         Implements memory areas
 *
 * PROGRAMMERS:     Rex Jolliff
 *                  David Welch
 *                  Eric Kohl
 *                  Philip Susi
 *                  Casper Hornstrup
 *                  Eric Kohl
 *                  Ge van Geldorp
 *                  Royce Mitchell III
 *                  Aleksey Bragin
 *                  Jason Filby
 *                  Thomas Weidenmueller
 *                  Gunnar Andre' Dalsnes
 *                  Mike Nordell
 *                  Alex Ionescu
 *                  Filip Navara
 *                  Herve Poussineau
 *                  Steven Edwards
 */

/* INCLUDES *****************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <cache/section/newmm.h>
#include <debug.h>

#include "ARM3/miarm.h"

MEMORY_AREA MiStaticMemoryAreas[MI_STATIC_MEMORY_AREAS];
ULONG MiStaticMemoryAreaCount;

MM_AVL_TABLE MiRosKernelVadRoot;
BOOLEAN MiRosKernelVadRootInitialized;

/* FUNCTIONS *****************************************************************/

PMEMORY_AREA
NTAPI
MmLocateMemoryAreaByAddress(
    PMMSUPPORT AddressSpace,
    PVOID Address)
{
    /* Do it the simple way */
    return MmLocateMemoryAreaByRegion(AddressSpace, Address, 1);
}

PMEMORY_AREA
NTAPI
MmLocateMemoryAreaByRegion(
    PMMSUPPORT AddressSpace,
    PVOID Address_,
    ULONG_PTR Length)
{
    ULONG_PTR StartVpn = (ULONG_PTR)Address_ / PAGE_SIZE;
    ULONG_PTR EndVpn = ((ULONG_PTR)Address_ + Length - 1) / PAGE_SIZE;
    PEPROCESS Process;
    PMM_AVL_TABLE Table;
    PMMADDRESS_NODE Node;
    PMEMORY_AREA MemoryArea;
    TABLE_SEARCH_RESULT Result;
    PMMVAD_LONG Vad;

    Process = MmGetAddressSpaceOwner(AddressSpace);
    Table = (Process != NULL) ? &Process->VadRoot : &MiRosKernelVadRoot;

    Result = MiCheckForConflictingNode(StartVpn, EndVpn, Table, &Node);
    if (Result != TableFoundNode)
    {
        return NULL;
    }

    Vad = (PMMVAD_LONG)Node;
    if (!MI_IS_MEMORY_AREA_VAD(Vad))
    {
        /* This is an ARM3 VAD, we don't return it. */
        return NULL;
    }
    else
    {
        MemoryArea = (PMEMORY_AREA)Node;
    }

    ASSERT(MemoryArea != NULL);
    return MemoryArea;
}

BOOLEAN
NTAPI
MmIsAddressRangeFree(
    _In_ PMMSUPPORT AddressSpace,
    _In_ PVOID Address,
    _In_ ULONG_PTR Length)
{
    ULONG_PTR StartVpn = (ULONG_PTR)Address / PAGE_SIZE;
    ULONG_PTR EndVpn = ((ULONG_PTR)Address + Length - 1) / PAGE_SIZE;
    PEPROCESS Process;
    PMM_AVL_TABLE Table;
    PMMADDRESS_NODE Node;
    TABLE_SEARCH_RESULT Result;

    Process = MmGetAddressSpaceOwner(AddressSpace);
    Table = (Process != NULL) ? &Process->VadRoot : &MiRosKernelVadRoot;

    Result = MiCheckForConflictingNode(StartVpn, EndVpn, Table, &Node);

    return (Result != TableFoundNode);
}

VOID
NTAPI
MiInsertVad(IN PMMVAD Vad,
            IN PMM_AVL_TABLE VadRoot);

ULONG
NTAPI
MiMakeProtectionMask(
    IN ULONG Protect
);


static VOID
MmInsertMemoryArea(
    PMMSUPPORT AddressSpace,
    PMEMORY_AREA marea,
    ULONG Protect)
{
    PEPROCESS Process = MmGetAddressSpaceOwner(AddressSpace);

    marea->VadNode.u.VadFlags.Protection = MiMakeProtectionMask(Protect);

    /* Build a lame VAD if this is a user-space allocation */
    if (marea->VadNode.EndingVpn + 1 < (ULONG_PTR)MmSystemRangeStart >> PAGE_SHIFT)
    {
        ASSERT(Process != NULL);
        if (marea->Type != MEMORY_AREA_OWNED_BY_ARM3)
        {
#ifdef NEWCC
            ASSERT(marea->Type == MEMORY_AREA_SECTION_VIEW || marea->Type == MEMORY_AREA_CACHE);
#else
            ASSERT(marea->Type == MEMORY_AREA_SECTION_VIEW);
#endif

            /* Insert the VAD */
            MiLockProcessWorkingSetUnsafe(PsGetCurrentProcess(), PsGetCurrentThread());
            MiInsertVad(&marea->VadNode, &Process->VadRoot);
            MiUnlockProcessWorkingSetUnsafe(PsGetCurrentProcess(), PsGetCurrentThread());
        }
    }
    else
    {
        ASSERT(Process == NULL);

        if (!MiRosKernelVadRootInitialized)
        {
            MiRosKernelVadRoot.BalancedRoot.u1.Parent = &MiRosKernelVadRoot.BalancedRoot;
            MiRosKernelVadRoot.Unused = 1;
            MiRosKernelVadRootInitialized = TRUE;
        }

        /* Insert the VAD */
        MiLockWorkingSet(PsGetCurrentThread(), &MmSystemCacheWs);
        MiInsertVad(&marea->VadNode, &MiRosKernelVadRoot);
        MiUnlockWorkingSet(PsGetCurrentThread(), &MmSystemCacheWs);
    }
}

PVOID NTAPI
MmFindGap(
    PMMSUPPORT AddressSpace,
    ULONG_PTR Length,
    ULONG_PTR Granularity,
    BOOLEAN TopDown,
    ULONG_PTR HighestAddress)
{
    PEPROCESS Process;
    PMM_AVL_TABLE VadRoot;
    TABLE_SEARCH_RESULT Result;
    PMMADDRESS_NODE Parent;
    ULONG_PTR StartingAddress, Ceiling;

    Process = MmGetAddressSpaceOwner(AddressSpace);
    VadRoot = Process ? &Process->VadRoot : &MiRosKernelVadRoot;

    /* A caller-supplied ceiling (e.g. derived from ZeroBits) constrains the
     * search; 0 means "no constraint" and falls back to the address-space top. */
    Ceiling = Process ? (ULONG_PTR)MM_HIGHEST_VAD_ADDRESS : (ULONG_PTR)-1;
    if (HighestAddress != 0 && HighestAddress < Ceiling)
        Ceiling = HighestAddress;

    if (TopDown || HighestAddress != 0)
    {
        /* Find an address top-down, bounded by the ceiling. A bottom-up search
         * cannot honor an upper bound, so a constrained request is satisfied
         * from the top of the permitted range instead. */
        Result = MiFindEmptyAddressRangeDownTree(Length,
                                                 Ceiling,
                                                 Granularity,
                                                 VadRoot,
                                                 &StartingAddress,
                                                 &Parent);
    }
    else
    {
        Result = MiFindEmptyAddressRangeInTree(Length,
                                               Granularity,
                                               VadRoot,
                                               &Parent,
                                               &StartingAddress);
    }

    if (Result == TableFoundNode)
    {
        return NULL;
    }

    /* Reject a result that would breach the requested ceiling. */
    if (HighestAddress != 0 &&
        (StartingAddress + Length - 1) > HighestAddress)
    {
        return NULL;
    }

    return (PVOID)StartingAddress;
}

/*
 * Translate a ZeroBits count/mask into the highest address a blind allocation
 * may occupy, returning FALSE for an invalid ZeroBits value.
 *
 * On 64-bit Windows (x64 and ARM64) a small ZeroBits value N (1..21) is a count: the upper
 * (32 + N) address bits must be zero, giving a ceiling of MAXULONG_PTR >>
 * (32 + N). Values 22..31 are neither a usable count nor a mask and are
 * rejected. Values >= 32 act as a bit-mask of high zero bits (32 is the WoW64
 * "low 4 GB" case). On x86 the classic MAXULONG_PTR >> N ceiling applies.
 */
BOOLEAN NTAPI
MiZeroBitsToHighestAddress(
    _In_ ULONG_PTR ZeroBits,
    _Out_ PULONG_PTR HighestAddress)
{
    if (ZeroBits == 0)
    {
        *HighestAddress = (ULONG_PTR)MM_HIGHEST_VAD_ADDRESS;
        return TRUE;
    }

#ifdef _WIN64
    if (ZeroBits <= 21)
    {
        *HighestAddress = MAXULONG_PTR >> (32 + ZeroBits);
        return TRUE;
    }

    if (ZeroBits == 32)
    {
        *HighestAddress = MAXULONG_PTR >> 32;
        return TRUE;
    }

    if (ZeroBits > 32)
    {
        ULONG_PTR Highest = ZeroBits;

        Highest |= Highest >> 1;
        Highest |= Highest >> 2;
        Highest |= Highest >> 4;
        Highest |= Highest >> 8;
        Highest |= Highest >> 16;
        Highest |= Highest >> 32;
        *HighestAddress = Highest;
        return TRUE;
    }

    return FALSE;
#else
    {
        ULONG_PTR Highest = MAXULONG_PTR >> ZeroBits;
        if (Highest > (ULONG_PTR)MM_HIGHEST_VAD_ADDRESS)
            return FALSE;
        *HighestAddress = Highest;
        return TRUE;
    }
#endif
}

VOID
NTAPI
MiRemoveNode(IN PMMADDRESS_NODE Node,
             IN PMM_AVL_TABLE Table);


/**
 * @name MmFreeMemoryArea
 *
 * Free an existing memory area.
 *
 * @param AddressSpace
 *        Address space to free the area from.
 * @param MemoryArea
 *        Memory area we're about to free.
 * @param FreePage
 *        Callback function for each freed page.
 * @param FreePageContext
 *        Context passed to the callback function.
 *
 * @return Status
 *
 * @remarks Lock the address space before calling this function.
 */

/*
 * Pages MmFreeMemoryArea unmapped, but did not give back yet: no processor may
 * still translate to a page when it goes back to its owner, so the TLB entries
 * go first, for the whole batch with one IPI instead of one per page.
 */
#define MI_UNMAP_BATCH_SIZE 256

typedef struct _MI_UNMAPPED_PAGE
{
    PVOID Address;
    PFN_NUMBER Page;
    SWAPENTRY SwapEntry;
    BOOLEAN Dirty;
} MI_UNMAPPED_PAGE, *PMI_UNMAPPED_PAGE;

typedef struct _MI_UNMAP_BATCH
{
    ULONG Count;
    ULONG FlushCount;
    PVOID Flush[MI_UNMAP_BATCH_SIZE];
    MI_UNMAPPED_PAGE Pages[MI_UNMAP_BATCH_SIZE];
} MI_UNMAP_BATCH, *PMI_UNMAP_BATCH;

#ifdef CONFIG_SMP
static
ULONG_PTR
NTAPI
MiFlushUnmapBatchWorker(
    _In_ ULONG_PTR Context)
{
    PMI_UNMAP_BATCH Batch = (PMI_UNMAP_BATCH)Context;
    ULONG i;

    /* Runs on every target processor: INVLPG also drops global translations */
    for (i = 0; i < Batch->FlushCount; i++)
        KeInvalidateTlbEntry(Batch->Flush[i]);
    return 0;
}

#ifdef _M_AMD64
static
ULONG_PTR
NTAPI
MiFlushUnmapProcessTbWorker(
    _In_ ULONG_PTR Context)
{
    UNREFERENCED_PARAMETER(Context);
    KeFlushProcessTb();
    return 0;
}
#endif
#endif

static
VOID
MiFlushUnmapBatch(
    _Inout_ PMI_UNMAP_BATCH Batch,
    _In_opt_ PEPROCESS Process,
    _In_ PMEMORY_AREA MemoryArea,
    _In_opt_ PMM_FREE_PAGE_FUNC FreePage,
    _In_opt_ PVOID FreePageContext)
{
    PMI_UNMAPPED_PAGE Entry;
    ULONG i;

    /* The unmapping already invalidated the local TLB entries */
#ifdef CONFIG_SMP
    if (Batch->FlushCount)
    {
#ifdef _M_AMD64
        KAFFINITY TargetSet;

        if (Process != NULL)
            TargetSet = (KAFFINITY)ReadAcquire64((volatile LONG64*)&Process->Pcb.ActiveProcessors);
        else
            TargetSet = KeActiveProcessors;

        TargetSet &= KeActiveProcessors & ~KeGetCurrentPrcb()->SetMember;
        if (TargetSet != 0)
        {
            if (Process != NULL && Batch->FlushCount >= 32)
                KiIpiGenericCallTargeted(TargetSet, MiFlushUnmapProcessTbWorker, 0, FALSE);
            else
                KiIpiGenericCallTargeted(TargetSet, MiFlushUnmapBatchWorker, (ULONG_PTR)Batch, FALSE);
        }
#else
        UNREFERENCED_PARAMETER(Process);
        if (KeActiveProcessors & ~KeGetCurrentPrcb()->SetMember)
            KeIpiGenericCall(MiFlushUnmapBatchWorker, (ULONG_PTR)Batch);
#endif
    }
#else
    UNREFERENCED_PARAMETER(Process);
#endif

    /* Only now can the pages go */
    for (i = 0; i < Batch->Count; i++)
    {
        Entry = &Batch->Pages[i];
        if (FreePage)
            FreePage(FreePageContext, MemoryArea, Entry->Address, Entry->Page, Entry->SwapEntry, Entry->Dirty);
    }

    Batch->Count = 0;
    Batch->FlushCount = 0;
}

NTSTATUS NTAPI
MmFreeMemoryArea(
    PMMSUPPORT AddressSpace,
    PMEMORY_AREA MemoryArea,
    PMM_FREE_PAGE_FUNC FreePage,
    PVOID FreePageContext)
{
    ULONG_PTR Address;
    PVOID EndAddress;
    PMI_UNMAP_BATCH Batch = NULL;

    /* Make sure we own the address space lock! */
#if (NTDDI_VERSION < NTDDI_LONGHORN)
    ASSERT(CONTAINING_RECORD(AddressSpace, EPROCESS, Vm)->AddressCreationLock.Owner == KeGetCurrentThread());
#endif

    /* Check magic */
    ASSERT(MemoryArea->Magic == 'erAM');

    if (MemoryArea->Type != MEMORY_AREA_OWNED_BY_ARM3)
    {
        PEPROCESS CurrentProcess = PsGetCurrentProcess();
        PEPROCESS Process = MmGetAddressSpaceOwner(AddressSpace);

        if ((Process != NULL) && (Process != CurrentProcess))
        {
            KeAttachProcess(&Process->Pcb);
        }

        EndAddress = MM_ROUND_UP(MA_GetEndingAddress(MemoryArea), PAGE_SIZE);

        /* Give back the pages in batches, see MI_UNMAP_BATCH_SIZE */
        if (FreePage != NULL)
            Batch = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Batch), TAG_MAREA);
        if (Batch)
        {
            Batch->Count = 0;
            Batch->FlushCount = 0;
        }

        for (Address = MA_GetStartingAddress(MemoryArea);
                Address < (ULONG_PTR)EndAddress;
                Address += PAGE_SIZE)
        {
            BOOLEAN Dirty = FALSE;
            SWAPENTRY SwapEntry = 0;
            PFN_NUMBER Page = 0;
            BOOLEAN DoFree, Mapped = FALSE;

            if (MmIsPageSwapEntry(Process, (PVOID)Address))
            {
                MmDeletePageFileMapping(Process, (PVOID)Address, &SwapEntry);
                /* We'll have to do some cleanup when we're on the page file */
                DoFree = TRUE;
            }
            else if (FreePage == NULL)
            {
                DoFree = MmDeletePhysicalMapping(Process, (PVOID)Address, &Dirty, &Page);
            }
            else if (Batch)
            {
                /* Only the local TLB entry goes now, the others with the batch */
                DoFree = MmDeleteVirtualMappingNoBroadcast(Process, (PVOID)Address, &Dirty, &Page);
                Mapped = DoFree;
            }
            else
            {
                DoFree = MmDeleteVirtualMapping(Process, (PVOID)Address, &Dirty, &Page);
            }

            if (DoFree && (FreePage != NULL))
            {
                if (!Batch)
                {
                    FreePage(FreePageContext, MemoryArea, (PVOID)Address, Page, SwapEntry, Dirty);
                    continue;
                }

                if (Mapped)
                    Batch->Flush[Batch->FlushCount++] = (PVOID)Address;
                Batch->Pages[Batch->Count].Address = (PVOID)Address;
                Batch->Pages[Batch->Count].Page = Page;
                Batch->Pages[Batch->Count].SwapEntry = SwapEntry;
                Batch->Pages[Batch->Count].Dirty = Dirty;
                if (++Batch->Count == MI_UNMAP_BATCH_SIZE)
                    MiFlushUnmapBatch(Batch, Process, MemoryArea, FreePage, FreePageContext);
            }
        }

        if (Batch)
        {
            MiFlushUnmapBatch(Batch, Process, MemoryArea, FreePage, FreePageContext);
            ExFreePoolWithTag(Batch, TAG_MAREA);
        }

        if (MemoryArea->VadNode.StartingVpn < (ULONG_PTR)MmSystemRangeStart >> PAGE_SHIFT)
        {
            ASSERT(MemoryArea->VadNode.EndingVpn + 1 < (ULONG_PTR)MmSystemRangeStart >> PAGE_SHIFT);
#ifdef NEWCC
            ASSERT(MemoryArea->Type == MEMORY_AREA_SECTION_VIEW || MemoryArea->Type == MEMORY_AREA_CACHE);
#else
            ASSERT(MemoryArea->Type == MEMORY_AREA_SECTION_VIEW);
#endif

            /* We do not have fake ARM3 memory areas anymore. */
            ASSERT(MI_IS_MEMORY_AREA_VAD(&MemoryArea->VadNode));
            MiLockProcessWorkingSet(PsGetCurrentProcess(), PsGetCurrentThread());
            MiRemoveNode((PMMADDRESS_NODE)&MemoryArea->VadNode, &Process->VadRoot);
            MiOrphanSecuredRanges(&MemoryArea->VadNode);
            MiUnlockProcessWorkingSet(PsGetCurrentProcess(), PsGetCurrentThread());
        }
        else
        {
            MiLockWorkingSet(PsGetCurrentThread(), &MmSystemCacheWs);
            MiRemoveNode((PMMADDRESS_NODE)&MemoryArea->VadNode, &MiRosKernelVadRoot);
            MiUnlockWorkingSet(PsGetCurrentThread(), &MmSystemCacheWs);
        }

        if ((Process != NULL) && (Process != CurrentProcess))
        {
            KeDetachProcess();
        }
    }

#if DBG
    MemoryArea->Magic = 'daeD';
#endif
    ExFreePoolWithTag(MemoryArea, TAG_MAREA);

    DPRINT("MmFreeMemoryArea() succeeded\n");

    return STATUS_SUCCESS;
}

/**
 * @name MmCreateMemoryArea
 *
 * Create a memory area.
 *
 * @param AddressSpace
 *        Address space to create the area in.
 * @param Type
 *        Type of the memory area.
 * @param BaseAddress
 *        Base address for the memory area we're about the create. On
 *        input it contains either 0 (auto-assign address) or preferred
 *        address. On output it contains the starting address of the
 *        newly created area.
 * @param Length
 *        Length of the area to allocate.
 * @param Attributes
 *        Protection attributes for the memory area.
 * @param Result
 *        Receives a pointer to the memory area on successful exit.
 *
 * @return Status
 *
 * @remarks Lock the address space before calling this function.
 */

NTSTATUS NTAPI
MmCreateMemoryArea(PMMSUPPORT AddressSpace,
                   ULONG Type,
                   PVOID *BaseAddress,
                   ULONG_PTR Length,
                   ULONG Protect,
                   PMEMORY_AREA *Result,
                   ULONG AllocationFlags,
                   ULONG Granularity)
{
    ULONG_PTR tmpLength;
    PMEMORY_AREA MemoryArea;
    ULONG_PTR EndingAddress;

    DPRINT("MmCreateMemoryArea(Type 0x%lx, BaseAddress %p, "
           "*BaseAddress %p, Length %p, AllocationFlags %x, "
           "Result %p)\n",
           Type, BaseAddress, *BaseAddress, Length, AllocationFlags,
           Result);

    /* Is this a static memory area? */
    if (Type & MEMORY_AREA_STATIC)
    {
        /* Use the static array instead of the pool */
        ASSERT(MiStaticMemoryAreaCount < MI_STATIC_MEMORY_AREAS);
        MemoryArea = &MiStaticMemoryAreas[MiStaticMemoryAreaCount++];
    }
    else
    {
        /* Allocate the memory area from nonpaged pool */
        MemoryArea = ExAllocatePoolWithTag(NonPagedPool,
                                           sizeof(MEMORY_AREA),
                                           TAG_MAREA);
    }

    if (!MemoryArea)
    {
        DPRINT1("Not enough memory.\n");
        return STATUS_NO_MEMORY;
    }

    RtlZeroMemory(MemoryArea, sizeof(MEMORY_AREA));
    MemoryArea->Type = Type & ~MEMORY_AREA_STATIC;
    MemoryArea->Flags = AllocationFlags;
    MemoryArea->Magic = 'erAM';
    MemoryArea->DeleteInProgress = FALSE;
    MI_SET_MEMORY_AREA_VAD(&MemoryArea->VadNode);
    if (MemoryArea->Type != MEMORY_AREA_OWNED_BY_ARM3)
    {
        MI_SET_ROSMM_VAD(&MemoryArea->VadNode);
    }

    if (*BaseAddress == 0)
    {
        tmpLength = (ULONG_PTR)MM_ROUND_UP(Length, PAGE_SIZE);
        *BaseAddress = MmFindGap(AddressSpace,
                                 tmpLength,
                                 Granularity,
                                 (AllocationFlags & MEM_TOP_DOWN) == MEM_TOP_DOWN,
                                 0);
        if ((*BaseAddress) == 0)
        {
            DPRINT("No suitable gap\n");
            if (!(Type & MEMORY_AREA_STATIC)) ExFreePoolWithTag(MemoryArea, TAG_MAREA);
            return STATUS_NO_MEMORY;
        }

        MemoryArea->VadNode.StartingVpn = (ULONG_PTR)*BaseAddress >> PAGE_SHIFT;
        MemoryArea->VadNode.EndingVpn = ((ULONG_PTR)*BaseAddress + tmpLength - 1) >> PAGE_SHIFT;
        MmInsertMemoryArea(AddressSpace, MemoryArea, Protect);
    }
    else
    {
        EndingAddress = ((ULONG_PTR)*BaseAddress + Length - 1) | (PAGE_SIZE - 1);
        *BaseAddress = ALIGN_DOWN_POINTER_BY(*BaseAddress, Granularity);
        tmpLength = EndingAddress + 1 - (ULONG_PTR)*BaseAddress;

        if (!MmGetAddressSpaceOwner(AddressSpace) && *BaseAddress < MmSystemRangeStart)
        {
            ASSERT(FALSE);
            if (!(Type & MEMORY_AREA_STATIC)) ExFreePoolWithTag(MemoryArea, TAG_MAREA);
            return STATUS_ACCESS_VIOLATION;
        }

        if (MmGetAddressSpaceOwner(AddressSpace) &&
                (ULONG_PTR)(*BaseAddress) + tmpLength > (ULONG_PTR)MmSystemRangeStart)
        {
            DPRINT("Memory area for user mode address space exceeds MmSystemRangeStart\n");
            if (!(Type & MEMORY_AREA_STATIC)) ExFreePoolWithTag(MemoryArea, TAG_MAREA);
            return STATUS_ACCESS_VIOLATION;
        }

        /* No need to check ARM3 owned memory areas, the range MUST be free */
        if (MemoryArea->Type != MEMORY_AREA_OWNED_BY_ARM3)
        {
            if (!MmIsAddressRangeFree(AddressSpace, *BaseAddress, tmpLength))
            {
                DPRINT("Memory area already occupied\n");
                if (!(Type & MEMORY_AREA_STATIC)) ExFreePoolWithTag(MemoryArea, TAG_MAREA);
                return STATUS_CONFLICTING_ADDRESSES;
            }
        }

        MemoryArea->VadNode.StartingVpn = (ULONG_PTR)*BaseAddress >> PAGE_SHIFT;
        MemoryArea->VadNode.EndingVpn = ((ULONG_PTR)*BaseAddress + tmpLength - 1) >> PAGE_SHIFT;
        MmInsertMemoryArea(AddressSpace, MemoryArea, Protect);
    }

    *Result = MemoryArea;

    DPRINT("MmCreateMemoryArea() succeeded (%p)\n", *BaseAddress);
    return STATUS_SUCCESS;
}

VOID
NTAPI
MiRosCleanupMemoryArea(
    PEPROCESS Process,
    PMMVAD Vad)
{
    PMEMORY_AREA MemoryArea;
    PVOID BaseAddress;
    NTSTATUS Status;

    /* We must be called from MmCleanupAddressSpace and nowhere else!
       Make sure things are as expected... */
    ASSERT(Process == PsGetCurrentProcess());
    ASSERT(Process->VmDeleted == TRUE);
    ASSERT((((ULONG_PTR)PsGetCurrentThread()->ThreadsProcess == (ULONG_PTR)Process) &&
            (Process->ActiveThreads == 1)) ||
           (Process->ActiveThreads == 0));

    MemoryArea = (PMEMORY_AREA)Vad;
    BaseAddress = (PVOID)MA_GetStartingAddress(MemoryArea);

    if (MemoryArea->Type == MEMORY_AREA_SECTION_VIEW)
    {
        Status = MiRosUnmapViewOfSection(Process, MemoryArea, BaseAddress, Process->ProcessExiting);
    }
#ifdef NEWCC
    else if (MemoryArea->Type == MEMORY_AREA_CACHE)
    {
        Status = MmUnmapViewOfCacheSegment(&Process->Vm, BaseAddress);
    }
#endif
    else
    {
        /* There shouldn't be anything else! */
        ASSERT(FALSE);
    }

    /* Make sure this worked! */
    ASSERT(NT_SUCCESS(Status));
}
/* EOF */
