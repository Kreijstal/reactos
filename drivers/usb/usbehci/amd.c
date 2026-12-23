/*
 * PROJECT:     ReactOS USB EHCI Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Keep AMD processors out of package C6 during isochronous transfers
 * COPYRIGHT:   Copyright 2026 The ReactOS Project
 */

#include "usbehci.h"

#include <intrin.h>

#define NDEBUG
#include <debug.h>

/*
 * Once all cores of a family 15h model 10h-1Fh processor halt, it switches off
 * the core voltage (package C6). Every interrupt then takes about 100 us longer,
 * and in that time the controller does not get at the memory soon enough either:
 * if that is where a frame starts, it skips the first microframe, and the packet
 * of an isochronous endpoint is lost.
 *
 * Do not allow that state while such an endpoint is open. The cores still
 * switch off one by one (core C6), which does no harm.
 *
 * The registers are described in the "BIOS and Kernel Developer's Guide (BKDG)
 * for AMD Family 15h Models 10h-1Fh Processors", 42300 Rev 3.12.
 */

#define AMD_NB_DEVICE               0x18
#define AMD_NB_FUNCTION             4
#define AMD_NB_15H_10H_ID           0x14041022

/* MMIO configuration base address */
#define AMD_MSR_MMIO_CONFIG_BASE    0xC0010058
#define AMD_MMIO_CONFIG_ENABLED     0x1ULL
#define AMD_MMIO_CONFIG_BASE_MASK   0x0000FFFFFFF00000ULL

/* D18F4x118 C-state Control 1: PwrOffEnCstAct0 and PwrOffEnCstAct1 */
#define AMD_CSTATE_CONTROL_1        0x118
#define AMD_CSTATE_PACKAGE_OFF      ((1UL << 9) | (1UL << 25))

ULONG __cdecl EhciAmdReadConfig(volatile ULONG *Address);
VOID __cdecl EhciAmdWriteConfig(volatile ULONG *Address, ULONG Value);

/* Shared by all controllers */
static PVOID EhciAmdConfigSpace;
static volatile ULONG *EhciAmdCStateControl;
static KSPIN_LOCK EhciAmdLock;
static ULONG EhciAmdIsoEndpoints;
static ULONG EhciAmdSavedBits;

VOID
NTAPI
EHCI_AmdInitialize(VOID)
{
    PCI_SLOT_NUMBER Slot;
    PHYSICAL_ADDRESS Address;
    ULONG64 Base;
    ULONG Id;

    PAGED_CODE();

    KeInitializeSpinLock(&EhciAmdLock);

    Slot.u.AsULONG = 0;
    Slot.u.bits.DeviceNumber = AMD_NB_DEVICE;
    Slot.u.bits.FunctionNumber = AMD_NB_FUNCTION;

    if (HalGetBusDataByOffset(PCIConfiguration, 0, Slot.u.AsULONG, &Id, 0, sizeof(Id)) != sizeof(Id) ||
        Id != AMD_NB_15H_10H_ID)
    {
        return;
    }

    Base = __readmsr(AMD_MSR_MMIO_CONFIG_BASE);
    if (!(Base & AMD_MMIO_CONFIG_ENABLED))
    {
        DPRINT1("EHCI_AmdInitialize: no MMIO configuration space\n");
        return;
    }

    Address.QuadPart = (Base & AMD_MMIO_CONFIG_BASE_MASK) +
                       (AMD_NB_DEVICE << 15) + (AMD_NB_FUNCTION << 12);

    EhciAmdConfigSpace = MmMapIoSpace(Address, PAGE_SIZE, MmNonCached);
    if (!EhciAmdConfigSpace)
    {
        DPRINT1("EHCI_AmdInitialize: MmMapIoSpace() failed\n");
        return;
    }

    EhciAmdCStateControl = (volatile ULONG *)((PUCHAR)EhciAmdConfigSpace + AMD_CSTATE_CONTROL_1);
}

VOID
NTAPI
EHCI_AmdUninitialize(VOID)
{
    ASSERT(EhciAmdIsoEndpoints == 0);

    if (EhciAmdConfigSpace)
        MmUnmapIoSpace(EhciAmdConfigSpace, PAGE_SIZE);

    EhciAmdConfigSpace = NULL;
    EhciAmdCStateControl = NULL;
}

/* The caller holds EhciAmdLock */
static
VOID
EHCI_AmdDisablePackageC6(VOID)
{
    ULONG Control = EhciAmdReadConfig(EhciAmdCStateControl);

    EhciAmdSavedBits = Control & AMD_CSTATE_PACKAGE_OFF;
    EhciAmdWriteConfig(EhciAmdCStateControl, Control & ~AMD_CSTATE_PACKAGE_OFF);
}

VOID
NTAPI
EHCI_AmdIsoEndpointOpened(VOID)
{
    KIRQL OldIrql;

    if (!EhciAmdCStateControl)
        return;

    KeAcquireSpinLock(&EhciAmdLock, &OldIrql);

    if (EhciAmdIsoEndpoints++ == 0)
        EHCI_AmdDisablePackageC6();

    KeReleaseSpinLock(&EhciAmdLock, OldIrql);
}

VOID
NTAPI
EHCI_AmdIsoEndpointClosed(VOID)
{
    KIRQL OldIrql;

    if (!EhciAmdCStateControl)
        return;

    KeAcquireSpinLock(&EhciAmdLock, &OldIrql);

    ASSERT(EhciAmdIsoEndpoints != 0);
    if (--EhciAmdIsoEndpoints == 0)
    {
        EhciAmdWriteConfig(EhciAmdCStateControl,
                           EhciAmdReadConfig(EhciAmdCStateControl) | EhciAmdSavedBits);
    }

    KeReleaseSpinLock(&EhciAmdLock, OldIrql);
}

/* The firmware sets the register up again when the system wakes up */
VOID
NTAPI
EHCI_AmdResume(VOID)
{
    KIRQL OldIrql;

    if (!EhciAmdCStateControl)
        return;

    KeAcquireSpinLock(&EhciAmdLock, &OldIrql);

    if (EhciAmdIsoEndpoints != 0 &&
        (EhciAmdReadConfig(EhciAmdCStateControl) & AMD_CSTATE_PACKAGE_OFF))
    {
        EHCI_AmdDisablePackageC6();
    }

    KeReleaseSpinLock(&EhciAmdLock, OldIrql);
}
