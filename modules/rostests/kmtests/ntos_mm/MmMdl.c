/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Kernel-Mode Test Suite MDL test
 * COPYRIGHT:   Copyright 2015,2023 Thomas Faber (thomas.faber@reactos.org)
 * COPYRIGHT:   Copyright 2017 Pierre Schweitzer (pierre@reactos.org)
 * COPYRIGHT:   Copyright 2026 Kreijstal <elektrischrainbow@gmail.com>
 */

#include <kmt_test.h>

static
VOID
TestMmAllocatePagesForMdl(VOID)
{
    PMDL Mdl;
    PHYSICAL_ADDRESS LowAddress;
    PHYSICAL_ADDRESS HighAddress;
    PHYSICAL_ADDRESS SkipBytes;
    PVOID SystemVa;
    PMDL Mdls[32];
    PVOID SystemVas[32];
    ULONG i;
    PPFN_NUMBER MdlPages;
    ULONG MdlPageCount;

    LowAddress.QuadPart = 0;
    HighAddress.QuadPart = -1;
    SkipBytes.QuadPart = 0;
    /* simple allocate/free */
    Mdl = MmAllocatePagesForMdl(LowAddress,
                                HighAddress,
                                SkipBytes,
                                2 * 1024 * 1024);
    ok(Mdl != NULL, "MmAllocatePagesForMdl failed\n");
    if (skip(Mdl != NULL, "No Mdl\n"))
        return;
    ok(MmGetMdlByteCount(Mdl) == 2 * 1024 * 1024, "Byte count: %lu\n", MmGetMdlByteCount(Mdl));
    ok(MmGetMdlVirtualAddress(Mdl) == NULL, "Virtual address: %p\n", MmGetMdlVirtualAddress(Mdl));
    ok(!(Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA), "MdlFlags: %lx\n", Mdl->MdlFlags);
    MdlPages = MmGetMdlPfnArray(Mdl);
    MdlPageCount = ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(Mdl), MmGetMdlByteCount(Mdl));
    ok(MdlPageCount == 2 * 1024 * 1024 / PAGE_SIZE, "MdlPageCount = %lu\n", MdlPageCount);
    for (i = 0; i < MdlPageCount; i++)
    {
        ok(MdlPages[i] != 0 && MdlPages[i] != (PFN_NUMBER)-1,
           "MdlPages[%lu] = 0x%I64x\n", i, (ULONGLONG)MdlPages[i]);
    }
    MmFreePagesFromMdl(Mdl);
    ExFreePoolWithTag(Mdl, 0);

    /* Now map/unmap it */
    Mdl = MmAllocatePagesForMdl(LowAddress,
                                HighAddress,
                                SkipBytes,
                                2 * 1024 * 1024);
    ok(Mdl != NULL, "MmAllocatePagesForMdl failed\n");
    if (skip(Mdl != NULL, "No Mdl\n"))
        return;
    ok(MmGetMdlByteCount(Mdl) == 2 * 1024 * 1024, "Byte count: %lu\n", MmGetMdlByteCount(Mdl));
    ok(MmGetMdlVirtualAddress(Mdl) == NULL, "Virtual address: %p\n", MmGetMdlVirtualAddress(Mdl));
    ok(!(Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA), "MdlFlags: %lx\n", Mdl->MdlFlags);
    SystemVa = MmMapLockedPagesSpecifyCache(Mdl,
                                            KernelMode,
                                            MmCached,
                                            NULL,
                                            FALSE,
                                            NormalPagePriority);
    ok(SystemVa != NULL, "MmMapLockedPagesSpecifyCache failed\n");
    if (!skip(SystemVa != NULL, "No system VA\n"))
    {
        ok(MmGetMdlByteCount(Mdl) == 2 * 1024 * 1024, "Byte count: %lu\n", MmGetMdlByteCount(Mdl));
        ok(MmGetMdlVirtualAddress(Mdl) == NULL, "Virtual address: %p, System VA: %p\n", MmGetMdlVirtualAddress(Mdl), SystemVa);
        ok(Mdl->MappedSystemVa == SystemVa, "MappedSystemVa: %p, System VA: %p\n", Mdl->MappedSystemVa, SystemVa);
        ok((Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA), "MdlFlags: %lx\n", Mdl->MdlFlags);
        MmUnmapLockedPages(SystemVa, Mdl);
    }
    ok(MmGetMdlByteCount(Mdl) == 2 * 1024 * 1024, "Byte count: %lu\n", MmGetMdlByteCount(Mdl));
    ok(MmGetMdlVirtualAddress(Mdl) == NULL, "Virtual address: %p\n", MmGetMdlVirtualAddress(Mdl));
    ok(!(Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA), "MdlFlags: %lx\n", Mdl->MdlFlags);
    MmFreePagesFromMdl(Mdl);
    ExFreePoolWithTag(Mdl, 0);

    /* Now map it, and free without unmapping */
    Mdl = MmAllocatePagesForMdl(LowAddress,
                                HighAddress,
                                SkipBytes,
                                2 * 1024 * 1024);
    ok(Mdl != NULL, "MmAllocatePagesForMdl failed\n");
    if (skip(Mdl != NULL, "No Mdl\n"))
        return;
    ok(MmGetMdlByteCount(Mdl) == 2 * 1024 * 1024, "Byte count: %lu\n", MmGetMdlByteCount(Mdl));
    ok(MmGetMdlVirtualAddress(Mdl) == NULL, "Virtual address: %p\n", MmGetMdlVirtualAddress(Mdl));
    ok(!(Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA), "MdlFlags: %lx\n", Mdl->MdlFlags);
    SystemVa = MmMapLockedPagesSpecifyCache(Mdl,
                                            KernelMode,
                                            MmCached,
                                            NULL,
                                            FALSE,
                                            NormalPagePriority);
    ok(SystemVa != NULL, "MmMapLockedPagesSpecifyCache failed\n");
    ok(MmGetMdlByteCount(Mdl) == 2 * 1024 * 1024, "Byte count: %lu\n", MmGetMdlByteCount(Mdl));
    ok(MmGetMdlVirtualAddress(Mdl) == NULL, "Virtual address: %p, System VA: %p\n", MmGetMdlVirtualAddress(Mdl), SystemVa);
    ok(Mdl->MappedSystemVa == SystemVa, "MappedSystemVa: %p, System VA: %p\n", Mdl->MappedSystemVa, SystemVa);
    ok((Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA), "MdlFlags: %lx\n", Mdl->MdlFlags);
    MmFreePagesFromMdl(Mdl);
    ExFreePoolWithTag(Mdl, 0);

    /* try to allocate 2 GB -- should succeed (possibly with fewer pages) but not map */
    Mdl = MmAllocatePagesForMdl(LowAddress,
                                HighAddress,
                                SkipBytes,
                                2UL * 1024 * 1024 * 1024);
    ok(Mdl != NULL, "MmAllocatePagesForMdl failed for 2 GB\n");
    if (Mdl != NULL)
    {
        ok(MmGetMdlByteCount(Mdl) <= 2UL * 1024 * 1024 * 1024, "Byte count: %lu\n", MmGetMdlByteCount(Mdl));
        ok(MmGetMdlVirtualAddress(Mdl) == NULL, "Virtual address: %p\n", MmGetMdlVirtualAddress(Mdl));
        ok(!(Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA), "MdlFlags: %lx\n", Mdl->MdlFlags);
        MdlPages = MmGetMdlPfnArray(Mdl);
        MdlPageCount = ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(Mdl), MmGetMdlByteCount(Mdl));
        ok(MdlPageCount <= 2UL * 1024 * 1024 * 1024 / PAGE_SIZE, "MdlPageCount = %lu\n", MdlPageCount);
        for (i = 0; i < MdlPageCount; i++)
        {
            if (MdlPages[i] == 0 ||
                MdlPages[i] == (PFN_NUMBER)-1)
            {
                ok(0, "MdlPages[%lu] = 0x%I64x\n", i, (ULONGLONG)MdlPages[i]);
            }
        }
        SystemVa = MmMapLockedPagesSpecifyCache(Mdl,
                                                KernelMode,
                                                MmCached,
                                                NULL,
                                                FALSE,
                                                NormalPagePriority);
#ifdef _M_IX86
        /*
         * MmAllocatePagesForMdl is allowed to return fewer pages than requested.
         * Only enforce the x86 mapping expectation if we actually got ~2GB.
         */
        if (MmGetMdlByteCount(Mdl) >= (1UL << 31))
            ok(SystemVa == NULL, "MmMapLockedPagesSpecifyCache succeeded for 2 GB\n");
        else
            trace("Skipping 2GB mapping expectation (allocated %lu bytes)\n",
                  MmGetMdlByteCount(Mdl));
#endif
        if (SystemVa != NULL)
            MmUnmapLockedPages(SystemVa, Mdl);
        ok(MmGetMdlByteCount(Mdl) <= 2UL * 1024 * 1024 * 1024, "Byte count: %lu\n", MmGetMdlByteCount(Mdl));
        ok(MmGetMdlVirtualAddress(Mdl) == NULL, "Virtual address: %p\n", MmGetMdlVirtualAddress(Mdl));
        ok(!(Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA), "MdlFlags: %lx\n", Mdl->MdlFlags);
        MmFreePagesFromMdl(Mdl);
        ExFreePoolWithTag(Mdl, 0);
    }

    /* now allocate and map 32 MB Mdls until we fail */
    for (i = 0; i < sizeof(Mdls) / sizeof(Mdls[0]); i++)
    {
        Mdls[i] = MmAllocatePagesForMdl(LowAddress,
                                        HighAddress,
                                        SkipBytes,
                                        32 * 1024 * 1024);
        if (Mdls[i] == NULL)
        {
            trace("MmAllocatePagesForMdl failed with i = %lu\n", i);
            break;
        }
        ok(MmGetMdlVirtualAddress(Mdls[i]) == NULL, "Virtual address: %p\n", MmGetMdlVirtualAddress(Mdls[i]));
        ok(!(Mdls[i]->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA), "MdlFlags: %lx\n", Mdls[i]->MdlFlags);
        SystemVas[i] = MmMapLockedPagesSpecifyCache(Mdls[i],
                                                    KernelMode,
                                                    MmCached,
                                                    NULL,
                                                    FALSE,
                                                    NormalPagePriority);
        if (SystemVas[i] == NULL)
        {
            ok(MmGetMdlByteCount(Mdls[i]) <= 32 * 1024 * 1024, "Byte count: %lu\n", MmGetMdlByteCount(Mdls[i]));
            ok(MmGetMdlVirtualAddress(Mdls[i]) == NULL, "Virtual address: %p\n", MmGetMdlVirtualAddress(Mdls[i]));
            ok(!(Mdls[i]->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA), "MdlFlags: %lx\n", Mdls[i]->MdlFlags);
            trace("MmMapLockedPagesSpecifyCache failed with i = %lu\n", i);
            break;
        }
        ok(MmGetMdlByteCount(Mdls[i]) <= 32 * 1024 * 1024, "Byte count: %lu\n", MmGetMdlByteCount(Mdls[i]));
        ok(MmGetMdlVirtualAddress(Mdls[i]) == NULL, "Virtual address: %p, System VA: %p\n", MmGetMdlVirtualAddress(Mdls[i]), SystemVas[i]);
        ok(Mdls[i]->MappedSystemVa == SystemVas[i], "MappedSystemVa: %p\n", Mdls[i]->MappedSystemVa, SystemVas[i]);
        ok((Mdls[i]->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA), "MdlFlags: %lx\n", Mdls[i]->MdlFlags);
    }
    for (i = 0; i < sizeof(Mdls) / sizeof(Mdls[0]); i++)
    {
        if (Mdls[i] == NULL)
            break;
        if (SystemVas[i] != NULL)
            MmUnmapLockedPages(SystemVas[i], Mdls[i]);
        MmFreePagesFromMdl(Mdls[i]);
        ExFreePoolWithTag(Mdls[i], 0);
        if (SystemVas[i] == NULL)
            break;
    }
}

/*
 * Ask for more pages than the machine has. The MDL can only be partial, and
 * it must not take the last of memory: its pages are locked, so whatever it
 * takes nobody can page out, and a system without a reserve left cannot even
 * page in what it needs to give the pages back.
 */
static
VOID
TestMmAllocatePagesForMdlReserve(VOID)
{
    NTSTATUS Status;
    SYSTEM_BASIC_INFORMATION BasicInfo;
    SYSTEM_PERFORMANCE_INFORMATION PerfInfo;
    PHYSICAL_ADDRESS LowAddress;
    PHYSICAL_ADDRESS HighAddress;
    PHYSICAL_ADDRESS SkipBytes;
    ULONGLONG Pages;
    ULONG AvailableBefore;
    PMDL Mdl;

    LowAddress.QuadPart = 0;
    HighAddress.QuadPart = -1;
    SkipBytes.QuadPart = 0;

    Status = ZwQuerySystemInformation(SystemBasicInformation,
                                      &BasicInfo,
                                      sizeof(BasicInfo),
                                      NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "No basic information\n"))
        return;

    /* All of RAM and then some, if one MDL can describe that much */
    Pages = (ULONGLONG)BasicInfo.NumberOfPhysicalPages + 16 * 1024 * 1024 / PAGE_SIZE;
    if (skip(Pages <= (MAXULONG >> PAGE_SHIFT), "%lu pages of RAM is too much for one MDL\n",
             BasicInfo.NumberOfPhysicalPages))
        return;

    Status = ZwQuerySystemInformation(SystemPerformanceInformation,
                                      &PerfInfo,
                                      sizeof(PerfInfo),
                                      NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "No performance information\n"))
        return;
    AvailableBefore = PerfInfo.AvailablePages;

    Mdl = MmAllocatePagesForMdl(LowAddress,
                                HighAddress,
                                SkipBytes,
                                (SIZE_T)(Pages << PAGE_SHIFT));
    Status = ZwQuerySystemInformation(SystemPerformanceInformation,
                                      &PerfInfo,
                                      sizeof(PerfInfo),
                                      NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    trace("Available pages %lu before, %lu after taking %lu bytes of %I64u\n",
          AvailableBefore, PerfInfo.AvailablePages,
          Mdl ? MmGetMdlByteCount(Mdl) : 0, Pages << PAGE_SHIFT);

    /* Not even the free list holds all of RAM, so this is partial or NULL */
    if (Mdl != NULL)
        ok(MmGetMdlByteCount(Mdl) < Pages << PAGE_SHIFT, "Byte count: %lu\n", MmGetMdlByteCount(Mdl));

    /* And it left something behind for everybody else */
    ok(PerfInfo.AvailablePages >= 128, "Only %lu pages left available\n", PerfInfo.AvailablePages);

    if (Mdl != NULL)
    {
        MmFreePagesFromMdl(Mdl);
        ExFreePoolWithTag(Mdl, 0);
    }
}

static
ULONG
GetAvailablePages(VOID)
{
    SYSTEM_PERFORMANCE_INFORMATION PerfInfo;
    NTSTATUS Status;

    Status = ZwQuerySystemInformation(SystemPerformanceInformation,
                                      &PerfInfo,
                                      sizeof(PerfInfo),
                                      NULL);
    return NT_SUCCESS(Status) ? PerfInfo.AvailablePages : 0;
}

/*
 * Bring memory down to less than a tenth of RAM. A large file copy keeps it
 * there, too, and a driver must still get the pages it needs.
 */
static
VOID
TestMmAllocatePagesForMdlLowMemory(VOID)
{
    const ULONG SmallSize = 1024 * 1024;
    NTSTATUS Status;
    SYSTEM_BASIC_INFORMATION BasicInfo;
    PHYSICAL_ADDRESS LowAddress;
    PHYSICAL_ADDRESS HighAddress;
    PHYSICAL_ADDRESS SkipBytes;
    PMDL LargeMdl;
    PMDL SmallMdls[8];
    PVOID Base = NULL;
    SIZE_T Size, Offset;
    ULONG Target, Before, Low, After, i;

    LowAddress.QuadPart = 0;
    HighAddress.QuadPart = -1;
    SkipBytes.QuadPart = 0;

    Status = ZwQuerySystemInformation(SystemBasicInformation,
                                      &BasicInfo,
                                      sizeof(BasicInfo),
                                      NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "No basic information\n"))
        return;
    if (skip(BasicInfo.NumberOfPhysicalPages <= 0x100000000ULL / PAGE_SIZE, "Too much RAM to fill\n"))
        return;
    Target = BasicInfo.NumberOfPhysicalPages / 11;

    /* One half goes to an MDL, because the commit limit keeps private memory
     * from filling all of RAM, and the rest to private memory */
    Before = GetAvailablePages();
    LargeMdl = MmAllocatePagesForMdl(LowAddress, HighAddress, SkipBytes, (SIZE_T)(Before / 2) * PAGE_SIZE);
    ok(LargeMdl != NULL, "No large MDL\n");

    Low = GetAvailablePages();
    Size = (Low > Target) ? (SIZE_T)(Low - Target) * PAGE_SIZE : PAGE_SIZE;
    Status = ZwAllocateVirtualMemory(NtCurrentProcess(),
                                     &Base,
                                     0,
                                     &Size,
                                     MEM_RESERVE | MEM_COMMIT,
                                     PAGE_READWRITE);
    if (NT_SUCCESS(Status))
    {
        _SEH2_TRY
        {
            for (Offset = 0; Offset < Size; Offset += PAGE_SIZE)
                *(volatile UCHAR *)((PUCHAR)Base + Offset) = 1;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }
    Low = GetAvailablePages();

    for (i = 0; i < RTL_NUMBER_OF(SmallMdls); i++)
    {
        SmallMdls[i] = MmAllocatePagesForMdlEx(LowAddress, HighAddress, SkipBytes, SmallSize, MmCached, 0);
    }
    After = GetAvailablePages();

    /* Give the memory back before reporting, which needs some itself */
    if (Base != NULL)
    {
        Size = 0;
        ZwFreeVirtualMemory(NtCurrentProcess(), &Base, &Size, MEM_RELEASE);
    }
    if (LargeMdl != NULL)
    {
        MmFreePagesFromMdl(LargeMdl);
        ExFreePoolWithTag(LargeMdl, 0);
    }

    trace("%lu pages of RAM, available: %lu, %lu when low, %lu after the small requests\n",
          BasicInfo.NumberOfPhysicalPages, Before, Low, After);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(After >= 128, "Only %lu pages left available\n", After);

    /* With a paging file, the pager may have made room meanwhile. The requests
     * must succeed either way. */
    for (i = 0; i < RTL_NUMBER_OF(SmallMdls); i++)
    {
        ok(SmallMdls[i] != NULL, "Small request %lu failed\n", i);
        if (SmallMdls[i] == NULL)
            continue;
        ok(MmGetMdlByteCount(SmallMdls[i]) == SmallSize, "Small request %lu got only %lu bytes\n",
           i, MmGetMdlByteCount(SmallMdls[i]));
        MmFreePagesFromMdl(SmallMdls[i]);
        ExFreePoolWithTag(SmallMdls[i], 0);
    }
}

static
VOID
TestMmBuildMdlForNonPagedPool(VOID)
{
    PVOID Page;
    PMDL Mdl;

    Page = ExAllocatePoolWithTag(PagedPool, PAGE_SIZE, 'Test');
    ok(Page != NULL, "ExAllocatePoolWithTag failed\n");
    if (skip(Page != NULL, "No buffer\n"))
        return;

    Mdl = IoAllocateMdl(Page, PAGE_SIZE, FALSE, FALSE, NULL);
    ok(Mdl != NULL, "IoAllocateMdl failed\n");
    if (skip(Mdl != NULL, "No MDL\n"))
        return;

    ok((Mdl->MdlFlags & MDL_PAGES_LOCKED) == 0, "MDL locked\n");
    ok((Mdl->MdlFlags & MDL_SOURCE_IS_NONPAGED_POOL) == 0, "MDL from non paged\n");

    // This fails an assertion on Windows 8+ checked and can bugcheck Windows 10+ free.
    if (GetNTVersion() < _WIN32_WINNT_WIN8)
    {
        MmBuildMdlForNonPagedPool(Mdl);
        ok((Mdl->MdlFlags & MDL_PAGES_LOCKED) == 0, "MDL locked\n");
        ok((Mdl->MdlFlags & MDL_SOURCE_IS_NONPAGED_POOL) != 0, "MDL from paged\n");
    }

    IoFreeMdl(Mdl);
    ExFreePoolWithTag(Page, 'Test');

    Page = ExAllocatePoolWithTag(NonPagedPool, PAGE_SIZE, 'Test');
    ok(Page != NULL, "ExAllocatePoolWithTag failed\n");
    if (skip(Page != NULL, "No buffer\n"))
        return;

    Mdl = IoAllocateMdl(Page, PAGE_SIZE, FALSE, FALSE, NULL);
    ok(Mdl != NULL, "IoAllocateMdl failed\n");
    if (skip(Mdl != NULL, "No MDL\n"))
        return;

    ok((Mdl->MdlFlags & MDL_PAGES_LOCKED) == 0, "MDL locked\n");
    ok((Mdl->MdlFlags & MDL_SOURCE_IS_NONPAGED_POOL) == 0, "MDL from non paged\n");

    MmBuildMdlForNonPagedPool(Mdl);
    ok((Mdl->MdlFlags & MDL_PAGES_LOCKED) == 0, "MDL locked\n");
    ok((Mdl->MdlFlags & MDL_SOURCE_IS_NONPAGED_POOL) != 0, "MDL from paged\n");

    IoFreeMdl(Mdl);
    ExFreePoolWithTag(Page, 'Test');
}

#ifdef _M_AMD64
/* The PTE of a mapped address through the PTE self-map (ReactOS keeps it
 * at the fixed PTE_BASE). Returns the cache bits PWT (1), PCD (2) and
 * PAT (4), or ~0 if the self-map does not describe the page. */
static
ULONG
CacheBitsOf(PVOID Address, PFN_NUMBER Pfn)
{
    ULONGLONG Pte = *(volatile ULONGLONG *)(0xFFFFF68000000000ULL +
                                            (((ULONG_PTR)Address >> 9) & 0x7FFFFFFFF8ULL));
    if (!(Pte & 1) || ((Pte >> 12) & 0xFFFFFFFFFULL) != Pfn)
        return ~0UL;
    return (ULONG)(((Pte >> 3) & 3) | (((Pte >> 7) & 1) << 2));
}

/* ReactOS's encodings (MI_MAKE_PTE_NON_CACHED/WRITE_COMBINE): UC is PCD
 * and PWT, WC is PWT alone on the WC slot of the PAT, UC without one. */
static
ULONG
ExpectedCacheBits(MEMORY_CACHING_TYPE CacheType)
{
    int Regs[4];
    switch (CacheType)
    {
    case MmNonCached: return 3;
    case MmWriteCombined:
        __cpuid(Regs, 1);
        return (Regs[3] & (1 << 16)) ? 1 : 3;
    default: return 0;
    }
}

/* Map Mdl with CacheType in kernel and in the calling process; every page
 * must have the PTE cache bits of that type. */
static
VOID
CheckMdlMappings(PMDL Mdl, MEMORY_CACHING_TYPE CacheType, PCSTR What)
{
    static const char *Names[] = {"MmNonCached", "MmCached", "MmWriteCombined"};
    PPFN_NUMBER Pages = MmGetMdlPfnArray(Mdl);
    ULONG Count = MmGetMdlByteCount(Mdl) >> PAGE_SHIFT, i, Bits;
    KPROCESSOR_MODE Mode;
    PVOID Va;

    for (Mode = KernelMode; Mode <= UserMode; ++Mode)
    {
        Va = NULL;
        _SEH2_TRY
        {
            Va = MmMapLockedPagesSpecifyCache(Mdl, Mode, CacheType, NULL, FALSE, NormalPagePriority);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Va = NULL;
        }
        _SEH2_END;
        ok(Va != NULL, "%s: %s %s mapping failed\n", What, Names[CacheType],
           Mode == KernelMode ? "kernel" : "user");
        if (!Va)
            continue;
        for (i = 0; i < Count; ++i)
        {
            Bits = CacheBitsOf((PUCHAR)Va + i * PAGE_SIZE, Pages[i]);
            if (Bits == ~0UL)
            {
                skip(FALSE, "No PTE self-map at PTE_BASE\n");
                break;
            }
            ok(Bits == ExpectedCacheBits(CacheType),
               "%s: %s %s mapping, page %lu: PTE cache bits %lx, expected %lx\n", What,
               Names[CacheType], Mode == KernelMode ? "kernel" : "user", i, Bits,
               ExpectedCacheBits(CacheType));
        }
        MmUnmapLockedPages(Va, Mdl);
    }
}

/* MmAllocatePagesForMdlEx pages map with the cache type they were asked
 * for, in kernel and user mode; MmAllocatePagesForMdl pages are cached RAM,
 * also when the page last belonged to a write-combined MDL. */
static
VOID
TestMdlCacheTypes(VOID)
{
    static const MEMORY_CACHING_TYPE Types[] = {MmNonCached, MmCached, MmWriteCombined};
    PHYSICAL_ADDRESS Low, High, Skip, At;
    PFN_NUMBER Pfn;
    PMDL Mdl;
    ULONG t, Reused = 0;

    Low.QuadPart = 0;
    High.QuadPart = -1;
    Skip.QuadPart = 0;
    for (t = 0; t < RTL_NUMBER_OF(Types); ++t)
    {
        Mdl = MmAllocatePagesForMdlEx(Low, High, Skip, 4 * PAGE_SIZE, Types[t], 0);
        ok(Mdl != NULL, "MmAllocatePagesForMdlEx %d failed\n", Types[t]);
        if (!Mdl)
            continue;
        ok(MmGetMdlByteCount(Mdl) == 4 * PAGE_SIZE, "Byte count %lu\n", MmGetMdlByteCount(Mdl));
        CheckMdlMappings(Mdl, Types[t], "Ex");
        MmFreePagesFromMdl(Mdl);
        ExFreePoolWithTag(Mdl, 0);
    }

    Mdl = MmAllocatePagesForMdl(Low, High, Skip, 4 * PAGE_SIZE);
    ok(Mdl != NULL, "MmAllocatePagesForMdl failed\n");
    if (Mdl)
    {
        CheckMdlMappings(Mdl, MmCached, "no type");
        MmFreePagesFromMdl(Mdl);
        ExFreePoolWithTag(Mdl, 0);
    }

    /* A page freed from a write-combined MDL, taken again without a type
     * from a range of just that page (HighAddress is its last byte), then
     * mapped cached. */
    for (t = 0; t < RTL_NUMBER_OF(Types); ++t)
    {
        Mdl = MmAllocatePagesForMdlEx(Low, High, Skip, PAGE_SIZE, MmWriteCombined, 0);
        ok(Mdl != NULL, "MmAllocatePagesForMdlEx failed\n");
        if (!Mdl)
            return;
        Pfn = MmGetMdlPfnArray(Mdl)[0];
        MmFreePagesFromMdl(Mdl);
        ExFreePoolWithTag(Mdl, 0);
        At.QuadPart = (LONGLONG)Pfn << PAGE_SHIFT;
        High.QuadPart = At.QuadPart + PAGE_SIZE - 1;
        Mdl = MmAllocatePagesForMdl(At, High, Skip, PAGE_SIZE);
        High.QuadPart = -1;
        if (!Mdl || MmGetMdlByteCount(Mdl) != PAGE_SIZE || MmGetMdlPfnArray(Mdl)[0] != Pfn)
        {
            skip(FALSE, "Page %Ix was taken before it could be reallocated\n", Pfn);
            if (Mdl)
            {
                MmFreePagesFromMdl(Mdl);
                ExFreePoolWithTag(Mdl, 0);
            }
            continue;
        }
        ++Reused;
        CheckMdlMappings(Mdl, MmCached, "reused WC page");
        MmFreePagesFromMdl(Mdl);
        ExFreePoolWithTag(Mdl, 0);
    }
    /* Another allocation may take a page in between, but not three times. */
    ok(Reused != 0, "A freed page could not be allocated again from a range of just that page\n");
}
#endif

/* The pages are zeroed, whoever wrote to them before. Pages that were just freed
 * are the first to be used again, before anything else has zeroed them. */
static
VOID
TestMdlPagesAreZeroed(VOID)
{
    const ULONG Size = 256 * PAGE_SIZE;
    PHYSICAL_ADDRESS Low, High, Skip;
    ULONG Round, i, Dirty;
    PULONG Data;
    PMDL Mdl;

    Low.QuadPart = 0;
    Skip.QuadPart = 0;
    for (Round = 0; Round < 8; ++Round)
    {
        /* All of memory, and a range that leaves out its end */
        High.QuadPart = -1;
        if (Round & 1)
            High.QuadPart = 512 * 1024 * 1024 - 1;
        Mdl = MmAllocatePagesForMdlEx(Low, High, Skip, Size, MmCached, 0);
        ok(Mdl != NULL, "Round %lu: MmAllocatePagesForMdlEx failed\n", Round);
        if (!Mdl)
            continue;
        Data = MmMapLockedPagesSpecifyCache(Mdl, KernelMode, MmCached, NULL, FALSE, NormalPagePriority);
        ok(Data != NULL, "Round %lu: not mapped\n", Round);
        if (Data)
        {
            for (i = Dirty = 0; i < MmGetMdlByteCount(Mdl) / sizeof(ULONG); ++i)
                Dirty += Data[i] != 0;
            ok(Dirty == 0, "Round %lu: %lu of %lu values are not zero\n", Round, Dirty, i);
            RtlFillMemory(Data, MmGetMdlByteCount(Mdl), 0xa5);
            MmUnmapLockedPages(Data, Mdl);
        }
        MmFreePagesFromMdl(Mdl);
        ExFreePoolWithTag(Mdl, 0);
    }
}

START_TEST(MmMdl)
{
    TestMdlPagesAreZeroed();
#ifdef _M_AMD64
    TestMdlCacheTypes();
#else
    skip(FALSE, "PTE cache bits are only checked on amd64\n");
#endif
    TestMmAllocatePagesForMdl();
    TestMmAllocatePagesForMdlReserve();
    TestMmAllocatePagesForMdlLowMemory();
    TestMmBuildMdlForNonPagedPool();
}
