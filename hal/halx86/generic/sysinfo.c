/*
 * PROJECT:         ReactOS HAL
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            hal/halx86/generic/sysinfo.c
 * PURPOSE:         HAL Information Routines
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 *                  Vadim Galyant (vgal@rambler.ru)
 */

/* INCLUDES *******************************************************************/

#include <hal.h>
typedef unsigned int UINT;
#include <x86x64/Cpuid.h>

#define NDEBUG
#include <debug.h>

HAL_AMLI_BAD_IO_ADDRESS_LIST HalAMLIBadIOAddressList[] =
{
    { 0x0000, 0x10, 1, NULL }, // DMA controller
    { 0x0020, 0x02, 0, NULL }, // Programmable Interrupt Controller (8259A)
    { 0x0040, 0x04, 1, NULL }, // System Timer 1
    { 0x0048, 0x04, 1, NULL }, // System Timer 2 failsafe
    { 0x0070, 0x02, 1, NULL }, // Real-time clock
    { 0x0074, 0x03, 1, NULL }, // Extended CMOS
    { 0x0081, 0x03, 1, NULL }, // DMA 1 page registers
    { 0x0087, 0x01, 1, NULL }, // DMA 1 Ch 0 low page
    { 0x0089, 0x01, 1, NULL }, // DMA 2 page registers
    { 0x008A, 0x02, 1, NULL }, // DMA 2 page registers
    { 0x008F, 0x01, 1, NULL }, // DMA 2 low page refresh
    { 0x0090, 0x02, 1, NULL }, // Arbitration control
    { 0x0093, 0x02, 1, NULL }, // Reserved system board setup
    { 0x0096, 0x02, 1, NULL }, // POS channel select
    { 0x00A0, 0x02, 0, NULL }, // Cascaded PIC
    { 0x00C0, 0x20, 1, NULL }, // ISA DMA
    { 0x04D0, 0x02, 0, NULL }, // PIC edge/level registers
    { 0x0CF8, 0x08, 1, &HaliHandlePCIConfigSpaceAccess }, // PCI configuration space
    { 0x0000, 0x00, 0, NULL } // Reserved
};

/* The standard PCI configuration mechanism #1 occupies ports CF8h-CFFh */
#define PCI_CONFIG_PORT_BASE 0xCF8
#define PCI_CONFIG_PORT_SIZE 0x08

extern KSPIN_LOCK HalpPCIConfigLock;

/* FUNCTIONS ******************************************************************/

NTSTATUS
NTAPI
HaliHandlePCIConfigSpaceAccess(_In_ BOOLEAN IsRead,
                               _In_ ULONG Port,
                               _In_ ULONG Length,
                               _Inout_ PULONG Buffer)
{
    KIRQL OldIrql;

    /*
     * AML may only reach the PCI configuration ports (CF8h-CFFh) through this
     * handler. Reject any access that does not fall entirely within that range.
     */
    if (Port < PCI_CONFIG_PORT_BASE ||
        Port + Length > PCI_CONFIG_PORT_BASE + PCI_CONFIG_PORT_SIZE)
    {
        return STATUS_UNSUCCESSFUL;
    }

    /*
     * Serialize with the HAL's own configuration-space accesses and block
     * interrupts on this processor, exactly like HalpPCISynchronizeType1, so
     * an OS-side access cannot interleave with the AML one.
     */
    KeRaiseIrql(HIGH_LEVEL, &OldIrql);
    KeAcquireSpinLockAtDpcLevel(&HalpPCIConfigLock);

    if (IsRead)
    {
        switch (Length)
        {
            case sizeof(UCHAR):
                *(PUCHAR)Buffer = READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)Port);
                break;
            case sizeof(USHORT):
                *(PUSHORT)Buffer = READ_PORT_USHORT((PUSHORT)(ULONG_PTR)Port);
                break;
            case sizeof(ULONG):
                *Buffer = READ_PORT_ULONG((PULONG)(ULONG_PTR)Port);
                break;
        }
    }
    else
    {
        switch (Length)
        {
            case sizeof(UCHAR):
                WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)Port, *(PUCHAR)Buffer);
                break;
            case sizeof(USHORT):
                WRITE_PORT_USHORT((PUSHORT)(ULONG_PTR)Port, *(PUSHORT)Buffer);
                break;
            case sizeof(ULONG):
                WRITE_PORT_ULONG((PULONG)(ULONG_PTR)Port, *Buffer);
                break;
        }
    }

    KeReleaseSpinLock(&HalpPCIConfigLock, OldIrql);
    return STATUS_SUCCESS;
}

static
NTSTATUS
HaliQueryProcessorBrandString(
    _Out_writes_(BrandStringLength) PCHAR BrandString,
    _In_ ULONG BrandStringLength,
    _Out_ PULONG ReturnedLength)
{
    CPUID_EXTENDED_FUNCTION_REGS ExtendedFunction;
    union
    {
        INT AsInt[3 * 4];
        CHAR Chars[49];
    } BrandStringUnion;

    *ReturnedLength = sizeof(BrandStringUnion.Chars);
    if (BrandStringLength < *ReturnedLength)
    {
        DPRINT1("HaliQueryProcessorBrandString: Buffer too small (%u < %u)\n", BrandStringLength, *ReturnedLength);
        return STATUS_INFO_LENGTH_MISMATCH;
    }

    /* Check if we can query the brand string */
    __cpuid(ExtendedFunction.AsInt32, CPUID_EXTENDED_FUNCTION);
    if (ExtendedFunction.MaxLeaf < CPUID_BRAND_STRING3)
    {
        return STATUS_NOT_SUPPORTED;
    }

    __cpuid(&BrandStringUnion.AsInt[0], CPUID_BRAND_STRING1);
    __cpuid(&BrandStringUnion.AsInt[4], CPUID_BRAND_STRING2);
    __cpuid(&BrandStringUnion.AsInt[8], CPUID_BRAND_STRING3);
    BrandStringUnion.Chars[48] = '\0'; // Ensure null-termination

    /* Copy the brand string to the output buffer */
    RtlCopyMemory(BrandString,
                  BrandStringUnion.Chars,
                  sizeof(BrandStringUnion.Chars));

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
HaliQuerySystemInformation(IN HAL_QUERY_INFORMATION_CLASS InformationClass,
                           IN ULONG BufferSize,
                           IN OUT PVOID Buffer,
                           OUT PULONG ReturnedLength)
{
#define REPORT_THIS_CASE(X) case X: DPRINT1("Unhandled case: %s\n", #X); break
    switch (InformationClass)
    {
        REPORT_THIS_CASE(HalInstalledBusInformation);
        case HalProfileSourceInformation:
        {
            PHAL_PROFILE_SOURCE_INFORMATION Information = Buffer;

            *ReturnedLength = sizeof(*Information);
            if (BufferSize < sizeof(*Information))
                return STATUS_INFO_LENGTH_MISMATCH;

            Information->Supported = HalpQueryProfileInterval(Information->Source,
                                                              &Information->Interval);
            if (!Information->Supported)
                Information->Interval = 0;
            return STATUS_SUCCESS;
        }
        REPORT_THIS_CASE(HalInformationClassUnused1);
        REPORT_THIS_CASE(HalPowerInformation);
        REPORT_THIS_CASE(HalProcessorSpeedInformation);
        REPORT_THIS_CASE(HalCallbackInformation);
        REPORT_THIS_CASE(HalMapRegisterInformation);
        REPORT_THIS_CASE(HalMcaLogInformation);
        case HalFrameBufferCachingInformation:
        {
            /* FIXME: TODO */
            return STATUS_NOT_IMPLEMENTED;
        }
        case HalDisplayBiosInformation:
        {
            HAL_DISPLAY_BIOS_INFORMATION DisplayBios;
            ULONG Length = sizeof(DisplayBios);

            /* The video BIOS only ever runs in the x86 emulator */
            DisplayBios = HalpVideoBiosPresent ? HalDisplayEmulatedBios : HalDisplayNoBios;

            if (BufferSize < Length)
                Length = BufferSize;

            RtlCopyMemory(Buffer, &DisplayBios, Length);
            *ReturnedLength = Length;
            return STATUS_SUCCESS;
        }
        REPORT_THIS_CASE(HalProcessorFeatureInformation);
        REPORT_THIS_CASE(HalNumaTopologyInterface);
        REPORT_THIS_CASE(HalErrorInformation);
        REPORT_THIS_CASE(HalCmcLogInformation);
        REPORT_THIS_CASE(HalCpeLogInformation);
        REPORT_THIS_CASE(HalQueryMcaInterface);
        case HalQueryAMLIIllegalIOPortAddresses:
        {
            ULONG Size = sizeof(HalAMLIBadIOAddressList);
            NTSTATUS Status = STATUS_INFO_LENGTH_MISMATCH;

            if (BufferSize >= Size)
            {
                RtlCopyMemory(Buffer, HalAMLIBadIOAddressList, Size);
                Status = STATUS_SUCCESS;
            }

            *ReturnedLength = Size;
            KeFlushWriteBuffer();
            return Status;
        }

        REPORT_THIS_CASE(HalQueryMaxHotPlugMemoryAddress);
        REPORT_THIS_CASE(HalPartitionIpiInterface);
        REPORT_THIS_CASE(HalPlatformInformation);
        REPORT_THIS_CASE(HalQueryProfileSourceList);
        REPORT_THIS_CASE(HalInitLogInformation);
        REPORT_THIS_CASE(HalFrequencyInformation);
        case HalProcessorBrandString:
        {
            return HaliQueryProcessorBrandString((PCHAR)Buffer, BufferSize, ReturnedLength);
        }
        case HalSecondaryInterruptInformation:
        {
            return HalpQuerySecondaryInformation(Buffer, BufferSize, ReturnedLength);
        }
        REPORT_THIS_CASE(HalHypervisorInformation);
        REPORT_THIS_CASE(HalPlatformTimerInformation);
        REPORT_THIS_CASE(HalAcpiAuditInformation);
        REPORT_THIS_CASE(HalIrtInformation);
    }
#undef REPORT_THIS_CASE

    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
HaliSetSystemInformation(IN HAL_SET_INFORMATION_CLASS InformationClass,
                         IN ULONG BufferSize,
                         IN OUT PVOID Buffer)
{
    if (InformationClass == HalRegisterSecondaryInterruptInterface)
        return HalpRegisterSecondaryProvider(Buffer, BufferSize);

    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}
