/*
 * PROJECT:     FreeLoader UEFI Support
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Hand the EFI runtime services over to the kernel
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * The UEFI specification lets an OS loader keep the runtime services after
 * ExitBootServices() by giving every EFI_MEMORY_RUNTIME range of the final
 * memory map a virtual address and calling SetVirtualAddressMap() once, in
 * physical mode. The firmware then converts its own pointers, and the OS calls
 * the services through those virtual addresses. The NT loader does the same
 * and reports the result in LOADER_PARAMETER_BLOCK::FirmwareInformation, from
 * where the HAL takes ResetSystem() for its reboot path.
 *
 * Every runtime range is mapped at KSEG0_BASE + its physical address: memory
 * the loader reports as LoaderFirmwarePermanent is mapped there anyway, the
 * kernel keeps the KSEG0 mappings for its whole lifetime and shares them with
 * every process, and memory-mapped I/O ranges cannot collide with RAM there.
 * The kernel reserves the VA range through the memory map handed over in
 * EfiInformation.EfiMemoryMap.
 */

#include <uefildr.h>
#include "../../ntldr/winldr.h"

#include <debug.h>
DBG_DEFAULT_CHANNEL(WINDOWS);

#if defined(_M_AMD64) && (NTDDI_VERSION >= NTDDI_WINBLUE)

/* The KSEG0 window the kernel keeps for loader mappings is 512 GB wide */
#define EFI_RT_KSEG0_WINDOW (512ULL * 1024 * 1024 * 1024)

#define NEXT_MEMORY_DESCRIPTOR(Descriptor, DescriptorSize) \
    ((EFI_MEMORY_DESCRIPTOR*)((ULONG_PTR)(Descriptor) + (DescriptorSize)))

extern EFI_SYSTEM_TABLE *GlobalSystemTable;
extern EFI_MEMORY_DESCRIPTOR *EfiMemoryMap;
extern UINTN EfiFinalMemoryMapSize;
extern UINTN EfiFinalDescriptorSize;
extern UINT32 EfiFinalDescriptorVersion;

BOOLEAN
MempMapEfiRuntimeRange(
    _In_ ULONG64 VirtualAddress,
    _In_ ULONG64 PhysicalAddress,
    _In_ PFN_NUMBER PageCount,
    _In_ BOOLEAN CacheDisable);

/* The kernel's top-level page table (ntldr/arch/amd64/winldr.c) */
extern PHARDWARE_PTE PxeBase;

static PLOADER_PARAMETER_BLOCK EfiRtLoaderBlock;
static PULONG64 EfiRtCallPml4;
static EFI_RUNTIME_SERVICES *EfiRtTable;
static PVIRTUAL_EFI_RUNTIME_SERVICES EfiRtVirtualServices;
static EFI_MEMORY_DESCRIPTOR *EfiRtVirtualMap;
static UINTN EfiRtVirtualMapSize;

static
VOID
UefiReserveRuntimePages(
    _In_ EFI_MEMORY_DESCRIPTOR *Descriptor)
{
    PPAGE_LOOKUP_TABLE_ITEM PageTable;
    PFN_NUMBER Entries, Page, LastPage;

    /* Only RAM can be handed to the kernel as free memory by mistake */
    if ((Descriptor->Type != EfiRuntimeServicesCode) &&
        (Descriptor->Type != EfiRuntimeServicesData))
    {
        return;
    }

    /*
     * The loader's memory map was taken before ExitBootServices(); boot
     * services memory freed since then may now belong to the runtime. The
     * final map is authoritative: keep these pages away from the kernel.
     */
    PageTable = MmGetMemoryMap(&Entries);
    Page = (PFN_NUMBER)(Descriptor->PhysicalStart / EFI_PAGE_SIZE);
    LastPage = Page + (PFN_NUMBER)Descriptor->NumberOfPages;
    for (; (Page < LastPage) && (Page < Entries); Page++)
    {
        if ((PageTable[Page].PageAllocated == LoaderFree) ||
            (PageTable[Page].PageAllocated == LoaderFirmwareTemporary))
        {
            MmMarkPagesInLookupTable(PageTable, Page, 1, LoaderFirmwarePermanent);
        }
        else if (PageTable[Page].PageAllocated != LoaderFirmwarePermanent)
        {
            WARN("EFI runtime page 0x%lx is loader type %lu\n",
                 Page, PageTable[Page].PageAllocated);
        }
    }
}

/*
 * Called after ExitBootServices(), once the kernel page tables exist and
 * before the loader's memory layout is turned into memory descriptors, so the
 * allocations and the page tables made here are reported to the kernel.
 */
VOID
UefiPrepareRuntimeServices(
    _Inout_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PEFI_FIRMWARE_INFORMATION EfiInformation;
    EFI_MEMORY_DESCRIPTOR *Descriptor, *FinalMap, *VirtualDescriptor;
    UINTN Index, Count, RuntimeCount;
    ULONG64 End;

    EfiInformation = &LoaderBlock->FirmwareInformation.u.EfiInformation;
    EfiInformation->FirmwareVersion = GlobalSystemTable->Hdr.Revision;
    EfiInformation->SetVirtualAddressMapStatus = (ULONG)EFI_NOT_STARTED;
    EfiInformation->MissedMappingsCount = 0;

    if (!EfiMemoryMap || !EfiFinalDescriptorSize || !GlobalSystemTable->RuntimeServices)
    {
        ERR("No final EFI memory map, EFI runtime services unavailable\n");
        return;
    }

    /* Copy the final memory map where the kernel can read it */
    Count = EfiFinalMemoryMapSize / EfiFinalDescriptorSize;
    FinalMap = MmAllocateMemoryWithType(EfiFinalMemoryMapSize, LoaderMemoryData);
    if (!FinalMap)
    {
        ERR("Cannot allocate the EFI memory map copy\n");
        return;
    }
    RtlCopyMemory(FinalMap, EfiMemoryMap, EfiFinalMemoryMapSize);

    /* Give every runtime range its virtual address */
    RuntimeCount = 0;
    Descriptor = FinalMap;
    for (Index = 0; Index < Count; Index++)
    {
        Descriptor->VirtualStart = 0;
        if (Descriptor->Attribute & EFI_MEMORY_RUNTIME)
        {
            End = Descriptor->PhysicalStart + Descriptor->NumberOfPages * EFI_PAGE_SIZE;
            if ((End <= Descriptor->PhysicalStart) || (End > EFI_RT_KSEG0_WINDOW))
            {
                ERR("EFI runtime range 0x%llx+0x%llx pages is outside KSEG0\n",
                    Descriptor->PhysicalStart, Descriptor->NumberOfPages);
                EfiInformation->MissedMappingsCount++;
            }
            else
            {
                Descriptor->VirtualStart = KSEG0_BASE + Descriptor->PhysicalStart;
                UefiReserveRuntimePages(Descriptor);
                if (!MempMapEfiRuntimeRange(Descriptor->VirtualStart,
                                            Descriptor->PhysicalStart,
                                            (PFN_NUMBER)Descriptor->NumberOfPages,
                                            !(Descriptor->Attribute & EFI_MEMORY_WB)))
                {
                    ERR("Cannot map EFI runtime range 0x%llx\n", Descriptor->PhysicalStart);
                    EfiInformation->MissedMappingsCount++;
                }
            }
            RuntimeCount++;
        }
        Descriptor = NEXT_MEMORY_DESCRIPTOR(Descriptor, EfiFinalDescriptorSize);
    }

    EfiInformation->EfiMemoryMap = PaToVa(FinalMap);
    EfiInformation->EfiMemoryMapSize = (ULONG)EfiFinalMemoryMapSize;
    EfiInformation->EfiMemoryMapDescriptorSize = (ULONG)EfiFinalDescriptorSize;

    /* SetVirtualAddressMap() needs every runtime range, or none at all */
    if (!RuntimeCount || EfiInformation->MissedMappingsCount)
    {
        ERR("EFI runtime: %lu ranges, %lu not mapped; not virtualizing\n",
            (ULONG)RuntimeCount, EfiInformation->MissedMappingsCount);
        return;
    }

    /* The list for SetVirtualAddressMap(): the runtime ranges only */
    EfiRtVirtualMapSize = RuntimeCount * EfiFinalDescriptorSize;
    EfiRtVirtualMap = MmAllocateMemoryWithType(EfiRtVirtualMapSize, LoaderMemoryData);
    EfiRtVirtualServices = MmAllocateMemoryWithType(sizeof(*EfiRtVirtualServices), LoaderMemoryData);
    if (!EfiRtVirtualMap || !EfiRtVirtualServices)
    {
        ERR("Cannot allocate the EFI virtual map\n");
        EfiRtVirtualMap = NULL;
        EfiRtVirtualServices = NULL;
        return;
    }
    RtlZeroMemory(EfiRtVirtualServices, sizeof(*EfiRtVirtualServices));

    Descriptor = FinalMap;
    VirtualDescriptor = EfiRtVirtualMap;
    for (Index = 0; Index < Count; Index++)
    {
        if (Descriptor->Attribute & EFI_MEMORY_RUNTIME)
        {
            RtlCopyMemory(VirtualDescriptor, Descriptor, EfiFinalDescriptorSize);
            VirtualDescriptor = NEXT_MEMORY_DESCRIPTOR(VirtualDescriptor, EfiFinalDescriptorSize);
        }
        Descriptor = NEXT_MEMORY_DESCRIPTOR(Descriptor, EfiFinalDescriptorSize);
    }

    /* The page table SetVirtualAddressMap() runs on, see below */
    EfiRtCallPml4 = MmAllocateMemoryWithType(EFI_PAGE_SIZE, LoaderMemoryData);
    if (!EfiRtCallPml4)
    {
        ERR("Cannot allocate the EFI call page table\n");
        return;
    }

    EfiRtTable = GlobalSystemTable->RuntimeServices;
    EfiRtLoaderBlock = LoaderBlock;
}

/*
 * Called with the firmware's identity mapping still active, right before the
 * loader switches to the kernel page tables. From here on the firmware's
 * pointers are KSEG0 addresses, valid only under the kernel page tables.
 */
VOID
UefiSetVirtualAddressMap(VOID)
{
    PEFI_FIRMWARE_INFORMATION EfiInformation;
    EFI_STATUS Status;
    ULONG_PTR OldCr3;
    ULONG Index;

    if (!EfiRtLoaderBlock)
        return;

    EfiInformation = &EfiRtLoaderBlock->FirmwareInformation.u.EfiInformation;

    /*
     * Run the call with both the physical and the new virtual addresses
     * mapped, as Windows and Linux do: the firmware's identity mapping, plus
     * the kernel's KSEG0 entry that holds the runtime ranges at their virtual
     * addresses. Some firmware (seen on HP machines) already uses the virtual
     * addresses inside SetVirtualAddressMap(); with only the identity mapping
     * it faults into the firmware's exception handler, which never returns.
     */
    OldCr3 = __readcr3();
    RtlCopyMemory(EfiRtCallPml4, (PVOID)(ULONG_PTR)(OldCr3 & ~0xFFFULL), EFI_PAGE_SIZE);
    Index = (ULONG)((KSEG0_BASE >> 39) & 0x1FF);
    EfiRtCallPml4[Index] = ((PULONG64)PxeBase)[Index];
    __writecr3((ULONG_PTR)EfiRtCallPml4);

    Status = EfiRtTable->SetVirtualAddressMap(EfiRtVirtualMapSize,
                                              EfiFinalDescriptorSize,
                                              EfiFinalDescriptorVersion,
                                              EfiRtVirtualMap);

    __writecr3(OldCr3);
    EfiInformation->SetVirtualAddressMapStatus = (ULONG)Status;
    if (Status != EFI_SUCCESS)
    {
        ERR("SetVirtualAddressMap failed: 0x%llx\n", (ULONG64)Status);
        return;
    }

    /* The firmware converted the table in place: copy out the virtual entries */
    EfiRtVirtualServices->GetTime = (ULONG_PTR)EfiRtTable->GetTime;
    EfiRtVirtualServices->SetTime = (ULONG_PTR)EfiRtTable->SetTime;
    EfiRtVirtualServices->GetWakeupTime = (ULONG_PTR)EfiRtTable->GetWakeupTime;
    EfiRtVirtualServices->SetWakeupTime = (ULONG_PTR)EfiRtTable->SetWakeupTime;
    EfiRtVirtualServices->SetVirtualAddressMap = (ULONG_PTR)EfiRtTable->SetVirtualAddressMap;
    EfiRtVirtualServices->ConvertPointer = (ULONG_PTR)EfiRtTable->ConvertPointer;
    EfiRtVirtualServices->GetVariable = (ULONG_PTR)EfiRtTable->GetVariable;
    EfiRtVirtualServices->GetNextVariableName = (ULONG_PTR)EfiRtTable->GetNextVariableName;
    EfiRtVirtualServices->SetVariable = (ULONG_PTR)EfiRtTable->SetVariable;
    EfiRtVirtualServices->GetNextHighMonotonicCount = (ULONG_PTR)EfiRtTable->GetNextHighMonotonicCount;
    EfiRtVirtualServices->ResetSystem = (ULONG_PTR)EfiRtTable->ResetSystem;
    EfiRtVirtualServices->UpdateCapsule = (ULONG_PTR)EfiRtTable->UpdateCapsule;
    EfiRtVirtualServices->QueryCapsuleCapabilities = (ULONG_PTR)EfiRtTable->QueryCapsuleCapabilities;
    EfiRtVirtualServices->QueryVariableInfo = (ULONG_PTR)EfiRtTable->QueryVariableInfo;
    EfiInformation->VirtualEfiRuntimeServices = PaToVa(EfiRtVirtualServices);
}

#endif /* _M_AMD64 && NTDDI_VERSION >= NTDDI_WINBLUE */

/* EOF */
