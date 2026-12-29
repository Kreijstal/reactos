/*
 *
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS kernel
 * FILE:            hal/halx86/generic/dma.c
 * PURPOSE:         DMA functions
 * PROGRAMMERS:     David Welch (welch@mcmail.com)
 *                  Filip Navara (navaraf@reactos.com)
 * UPDATE HISTORY:
 *                  Created 22/05/98
 */

/**
 * @page DMA Implementation Notes
 *
 * Concepts:
 *
 * - Map register
 *
 *   Abstract encapsulation of physically contiguous buffer that resides
 *   in memory accessible by both the DMA device / controller and the system.
 *   The map registers are allocated and distributed on demand and are
 *   scarce resource.
 *
 *   The actual use of map registers is to allow transfers from/to buffer
 *   located in physical memory at address inaccessible by the DMA device /
 *   controller directly. For such transfers the map register buffers
 *   are used as intermediate data storage.
 *
 * - Master adapter
 *
 *   A container for map registers (typically corresponding to one physical
 *   bus connection type). There can be master adapters for 24-bit address
 *   ranges, 32-bit address ranges, etc. Every time a new DMA adapter is
 *   created it's associated with a corresponding master adapter that
 *   is used for any map register allocation requests.
 *
 * - Bus-master / Slave DMA
 *
 *   Slave DMA is term used for DMA transfers done by the system (E)ISA
 *   controller as opposed to transfers mastered by the device itself
 *   (hence the name).
 *
 *   For slave DMA special care is taken to actually access the system
 *   controller and handle the transfers. The relevant code is in
 *   HalpDmaInitializeEisaAdapter, HalReadDmaCounter, IoFlushAdapterBuffers
 *   and IoMapTransfer.
 *
 * Implementation:
 *
 * - Allocation of map registers
 *
 *   Initial set of map registers is allocated on the system start to
 *   ensure that low memory won't get filled up later. Additional map
 *   registers are allocated as needed by HalpGrowMapBuffers. This
 *   routine is called on two places:
 *
 *   - HalGetAdapter, since we're at PASSIVE_LEVEL and it's known that
 *     more map registers will probably be needed.
 *   - IoAllocateAdapterChannel (indirectly using HalpGrowMapBufferWorker
 *     since we're at DISPATCH_LEVEL and call HalpGrowMapBuffers directly)
 *     when no more map registers are free.
 *
 *   Note that even if no more map registers can be allocated it's not
 *   the end of the world. The adapters waiting for free map registers
 *   are queued in the master adapter's queue and once one driver hands
 *   back it's map registers (using IoFreeMapRegisters or indirectly using
 *   the execution routine callback in IoAllocateAdapterChannel) the
 *   queue gets processed and the map registers are reassigned.
 */

/* INCLUDES *****************************************************************/

#include <hal.h>
#include <suppress.h>

#define NDEBUG
#include <debug.h>

#ifndef _MINIHAL_
static KEVENT HalpDmaLock;
static KSPIN_LOCK HalpDmaAdapterListLock;
static LIST_ENTRY HalpDmaAdapterList;
static PADAPTER_OBJECT HalpEisaAdapter[8];
#endif
static BOOLEAN HalpEisaDma;

/*
 * Highest physical address of RAM, like Windows' HalpMaximumPhysicalMemoryAddress.
 * Until HalpInitDma has looked at the memory map, assume memory may lie
 * anywhere, so every device that cannot address it all gets map registers.
 */
#ifndef _MINIHAL_
static ULONGLONG HalpMaximumPhysicalMemoryAddress = MAXULONGLONG;
/*
 * The map register pools. A bus master that addresses 32 bits (or more) gets
 * its map buffers anywhere below 4 GB; everything else (ISA/EISA system DMA,
 * ISA bus masters) needs them below 16 MB. One pool for both put every map
 * buffer in the 16 MB window on x86, where a few busy PCI masters used up the
 * contiguous low memory it is carved from, and requests then waited for
 * map registers forever.
 */
static PADAPTER_OBJECT HalpMasterAdapter;
static PADAPTER_OBJECT HalpIsaMasterAdapter;
#ifndef _MINIHAL_
static
VOID
HalpFreeMapRegisters(IN PADAPTER_OBJECT MasterAdapter,
                     IN PVOID MapRegisterBase,
                     IN ULONG NumberOfMapRegisters);
#endif
#endif

static const ULONG_PTR HalpEisaPortPage[8] = {
   FIELD_OFFSET(DMA_PAGE, Channel0),
   FIELD_OFFSET(DMA_PAGE, Channel1),
   FIELD_OFFSET(DMA_PAGE, Channel2),
   FIELD_OFFSET(DMA_PAGE, Channel3),
   0,
   FIELD_OFFSET(DMA_PAGE, Channel5),
   FIELD_OFFSET(DMA_PAGE, Channel6),
   FIELD_OFFSET(DMA_PAGE, Channel7)
};

#ifndef _MINIHAL_
NTSTATUS
NTAPI
HalCalculateScatterGatherListSize(
    IN PADAPTER_OBJECT AdapterObject,
    IN PMDL Mdl OPTIONAL,
    IN PVOID CurrentVa,
    IN ULONG Length,
    OUT PULONG ScatterGatherListSize,
    OUT PULONG pNumberOfMapRegisters);

NTSTATUS
NTAPI
HalBuildScatterGatherList(
    IN PADAPTER_OBJECT AdapterObject,
    IN PDEVICE_OBJECT DeviceObject,
    IN PMDL Mdl,
    IN PVOID CurrentVa,
    IN ULONG Length,
    IN PDRIVER_LIST_CONTROL ExecutionRoutine,
    IN PVOID Context,
    IN BOOLEAN WriteToDevice,
    IN PVOID ScatterGatherBuffer,
    IN ULONG ScatterGatherLength);

NTSTATUS
NTAPI
HalBuildMdlFromScatterGatherList(
    IN PDMA_ADAPTER DmaAdapter,
    IN PSCATTER_GATHER_LIST ScatterGather,
    IN PMDL OriginalMdl,
    OUT PMDL *TargetMdl);


static DMA_OPERATIONS HalpDmaOperations = {
   sizeof(DMA_OPERATIONS),
   (PPUT_DMA_ADAPTER)HalPutDmaAdapter,
   (PALLOCATE_COMMON_BUFFER)HalAllocateCommonBuffer,
   (PFREE_COMMON_BUFFER)HalFreeCommonBuffer,
   NULL, /* Initialized in HalpInitDma() */
   NULL, /* Initialized in HalpInitDma() */
   NULL, /* Initialized in HalpInitDma() */
   NULL, /* Initialized in HalpInitDma() */
   NULL, /* Initialized in HalpInitDma() */
   (PGET_DMA_ALIGNMENT)HalpDmaGetDmaAlignment,
   (PREAD_DMA_COUNTER)HalReadDmaCounter,
   (PGET_SCATTER_GATHER_LIST)HalGetScatterGatherList,
   (PPUT_SCATTER_GATHER_LIST)HalPutScatterGatherList,
   (PCALCULATE_SCATTER_GATHER_LIST_SIZE)HalCalculateScatterGatherListSize,
   (PBUILD_SCATTER_GATHER_LIST)HalBuildScatterGatherList,
   (PBUILD_MDL_FROM_SCATTER_GATHER_LIST)HalBuildMdlFromScatterGatherList
};
#endif

/*
 * Capacity of the master adapter's map register table, i.e. the most the
 * shared map buffer pool can ever grow to (one page per register).  The
 * buffers themselves are only allocated on demand by HalpGrowMapBuffers.
 *
 * This used to be 64 (256 KB).  With memory above 4 GB every in-flight
 * transfer of every 32-bit bus master holds registers from this one pool -- a
 * NIC's transmit ring keeps them until its packets are sent -- so a fixed
 * 64-entry table ran out and a 16-register disk request then waited for a
 * growth that could never happen.  Windows has no such ceiling: it allocates
 * map buffer pages as they are needed (HalpDmaGrowScatterMapBuffers ->
 * MmAllocatePagesForMdl).  4096 registers bound the pool at 16 MB of bounce
 * memory while costing only the 64 KB table and a 512-byte bitmap up front.
 */
#define MAX_MAP_REGISTERS 4096

/*
 * The least a waiting request grows the pool by, in map registers: one 64 KB
 * block (see HalpGrowMapBufferWorker).
 */
#define HALP_MAP_BUFFER_INCREMENT (0x10000 >> PAGE_SHIFT)

#define TAG_DMA ' AMD'

/* FUNCTIONS *****************************************************************/

#if defined(SARCH_PC98)
/*
 * Disable I/O for safety.
 * FIXME: Add support for PC-98 DMA controllers.
 */
#undef WRITE_PORT_UCHAR
#undef READ_PORT_UCHAR

#define WRITE_PORT_UCHAR(Port, Data) \
    do { \
        UNIMPLEMENTED; \
        (Port); \
        (Data); \
    } while (0)

#define READ_PORT_UCHAR(Port) 0x00
#endif

#ifndef _MINIHAL_
CODE_SEG("INIT")
VOID
HalpInitDma(VOID)
{
    /*
     * Initialize the DMA Operation table
     */
    HalpDmaOperations.AllocateAdapterChannel = (PALLOCATE_ADAPTER_CHANNEL)IoAllocateAdapterChannel;
    HalpDmaOperations.FlushAdapterBuffers = (PFLUSH_ADAPTER_BUFFERS)IoFlushAdapterBuffers;
    HalpDmaOperations.FreeAdapterChannel = (PFREE_ADAPTER_CHANNEL)IoFreeAdapterChannel;
    HalpDmaOperations.FreeMapRegisters = (PFREE_MAP_REGISTERS)IoFreeMapRegisters;
    HalpDmaOperations.MapTransfer = (PMAP_TRANSFER)IoMapTransfer;

    if (HalpBusType == MACHINE_TYPE_EISA)
    {
        /*
        * Check if Extended DMA is available. We're just going to do a random
        * read and write.
        */
        WRITE_PORT_UCHAR(UlongToPtr(FIELD_OFFSET(EISA_CONTROL, DmaController2Pages.Channel2)), 0x2A);
        if (READ_PORT_UCHAR(UlongToPtr(FIELD_OFFSET(EISA_CONTROL, DmaController2Pages.Channel2))) == 0x2A)
        {
            DPRINT1("Machine supports EISA DMA. Bus type: %lu\n", HalpBusType);
            HalpEisaDma = TRUE;
        }
    }

    /*
     * Intialize all the global variables and allocate master adapter with
     * first map buffers.
     */
    InitializeListHead(&HalpDmaAdapterList);
    KeInitializeSpinLock(&HalpDmaAdapterListLock);
    /* An auto-reset event: a notification event never resets, so every
     * waiter passed it and growths / adapter creation ran concurrently. */
    KeInitializeEvent(&HalpDmaLock, SynchronizationEvent, TRUE);
    HalpMasterAdapter = HalpDmaAllocateMasterAdapter(TRUE);
    HalpIsaMasterAdapter = HalpDmaAllocateMasterAdapter(FALSE);

    /*
     * Find the highest RAM address: a 32-bit bus master can reach all of
     * memory when there is none above 4 GB, and then needs no map registers.
     */
    {
        PPHYSICAL_MEMORY_RANGE Ranges, Range;
        ULONGLONG Highest = 0;

        Ranges = MmGetPhysicalMemoryRanges();
        NT_ASSERT(Ranges != NULL);
        if (Ranges)
        {
            for (Range = Ranges;
                 Range->BaseAddress.QuadPart || Range->NumberOfBytes.QuadPart;
                 Range++)
            {
                Highest = max(Highest, (ULONGLONG)(Range->BaseAddress.QuadPart +
                                                   Range->NumberOfBytes.QuadPart - 1));
            }
            ExFreePoolWithTag(Ranges, 'hPmM');
            HalpMaximumPhysicalMemoryAddress = Highest;
        }
        DPRINT1("Highest physical memory address 0x%I64x\n", HalpMaximumPhysicalMemoryAddress);
    }

    /*
     * Setup the HalDispatchTable callback for creating PnP DMA adapters. It's
     * used by IoGetDmaAdapter in the kernel.
     */
    HalGetDmaAdapter = HalpGetDmaAdapter;
}
#endif

/**
 * @name HalpGetAdapterMaximumPhysicalAddress
 *
 * Get the maximum physical address acceptable by the device represented
 * by the passed DMA adapter.
 */
PHYSICAL_ADDRESS
NTAPI
HalpGetAdapterMaximumPhysicalAddress(IN PADAPTER_OBJECT AdapterObject)
{
    PHYSICAL_ADDRESS HighestAddress;

    if (AdapterObject->MasterDevice)
    {
        if (AdapterObject->Dma64BitAddresses)
        {
            HighestAddress.QuadPart = 0xFFFFFFFFFFFFFFFFULL;
            return HighestAddress;
        }
        else if (AdapterObject->Dma32BitAddresses)
        {
            HighestAddress.QuadPart = 0xFFFFFFFF;
            return HighestAddress;
        }
    }

    HighestAddress.QuadPart = 0xFFFFFF;
    return HighestAddress;
}

#ifndef _MINIHAL_
/**
 * @name HalpGrowMapBuffers
 *
 * Allocate initial, or additional, map buffers for DMA master adapter.
 *
 * @param MasterAdapter
 *        DMA master adapter to allocate buffers for.
 * @param SizeOfMapBuffers
 *        Size of the map buffers to allocate (not including the size
 *        already allocated).
 */
BOOLEAN
NTAPI
HalpGrowMapBuffers(IN PADAPTER_OBJECT AdapterObject,
                  IN ULONG SizeOfMapBuffers)
{
    PVOID VirtualAddress, FirstVirtualAddress;
    PHYSICAL_ADDRESS PhysicalAddress;
    PHYSICAL_ADDRESS HighestAcceptableAddress;
    PHYSICAL_ADDRESS LowestAcceptableAddress;
    PHYSICAL_ADDRESS BoundryAddressMultiple;
    KIRQL OldIrql;
    ULONG MapRegisterCount;
    ULONG PlaceHolderCount;

    /*
     * Check if enough map register slots are available.
     *
     * The loop below burns an extra slot as a placeholder whenever the new
     * block does not continue the previous one, and (for non-EISA DMA) on
     * every 64Kb break inside it.  Those slots used to be left out of this
     * check, so a growth that exactly filled the table walked one entry past
     * MapRegisterBase[MAX_MAP_REGISTERS] and cleared one bit past the end of
     * the bitmap - a write into whatever nonpaged pool block follows them.
     * Reserve room for the placeholders instead.
     */
    MapRegisterCount = BYTES_TO_PAGES(SizeOfMapBuffers);
    PlaceHolderCount = (AdapterObject->NumberOfMapRegisters != 0) ? 1 : 0;
    if (!HalpEisaDma) PlaceHolderCount += MapRegisterCount >> 4;

    if (MapRegisterCount + PlaceHolderCount +
        AdapterObject->NumberOfMapRegisters > MAX_MAP_REGISTERS)
    {
        DPRINT("No more map register slots available! (Current: %d | Requested: %d | Limit: %d)\n",
               AdapterObject->NumberOfMapRegisters,
               MapRegisterCount,
               MAX_MAP_REGISTERS);
        return FALSE;
    }

    /*
     * Allocate memory for the new map registers. For 32-bit adapters we use
     * two passes in order not to waste scare resource (low memory).
     */
    HighestAcceptableAddress = HalpGetAdapterMaximumPhysicalAddress(AdapterObject);
    LowestAcceptableAddress.HighPart = 0;
    LowestAcceptableAddress.LowPart = HighestAcceptableAddress.LowPart == 0xFFFFFFFF ? 0x1000000 : 0;

    /*
     * Keep each allocation within a single 64Kb region.  The loop below burns
     * a map register as a placeholder whenever a run of pages crosses a 64Kb
     * boundary, because the legacy DMA controller cannot cross one.  When that
     * happens *inside* an allocation it permanently fragments the shared map
     * register bitmap: with MAX_MAP_REGISTERS pages chopped every 64Kb, a
     * contiguous run of the full 16 registers that HalGetAdapter hands out to
     * a busmaster becomes unobtainable, and such a request then waits on the
     * master adapter queue forever.  Asking for a non-straddling block yields
     * an aligned region instead, so the placeholder is only ever needed
     * between separate allocations.
     */
    if (SizeOfMapBuffers <= 0x10000)
    {
        BoundryAddressMultiple.QuadPart = 0x10000;
    }
    else
    {
        BoundryAddressMultiple.QuadPart = 0;
    }

    /*
     * DMA is coherent with the caches on a PC. The processor copies all data
     * from and to these buffers, which takes about 17 ms for 96 KB if they are
     * not cached.
     */
    VirtualAddress = MmAllocateContiguousMemorySpecifyCache(MapRegisterCount << PAGE_SHIFT,
                                                            LowestAcceptableAddress,
                                                            HighestAcceptableAddress,
                                                            BoundryAddressMultiple,
                                                            MmCached);
    if (!(VirtualAddress) && (LowestAcceptableAddress.LowPart))
    {
        LowestAcceptableAddress.LowPart = 0;
        VirtualAddress = MmAllocateContiguousMemorySpecifyCache(MapRegisterCount << PAGE_SHIFT,
                                                                LowestAcceptableAddress,
                                                                HighestAcceptableAddress,
                                                                BoundryAddressMultiple,
                                                                MmCached);
    }

    if (!VirtualAddress) return FALSE;

    FirstVirtualAddress = VirtualAddress;
    DBG_UNREFERENCED_LOCAL_VARIABLE(FirstVirtualAddress);
    PhysicalAddress = MmGetPhysicalAddress(VirtualAddress);

    /*
     * All the following must be done with the master adapter lock held
     * to prevent corruption.
     */
    KeAcquireSpinLock(&AdapterObject->SpinLock, &OldIrql);

    /*
     * Setup map register entries for the buffer allocated. Each entry has
     * a virtual and physical address and corresponds to PAGE_SIZE large
     * buffer.
     */
    if (MapRegisterCount > 0)
    {
        PROS_MAP_REGISTER_ENTRY CurrentEntry, PreviousEntry;

        CurrentEntry = AdapterObject->MapRegisterBase + AdapterObject->NumberOfMapRegisters;
        do
        {
            /*
             * Leave one entry free for every non-contiguous memory region
             * in the map register bitmap. This ensures that we can search
             * using RtlFindClearBits for contiguous map register regions.
             *
             * Also for non-EISA DMA leave one free entry for every 64Kb
             * break, because the DMA controller can handle only coniguous
             * 64Kb regions.
             */
            if (CurrentEntry != AdapterObject->MapRegisterBase)
            {
                PreviousEntry = CurrentEntry - 1;
                if ((PreviousEntry->PhysicalAddress.LowPart + PAGE_SIZE) == PhysicalAddress.LowPart)
                {
                    if (!HalpEisaDma)
                    {
                        if ((PreviousEntry->PhysicalAddress.LowPart ^ PhysicalAddress.LowPart) & 0xFFFF0000)
                        {
                            /* A block of up to 64 KB was asked for inside
                             * one 64 KB region: only its first page can
                             * start a new region */
                            ASSERT((SizeOfMapBuffers > 0x10000) ||
                                   (VirtualAddress == FirstVirtualAddress));
                            CurrentEntry++;
                            AdapterObject->NumberOfMapRegisters++;
                        }
                    }
                }
                else
                {
                    CurrentEntry++;
                    AdapterObject->NumberOfMapRegisters++;
                }
            }

            /*
             * Belt and braces: whatever the placeholder arithmetic above
             * worked out to, never touch an entry outside the table.
             */
            if ((ULONG)(CurrentEntry - AdapterObject->MapRegisterBase) >= MAX_MAP_REGISTERS)
            {
                DPRINT1("HalpGrowMapBuffers: map register table full, %lu page(s) dropped\n",
                        MapRegisterCount);
                break;
            }

            RtlClearBit(AdapterObject->MapRegisters,
                        (ULONG)(CurrentEntry - AdapterObject->MapRegisterBase));
            CurrentEntry->VirtualAddress = VirtualAddress;
            CurrentEntry->PhysicalAddress = PhysicalAddress;

            PhysicalAddress.LowPart += PAGE_SIZE;
            VirtualAddress = (PVOID)((ULONG_PTR)VirtualAddress + PAGE_SIZE);

            CurrentEntry++;
            AdapterObject->NumberOfMapRegisters++;
            MapRegisterCount--;
        } while (MapRegisterCount);
    }

    KeReleaseSpinLock(&AdapterObject->SpinLock, OldIrql);

    return TRUE;
}

/**
 * @name HalpDmaAllocateMasterAdapter
 *
 * Helper routine to allocate and initialize master adapter object and it's
 * associated map register buffers.
 *
 * @see HalpInitDma
 */
PADAPTER_OBJECT
NTAPI
HalpDmaAllocateMasterAdapter(IN BOOLEAN Dma32BitAddresses)
{
    PADAPTER_OBJECT MasterAdapter;
    ULONG Size, SizeOfBitmap;

    SizeOfBitmap = MAX_MAP_REGISTERS;
    Size = sizeof(ADAPTER_OBJECT);
    Size += sizeof(RTL_BITMAP);
    Size += (SizeOfBitmap + 7) >> 3;

    MasterAdapter = ExAllocatePoolWithTag(NonPagedPool, Size, TAG_DMA);
    if (!MasterAdapter) return NULL;

    RtlZeroMemory(MasterAdapter, Size);

    KeInitializeSpinLock(&MasterAdapter->SpinLock);
    InitializeListHead(&MasterAdapter->AdapterQueue);

    MasterAdapter->MapRegisters = (PVOID)(MasterAdapter + 1);
    RtlInitializeBitMap(MasterAdapter->MapRegisters,
                        (PULONG)(MasterAdapter->MapRegisters + 1),
                        SizeOfBitmap);
    RtlSetAllBits(MasterAdapter->MapRegisters);
    MasterAdapter->NumberOfMapRegisters = 0;
    MasterAdapter->CommittedMapRegisters = 0;

    MasterAdapter->MapRegisterBase = ExAllocatePoolWithTag(NonPagedPool,
                                                           SizeOfBitmap *
                                                           sizeof(ROS_MAP_REGISTER_ENTRY),
                                                           TAG_DMA);
    if (!MasterAdapter->MapRegisterBase)
    {
        ExFreePool(MasterAdapter);
        return NULL;
    }

    RtlZeroMemory(MasterAdapter->MapRegisterBase,
                  SizeOfBitmap * sizeof(ROS_MAP_REGISTER_ENTRY));

    /* The pool's buffers must be reachable by every adapter using it
     * (HalpGetAdapterMaximumPhysicalAddress) */
    MasterAdapter->MasterDevice = Dma32BitAddresses;
    MasterAdapter->Dma32BitAddresses = Dma32BitAddresses;

    if (!HalpGrowMapBuffers(MasterAdapter, 0x10000))
    {
        ExFreePool(MasterAdapter);
        return NULL;
    }

    return MasterAdapter;
}

/**
 * @name HalpDmaAllocateChildAdapter
 *
 * Helper routine of HalGetAdapter. Allocate child adapter object and
 * fill out some basic fields.
 *
 * @see HalGetAdapter
 */
PADAPTER_OBJECT
NTAPI
HalpDmaAllocateChildAdapter(IN ULONG NumberOfMapRegisters,
                            IN PDEVICE_DESCRIPTION DeviceDescription)
{
    PADAPTER_OBJECT AdapterObject;
    OBJECT_ATTRIBUTES ObjectAttributes;
    NTSTATUS Status;
    HANDLE Handle;

    InitializeObjectAttributes(&ObjectAttributes,
                               NULL,
                               OBJ_KERNEL_HANDLE | OBJ_PERMANENT,
                               NULL,
                               NULL);

    Status = ObCreateObject(KernelMode,
                            IoAdapterObjectType,
                            &ObjectAttributes,
                            KernelMode,
                            NULL,
                            sizeof(ADAPTER_OBJECT),
                            0,
                            0,
                            (PVOID)&AdapterObject);
    if (!NT_SUCCESS(Status)) return NULL;

    RtlZeroMemory(AdapterObject, sizeof(ADAPTER_OBJECT));

    Status = ObInsertObject(AdapterObject,
                            NULL,
                            FILE_READ_DATA | FILE_WRITE_DATA,
                            0,
                            NULL,
                            &Handle);
    if (!NT_SUCCESS(Status)) return NULL;

    ObReferenceObject(AdapterObject);

    ZwClose(Handle);

    AdapterObject->DmaHeader.Version = (USHORT)DeviceDescription->Version;
    AdapterObject->DmaHeader.Size = sizeof(ADAPTER_OBJECT);
    AdapterObject->DmaHeader.DmaOperations = &HalpDmaOperations;
    AdapterObject->MapRegistersPerChannel = 1;
    AdapterObject->Dma32BitAddresses = DeviceDescription->Dma32BitAddresses;
    AdapterObject->ChannelNumber = 0xFF;
    KeInitializeDeviceQueue(&AdapterObject->ChannelWaitQueue);

    return AdapterObject;
}
#endif

/**
 * @name HalpDmaInitializeEisaAdapter
 *
 * Setup DMA modes and extended modes for (E)ISA DMA adapter object.
 */
BOOLEAN
NTAPI
HalpDmaInitializeEisaAdapter(IN PADAPTER_OBJECT AdapterObject,
                             IN PDEVICE_DESCRIPTION DeviceDescription)
{
    UCHAR Controller;
    DMA_MODE DmaMode = {{0 }};
    DMA_EXTENDED_MODE ExtendedMode = {{ 0 }};
    PVOID AdapterBaseVa;

    Controller = (DeviceDescription->DmaChannel & 4) ? 2 : 1;

    if (Controller == 1)
    {
        AdapterBaseVa = UlongToPtr(FIELD_OFFSET(EISA_CONTROL, DmaController1));
    }
    else
    {
        AdapterBaseVa = UlongToPtr(FIELD_OFFSET(EISA_CONTROL, DmaController2));
    }

    AdapterObject->AdapterNumber = Controller;
    AdapterObject->ChannelNumber = (UCHAR)(DeviceDescription->DmaChannel & 3);
    AdapterObject->PagePort = (PUCHAR)HalpEisaPortPage[DeviceDescription->DmaChannel];
    AdapterObject->Width16Bits = FALSE;
    AdapterObject->AdapterBaseVa = AdapterBaseVa;

    if (HalpEisaDma)
    {
        ExtendedMode.ChannelNumber = AdapterObject->ChannelNumber;

        switch (DeviceDescription->DmaSpeed)
        {
            case Compatible: ExtendedMode.TimingMode = COMPATIBLE_TIMING; break;
            case TypeA: ExtendedMode.TimingMode = TYPE_A_TIMING; break;
            case TypeB: ExtendedMode.TimingMode = TYPE_B_TIMING; break;
            case TypeC: ExtendedMode.TimingMode = BURST_TIMING; break;
            default:
                return FALSE;
        }

        switch (DeviceDescription->DmaWidth)
        {
            case Width8Bits: ExtendedMode.TransferSize = B_8BITS; break;
            case Width16Bits: ExtendedMode.TransferSize = B_16BITS; break;
            case Width32Bits: ExtendedMode.TransferSize = B_32BITS; break;
            default:
                return FALSE;
        }

        if (Controller == 1)
        {
            WRITE_PORT_UCHAR(UlongToPtr(FIELD_OFFSET(EISA_CONTROL, DmaExtendedMode1)),
                            ExtendedMode.Byte);
        }
        else
        {
            WRITE_PORT_UCHAR(UlongToPtr(FIELD_OFFSET(EISA_CONTROL, DmaExtendedMode2)),
                            ExtendedMode.Byte);
        }
    }
    else
    {
        /*
         * Validate setup for non-busmaster DMA adapter. Secondary controller
         * supports only 16-bit transfers and main controller supports only
         * 8-bit transfers. Anything else is invalid.
         */
        if (!DeviceDescription->Master)
        {
            if ((Controller == 2) && (DeviceDescription->DmaWidth == Width16Bits))
            {
                AdapterObject->Width16Bits = TRUE;
            }
            else if ((Controller != 1) || (DeviceDescription->DmaWidth != Width8Bits))
            {
                return FALSE;
            }
        }
    }

    DmaMode.Channel = AdapterObject->ChannelNumber;
    DmaMode.AutoInitialize = DeviceDescription->AutoInitialize;

    /*
     * Set the DMA request mode.
     *
     * For (E)ISA bus master devices just unmask (enable) the DMA channel
     * and set it to cascade mode. Otherwise just select the right one
     * bases on the passed device description.
     */
    if (DeviceDescription->Master)
    {
        DmaMode.RequestMode = CASCADE_REQUEST_MODE;
        if (Controller == 1)
        {
            /* Set the Request Data */
            _PRAGMA_WARNING_SUPPRESS(__WARNING_DEREF_NULL_PTR)
            WRITE_PORT_UCHAR(&((PDMA1_CONTROL)AdapterBaseVa)->Mode, DmaMode.Byte);

            /* Unmask DMA Channel */
            WRITE_PORT_UCHAR(&((PDMA1_CONTROL)AdapterBaseVa)->SingleMask,
                             AdapterObject->ChannelNumber | DMA_CLEARMASK);
        }
        else
        {
            /* Set the Request Data */
            WRITE_PORT_UCHAR(&((PDMA2_CONTROL)AdapterBaseVa)->Mode, DmaMode.Byte);

            /* Unmask DMA Channel */
            WRITE_PORT_UCHAR(&((PDMA2_CONTROL)AdapterBaseVa)->SingleMask,
                             AdapterObject->ChannelNumber | DMA_CLEARMASK);
        }
    }
    else
    {
        if (DeviceDescription->DemandMode)
        {
            DmaMode.RequestMode = DEMAND_REQUEST_MODE;
        }
        else
        {
            DmaMode.RequestMode = SINGLE_REQUEST_MODE;
        }
    }

    AdapterObject->AdapterMode = DmaMode;

    return TRUE;
}

#ifndef _MINIHAL_
/**
 * @name HalGetAdapter
 *
 * Allocate an adapter object for DMA device.
 *
 * @param DeviceDescription
 *        Structure describing the attributes of the device.
 * @param NumberOfMapRegisters
 *        On return filled with the maximum number of map registers the
 *        device driver can allocate for DMA transfer operations.
 *
 * @return The DMA adapter on success, NULL otherwise.
 *
 * @implemented
 */
PADAPTER_OBJECT
NTAPI
HalGetAdapter(IN PDEVICE_DESCRIPTION DeviceDescription,
              OUT PULONG NumberOfMapRegisters)
{
    PADAPTER_OBJECT AdapterObject = NULL;
    BOOLEAN EisaAdapter;
    ULONG MapRegisters;
    ULONG MaximumLength;
    KIRQL OldIrql;

    /* Validate parameters in device description */
    if (DeviceDescription->Version > DEVICE_DESCRIPTION_VERSION2) return NULL;

    /*
     * See if we're going to use ISA/EISA DMA adapter. These adapters are
     * special since they're reused.
     *
     * Also note that we check for channel number since there are only 8 DMA
     * channels on ISA, so any request above this requires new adapter.
     */
    if (((DeviceDescription->InterfaceType == Eisa) ||
         (DeviceDescription->InterfaceType == Isa)) || !(DeviceDescription->Master))
    {
        if (((DeviceDescription->InterfaceType == Isa) ||
             (DeviceDescription->InterfaceType == Eisa)) &&
            (DeviceDescription->DmaChannel >= 8))
        {
            EisaAdapter = FALSE;
        }
        else
        {
            EisaAdapter = TRUE;
        }
    }
    else
    {
        EisaAdapter = FALSE;
    }

    /*
     * Disallow creating adapter for ISA/EISA DMA channel 4 since it's used
     * for cascading the controllers and it's not available for software use.
     */
    if ((EisaAdapter) && (DeviceDescription->DmaChannel == 4)) return NULL;

    /*
     * Calculate the number of map registers.
     *
     * - For EISA and 64-bit PCI scatter/gather no map registers are needed.
     * - For ISA slave scatter/gather one map register is needed.
     * - For all other cases the number of map registers depends on
     *   DeviceDescription->MaximumLength.
     *
     * PCI scatter/gather devices with only 32-bit addressing still need map
     * registers so IoMapTransfer can bounce buffers above the device limit,
     * but only when there is memory above that limit. Like Windows
     * (HalGetAdapterV2 compares HalpMaximumPhysicalMemoryAddress with 4 GB),
     * give them none otherwise: the device reaches every buffer directly,
     * and the small shared map register pool is not tied up by every
     * transfer in flight (a NIC's whole transmit ring) until a disk request
     * can no longer get any and its I/O stalls for good.
     */
    MaximumLength = DeviceDescription->MaximumLength & MAXLONG;
    if ((DeviceDescription->ScatterGather) &&
        ((DeviceDescription->InterfaceType == Eisa) ||
         ((DeviceDescription->InterfaceType == PCIBus) &&
          ((DeviceDescription->Dma64BitAddresses) ||
           (HalpMaximumPhysicalMemoryAddress <= 0xFFFFFFFFULL)))))
    {
        MapRegisters = 0;
    }
    else if ((DeviceDescription->ScatterGather) && !(DeviceDescription->Master))
    {
        MapRegisters = 1;
    }
    else
    {
        /*
         * In the equation below the additional map register added by
         * the "+1" accounts for the case when a transfer does not start
         * at a page-aligned address.
         */
        MapRegisters = BYTES_TO_PAGES(MaximumLength) + 1;
        if (MapRegisters > 16) MapRegisters = 16;
    }

    /*
     * Acquire the DMA lock that is used to protect the EISA adapter array.
     */
    KeWaitForSingleObject(&HalpDmaLock, Executive, KernelMode, FALSE, NULL);

    /*
     * Now we must get ahold of the adapter object. For first eight ISA/EISA
     * channels there are static adapter objects that are reused and updated
     * on succesive HalGetAdapter calls. In other cases a new adapter object
     * is always created and it's to the DMA adapter list (HalpDmaAdapterList).
     */
    if (EisaAdapter)
    {
        AdapterObject = HalpEisaAdapter[DeviceDescription->DmaChannel];
        if (AdapterObject)
        {
            if ((AdapterObject->NeedsMapRegisters) &&
                (MapRegisters > AdapterObject->MapRegistersPerChannel))
            {
                AdapterObject->MapRegistersPerChannel = MapRegisters;
            }
        }
    }

    if (AdapterObject == NULL)
    {
        AdapterObject = HalpDmaAllocateChildAdapter(MapRegisters, DeviceDescription);
        if (AdapterObject == NULL)
        {
            KeSetEvent(&HalpDmaLock, 0, 0);
            return NULL;
        }

        if (EisaAdapter)
        {
            HalpEisaAdapter[DeviceDescription->DmaChannel] = AdapterObject;
        }

        if (MapRegisters > 0)
        {
            AdapterObject->NeedsMapRegisters = TRUE;
            AdapterObject->MapRegistersPerChannel = MapRegisters;
        }
        else
        {
            AdapterObject->NeedsMapRegisters = FALSE;
            if (DeviceDescription->Master)
            {
                AdapterObject->MapRegistersPerChannel = BYTES_TO_PAGES(MaximumLength) + 1;
            }
            else
            {
                AdapterObject->MapRegistersPerChannel = 1;
            }
        }
    }

    /*
     * Release the DMA lock. HalpEisaAdapter will no longer be touched,
     * so we don't need it.
     */
    KeSetEvent(&HalpDmaLock, 0, 0);

    if (!EisaAdapter)
    {
        /* If it's not one of the static adapters, add it to the list */
        KeAcquireSpinLock(&HalpDmaAdapterListLock, &OldIrql);
        InsertTailList(&HalpDmaAdapterList, &AdapterObject->AdapterList);
        KeReleaseSpinLock(&HalpDmaAdapterListLock, OldIrql);
    }

    /*
     * Setup the values in the adapter object that are common for all
     * types of buses.
     */
    if (DeviceDescription->Version >= DEVICE_DESCRIPTION_VERSION1)
    {
        AdapterObject->IgnoreCount = DeviceDescription->IgnoreCount;
    }
    else
    {
        AdapterObject->IgnoreCount = 0;
    }

    AdapterObject->Dma32BitAddresses = DeviceDescription->Dma32BitAddresses;
    AdapterObject->Dma64BitAddresses = DeviceDescription->Dma64BitAddresses;
    AdapterObject->ScatterGather = DeviceDescription->ScatterGather;
    AdapterObject->MasterDevice = DeviceDescription->Master;
    *NumberOfMapRegisters = AdapterObject->MapRegistersPerChannel;

    /*
     * Take map registers from the pool this adapter can reach. A static
     * (E)ISA adapter described again keeps the pool its registers came from,
     * so a new description must not change which one that is.
     */
    {
        PADAPTER_OBJECT MasterAdapter;

        MasterAdapter = ((AdapterObject->MasterDevice) &&
                         ((AdapterObject->Dma32BitAddresses) ||
                          (AdapterObject->Dma64BitAddresses)))
                        ? HalpMasterAdapter : HalpIsaMasterAdapter;
        ASSERT((AdapterObject->MasterAdapter == NULL) ||
               (AdapterObject->MasterAdapter == MasterAdapter));
        AdapterObject->MasterAdapter = MasterAdapter;
    }

    /*
     * For non-(E)ISA adapters we have already done all the work. On the
     * other hand for (E)ISA adapters we must still setup the DMA modes
     * and prepare the controller.
     */
    if (EisaAdapter)
    {
        if (!HalpDmaInitializeEisaAdapter(AdapterObject, DeviceDescription))
        {
            ObDereferenceObject(AdapterObject);
            return NULL;
        }
    }

    return AdapterObject;
}

/**
 * @name HalpGetDmaAdapter
 *
 * Internal routine to allocate PnP DMA adapter object. It's exported through
 * HalDispatchTable and used by IoGetDmaAdapter.
 *
 * @see HalGetAdapter
 */
PDMA_ADAPTER
NTAPI
HalpGetDmaAdapter(IN PVOID Context,
                  IN PDEVICE_DESCRIPTION DeviceDescription,
                  OUT PULONG NumberOfMapRegisters)
{
    return &HalGetAdapter(DeviceDescription, NumberOfMapRegisters)->DmaHeader;
}

/**
 * @name HalPutDmaAdapter
 *
 * Internal routine to free DMA adapter and resources for reuse. It's exported
 * using the DMA_OPERATIONS interface by HalGetAdapter.
 *
 * @see HalGetAdapter
 */
VOID
NTAPI
HalPutDmaAdapter(IN PADAPTER_OBJECT AdapterObject)
{
    KIRQL OldIrql;
    if (AdapterObject->ChannelNumber == 0xFF)
    {
        KeAcquireSpinLock(&HalpDmaAdapterListLock, &OldIrql);
        RemoveEntryList(&AdapterObject->AdapterList);
        KeReleaseSpinLock(&HalpDmaAdapterListLock, OldIrql);
    }

    ObDereferenceObject(AdapterObject);
}

/**
 * @name HalAllocateCommonBuffer
 *
 * Allocates memory that is visible to both the processor(s) and the DMA
 * device.
 *
 * @param AdapterObject
 *        Adapter object representing the bus master or system dma controller.
 * @param Length
 *        Number of bytes to allocate.
 * @param LogicalAddress
 *        Logical address the driver can use to access the buffer.
 * @param CacheEnabled
 *        Specifies if the memory can be cached.
 *
 * @return The base virtual address of the memory allocated or NULL on failure.
 *
 * @remarks
 *    On real NT x86 systems the CacheEnabled parameter is ignored, we honour
 *    it. If it proves to cause problems change it.
 *
 * @see HalFreeCommonBuffer
 *
 * @implemented
 */
PVOID
NTAPI
HalAllocateCommonBuffer(IN PADAPTER_OBJECT AdapterObject,
                        IN ULONG Length,
                        IN PPHYSICAL_ADDRESS LogicalAddress,
                        IN BOOLEAN CacheEnabled)
{
    PHYSICAL_ADDRESS LowestAcceptableAddress;
    PHYSICAL_ADDRESS HighestAcceptableAddress;
    PHYSICAL_ADDRESS BoundryAddressMultiple;
    PVOID VirtualAddress;

    LowestAcceptableAddress.QuadPart = 0;
    HighestAcceptableAddress = HalpGetAdapterMaximumPhysicalAddress(AdapterObject);
    BoundryAddressMultiple.QuadPart = 0;

    /*
     * For bus-master DMA devices the buffer mustn't cross 4Gb boundary. For
     * slave DMA devices the 64Kb boundary mustn't be crossed since the
     * controller wouldn't be able to handle it.
     */
    if (AdapterObject->MasterDevice)
    {
        BoundryAddressMultiple.HighPart = 1;
    }
    else
    {
        BoundryAddressMultiple.LowPart = 0x10000;
    }

    VirtualAddress = MmAllocateContiguousMemorySpecifyCache(Length,
                                                            LowestAcceptableAddress,
                                                            HighestAcceptableAddress,
                                                            BoundryAddressMultiple,
                                                            CacheEnabled ? MmCached :
                                                            MmNonCached);
    if (VirtualAddress == NULL) return NULL;

    *LogicalAddress = MmGetPhysicalAddress(VirtualAddress);

    return VirtualAddress;
}

/**
 * @name HalFreeCommonBuffer
 *
 * Free common buffer allocated with HalAllocateCommonBuffer.
 *
 * @see HalAllocateCommonBuffer
 *
 * @implemented
 */
VOID
NTAPI
HalFreeCommonBuffer(IN PADAPTER_OBJECT AdapterObject,
                    IN ULONG Length,
                    IN PHYSICAL_ADDRESS LogicalAddress,
                    IN PVOID VirtualAddress,
                    IN BOOLEAN CacheEnabled)
{
    MmFreeContiguousMemorySpecifyCache(VirtualAddress,
                                       Length,
                                       CacheEnabled ? MmCached : MmNonCached);
}

typedef struct _SCATTER_GATHER_CONTEXT {
    BOOLEAN UsingUserBuffer;
    PADAPTER_OBJECT AdapterObject;
    PMDL Mdl;
    PUCHAR CurrentVa;
    ULONG Length;
    PDRIVER_LIST_CONTROL AdapterListControlRoutine;
    PVOID AdapterListControlContext, MapRegisterBase;
    ULONG MapRegisterCount;
    BOOLEAN WriteToDevice;
    PSCATTER_GATHER_LIST ScatterGatherList;
    WAIT_CONTEXT_BLOCK Wcb;
} SCATTER_GATHER_CONTEXT, *PSCATTER_GATHER_CONTEXT;

/*
 * A scatter/gather list buffer holds the list, with room for one element per
 * page the transfer spans, followed by the HAL's context. Every element
 * IoMapTransfer emits ends at a page boundary or at the end of the transfer,
 * so no transfer needs more elements than it spans pages, contiguous or not,
 * mapped through map registers or not.
 */
#define HALP_SG_LIST_SIZE(Count) \
    ALIGN_UP_BY(FIELD_OFFSET(SCATTER_GATHER_LIST, Elements) + \
                (Count) * sizeof(SCATTER_GATHER_ELEMENT), \
                MEMORY_ALLOCATION_ALIGNMENT)

/*
 * The part of a transfer that one MDL describes. The next MDLs of the chain
 * have the rest. Every piece has its own map registers, one for each page that
 * it spans.
 */
typedef struct _HALP_SG_PIECE
{
    PMDL Mdl;
    PUCHAR CurrentVa;
    ULONG Length;
    ULONG RemainingLength;      /* Of the transfer after this piece */
    ULONG RegisterIndex;
    ULONG RegisterCount;
    BOOLEAN Started;
} HALP_SG_PIECE, *PHALP_SG_PIECE;

static
VOID
HalpInitializeSgPiece(
    _Out_ PHALP_SG_PIECE Piece,
    _In_opt_ PMDL Mdl,
    _In_ PVOID CurrentVa,
    _In_ ULONG Length)
{
    RtlZeroMemory(Piece, sizeof(*Piece));
    Piece->Mdl = Mdl;
    Piece->CurrentVa = CurrentVa;
    Piece->RemainingLength = Length;
}

/* Go to the first or to the next piece. Returns FALSE after the last one. */
static
BOOLEAN
HalpNextSgPiece(
    _Inout_ PHALP_SG_PIECE Piece)
{
    ULONG_PTR Offset;

    Piece->RegisterIndex += Piece->RegisterCount;
    Piece->RegisterCount = 0;
    while (Piece->RemainingLength > 0)
    {
        if (Piece->Started)
        {
            Piece->Mdl = Piece->Mdl->Next;
            Piece->CurrentVa = MmGetMdlVirtualAddress(Piece->Mdl);
        }
        Piece->Started = TRUE;

        /* All the rest belongs to the last MDL */
        Piece->Length = Piece->RemainingLength;
        if (Piece->Mdl != NULL && Piece->Mdl->Next != NULL)
        {
            Offset = (ULONG_PTR)Piece->CurrentVa - (ULONG_PTR)MmGetMdlVirtualAddress(Piece->Mdl);
            if (Offset >= MmGetMdlByteCount(Piece->Mdl))
                continue;
            Piece->Length = min(Piece->Length, MmGetMdlByteCount(Piece->Mdl) - (ULONG)Offset);
        }

        Piece->RemainingLength -= Piece->Length;
        Piece->RegisterCount = ADDRESS_AND_SIZE_TO_SPAN_PAGES(Piece->CurrentVa, Piece->Length);
        return TRUE;
    }
    Piece->Length = 0;
    return FALSE;
}

/* The map registers of a piece, with the flag that MapRegisterBase has */
static
PVOID
HalpGetSgPieceRegisters(
    _In_ PHALP_SG_PIECE Piece,
    _In_opt_ PVOID MapRegisterBase)
{
    if (MapRegisterBase == NULL)
        return NULL;
    return (PVOID)((ULONG_PTR)MapRegisterBase + Piece->RegisterIndex * sizeof(ROS_MAP_REGISTER_ENTRY));
}

IO_ALLOCATION_ACTION
NTAPI
HalpScatterGatherAdapterControl(IN PDEVICE_OBJECT DeviceObject,
                                IN PIRP Irp,
                                IN PVOID MapRegisterBase,
                                IN PVOID Context)
{
    PSCATTER_GATHER_CONTEXT AdapterControlContext = Context;
    PADAPTER_OBJECT AdapterObject = AdapterControlContext->AdapterObject;
    PSCATTER_GATHER_LIST ScatterGatherList = AdapterControlContext->ScatterGatherList;
    PSCATTER_GATHER_ELEMENT Element;
    ULONG ElementCount = 0;
    HALP_SG_PIECE Piece;
    PVOID PieceRegisters;

    /* Store the map register base for later in HalPutScatterGatherList */
    AdapterControlContext->MapRegisterBase = MapRegisterBase;

    /*
     * Everything that can fail (the list buffer, the number of map registers
     * the transfer needs) was settled by HalBuildScatterGatherList before it
     * accepted the request. From here on the driver's routine has to be
     * called: HalBuildScatterGatherList already returned success, so going
     * back without it loses the request with no error reported to anyone.
     */
    HalpInitializeSgPiece(&Piece,
                          AdapterControlContext->Mdl,
                          AdapterControlContext->CurrentVa,
                          AdapterControlContext->Length);
    while (HalpNextSgPiece(&Piece))
    {
        PieceRegisters = HalpGetSgPieceRegisters(&Piece, MapRegisterBase);
        if (PieceRegisters != NULL)
            ((PROS_MAP_REGISTER_ENTRY)((ULONG_PTR)PieceRegisters & ~MAP_BASE_SW_SG))->Counter = 0;

        while (Piece.Length > 0)
        {
            /* The list has room for one element per page of the transfer */
            ASSERT(ElementCount < AdapterControlContext->MapRegisterCount);
            Element = &ScatterGatherList->Elements[ElementCount];

            Element->Length = Piece.Length;
            Element->Reserved = 0;
            Element->Address = IoMapTransfer(AdapterObject,
                                             Piece.Mdl,
                                             PieceRegisters,
                                             Piece.CurrentVa,
                                             &Element->Length,
                                             AdapterControlContext->WriteToDevice);

            /* IoMapTransfer maps at least up to the next page boundary, and the
             * grant covers every page of the transfer */
            ASSERT(Element->Length != 0);
            ASSERT(Element->Length <= Piece.Length);

            DPRINT("Allocated one S/G element: 0x%I64x with length: 0x%x\n",
                   Element->Address.QuadPart, Element->Length);

            Piece.CurrentVa += Element->Length;
            Piece.Length -= Element->Length;
            ElementCount++;
        }
    }

    ScatterGatherList->NumberOfElements = ElementCount;
    ScatterGatherList->Reserved = (ULONG_PTR)AdapterControlContext;

    DPRINT("Initiating S/G DMA with %lu element(s)\n", ElementCount);

    /*
     * The list and its buffer belong to the driver once its routine runs:
     * the driver may put the list (and reuse the buffer) before it returns,
     * so nothing here may touch the context afterwards.
     */
    AdapterControlContext->AdapterListControlRoutine(DeviceObject,
                                                     Irp,
                                                     ScatterGatherList,
                                                     AdapterControlContext->AdapterListControlContext);

    return DeallocateObjectKeepRegisters;
}

/**
 * @name HalGetScatterGatherList
 *
 * Creates a scatter-gather list to be using in scatter/gather DMA
 *
 * @param AdapterObject
 *        Adapter object representing the bus master or system dma controller.
 * @param DeviceObject
 *        The device target for DMA.
 * @param Mdl
 *        The MDL that describes the buffer to be mapped, or a chain of them.
 * @param CurrentVa
 *        The current VA in the buffer to be mapped for transfer.
 * @param Length
 *        Specifies the length of data in bytes to be mapped.
 * @param ExecutionRoutine
 *        A caller supplied AdapterListControl routine to be called when DMA is available.
 * @param Context
 *        Context passed to the AdapterListControl routine.
 * @param WriteToDevice
 *        Indicates direction of DMA operation.
 *
 * @return The status of the operation.
 *
 * @see HalBuildScatterGatherList
 *
 * @implemented
 */
 NTSTATUS
 NTAPI
 HalGetScatterGatherList(IN PADAPTER_OBJECT AdapterObject,
                         IN PDEVICE_OBJECT DeviceObject,
                         IN PMDL Mdl,
                         IN PVOID CurrentVa,
                         IN ULONG Length,
                         IN PDRIVER_LIST_CONTROL ExecutionRoutine,
                         IN PVOID Context,
                         IN BOOLEAN WriteToDevice)
{
    return HalBuildScatterGatherList(AdapterObject,
                                     DeviceObject,
                                     Mdl,
                                     CurrentVa,
                                     Length,
                                     ExecutionRoutine,
                                     Context,
                                     WriteToDevice,
                                     NULL,
                                     0);
}

/**
 * @name HalPutScatterGatherList
 *
 * Frees a scatter-gather list allocated from HalBuildScatterGatherList
 *
 * @param AdapterObject
 *        Adapter object representing the bus master or system dma controller.
 * @param ScatterGather
 *        The scatter/gather list to be freed.
 * @param WriteToDevice
 *        Indicates direction of DMA operation.
 *
 * @return None
 *
 * @see HalBuildScatterGatherList
 *
 * @implemented
 */
VOID
NTAPI
HalPutScatterGatherList(IN PADAPTER_OBJECT AdapterObject,
                        IN PSCATTER_GATHER_LIST ScatterGather,
                        IN BOOLEAN WriteToDevice)
{
    PSCATTER_GATHER_CONTEXT AdapterControlContext = (PSCATTER_GATHER_CONTEXT)ScatterGather->Reserved;
    PVOID MapRegisterBase, PieceRegisters = NULL;
    BOOLEAN FreeAdapterControlContext;
    HALP_SG_PIECE Piece;
    ULONG i;

    HalpInitializeSgPiece(&Piece,
                          AdapterControlContext->Mdl,
                          AdapterControlContext->CurrentVa,
                          AdapterControlContext->Length);

    for (i = 0; i < ScatterGather->NumberOfElements; i++)
    {
        /* The elements were made piece by piece */
        if (Piece.Length == 0)
        {
            HalpNextSgPiece(&Piece);
            PieceRegisters = HalpGetSgPieceRegisters(&Piece, AdapterControlContext->MapRegisterBase);
        }

        MapRegisterBase = PieceRegisters;
        if ((MapRegisterBase != NULL) &&
            !((ULONG_PTR)MapRegisterBase & MAP_BASE_SW_SG))
        {
            PROS_MAP_REGISTER_ENTRY MapRegister;
            PHYSICAL_ADDRESS ElementAddress;
            ULONG j;

            MapRegister = AdapterControlContext->MapRegisterBase;
            ElementAddress = ScatterGather->Elements[i].Address;
            ElementAddress.QuadPart -= BYTE_OFFSET(ElementAddress.LowPart);

            for (j = 0; j < AdapterControlContext->MapRegisterCount; j++)
            {
                if (MapRegister[j].PhysicalAddress.QuadPart == ElementAddress.QuadPart)
                {
                    MapRegisterBase = &MapRegister[j];
                    break;
                }
            }
        }

        IoFlushAdapterBuffers(AdapterObject,
                              Piece.Mdl,
                              MapRegisterBase,
                              Piece.CurrentVa,
                              ScatterGather->Elements[i].Length,
                              AdapterControlContext->WriteToDevice);
        Piece.CurrentVa += ScatterGather->Elements[i].Length;
        Piece.Length -= ScatterGather->Elements[i].Length;
    }

    if ((AdapterControlContext->MapRegisterBase != NULL) &&
        !((ULONG_PTR)AdapterControlContext->MapRegisterBase & MAP_BASE_SW_SG))
    {
        ((PROS_MAP_REGISTER_ENTRY)AdapterControlContext->MapRegisterBase)->Counter = 0;
    }

    IoFreeMapRegisters(AdapterObject,
                       AdapterControlContext->MapRegisterBase,
                       AdapterControlContext->MapRegisterCount);


    /* The list and the context share one buffer, which starts with the list */
    ASSERT(AdapterControlContext->ScatterGatherList == ScatterGather);
    FreeAdapterControlContext = !AdapterControlContext->UsingUserBuffer;

    /* If this is our buffer, release it */
    if (FreeAdapterControlContext)
        ExFreePoolWithTag(ScatterGather, TAG_DMA);

    DPRINT("S/G DMA has finished!\n");
}

NTSTATUS
NTAPI
HalCalculateScatterGatherListSize(
    IN PADAPTER_OBJECT AdapterObject,
    IN PMDL Mdl OPTIONAL,
    IN PVOID CurrentVa,
    IN ULONG Length,
    OUT PULONG ScatterGatherListSize,
    OUT PULONG pNumberOfMapRegisters)
{
    ULONG NumberOfMapRegisters = 0;
    HALP_SG_PIECE Piece;
    ULONG SgSize;

    /* One map register and one list element per page the transfer spans,
     * separately for each MDL */
    HalpInitializeSgPiece(&Piece, Mdl, CurrentVa, Length);
    while (HalpNextSgPiece(&Piece))
        NumberOfMapRegisters += Piece.RegisterCount;
    SgSize = HALP_SG_LIST_SIZE(NumberOfMapRegisters) + sizeof(SCATTER_GATHER_CONTEXT);

    *ScatterGatherListSize = SgSize;
    if (pNumberOfMapRegisters) *pNumberOfMapRegisters = NumberOfMapRegisters;

    return STATUS_SUCCESS;
}

/**
 * @name HalBuildScatterGatherList
 *
 * Creates a scatter-gather list to be using in scatter/gather DMA
 *
 * @param AdapterObject
 *        Adapter object representing the bus master or system dma controller.
 * @param DeviceObject
 *        The device target for DMA.
 * @param Mdl
 *        The MDL that describes the buffer to be mapped, or a chain of them.
 * @param CurrentVa
 *        The current VA in the buffer to be mapped for transfer.
 * @param Length
 *        Specifies the length of data in bytes to be mapped.
 * @param ExecutionRoutine
 *        A caller supplied AdapterListControl routine to be called when DMA is available.
 * @param Context
 *        Context passed to the AdapterListControl routine.
 * @param WriteToDevice
 *        Indicates direction of DMA operation.
 *
 * @param ScatterGatherBuffer
 *        User buffer for the scatter-gather list
 *
 * @param ScatterGatherBufferLength
 *        Buffer length
 *
 * @return The status of the operation.
 *
 * @see HalPutScatterGatherList
 *
 * @implemented
 */
NTSTATUS
NTAPI
HalBuildScatterGatherList(
    IN PADAPTER_OBJECT AdapterObject,
    IN PDEVICE_OBJECT DeviceObject,
    IN PMDL Mdl,
    IN PVOID CurrentVa,
    IN ULONG Length,
    IN PDRIVER_LIST_CONTROL ExecutionRoutine,
    IN PVOID Context,
    IN BOOLEAN WriteToDevice,
    IN PVOID ScatterGatherBuffer,
    IN ULONG ScatterGatherBufferLength)
{
    NTSTATUS Status;
    ULONG SgSize, NumberOfMapRegisters;
    PSCATTER_GATHER_CONTEXT ScatterGatherContext;
    BOOLEAN UsingUserBuffer;

    Status = HalCalculateScatterGatherListSize(AdapterObject,
                                               Mdl,
                                               CurrentVa,
                                               Length,
                                               &SgSize,
                                               &NumberOfMapRegisters);
    if (!NT_SUCCESS(Status)) return Status;

    /*
     * A transfer may span at most the number of map registers HalGetAdapter
     * reported for the adapter (also for one that needs none, which may be
     * given BYTES_TO_PAGES(MaximumLength) + 1 pages). Refuse a longer one
     * now, as Windows does: once the request is accepted, the list control
     * routine has to be called with a list that covers the whole transfer.
     * The pieces of an MDL chain can span more pages than their length needs,
     * HalAllocateAdapterChannel refuses that if there are map registers.
     */
    if (ADDRESS_AND_SIZE_TO_SPAN_PAGES(CurrentVa, Length) > AdapterObject->MapRegistersPerChannel)
    {
        DPRINT1("Transfer of 0x%lx bytes spans %lu pages, the adapter allows %lu\n",
                Length, NumberOfMapRegisters, AdapterObject->MapRegistersPerChannel);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (ScatterGatherBuffer)
    {
        /* Checking if user buffer is enough */
        if (ScatterGatherBufferLength < SgSize)
        {
            return STATUS_BUFFER_TOO_SMALL;
        }
        UsingUserBuffer = TRUE;
    }
    else
    {
        ScatterGatherBuffer = ExAllocatePoolWithTag(NonPagedPool, SgSize, TAG_DMA);
        if (!ScatterGatherBuffer)
        {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        UsingUserBuffer = FALSE;
    }

    {
        /* The list comes first, then the context (see HALP_SG_LIST_SIZE) */
        ScatterGatherContext = (PSCATTER_GATHER_CONTEXT)((PUCHAR)ScatterGatherBuffer +
                                                         HALP_SG_LIST_SIZE(NumberOfMapRegisters));
        ScatterGatherContext->ScatterGatherList = ScatterGatherBuffer;

        /* Fill the scatter-gather context */
        ScatterGatherContext->UsingUserBuffer = UsingUserBuffer;
        ScatterGatherContext->AdapterObject = AdapterObject;
        ScatterGatherContext->Mdl = Mdl;
        ScatterGatherContext->CurrentVa = CurrentVa;
        ScatterGatherContext->Length = Length;
        ScatterGatherContext->MapRegisterCount = NumberOfMapRegisters;
        ScatterGatherContext->AdapterListControlRoutine = ExecutionRoutine;
        ScatterGatherContext->AdapterListControlContext = Context;
        ScatterGatherContext->WriteToDevice = WriteToDevice;

        ScatterGatherContext->Wcb.DeviceObject = DeviceObject;
        ScatterGatherContext->Wcb.DeviceContext = (PVOID)ScatterGatherContext;
        ScatterGatherContext->Wcb.CurrentIrp = DeviceObject->CurrentIrp;

        Status = HalAllocateAdapterChannel(AdapterObject,
                                           &ScatterGatherContext->Wcb,
                                           NumberOfMapRegisters,
                                           HalpScatterGatherAdapterControl);

        if (!NT_SUCCESS(Status))
        {
            if (!UsingUserBuffer)
                ExFreePoolWithTag(ScatterGatherBuffer, TAG_DMA);
            return Status;
        }
    }

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
HalBuildMdlFromScatterGatherList(
    IN PDMA_ADAPTER DmaAdapter,
    IN PSCATTER_GATHER_LIST ScatterGather,
    IN PMDL OriginalMdl,
    OUT PMDL *TargetMdl)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}
#endif

/**
 * @name HalpDmaGetDmaAlignment
 *
 * Internal routine to return the DMA alignment requirement. It's exported
 * using the DMA_OPERATIONS interface by HalGetAdapter.
 *
 * @see HalGetAdapter
 */
ULONG
NTAPI
HalpDmaGetDmaAlignment(IN PADAPTER_OBJECT AdapterObject)
{
    return 1;
}

/*
 * @name HalReadDmaCounter
 *
 * Read DMA operation progress counter.
 *
 * @implemented
 */
ULONG
NTAPI
HalReadDmaCounter(IN PADAPTER_OBJECT AdapterObject)
{
    KIRQL OldIrql;
    ULONG Count, OldCount;

    ASSERT(!AdapterObject->MasterDevice);

    /*
     * Acquire the master adapter lock since we're going to mess with the
     * system DMA controller registers and we really don't want anyone
     * to do the same at the same time.
     */
    KeAcquireSpinLock(&AdapterObject->MasterAdapter->SpinLock, &OldIrql);

    /* Send the request to the specific controller. */
    if (AdapterObject->AdapterNumber == 1)
    {
        PDMA1_CONTROL DmaControl1 = AdapterObject->AdapterBaseVa;

        Count = 0xffff00;
        do
        {
            OldCount = Count;

            /* Send Reset */
            WRITE_PORT_UCHAR(&DmaControl1->ClearBytePointer, 0);

            /* Read Count */
            Count = READ_PORT_UCHAR(&DmaControl1->DmaAddressCount
                                    [AdapterObject->ChannelNumber].DmaBaseCount);
            Count |= READ_PORT_UCHAR(&DmaControl1->DmaAddressCount
                                     [AdapterObject->ChannelNumber].DmaBaseCount) << 8;
        } while (0xffff00 & (OldCount ^ Count));
    }
    else
    {
        PDMA2_CONTROL DmaControl2 = AdapterObject->AdapterBaseVa;

        Count = 0xffff00;
        do
        {
            OldCount = Count;

            /* Send Reset */
            WRITE_PORT_UCHAR(&DmaControl2->ClearBytePointer, 0);

            /* Read Count */
            Count = READ_PORT_UCHAR(&DmaControl2->DmaAddressCount
                                    [AdapterObject->ChannelNumber].DmaBaseCount);
            Count |= READ_PORT_UCHAR(&DmaControl2->DmaAddressCount
                                     [AdapterObject->ChannelNumber].DmaBaseCount) << 8;
        } while (0xffff00 & (OldCount ^ Count));
    }

    KeReleaseSpinLock(&AdapterObject->MasterAdapter->SpinLock, OldIrql);

    Count++;
    Count &= 0xffff;
    if (AdapterObject->Width16Bits) Count *= 2;

    return Count;
}

#ifndef _MINIHAL_
/**
 * @name HalpGrowMapBufferWorker
 *
 * Helper routine of HalAllocateAdapterChannel for allocating map registers
 * at PASSIVE_LEVEL in work item.
 */
VOID
NTAPI
HalpGrowMapBufferWorker(IN PVOID DeferredContext)
{
    PADAPTER_OBJECT AdapterObject = (PADAPTER_OBJECT)DeferredContext;
    PADAPTER_OBJECT MasterAdapter = AdapterObject->MasterAdapter;
    ULONG NumberOfMapRegisters;
    PADAPTER_OBJECT Head;
    KIRQL OldIrql;
    BOOLEAN Grew, HeadFits, Succeeded = TRUE;

    for (;;)
    {
        /*
         * Grow for whoever heads the master queue now, and only if the pool
         * cannot serve it as it is.  The queue walk hands registers to the
         * head, which need not be the request this work item was queued for:
         * a one-register request queued ahead of a fifteen-register one takes
         * one page of the fifteen just grown, whose own growth then left it a
         * fourteen-register run, and a work item may also outlive the request
         * it was queued for (served meanwhile by a free) while that adapter's
         * next, larger request waits.  Growing for the original request only
         * left the request behind waiting for some other adapter to free
         * registers next to its run, which a busy pool of small long-lived
         * grants never does, and its driver's I/O stalled for good (USB disk,
         * bug #42).  Growing whenever a work item ran, on the other hand,
         * grew the pool once for every request that ever had to wait, even
         * when frees had long served it, and every growth takes slots of the
         * fixed-size map register table for good.
         *
         * HalpDmaLock serializes the growths, so a head that one worker grew
         * for is not grown for again by the next one.
         */
        KeWaitForSingleObject(&HalpDmaLock, Executive, KernelMode, FALSE, NULL);

        KeAcquireSpinLock(&MasterAdapter->SpinLock, &OldIrql);
        if (IsListEmpty(&MasterAdapter->AdapterQueue))
        {
            /* This adapter is not queued: its next wait queues the item again */
            ASSERT(AdapterObject->GrowWorkItemQueued);
            AdapterObject->GrowWorkItemQueued = FALSE;
            KeReleaseSpinLock(&MasterAdapter->SpinLock, OldIrql);
            KeSetEvent(&HalpDmaLock, 0, 0);
            break;
        }
        Head = CONTAINING_RECORD(MasterAdapter->AdapterQueue.Flink, ADAPTER_OBJECT, AdapterQueue);
        NumberOfMapRegisters = Head->NumberOfMapRegisters;
        ASSERT(NumberOfMapRegisters != 0);
        ASSERT(NumberOfMapRegisters <= Head->MapRegistersPerChannel);
        /*
         * Only adapters that need map registers wait here, and HalGetAdapter
         * gives them at most 16, one block: a growth of one block always
         * serves the head. For a larger head every growth would succeed
         * without serving it, and this loop would grow the pool until the
         * map register table is full.
         */
        ASSERT(Head->NeedsMapRegisters);
        ASSERT(NumberOfMapRegisters <= HALP_MAP_BUFFER_INCREMENT);
        HeadFits = (RtlFindClearBits(MasterAdapter->MapRegisters, NumberOfMapRegisters, 0) != MAXULONG);
        KeReleaseSpinLock(&MasterAdapter->SpinLock, OldIrql);

        Grew = FALSE;
        if (!HeadFits)
        {
            /*
             * Grow by at least one 64 KB block (NT, too, grows the map
             * buffers by more than the waiting request needs).  A block of up
             * to 64 KB is allocated inside one aligned 64 KB region, so it
             * is one contiguous run in the bitmap that serves any single
             * request (HalGetAdapter caps them at 16 registers), and it
             * costs the table at most one placeholder slot (see
             * HalpGrowMapBuffers).  Growing by what the head asked for,
             * often one page, spent a placeholder slot on every page: half
             * of the table was placeholders, so it filled at 2048 pages and
             * from then on the pool could not grow at all.  Fall back to the
             * exact size when a whole block cannot be had (fragmented low
             * memory, or the table nearly full).
             */
            Succeeded = HalpGrowMapBuffers(MasterAdapter,
                                           max(NumberOfMapRegisters, HALP_MAP_BUFFER_INCREMENT) << PAGE_SHIFT);
            if (!Succeeded && NumberOfMapRegisters < HALP_MAP_BUFFER_INCREMENT)
                Succeeded = HalpGrowMapBuffers(MasterAdapter, NumberOfMapRegisters << PAGE_SHIFT);
            Grew = Succeeded;
        }
        KeSetEvent(&HalpDmaLock, 0, 0);

        /*
         * Walk the queue no matter how the growth went: map registers freed
         * since the check above may satisfy the head by now, and this routine
         * and IoFreeMapRegisters are the only places that ever re-examine the
         * queue. Walk it by freeing no registers.
         */
        OldIrql = KfRaiseIrql(DISPATCH_LEVEL);
        HalpFreeMapRegisters(MasterAdapter, NULL, 0);
        KfLowerIrql(OldIrql);

        /*
         * The walk served the head unless something else took the registers
         * first, and stopped at the next request the pool cannot serve. Look
         * at the queue again until it is empty: a worker that stopped while
         * requests were still queued (because the head fit, served by a walk
         * still in progress elsewhere) would leave the request behind that
         * head to wait for a free.
         */
        if (HeadFits || Grew)
            continue;

        /*
         * Growth failed with adapters still queued. Giving up here strands
         * them until someone frees registers: their execution routines only
         * run from a queue walk, so a request the current bitmap cannot
         * satisfy would never be delivered to its driver if no adapter frees
         * any. Retry the growth instead, with a delay so a persistent failure
         * does not busy-loop a worker thread on contiguous-memory allocation.
         */
        ASSERT(!Succeeded);
        {
            static LONG HalpGrowRetries = 0;
            LONG Retries = InterlockedIncrement(&HalpGrowRetries);
            LARGE_INTEGER Delay;

            if (Retries == 1 || (Retries % 40) == 0)
            {
                DPRINT1("HalpGrowMapBufferWorker: growth failed with adapters still queued (%ld retries)\n",
                        Retries);
            }

            Delay.QuadPart = -250 * 10000;    /* 250 ms */
            KeDelayExecutionThread(KernelMode, FALSE, &Delay);
            ExQueueWorkItem(&AdapterObject->GrowWorkItem, DelayedWorkQueue);
            return;
        }
    }

    /* Taken by HalpQueueGrowMapBuffers */
    ObDereferenceObject(AdapterObject);
}

/*
 * Queue a map buffer growth for an adapter that has just been put on the
 * master adapter queue because the bitmap cannot satisfy it.  Growth needs
 * PASSIVE_LEVEL, so it runs in a work item; HalpGrowMapBufferWorker then walks
 * the queue.  Every path that queues an adapter must do this: a queued adapter
 * is otherwise only revisited when some other adapter frees map registers,
 * and transfers that hold theirs (a NIC transmit ring) may not free any.
 */
static
VOID
HalpQueueGrowMapBuffers(IN PADAPTER_OBJECT AdapterObject,
                        IN ULONG NumberOfMapRegisters)
{
    PADAPTER_OBJECT MasterAdapter = AdapterObject->MasterAdapter;

    /* Called with the master adapter lock held, right after queueing */
    UNREFERENCED_PARAMETER(MasterAdapter);
    UNREFERENCED_PARAMETER(NumberOfMapRegisters);
    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    ASSERT(!IsListEmpty(&MasterAdapter->AdapterQueue));

    /*
     * Each adapter has a work item of its own: it is not allocated per
     * request, since a work item that could not be allocated left the
     * adapter queued, its driver already told the request was accepted, and
     * nothing would look at the queue again unless some other adapter
     * happened to free map registers. It is per adapter, not one for the
     * master queue, so that a worker thread held up (readied for a busy
     * processor, say) holds up only the growth of its own adapter's request.
     * The worker grows for whoever heads the queue and runs until the queue
     * is empty; while it is queued or running for this adapter, it also
     * serves this adapter's next wait. The reference keeps the adapter, and
     * so the work item, alive until the worker is done with it.
     */
    if (!AdapterObject->GrowWorkItemQueued)
    {
        AdapterObject->GrowWorkItemQueued = TRUE;
        ObReferenceObject(AdapterObject);
        ExInitializeWorkItem(&AdapterObject->GrowWorkItem, HalpGrowMapBufferWorker, AdapterObject);
        ExQueueWorkItem(&AdapterObject->GrowWorkItem, DelayedWorkQueue);
    }
}

/**
 * @name HalAllocateAdapterChannel
 *
 * Setup map registers for an adapter object.
 *
 * @param AdapterObject
 *        Pointer to an ADAPTER_OBJECT to set up.
 * @param WaitContextBlock
 *        Context block to be used with ExecutionRoutine.
 * @param NumberOfMapRegisters
 *        Number of map registers requested.
 * @param ExecutionRoutine
 *        Callback to call when map registers are allocated.
 *
 * @return
 *    If not enough map registers can be allocated then
 *    STATUS_INSUFFICIENT_RESOURCES is returned. If the function
 *    succeeds or the callback is queued for later delivering then
 *    STATUS_SUCCESS is returned.
 *
 * @see IoFreeAdapterChannel
 *
 * @implemented
 */
NTSTATUS
NTAPI
HalAllocateAdapterChannel(IN PADAPTER_OBJECT AdapterObject,
                          IN PWAIT_CONTEXT_BLOCK WaitContextBlock,
                          IN ULONG NumberOfMapRegisters,
                          IN PDRIVER_CONTROL ExecutionRoutine)
{
    PADAPTER_OBJECT MasterAdapter;
    ULONG Index = MAXULONG;
    ULONG Result;
    KIRQL OldIrql;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    /*
     * A request for more map registers than one transfer may use is refused
     * whether or not the channel is free: IoFreeAdapterChannel starts the
     * requests queued on the channel without checking them again.
     */
    if ((NumberOfMapRegisters) && (AdapterObject->NeedsMapRegisters) &&
        (NumberOfMapRegisters > AdapterObject->MapRegistersPerChannel))
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Set up the wait context block in case we can't run right away. */
    WaitContextBlock->DeviceRoutine = ExecutionRoutine;
    WaitContextBlock->NumberOfMapRegisters = NumberOfMapRegisters;

    /* Returns true if queued, else returns false and sets the queue to busy */
    if (KeInsertDeviceQueue(&AdapterObject->ChannelWaitQueue,
                            &WaitContextBlock->WaitQueueEntry))
    {
        return STATUS_SUCCESS;
    }

    MasterAdapter = AdapterObject->MasterAdapter;

    AdapterObject->NumberOfMapRegisters = NumberOfMapRegisters;
    AdapterObject->CurrentWcb = WaitContextBlock;

    if ((NumberOfMapRegisters) && (AdapterObject->NeedsMapRegisters))
    {
        /*
         * Get the map registers. This is partly complicated by the fact
         * that new map registers can only be allocated at PASSIVE_LEVEL
         * and we're currently at DISPATCH_LEVEL. The following code has
         * two code paths:
         *
         * - If there is no adapter queued for map register allocation,
         *   try to see if enough contiguous map registers are present.
         *   In case they're we can just get them and proceed further.
         *
         * - If some adapter is already present in the queue we must
         *   respect the order of adapters asking for map registers and
         *   so the fast case described above can't take place.
         *   This case is also entered if not enough coniguous map
         *   registers are present.
         *
         *   A work queue item is allocated and queued, the adapter is
         *   also queued into the master adapter queue. The worker
         *   routine does the job of allocating the map registers at
         *   PASSIVE_LEVEL and calling the ExecutionRoutine.
         */

        KeAcquireSpinLock(&MasterAdapter->SpinLock, &OldIrql);

        if (IsListEmpty(&MasterAdapter->AdapterQueue))
        {
            Index = RtlFindClearBitsAndSet(MasterAdapter->MapRegisters, NumberOfMapRegisters, 0);
            if (Index != MAXULONG)
            {
                AdapterObject->MapRegisterBase = MasterAdapter->MapRegisterBase + Index;
                if (!AdapterObject->ScatterGather)
                {
                    AdapterObject->MapRegisterBase = (PROS_MAP_REGISTER_ENTRY)((ULONG_PTR)AdapterObject->MapRegisterBase | MAP_BASE_SW_SG);
                }
            }
        }

        if (Index == MAXULONG)
        {
            InsertTailList(&MasterAdapter->AdapterQueue, &AdapterObject->AdapterQueue);
            HalpQueueGrowMapBuffers(AdapterObject, NumberOfMapRegisters);

            KeReleaseSpinLock(&MasterAdapter->SpinLock, OldIrql);

            return STATUS_SUCCESS;
        }

        KeReleaseSpinLock(&MasterAdapter->SpinLock, OldIrql);
    }
    else
    {
        AdapterObject->MapRegisterBase = NULL;
        AdapterObject->NumberOfMapRegisters = 0;
    }

    AdapterObject->CurrentWcb = WaitContextBlock;

    if (AdapterObject->MapRegisterBase != NULL)
    {
        /*
         * Software scatter/gather grants carry MAP_BASE_SW_SG in the low
         * bits of the pointer, so the entry has to be reached through the
         * masked pointer.  Skipping them let such a grant start with
         * whatever the previous owner of that entry had left in Counter,
         * and a left-over MAXULONG (the "whole buffer was bounced" marker)
         * is then taken by IoMapTransfer as a map register *index*: it
         * reads a physical address from far outside the table and programs
         * the device with it.
         */
        ((PROS_MAP_REGISTER_ENTRY)((ULONG_PTR)AdapterObject->MapRegisterBase &
                                   ~MAP_BASE_SW_SG))->Counter = 0;
    }

    Result = ExecutionRoutine(WaitContextBlock->DeviceObject,
                              WaitContextBlock->CurrentIrp,
                              AdapterObject->MapRegisterBase,
                              WaitContextBlock->DeviceContext);

    /*
     * Possible return values:
     *
     * - KeepObject
     *   Don't free any resources, the ADAPTER_OBJECT is still in use and
     *   the caller will call IoFreeAdapterChannel later.
     *
     * - DeallocateObject
     *   Deallocate the map registers and release the ADAPTER_OBJECT, so
     *   someone else can use it.
     *
     * - DeallocateObjectKeepRegisters
     *   Release the ADAPTER_OBJECT, but hang on to the map registers. The
     *   client will later call IoFreeMapRegisters.
     *
     * NOTE:
     * IoFreeAdapterChannel runs the queue, so it must be called unless
     * the adapter object is not to be freed.
     */
    if (Result == DeallocateObject)
    {
        IoFreeAdapterChannel(AdapterObject);
    }
    else if (Result == DeallocateObjectKeepRegisters)
    {
        AdapterObject->NumberOfMapRegisters = 0;
        IoFreeAdapterChannel(AdapterObject);
    }

    return STATUS_SUCCESS;
}

/**
 * @name IoFreeAdapterChannel
 *
 * Free DMA resources allocated by IoAllocateAdapterChannel.
 *
 * @param AdapterObject
 *        Adapter object with resources to free.
 *
 * @remarks
 *    This function releases map registers registers assigned to the DMA
 *    adapter. After releasing the adapter, it checks the adapter's queue
 *    and runs each queued device object in series until the queue is
 *    empty. This is the only way the device queue is emptied.
 *
 * @see IoAllocateAdapterChannel
 *
 * @implemented
 */
VOID
NTAPI
IoFreeAdapterChannel(IN PADAPTER_OBJECT AdapterObject)
{
    PADAPTER_OBJECT MasterAdapter;
    PKDEVICE_QUEUE_ENTRY DeviceQueueEntry;
    PWAIT_CONTEXT_BLOCK WaitContextBlock;
    ULONG Index = MAXULONG;
    ULONG Result;
    KIRQL OldIrql;

    MasterAdapter = AdapterObject->MasterAdapter;

    for (;;)
    {
        /*
         * To keep map registers, call here with AdapterObject->
         * NumberOfMapRegisters set to zero. This trick is used in
         * HalAllocateAdapterChannel for example.
         */
        if (AdapterObject->NumberOfMapRegisters)
        {
            IoFreeMapRegisters(AdapterObject,
                               AdapterObject->MapRegisterBase,
                               AdapterObject->NumberOfMapRegisters);
        }

        DeviceQueueEntry = KeRemoveDeviceQueue(&AdapterObject->ChannelWaitQueue);
        if (!DeviceQueueEntry) break;

        WaitContextBlock = CONTAINING_RECORD(DeviceQueueEntry,
                                             WAIT_CONTEXT_BLOCK,
                                             WaitQueueEntry);

        AdapterObject->CurrentWcb = WaitContextBlock;
        AdapterObject->NumberOfMapRegisters = WaitContextBlock->NumberOfMapRegisters;

        /* Each dequeued request needs its own grant: a stale Index from the
         * previous round, with the master queue busy, handed this request the
         * previous one's (already freed) map registers without reserving them. */
        Index = MAXULONG;

        /*
         * Only an adapter that needs map registers takes any: the same rule
         * HalAllocateAdapterChannel applies to a request it starts at once.
         * A bus master that reaches all memory (64-bit scatter/gather) may
         * map BYTES_TO_PAGES(MaximumLength) + 1 pages per transfer, more than
         * a contiguous run of the pool ever holds (16, one 64 KB block).
         * Its request queued on the busy channel went to the master queue
         * for 31 registers instead, no growth could serve it, the pool grew
         * until the map register table was full, and storahci's DMA never
         * started again.
         */
        if ((WaitContextBlock->NumberOfMapRegisters) && (AdapterObject->NeedsMapRegisters))
        {
            ASSERT(MasterAdapter != NULL);
            ASSERT(WaitContextBlock->NumberOfMapRegisters <= AdapterObject->MapRegistersPerChannel);

            KeAcquireSpinLock(&MasterAdapter->SpinLock, &OldIrql);

            if (IsListEmpty(&MasterAdapter->AdapterQueue))
            {
                Index = RtlFindClearBitsAndSet(MasterAdapter->MapRegisters,
                                               WaitContextBlock->NumberOfMapRegisters,
                                               0);
                if (Index != MAXULONG)
                {
                    AdapterObject->MapRegisterBase = MasterAdapter->MapRegisterBase + Index;
                    if (!AdapterObject->ScatterGather)
                    {
                        AdapterObject->MapRegisterBase =(PROS_MAP_REGISTER_ENTRY)((ULONG_PTR)AdapterObject->MapRegisterBase | MAP_BASE_SW_SG);
                    }
                }
            }

            if (Index == MAXULONG)
            {
                /* As in HalAllocateAdapterChannel: without a growth this
                 * request waited until some other adapter happened to free
                 * map registers, and with every holder keeping its own
                 * (scatter/gather transfers in flight) that was never. */
                InsertTailList(&MasterAdapter->AdapterQueue, &AdapterObject->AdapterQueue);
                HalpQueueGrowMapBuffers(AdapterObject, WaitContextBlock->NumberOfMapRegisters);
                KeReleaseSpinLock(&MasterAdapter->SpinLock, OldIrql);
                break;
            }

            KeReleaseSpinLock(&MasterAdapter->SpinLock, OldIrql);
        }
        else
        {
            AdapterObject->MapRegisterBase = NULL;
            AdapterObject->NumberOfMapRegisters = 0;
        }

        /*
         * Reset the progress counter, the way HalAllocateAdapterChannel and
         * IoFreeMapRegisters do on the grants they hand out.  Leaving it
         * alone here let a transfer dispatched off the channel queue start
         * with whatever the previous owner of that entry had left behind, so
         * its first IoMapTransfer round would index the map registers from
         * that stale offset - outside the range it was actually given.
         */
        if (AdapterObject->MapRegisterBase != NULL)
        {
            /*
             * Software scatter/gather grants carry MAP_BASE_SW_SG in the low
             * bits of the pointer, so the entry has to be reached through the
             * masked pointer.  Skipping them let such a grant start with
             * whatever the previous owner of that entry had left in Counter,
             * and a left-over MAXULONG (the "whole buffer was bounced" marker)
             * is then taken by IoMapTransfer as a map register *index*: it
             * reads a physical address from far outside the table and programs
             * the device with it.
             */
            ((PROS_MAP_REGISTER_ENTRY)((ULONG_PTR)AdapterObject->MapRegisterBase &
                                       ~MAP_BASE_SW_SG))->Counter = 0;
        }

        /* Call the adapter control routine. */
        Result = ((PDRIVER_CONTROL)WaitContextBlock->DeviceRoutine)(WaitContextBlock->DeviceObject,
                                                                    WaitContextBlock->CurrentIrp,
                                                                    AdapterObject->MapRegisterBase,
                                                                    WaitContextBlock->DeviceContext);
        switch (Result)
        {
            case KeepObject:
                /*
                 * We're done until the caller manually calls IoFreeAdapterChannel
                 * or IoFreeMapRegisters.
                 */
                return;

            case DeallocateObjectKeepRegisters:
                /*
                 * Hide the map registers so they aren't deallocated next time
                 * around.
                 */
                AdapterObject->NumberOfMapRegisters = 0;
                break;

            default:
                break;
        }
    }
}

/**
 * @name IoFreeMapRegisters
 *
 * Free map registers reserved by the system for a DMA.
 *
 * @param AdapterObject
 *        DMA adapter to free map registers on.
 * @param MapRegisterBase
 *        Handle to map registers to free.
 * @param NumberOfRegisters
 *        Number of map registers to be freed.
 *
 * @implemented
 */
VOID
NTAPI
IoFreeMapRegisters(IN PADAPTER_OBJECT AdapterObject,
                   IN PVOID MapRegisterBase,
                   IN ULONG NumberOfMapRegisters)
{
    PADAPTER_OBJECT MasterAdapter = AdapterObject->MasterAdapter;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    if (!(MasterAdapter) || !(MapRegisterBase)) return;

    HalpFreeMapRegisters(MasterAdapter, MapRegisterBase, NumberOfMapRegisters);
}

/*
 * Free map registers (none if NumberOfMapRegisters is 0) and start the
 * adapters waiting on the master queue that the pool can now serve.
 */
static
VOID
HalpFreeMapRegisters(IN PADAPTER_OBJECT MasterAdapter,
                     IN PVOID MapRegisterBase,
                     IN ULONG NumberOfMapRegisters)
{
    PADAPTER_OBJECT AdapterObject;
    PLIST_ENTRY ListEntry;
    KIRQL OldIrql;
    ULONG Index;
    ULONG Result;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    KeAcquireSpinLock(&MasterAdapter->SpinLock, &OldIrql);

    if (NumberOfMapRegisters != 0)
    {
        PROS_MAP_REGISTER_ENTRY RealMapRegisterBase;

        RealMapRegisterBase = (PROS_MAP_REGISTER_ENTRY)((ULONG_PTR)MapRegisterBase & ~MAP_BASE_SW_SG);
        RtlClearBits(MasterAdapter->MapRegisters,
                     (ULONG)(RealMapRegisterBase - MasterAdapter->MapRegisterBase),
                     NumberOfMapRegisters);
    }

    /*
     * Now that we freed few map registers it's time to look at the master
     * adapter queue and see if there is someone waiting for map registers.
     */
    while (!IsListEmpty(&MasterAdapter->AdapterQueue))
    {
        ListEntry = RemoveHeadList(&MasterAdapter->AdapterQueue);
        AdapterObject = CONTAINING_RECORD(ListEntry, struct _ADAPTER_OBJECT, AdapterQueue);

        if (AdapterObject->NumberOfMapRegisters == 0)
        {
            /*
             * Nothing to reserve.  RtlFindClearBitsAndSet() answers a request
             * for zero bits with index 0 without setting anything, so going
             * through the code below would hand this adapter a base pointing
             * at map register 0 - which belongs to whichever transfer holds
             * it right now - and then zero that transfer's progress counter,
             * making its next IoMapTransfer round hand the device a bounce
             * page that is already in use by someone else.
             */
            KeReleaseSpinLock(&MasterAdapter->SpinLock, OldIrql);
            AdapterObject->MapRegisterBase = NULL;
        }
        else
        {
            Index = RtlFindClearBitsAndSet(MasterAdapter->MapRegisters,
                                           AdapterObject->NumberOfMapRegisters,
                                           0);
            if (Index == MAXULONG)
            {
                InsertHeadList(&MasterAdapter->AdapterQueue, ListEntry);
                break;
            }

            KeReleaseSpinLock(&MasterAdapter->SpinLock, OldIrql);

            AdapterObject->MapRegisterBase = MasterAdapter->MapRegisterBase + Index;

            /* A fresh grant starts with no transfer progress on record, for
             * software scatter/gather just as much as for the hardware kind
             * (see HalAllocateAdapterChannel). */
            MasterAdapter->MapRegisterBase[Index].Counter = 0;

            if (!AdapterObject->ScatterGather)
            {
                AdapterObject->MapRegisterBase =
                    (PROS_MAP_REGISTER_ENTRY)((ULONG_PTR)AdapterObject->MapRegisterBase | MAP_BASE_SW_SG);
            }
        }

        Result = ((PDRIVER_CONTROL)AdapterObject->CurrentWcb->DeviceRoutine)(AdapterObject->CurrentWcb->DeviceObject,
                                                                             AdapterObject->CurrentWcb->CurrentIrp,
                                                                             AdapterObject->MapRegisterBase,
                                                                             AdapterObject->CurrentWcb->DeviceContext);
        switch (Result)
        {
            case DeallocateObjectKeepRegisters:
                AdapterObject->NumberOfMapRegisters = 0;
                /* fall through */

            case DeallocateObject:
                /*
                 * IoFreeAdapterChannel frees AdapterObject->NumberOfMapRegisters
                 * itself.  Clearing them here as well freed the grant twice: a
                 * second RtlClearBits after another adapter had been given the
                 * same bits left two transfers sharing the bounce pages.
                 */
                IoFreeAdapterChannel(AdapterObject);
                break;

            default:
                break;
        }

        KeAcquireSpinLock(&MasterAdapter->SpinLock, &OldIrql);
    }

    KeReleaseSpinLock(&MasterAdapter->SpinLock, OldIrql);
}

/**
 * @name HalpMapTransferChunkLength
 *
 * Length of the run starting at CurrentVa that IoMapTransfer maps in one call.
 *
 * @remarks
 *    IoMapTransfer walks a buffer in physically contiguous runs and decides
 *    per run whether that run has to be bounced through the map registers.
 *    IoFlushAdapterBuffers has to copy the bounced runs back and therefore has
 *    to split the buffer exactly the same way, so both use this helper.
 */
static
ULONG
NTAPI
HalpMapTransferChunkLength(IN PMDL Mdl,
                           IN PVOID CurrentVa,
                           IN ULONG Length)
{
    PPFN_NUMBER MdlPagesPtr;
    PFN_NUMBER MdlPage1, MdlPage2;
    ULONG TransferLength;

    MdlPagesPtr = MmGetMdlPfnArray(Mdl);
    MdlPagesPtr += ((ULONG_PTR)CurrentVa - (ULONG_PTR)Mdl->StartVa) >> PAGE_SHIFT;

    TransferLength = PAGE_SIZE - BYTE_OFFSET(CurrentVa);

    /*
     * We can only transfer pages that are physically contiguous and that don't
     * cross the 64Kb boundary (this limitation applies only for ISA
     * controllers).
     */
    while (TransferLength < Length)
    {
        MdlPage1 = *MdlPagesPtr;
        MdlPage2 = *(MdlPagesPtr + 1);
        if (MdlPage1 + 1 != MdlPage2) break;
        if (!HalpEisaDma && ((MdlPage1 ^ MdlPage2) & ~0xF)) break;
        TransferLength += PAGE_SIZE;
        MdlPagesPtr++;
    }

    if (TransferLength > Length) TransferLength = Length;

    return TransferLength;
}

/**
 * @name HalpRemainingMapRegisters
 *
 * Map registers still usable from MapRegister onwards.
 *
 * @remarks
 *    A transfer may only use the registers it was granted by
 *    HalAllocateAdapterChannel, and no code path may ever touch an entry
 *    outside the master adapter's table.  Both limits are enforced here so
 *    IoMapTransfer and IoFlushAdapterBuffers agree on them.
 */
static
ULONG
NTAPI
HalpRemainingMapRegisters(IN PADAPTER_OBJECT AdapterObject,
                          IN PROS_MAP_REGISTER_ENTRY RealMapRegisterBase,
                          IN ULONG MapRegister)
{
    PADAPTER_OBJECT MasterAdapter = AdapterObject->MasterAdapter;
    ULONG Limit = MAXULONG;
    ULONG Offset;

    /*
     * Bound by the grant, when one is on record -- but only for a slave
     * adapter, which owns one channel and so one grant at a time.  A bus
     * master can hold several HalAllocateAdapterChannel grants at once
     * (usbport keeps one per outstanding transfer on a single adapter), and
     * AdapterObject->NumberOfMapRegisters is whichever was granted last: a
     * 16-register transfer flushed after a 1-register one was granted was cut
     * off after one page, leaving the rest of its data in the map buffers.
     * The master table bound below still keeps every access in range.
     */
    if (!AdapterObject->MasterDevice && AdapterObject->NumberOfMapRegisters != 0)
    {
        if (MapRegister >= AdapterObject->NumberOfMapRegisters) return 0;
        Limit = AdapterObject->NumberOfMapRegisters - MapRegister;
    }

    /* Bound by the master adapter's table in any case. */
    if ((MasterAdapter) && (MasterAdapter->MapRegisterBase))
    {
        Offset = (ULONG)(RealMapRegisterBase - MasterAdapter->MapRegisterBase);
        if (Offset >= MAX_MAP_REGISTERS) return 0;
        if (MapRegister >= (MAX_MAP_REGISTERS - Offset)) return 0;
        if (Limit > (MAX_MAP_REGISTERS - Offset - MapRegister))
        {
            Limit = MAX_MAP_REGISTERS - Offset - MapRegister;
        }
    }

    return Limit;
}

/**
 * @name HalpMdlPhysicalAddress
 *
 * Physical address that CurrentVa maps to inside Mdl.
 */
static
PHYSICAL_ADDRESS
NTAPI
HalpMdlPhysicalAddress(IN PMDL Mdl,
                       IN PVOID CurrentVa)
{
    PPFN_NUMBER MdlPagesPtr;
    PHYSICAL_ADDRESS PhysicalAddress;

    MdlPagesPtr = MmGetMdlPfnArray(Mdl);
    MdlPagesPtr += ((ULONG_PTR)CurrentVa - (ULONG_PTR)Mdl->StartVa) >> PAGE_SHIFT;

    PhysicalAddress.QuadPart = (ULONGLONG)*MdlPagesPtr << PAGE_SHIFT;
    PhysicalAddress.QuadPart += BYTE_OFFSET(CurrentVa);

    return PhysicalAddress;
}

/**
 * @name HalpCopyBufferMap
 *
 * Helper function for copying data from/to map register buffers.
 *
 * @see IoFlushAdapterBuffers, IoMapTransfer
 */
VOID
NTAPI
HalpCopyBufferMap(IN PMDL Mdl,
                  IN PROS_MAP_REGISTER_ENTRY MapRegisterBase,
                  IN PVOID CurrentVa,
                  IN ULONG Length,
                  IN BOOLEAN WriteToDevice)
{
    ULONG CurrentLength;
    ULONG_PTR CurrentAddress;
    ULONG ByteOffset;
    PVOID VirtualAddress;

    VirtualAddress = MmGetSystemAddressForMdlSafe(Mdl, HighPagePriority);
    if (!VirtualAddress)
    {
        /*
         * NOTE: On real NT a mechanism with reserved pages is implemented
         * to handle this case in a slow, but graceful non-fatal way.
         */
         KeBugCheckEx(HAL_MEMORY_ALLOCATION, PAGE_SIZE, 0, (ULONG_PTR)__FILE__, 0);
    }

    CurrentAddress = (ULONG_PTR)VirtualAddress +
                     (ULONG_PTR)CurrentVa -
                     (ULONG_PTR)MmGetMdlVirtualAddress(Mdl);

    while (Length > 0)
    {
        ByteOffset = BYTE_OFFSET(CurrentAddress);
        CurrentLength = PAGE_SIZE - ByteOffset;
        if (CurrentLength > Length) CurrentLength = Length;

        if (WriteToDevice)
        {
            RtlCopyMemory((PVOID)((ULONG_PTR)MapRegisterBase->VirtualAddress + ByteOffset),
                          (PVOID)CurrentAddress,
                          CurrentLength);
        }
        else
        {
            RtlCopyMemory((PVOID)CurrentAddress,
                          (PVOID)((ULONG_PTR)MapRegisterBase->VirtualAddress + ByteOffset),
                          CurrentLength);
        }

        Length -= CurrentLength;
        CurrentAddress += CurrentLength;
        MapRegisterBase++;
    }
}

/**
 * @name IoFlushAdapterBuffers
 *
 * Flush any data remaining in the DMA controller's memory into the host
 * memory.
 *
 * @param AdapterObject
 *        The adapter object to flush.
 * @param Mdl
 *        Original MDL to flush data into.
 * @param MapRegisterBase
 *        Map register base that was just used by IoMapTransfer, etc.
 * @param CurrentVa
 *        Offset into Mdl to be flushed into, same as was passed to
 *        IoMapTransfer.
 * @param Length
 *        Length of the buffer to be flushed into.
 * @param WriteToDevice
 *        TRUE if it's a write, FALSE if it's a read.
 *
 * @return TRUE in all cases.
 *
 * @remarks
 *    This copies data from the map register-backed buffer to the user's
 *    target buffer. Data are not in the user buffer until this function
 *    is called.
 *    For slave DMA transfers the controller channel is masked effectively
 *    stopping the current transfer.
 *
 * @unimplemented.
 */
BOOLEAN
NTAPI
IoFlushAdapterBuffers(IN PADAPTER_OBJECT AdapterObject,
                      IN PMDL Mdl,
                      IN PVOID MapRegisterBase,
                      IN PVOID CurrentVa,
                      IN ULONG Length,
                      IN BOOLEAN WriteToDevice)
{
    BOOLEAN SlaveDma = FALSE;
    PROS_MAP_REGISTER_ENTRY RealMapRegisterBase;
    PHYSICAL_ADDRESS HighestAcceptableAddress;
    PHYSICAL_ADDRESS PhysicalAddress;

    /* Sanity checks */
    ASSERT_IRQL_LESS_OR_EQUAL(DISPATCH_LEVEL);
    ASSERT(AdapterObject);

    if (!AdapterObject->MasterDevice)
    {
        /* Mask out (disable) the DMA channel. */
        if (AdapterObject->AdapterNumber == 1)
        {
            PDMA1_CONTROL DmaControl1 = AdapterObject->AdapterBaseVa;
            WRITE_PORT_UCHAR(&DmaControl1->SingleMask,
                             AdapterObject->ChannelNumber | DMA_SETMASK);
        }
        else
        {
            PDMA2_CONTROL DmaControl2 = AdapterObject->AdapterBaseVa;
            WRITE_PORT_UCHAR(&DmaControl2->SingleMask,
                             AdapterObject->ChannelNumber | DMA_SETMASK);
        }
        SlaveDma = TRUE;
    }

    /* This can happen if the device supports hardware scatter/gather. */
    if (MapRegisterBase == NULL) return TRUE;

    RealMapRegisterBase = (PROS_MAP_REGISTER_ENTRY)((ULONG_PTR)MapRegisterBase & ~MAP_BASE_SW_SG);

    if (!WriteToDevice)
    {
        if ((ULONG_PTR)MapRegisterBase & MAP_BASE_SW_SG)
        {
            if (RealMapRegisterBase->Counter != MAXULONG)
            {
                if ((SlaveDma) && !(AdapterObject->IgnoreCount))
                {
                    Length -= HalReadDmaCounter(AdapterObject);
                }
            }
            HalpCopyBufferMap(Mdl,
                              RealMapRegisterBase,
                              CurrentVa,
                              Length,
                              FALSE);
        }
        else
        {
            ULONG_PTR ChunkVa = (ULONG_PTR)CurrentVa;
            ULONG Remaining = Length;
            ULONG MapRegister = 0;

            /*
             * IoMapTransfer decides for every physically contiguous run of the
             * buffer, on its own, whether that run had to be bounced through
             * the map registers, so the copy back has to be split the same way.
             *
             * Deciding once from the physical address of the *first* page --
             * as this used to do -- silently loses every bounced run of a
             * buffer whose first page happens to sit below the device's
             * addressing limit: the device's data stays in the map buffers and
             * the caller's pages keep whatever they held before, which is
             * zeroes for a fresh page and the previous owner's bytes for a
             * recycled one.  A 32-bit busmaster on a machine with memory above
             * 4 GB hits that on any buffer that straddles the limit.
             */
            HighestAcceptableAddress = HalpGetAdapterMaximumPhysicalAddress(AdapterObject);

            while (Remaining > 0)
            {
                ULONG ChunkLength;
                ULONG MapRegistersLeft;

                ChunkLength = HalpMapTransferChunkLength(Mdl,
                                                         (PVOID)ChunkVa,
                                                         Remaining);

                /*
                 * Split exactly the way IoMapTransfer did, and never let
                 * HalpCopyBufferMap walk out of the master table: it
                 * dereferences MapRegisterBase[i].VirtualAddress for every
                 * page it copies, so an index past the end would write
                 * through a pointer read out of unrelated nonpaged pool.
                 */
                MapRegistersLeft = HalpRemainingMapRegisters(AdapterObject,
                                                             RealMapRegisterBase,
                                                             MapRegister);
                if (MapRegistersLeft == 0)
                {
                    DPRINT1("IoFlushAdapterBuffers: ran out of map registers after %lu register(s), "
                            "0x%lx byte(s) not copied back\n", MapRegister, Remaining);
                    ASSERT(FALSE);
                    break;
                }

                if (BYTES_TO_PAGES(BYTE_OFFSET(ChunkVa) + ChunkLength) > MapRegistersLeft)
                {
                    ChunkLength = (MapRegistersLeft << PAGE_SHIFT) - BYTE_OFFSET(ChunkVa);
                }

                PhysicalAddress = HalpMdlPhysicalAddress(Mdl, (PVOID)ChunkVa);

                if ((PhysicalAddress.QuadPart + ChunkLength) >
                    HighestAcceptableAddress.QuadPart)
                {
                    HalpCopyBufferMap(Mdl,
                                      RealMapRegisterBase + MapRegister,
                                      (PVOID)ChunkVa,
                                      ChunkLength,
                                      FALSE);
                }

                /* Mirrors the map register accounting IoMapTransfer keeps in
                 * RealMapRegisterBase->Counter. */
                MapRegister += BYTES_TO_PAGES(BYTE_OFFSET(ChunkVa) + ChunkLength);
                ChunkVa += ChunkLength;
                Remaining -= ChunkLength;
            }
        }
    }

    RealMapRegisterBase->Counter = 0;

    return TRUE;
}

/**
 * @name IoMapTransfer
 *
 * Map a DMA for transfer and do the DMA if it's a slave.
 *
 * @param AdapterObject
 *        Adapter object to do the DMA on. Bus-master may pass NULL.
 * @param Mdl
 *        Locked-down user buffer to DMA in to or out of.
 * @param MapRegisterBase
 *        Handle to map registers to use for this dma.
 * @param CurrentVa
 *        Index into Mdl to transfer into/out of.
 * @param Length
 *        Length of transfer. Number of bytes actually transferred on
 *        output.
 * @param WriteToDevice
 *        TRUE if it's an output DMA, FALSE otherwise.
 *
 * @return
 *    A logical address that can be used to program a DMA controller, it's
 *    not meaningful for slave DMA device.
 *
 * @remarks
 *    This function does a copyover to contiguous memory <16MB represented
 *    by the map registers if needed. If the buffer described by MDL can be
 *    used as is no copyover is done.
 *    If it's a slave transfer, this function actually performs it.
 *
 * @implemented
 */
PHYSICAL_ADDRESS
NTAPI
IoMapTransfer(IN PADAPTER_OBJECT AdapterObject,
              IN PMDL Mdl,
              IN PVOID MapRegisterBase,
              IN PVOID CurrentVa,
              IN OUT PULONG Length,
              IN BOOLEAN WriteToDevice)
{
    PPFN_NUMBER MdlPagesPtr;
    PFN_NUMBER MdlPage1, MdlPage2;
    ULONG ByteOffset;
    ULONG TransferOffset;
    ULONG TransferLength;
    BOOLEAN UseMapRegisters;
    PROS_MAP_REGISTER_ENTRY RealMapRegisterBase;
    PHYSICAL_ADDRESS PhysicalAddress;
    PHYSICAL_ADDRESS HighestAcceptableAddress;
    ULONG Counter;
    DMA_MODE AdapterMode;
    KIRQL OldIrql;

    /*
     * Precalculate some values that are used in all cases.
     *
     * ByteOffset is offset inside the page at which the transfer starts.
     * MdlPagesPtr is pointer inside the MDL page chain at the page where the
     *             transfer start.
     * PhysicalAddress is physical address corresponding to the transfer
     *                 start page and offset.
     * TransferLength is the initial length of the transfer, which is reminder
     *                of the first page. The actual value is calculated below.
     *
     * Note that all the variables can change during the processing which
     * takes place below. These are just initial values.
     */
    ByteOffset = BYTE_OFFSET(CurrentVa);

    MdlPagesPtr = MmGetMdlPfnArray(Mdl);
    MdlPagesPtr += ((ULONG_PTR)CurrentVa - (ULONG_PTR)Mdl->StartVa) >> PAGE_SHIFT;

    PhysicalAddress.QuadPart = *MdlPagesPtr << PAGE_SHIFT;
    PhysicalAddress.QuadPart += ByteOffset;

    TransferLength = PAGE_SIZE - ByteOffset;

    /*
     * Special case for bus master adapters with S/G support. We can directly
     * use the buffer specified by the MDL, so not much work has to be done.
     *
     * Just return the passed VA's corresponding physical address and update
     * length to the number of physically contiguous bytes found. Also
     * pages crossing the 4Gb boundary aren't considered physically contiguous.
     */
    if (MapRegisterBase == NULL)
    {
        while (TransferLength < *Length)
        {
            MdlPage1 = *MdlPagesPtr;
            MdlPage2 = *(MdlPagesPtr + 1);
            if (MdlPage1 + 1 != MdlPage2) break;
            if ((MdlPage1 ^ MdlPage2) & ~0xFFFFF) break;
            TransferLength += PAGE_SIZE;
            MdlPagesPtr++;
        }

        if (TransferLength < *Length) *Length = TransferLength;

        return PhysicalAddress;
    }

    /*
     * The code below applies to slave DMA adapters and bus master adapters
     * without hardward S/G support.
     */
    RealMapRegisterBase = (PROS_MAP_REGISTER_ENTRY)((ULONG_PTR)MapRegisterBase & ~MAP_BASE_SW_SG);

    /* Size of the run we can map in one go (see the helper). */
    TransferLength = HalpMapTransferChunkLength(Mdl, CurrentVa, *Length);

    /*
     * If we're about to simulate software S/G and not all the pages are
     * physically contiguous then we must use the map registers to store
     * the data and allow the whole transfer to proceed at once.
     */
    if (((ULONG_PTR)MapRegisterBase & MAP_BASE_SW_SG) && (TransferLength < *Length))
    {
        UseMapRegisters = TRUE;
        PhysicalAddress = RealMapRegisterBase->PhysicalAddress;
        PhysicalAddress.QuadPart += ByteOffset;
        TransferLength = *Length;
        RealMapRegisterBase->Counter = MAXULONG;
        Counter = 0;
    }
    else
    {
        /*
         * This is ordinary DMA transfer, so just update the progress
         * counters. These are used by IoFlushAdapterBuffers to track
         * the transfer progress.
         */
        ULONG MapRegistersLeft;

        UseMapRegisters = FALSE;
        Counter = RealMapRegisterBase->Counter;

        /*
         * This run may only be described by map registers this transfer owns.
         * Without this clamp a caller that asks to map more than it reserved
         * makes the code below index RealMapRegisterBase[] past the end of
         * its grant - and, for a grant near the end of the master table, past
         * the end of the table itself, so HalpCopyBufferMap would then write
         * through a VirtualAddress read out of unrelated nonpaged pool.
         *
         * IoMapTransfer is allowed to map less than it was asked for and
         * reports what it mapped in *Length, so simply shorten the run and
         * let the caller come back for the rest.
         *
         * Software S/G keeps a MAXULONG marker in Counter instead of a
         * register index and always uses register 0, so it is left alone.
         */
        if (!((ULONG_PTR)MapRegisterBase & MAP_BASE_SW_SG))
        {
            MapRegistersLeft = HalpRemainingMapRegisters(AdapterObject,
                                                         RealMapRegisterBase,
                                                         Counter);
            if (MapRegistersLeft == 0)
            {
                DPRINT1("IoMapTransfer: no map register left (Counter %lu, granted %lu) - "
                        "the caller asked to map more than it reserved\n",
                        Counter, AdapterObject->NumberOfMapRegisters);
                ASSERT(FALSE);
                *Length = 0;
                PhysicalAddress.QuadPart = 0;
                return PhysicalAddress;
            }

            if (BYTES_TO_PAGES(ByteOffset + TransferLength) > MapRegistersLeft)
            {
                TransferLength = (MapRegistersLeft << PAGE_SHIFT) - ByteOffset;
            }
        }

        RealMapRegisterBase->Counter += BYTES_TO_PAGES(ByteOffset + TransferLength);

        /*
         * Check if the buffer doesn't exceed the highest physical address
         * limit of the device. In that case we must use the map registers to
         * store the data.
         */
        HighestAcceptableAddress = HalpGetAdapterMaximumPhysicalAddress(AdapterObject);
        if ((PhysicalAddress.QuadPart + TransferLength) > HighestAcceptableAddress.QuadPart)
        {
            UseMapRegisters = TRUE;

            /*
             * The clamp above guarantees this entry, and every entry
             * HalpCopyBufferMap walks from it, is inside both the grant and
             * the master table.  An uninitialised entry would mean the
             * bitmap handed out a slot that was never backed by a buffer.
             */
            if (!((ULONG_PTR)MapRegisterBase & MAP_BASE_SW_SG) &&
                (RealMapRegisterBase[Counter].VirtualAddress == NULL))
            {
                DPRINT1("IoMapTransfer: map register %lu of the grant at %p has no buffer\n",
                        Counter, RealMapRegisterBase);
                ASSERT(FALSE);
                *Length = 0;
                PhysicalAddress.QuadPart = 0;
                return PhysicalAddress;
            }

            /*
             * Software scatter/gather always bounces through the first
             * register of the grant: that is the one HalpCopyBufferMap below
             * is handed (RealMapRegisterBase + Counter, with Counter zeroed
             * here), and the one the non-contiguous case above uses.  Select
             * it *before* the device address is taken, so the address handed
             * to the device names the buffer the data is actually copied into.
             * Taking it from RealMapRegisterBase[Counter] first, while Counter
             * still holds the accumulated page offset, points the device at a
             * different register - or, if Counter carried a stale MAXULONG,
             * at memory outside the map register table altogether.
             */
            if ((ULONG_PTR)MapRegisterBase & MAP_BASE_SW_SG)
            {
                RealMapRegisterBase->Counter = MAXULONG;
                Counter = 0;
            }

            PhysicalAddress = RealMapRegisterBase[Counter].PhysicalAddress;
            PhysicalAddress.QuadPart += ByteOffset;
        }
    }

    /*
     * If we decided to use the map registers (see above) and we're about
     * to transfer data to the device then copy the buffers into the map
     * register memory.
     */
    if ((UseMapRegisters) && (WriteToDevice))
    {
        HalpCopyBufferMap(Mdl,
                          RealMapRegisterBase + Counter,
                          CurrentVa,
                          TransferLength,
                          WriteToDevice);
    }

    /*
     * Return the length of transfer that actually takes place.
     */
    *Length = TransferLength;

    /*
     * If we're doing slave (system) DMA then program the (E)ISA controller
     * to actually start the transfer.
     */
    if ((AdapterObject) && !(AdapterObject->MasterDevice))
    {
        AdapterMode = AdapterObject->AdapterMode;

        if (WriteToDevice)
        {
            AdapterMode.TransferType = WRITE_TRANSFER;
        }
        else
        {
            AdapterMode.TransferType = READ_TRANSFER;
            if (AdapterObject->IgnoreCount)
            {
                RtlZeroMemory((PUCHAR)RealMapRegisterBase[Counter].VirtualAddress + ByteOffset,
                              TransferLength);
            }
        }

        TransferOffset = PhysicalAddress.LowPart & 0xFFFF;
        if (AdapterObject->Width16Bits)
        {
            TransferLength >>= 1;
            TransferOffset >>= 1;
        }

        KeAcquireSpinLock(&AdapterObject->MasterAdapter->SpinLock, &OldIrql);

        if (AdapterObject->AdapterNumber == 1)
        {
            PDMA1_CONTROL DmaControl1 = AdapterObject->AdapterBaseVa;

            /* Reset Register */
            WRITE_PORT_UCHAR(&DmaControl1->ClearBytePointer, 0);

            /* Set the Mode */
            WRITE_PORT_UCHAR(&DmaControl1->Mode, AdapterMode.Byte);

            /* Set the Offset Register */
            WRITE_PORT_UCHAR(&DmaControl1->DmaAddressCount[AdapterObject->ChannelNumber].DmaBaseAddress,
                             (UCHAR)(TransferOffset));
            WRITE_PORT_UCHAR(&DmaControl1->DmaAddressCount[AdapterObject->ChannelNumber].DmaBaseAddress,
                             (UCHAR)(TransferOffset >> 8));

            /* Set the Page Register */
            WRITE_PORT_UCHAR(AdapterObject->PagePort + FIELD_OFFSET(EISA_CONTROL, DmaController1Pages),
                             (UCHAR)(PhysicalAddress.LowPart >> 16));
            if (HalpEisaDma)
            {
                WRITE_PORT_UCHAR(AdapterObject->PagePort + FIELD_OFFSET(EISA_CONTROL, DmaController2Pages),
                                 0);
            }

            /* Set the Length */
            WRITE_PORT_UCHAR(&DmaControl1->DmaAddressCount[AdapterObject->ChannelNumber].DmaBaseCount,
                             (UCHAR)(TransferLength - 1));
            WRITE_PORT_UCHAR(&DmaControl1->DmaAddressCount[AdapterObject->ChannelNumber].DmaBaseCount,
                             (UCHAR)((TransferLength - 1) >> 8));

            /* Unmask the Channel */
            WRITE_PORT_UCHAR(&DmaControl1->SingleMask, AdapterObject->ChannelNumber | DMA_CLEARMASK);
        }
        else
        {
            PDMA2_CONTROL DmaControl2 = AdapterObject->AdapterBaseVa;

            /* Reset Register */
            WRITE_PORT_UCHAR(&DmaControl2->ClearBytePointer, 0);

            /* Set the Mode */
            WRITE_PORT_UCHAR(&DmaControl2->Mode, AdapterMode.Byte);

            /* Set the Offset Register */
            WRITE_PORT_UCHAR(&DmaControl2->DmaAddressCount[AdapterObject->ChannelNumber].DmaBaseAddress,
                             (UCHAR)(TransferOffset));
            WRITE_PORT_UCHAR(&DmaControl2->DmaAddressCount[AdapterObject->ChannelNumber].DmaBaseAddress,
                             (UCHAR)(TransferOffset >> 8));

            /* Set the Page Register */
            WRITE_PORT_UCHAR(AdapterObject->PagePort + FIELD_OFFSET(EISA_CONTROL, DmaController1Pages),
                             (UCHAR)(PhysicalAddress.u.LowPart >> 16));
            if (HalpEisaDma)
            {
                WRITE_PORT_UCHAR(AdapterObject->PagePort + FIELD_OFFSET(EISA_CONTROL, DmaController2Pages),
                                 0);
            }

            /* Set the Length */
            WRITE_PORT_UCHAR(&DmaControl2->DmaAddressCount[AdapterObject->ChannelNumber].DmaBaseCount,
                             (UCHAR)(TransferLength - 1));
            WRITE_PORT_UCHAR(&DmaControl2->DmaAddressCount[AdapterObject->ChannelNumber].DmaBaseCount,
                             (UCHAR)((TransferLength - 1) >> 8));

            /* Unmask the Channel */
            WRITE_PORT_UCHAR(&DmaControl2->SingleMask,
                             AdapterObject->ChannelNumber | DMA_CLEARMASK);
        }

        KeReleaseSpinLock(&AdapterObject->MasterAdapter->SpinLock, OldIrql);
    }

    /*
     * Return physical address of the buffer with data that is used for the
     * transfer. It can either point inside the Mdl that was passed by the
     * caller or into the map registers if the Mdl buffer can't be used
     * directly.
     */
     return PhysicalAddress;
}
#endif

/**
 * @name HalFlushCommonBuffer
 *
 * @implemented
 */
BOOLEAN
NTAPI
HalFlushCommonBuffer(IN PADAPTER_OBJECT AdapterObject,
                     IN ULONG Length,
                     IN PHYSICAL_ADDRESS LogicalAddress,
                     IN PVOID VirtualAddress)
{
    /* Function always returns true */
    return TRUE;
}

/*
 * @implemented
 */
PVOID
NTAPI
HalAllocateCrashDumpRegisters(IN PADAPTER_OBJECT AdapterObject,
                              IN OUT PULONG NumberOfMapRegisters)
{
    PADAPTER_OBJECT MasterAdapter = AdapterObject->MasterAdapter;
    ULONG MapRegisterNumber;

    /* Check if it needs map registers */
    if (AdapterObject->NeedsMapRegisters)
    {
        /* Check if we have enough */
        if (*NumberOfMapRegisters > AdapterObject->MapRegistersPerChannel)
        {
            /* We don't, fail */
            AdapterObject->NumberOfMapRegisters = 0;
            return NULL;
        }

        /* Try to find free map registers */
        MapRegisterNumber = RtlFindClearBitsAndSet(MasterAdapter->MapRegisters,
                                                   *NumberOfMapRegisters,
                                                   0);

        /* Check if nothing was found */
        if (MapRegisterNumber == MAXULONG)
        {
            /* No free registers found, so use the base registers */
            RtlSetBits(MasterAdapter->MapRegisters,
                       0,
                       *NumberOfMapRegisters);
            MapRegisterNumber = 0;
        }

        /* Calculate the new base */
        AdapterObject->MapRegisterBase =
            (PROS_MAP_REGISTER_ENTRY)(MasterAdapter->MapRegisterBase +
                                      MapRegisterNumber);

        /* Check if scatter gather isn't supported */
        if (!AdapterObject->ScatterGather)
        {
            /* Set the flag */
            AdapterObject->MapRegisterBase =
                (PROS_MAP_REGISTER_ENTRY)
                ((ULONG_PTR)AdapterObject->MapRegisterBase | MAP_BASE_SW_SG);
        }
    }
    else
    {
        AdapterObject->MapRegisterBase = NULL;
        AdapterObject->NumberOfMapRegisters = 0;
    }

    /* Return the base */
    return AdapterObject->MapRegisterBase;
}

/* EOF */
