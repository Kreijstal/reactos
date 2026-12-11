/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     The PCI bus: resources, configuration space, interrupt,
 *              DMA memory, registry parameters
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * What rtl_pci_probe() gets from the Linux PCI layer, the miniport gets
 * from NDIS: the memory BAR (rtlwifi's bar_id 2; the 8723BE's BAR 0 is I/O
 * ports and unused), configuration space through ndis.sys, a line or
 * message interrupt, and memory the device can reach.  The hardware layer
 * sees all of it as RTL8723BE_BUS.
 *
 * The interrupt does what rtl_pci's handler does first -- read and
 * acknowledge HISR/HISRE -- and leaves the rest to the chip worker, which
 * it wakes from the DPC: receive, transmit completion and C2H processing
 * all happen there (Rtl8723HwReceive/Rtl8723HwService).
 */

#include "rtl8723be.h"

#define NDEBUG
#include <debug.h>

/* ndis.sys exports NdisMGetBusData (60io.c) and reads the device's own
 * configuration space through its PDO's bus interface.  The e1000e compat
 * header maps the name onto HalGetBusDataByOffset on bus 0 slot 0 --
 * some other device entirely -- so call the real one (as ar9485 does). */
#ifdef NdisMGetBusData
#undef NdisMGetBusData
#endif
ULONG NTAPI
NdisMGetBusData(
    _In_ NDIS_HANDLE NdisMiniportHandle,
    _In_ ULONG WhichSpace,
    _In_ ULONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length);

#ifdef NdisMSetBusData
#undef NdisMSetBusData
#endif
ULONG NTAPI
NdisMSetBusData(
    _In_ NDIS_HANDLE NdisMiniportHandle,
    _In_ ULONG WhichSpace,
    _In_ ULONG Offset,
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length);

/* ndis.sys exports it (60adapter.c); the DDK header does not declare it. */
NDIS_STATUS NTAPI
NdisOpenConfigurationEx(
    _In_ PNDIS_CONFIGURATION_OBJECT ConfigObject,
    _Out_ PNDIS_HANDLE ConfigurationHandle);

/* ================================================================== *
 *  RTL8723BE_BUS
 * ================================================================== */

/*
 * The 8723BE's descriptors hold 32-bit addresses (rtl_pci_probe() sets a
 * 32-bit DMA mask for it), and ndis.sys's DMA adapter is a 64-bit one, so
 * allocate below 4 GiB directly.  x86 PCIe is cache coherent; uncached
 * memory is what NdisMAllocateSharedMemory hands out too.
 */
static void *
BusAllocCommon(void *Context, unsigned int Size, unsigned long long *Physical)
{
    PHYSICAL_ADDRESS Low, High, Boundary;
    PVOID Va;

    UNREFERENCED_PARAMETER(Context);
    Low.QuadPart = 0;
    High.QuadPart = 0xFFFFFFFFLL;
    Boundary.QuadPart = 0;
    Va = MmAllocateContiguousMemorySpecifyCache(Size, Low, High, Boundary,
                                                MmNonCached);
    if (Va == NULL)
        return NULL;
    *Physical = (unsigned long long)MmGetPhysicalAddress(Va).QuadPart;
    return Va;
}

static void
BusFreeCommon(void *Context, unsigned int Size, void *Virtual,
              unsigned long long Physical)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Physical);
    MmFreeContiguousMemorySpecifyCache(Virtual, Size, MmNonCached);
}

static int
BusReadConfig(void *Context, unsigned int Offset, void *Buffer,
              unsigned int Length)
{
    PRTL8723BE_ADAPTER Adapter = (PRTL8723BE_ADAPTER)Context;

    return NdisMGetBusData(Adapter->MiniportAdapterHandle,
                           PCI_WHICHSPACE_CONFIG, Offset, Buffer,
                           Length) == Length ? 0 : -1;
}

static int
BusWriteConfig(void *Context, unsigned int Offset, const void *Buffer,
               unsigned int Length)
{
    PRTL8723BE_ADAPTER Adapter = (PRTL8723BE_ADAPTER)Context;

    return NdisMSetBusData(Adapter->MiniportAdapterHandle,
                           PCI_WHICHSPACE_CONFIG, Offset, (PVOID)Buffer,
                           Length) == Length ? 0 : -1;
}

VOID
RTL8723BEGetBus(_In_ PRTL8723BE_ADAPTER Adapter, _Out_ RTL8723BE_BUS *Bus)
{
    RtlZeroMemory(Bus, sizeof(*Bus));
    Bus->Context = Adapter;
    Bus->Mmio = Adapter->MmioBase;
    Bus->MmioLength = Adapter->MmioLength;
    Bus->AllocCommon = BusAllocCommon;
    Bus->FreeCommon = BusFreeCommon;
    Bus->ReadConfig = BusReadConfig;
    Bus->WriteConfig = BusWriteConfig;
}

/* ================================================================== *
 *  Resources
 * ================================================================== */

NDIS_STATUS
RTL8723BEPciInitialize(_In_ PRTL8723BE_ADAPTER Adapter,
                       _In_ PNDIS_MINIPORT_INIT_PARAMETERS InitParameters)
{
    PNDIS_RESOURCE_LIST Resources = InitParameters->AllocatedResources;
    UCHAR Config[0x30];
    BOOLEAN HaveInterrupt = FALSE;
    ULONG i;

    RtlZeroMemory(Config, sizeof(Config));
    if (NdisMGetBusData(Adapter->MiniportAdapterHandle, PCI_WHICHSPACE_CONFIG,
                        0, Config, sizeof(Config)) < sizeof(Config))
    {
        DPRINT1("RTL8723BE: PCI configuration space not readable\n");
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    Adapter->VendorId = (USHORT)(Config[0] | (Config[1] << 8));
    Adapter->DeviceId = (USHORT)(Config[2] | (Config[3] << 8));
    Adapter->RevisionId = Config[8];
    Adapter->SubsystemVendorId = (USHORT)(Config[0x2c] | (Config[0x2d] << 8));
    Adapter->SubsystemId = (USHORT)(Config[0x2e] | (Config[0x2f] << 8));
    DPRINT1("RTL8723BE: PCI %04X:%04X rev %02x subsystem %04X:%04X, "
            "command %02x%02x\n", Adapter->VendorId, Adapter->DeviceId,
            Adapter->RevisionId, Adapter->SubsystemVendorId,
            Adapter->SubsystemId, Config[5], Config[4]);

    if (Resources == NULL)
    {
        DPRINT1("RTL8723BE: no resources assigned\n");
        return NDIS_STATUS_RESOURCES;
    }

    for (i = 0; i < Resources->Count; i++)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR R = &Resources->PartialDescriptors[i];

        switch (R->Type)
        {
            case CmResourceTypeMemory:
                /* The register file is BAR 2, the one memory BAR. */
                if (Adapter->MmioBase != NULL)
                    break;
                Adapter->MmioPhysical = R->u.Memory.Start;
                Adapter->MmioLength = R->u.Memory.Length;
                break;

            case CmResourceTypeInterrupt:
                if (R->Flags & CM_RESOURCE_INTERRUPT_MESSAGE)
                {
                    Adapter->MessageInterrupt = TRUE;
                    Adapter->InterruptVector = R->u.MessageInterrupt.Translated.Vector;
                    Adapter->InterruptLevel = R->u.MessageInterrupt.Translated.Level;
                }
                else
                {
                    Adapter->MessageInterrupt = FALSE;
                    Adapter->InterruptVector = R->u.Interrupt.Vector;
                    Adapter->InterruptLevel = R->u.Interrupt.Level;
                    Adapter->InterruptShared =
                        (R->ShareDisposition == CmResourceShareShared);
                }
                HaveInterrupt = TRUE;
                break;

            default:
                break;
        }
        if (R->Type == CmResourceTypeMemory && Adapter->MmioLength &&
            Adapter->MmioBase == NULL)
        {
            Adapter->MmioBase = MmMapIoSpace(Adapter->MmioPhysical,
                                             Adapter->MmioLength, MmNonCached);
            if (Adapter->MmioBase == NULL)
            {
                DPRINT1("RTL8723BE: cannot map BAR at 0x%I64x (%lu bytes)\n",
                        Adapter->MmioPhysical.QuadPart, Adapter->MmioLength);
                return NDIS_STATUS_RESOURCES;
            }
        }
    }

    if (Adapter->MmioBase == NULL)
    {
        DPRINT1("RTL8723BE: no memory BAR in the resource list\n");
        return NDIS_STATUS_RESOURCES;
    }
    if (Adapter->MmioLength < 0x1000)
    {
        DPRINT1("RTL8723BE: BAR of %lu bytes is too small for the register file\n",
                Adapter->MmioLength);
        return NDIS_STATUS_RESOURCES;
    }
    DPRINT1("RTL8723BE: BAR 0x%I64x, %lu bytes; %s interrupt vector %lu level %lu%s\n",
            Adapter->MmioPhysical.QuadPart, Adapter->MmioLength,
            HaveInterrupt ? (Adapter->MessageInterrupt ? "message" : "line") : "NO",
            Adapter->InterruptVector, Adapter->InterruptLevel,
            Adapter->InterruptShared ? " (shared)" : "");
    return NDIS_STATUS_SUCCESS;
}

VOID
RTL8723BEPciShutdown(_In_ PRTL8723BE_ADAPTER Adapter)
{
    if (Adapter->MmioBase != NULL)
    {
        MmUnmapIoSpace(Adapter->MmioBase, Adapter->MmioLength);
        Adapter->MmioBase = NULL;
    }
}

/* ================================================================== *
 *  Interrupt
 * ================================================================== */

static BOOLEAN NTAPI
RTL8723BEIsr(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _Out_ PBOOLEAN QueueDefaultInterruptDpc,
    _Out_ PULONG TargetProcessors)
{
    PRTL8723BE_ADAPTER Adapter = (PRTL8723BE_ADAPTER)MiniportInterruptContext;

    *TargetProcessors = 0;
    *QueueDefaultInterruptDpc = FALSE;
    InterlockedIncrement(&Adapter->IsrCalls);
    if (Adapter->Hw == NULL || !Rtl8723HwIsr(Adapter->Hw))
        return FALSE;       /* not ours: the line may be shared */
    *QueueDefaultInterruptDpc = TRUE;
    return TRUE;
}

static VOID NTAPI
RTL8723BEInterruptDpc(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _In_ PVOID MiniportDpcContext,
    _In_ PVOID ReceiveThrottleParameters,
    _In_ PVOID NdisReserved2)
{
    PRTL8723BE_ADAPTER Adapter = (PRTL8723BE_ADAPTER)MiniportInterruptContext;

    UNREFERENCED_PARAMETER(MiniportDpcContext);
    UNREFERENCED_PARAMETER(ReceiveThrottleParameters);
    UNREFERENCED_PARAMETER(NdisReserved2);

    InterlockedIncrement(&Adapter->DpcCount);
    KeSetEvent(&Adapter->ChipWake, IO_NO_INCREMENT, FALSE);
}

static BOOLEAN NTAPI
RTL8723BEMessageIsr(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _In_ ULONG MessageId,
    _Out_ PBOOLEAN QueueDefaultInterruptDpc,
    _Out_ PULONG TargetProcessors)
{
    UNREFERENCED_PARAMETER(MessageId);
    return RTL8723BEIsr(MiniportInterruptContext, QueueDefaultInterruptDpc,
                        TargetProcessors);
}

static VOID NTAPI
RTL8723BEMessageDpc(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _In_ ULONG MessageId,
    _In_ PVOID MiniportDpcContext,
    _In_ PVOID ReceiveThrottleParameters,
    _In_ PVOID NdisReserved2)
{
    UNREFERENCED_PARAMETER(MessageId);
    RTL8723BEInterruptDpc(MiniportInterruptContext, MiniportDpcContext,
                          ReceiveThrottleParameters, NdisReserved2);
}

/* The chip's own mask (HIMR) is what the hardware layer programs; NDIS
 * only needs these to exist. */
static VOID NTAPI
RTL8723BEDisableInterrupt(_In_ NDIS_HANDLE MiniportInterruptContext)
{
    UNREFERENCED_PARAMETER(MiniportInterruptContext);
}

static VOID NTAPI
RTL8723BEEnableInterrupt(_In_ NDIS_HANDLE MiniportInterruptContext)
{
    UNREFERENCED_PARAMETER(MiniportInterruptContext);
}

static VOID NTAPI
RTL8723BEDisableMessageInterrupt(_In_ NDIS_HANDLE MiniportInterruptContext,
                                 _In_ ULONG MessageId)
{
    UNREFERENCED_PARAMETER(MiniportInterruptContext);
    UNREFERENCED_PARAMETER(MessageId);
}

static VOID NTAPI
RTL8723BEEnableMessageInterrupt(_In_ NDIS_HANDLE MiniportInterruptContext,
                                _In_ ULONG MessageId)
{
    UNREFERENCED_PARAMETER(MiniportInterruptContext);
    UNREFERENCED_PARAMETER(MessageId);
}

NDIS_STATUS
RTL8723BERegisterInterrupt(_In_ PRTL8723BE_ADAPTER Adapter)
{
    NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS IntChars;
    NDIS_STATUS Status;

    NdisZeroMemory(&IntChars, sizeof(IntChars));
    IntChars.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_INTERRUPT;
    IntChars.Header.Revision = NDIS_MINIPORT_INTERRUPT_REVISION_1;
    IntChars.Header.Size = sizeof(IntChars);
    IntChars.InterruptHandler = RTL8723BEIsr;
    IntChars.InterruptDpcHandler = RTL8723BEInterruptDpc;
    IntChars.DisableInterruptHandler = RTL8723BEDisableInterrupt;
    IntChars.EnableInterruptHandler = RTL8723BEEnableInterrupt;
    IntChars.MsiSupported = Adapter->MessageInterrupt;
    IntChars.MsiSyncWithAllMessages = Adapter->MessageInterrupt;
    IntChars.MessageInterruptHandler = RTL8723BEMessageIsr;
    IntChars.MessageInterruptDpcHandler = RTL8723BEMessageDpc;
    IntChars.DisableMessageInterruptHandler = RTL8723BEDisableMessageInterrupt;
    IntChars.EnableMessageInterruptHandler = RTL8723BEEnableMessageInterrupt;

    Status = NdisMRegisterInterruptEx(Adapter->MiniportAdapterHandle, Adapter,
                                      &IntChars, &Adapter->InterruptHandle);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        Adapter->InterruptHandle = NULL;
        DPRINT1("RTL8723BE: NdisMRegisterInterruptEx failed 0x%08lx; "
                "the chip worker polls the rings instead\n", Status);
    }
    return Status;
}

VOID
RTL8723BEUnregisterInterrupt(_In_ PRTL8723BE_ADAPTER Adapter)
{
    if (Adapter->InterruptHandle != NULL)
    {
        NdisMDeregisterInterruptEx(Adapter->InterruptHandle);
        Adapter->InterruptHandle = NULL;
    }
}

/* ================================================================== *
 *  Registry parameters (the adapter's driver key)
 * ================================================================== */

static ULONG
ReadUlong(_In_opt_ NDIS_HANDLE Configuration, _In_ PCWSTR Keyword,
          _In_ ULONG Default)
{
    PNDIS_CONFIGURATION_PARAMETER Parameter;
    NDIS_STRING Name;
    NDIS_STATUS Status;

    if (Configuration == NULL)
        return Default;
    RtlInitUnicodeString(&Name, Keyword);
    NdisReadConfiguration(&Status, &Parameter, Configuration, &Name,
                          NdisParameterInteger);
    if (Status != NDIS_STATUS_SUCCESS ||
        Parameter->ParameterType != NdisParameterInteger)
        return Default;
    return Parameter->ParameterData.IntegerData;
}

/*
 * AntSel: rtl8723be's ant_sel module parameter.  0 takes the antenna
 * configuration from the efuse; some laptops' efuse names the wrong one,
 * and the card then hears almost nothing -- 1 or 2 forces it, as on Linux.
 * DebugLevel / DebugMask: rtlwifi's debug_level / debug_mask, for the
 * rtl_dbg() traces of the hardware layer.
 */
VOID
RTL8723BEReadParameters(_In_ PRTL8723BE_ADAPTER Adapter,
                        _Out_ RTL8723BE_PARAMS *Params)
{
    NDIS_CONFIGURATION_OBJECT Object;
    NDIS_HANDLE Configuration = NULL;

    RtlZeroMemory(Params, sizeof(*Params));
    RtlZeroMemory(&Object, sizeof(Object));
    Object.Header.Type = NDIS_OBJECT_TYPE_CONFIGURATION_OBJECT;
    Object.Header.Revision = NDIS_CONFIGURATION_OBJECT_REVISION_1;
    Object.Header.Size = NDIS_SIZEOF_CONFIGURATION_OBJECT_REVISION_1;
    Object.NdisHandle = Adapter->MiniportAdapterHandle;
    if (NdisOpenConfigurationEx(&Object, &Configuration) != NDIS_STATUS_SUCCESS)
        Configuration = NULL;

    Params->AntSel = (int)ReadUlong(Configuration, L"AntSel", 0);
    if (Params->AntSel < 0 || Params->AntSel > 2)
        Params->AntSel = 0;
    Params->DebugLevel = (int)ReadUlong(Configuration, L"DebugLevel", 0);
    Params->DebugMask = ReadUlong(Configuration, L"DebugMask", 0xffffffff);

    if (Configuration != NULL)
        NdisCloseConfiguration(Configuration);
}
