/*
 * PROJECT:     ReactOS Hardware Abstraction Layer
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Initialize the APIC HAL
 * COPYRIGHT:   Copyright 2011 Timo Kreuzer <timo.kreuzer@reactos.org>
 */

/* INCLUDES *****************************************************************/

#include <hal.h>
#include "apicp.h"
#include <smp.h>
#define NDEBUG
#include <debug.h>

VOID
NTAPI
ApicInitializeLocalApic(ULONG Cpu);

/* FUNCTIONS ****************************************************************/

VOID
NTAPI
HalpInitProcessor(
    IN ULONG ProcessorNumber,
    IN PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    /* KeStallExecutionProcessor must keep time on this processor from now
     * on. The boot processor initializes the kernel debugger transport right
     * after this, long before HalInitSystem: KDNET's link and handshake waits
     * run on these stalls. */
    HalpCalibrateStallExecution();

    if (ProcessorNumber == 0)
    {
        /*
         * Identify the boot processor by the ID its local APIC has now, which
         * is what the MADT lists. CPUID's initial APIC ID is the power-on
         * value, and firmware may renumber the local APICs afterwards: AMD
         * family 15h systems apply an APIC ID offset (e.g. 0x10..0x13 in the
         * MADT while CPUID still reports 0..3). Matching on CPUID there made
         * the MADT look like it lacked the boot processor, so only one
         * processor was ever started.
         */
        HalpParseApicTables(LoaderBlock, ApicRead(APIC_ID) >> 24);
    }

    HalpSetupProcessorsTable(ProcessorNumber);

    /* Initialize the local APIC for this cpu */
    ApicInitializeLocalApic(ProcessorNumber);

    /* Measure the profile timer (but don't start it). The boot processor
     * does this in phase 0, once the TSC rate is known. */
    if (ProcessorNumber != 0)
        HalInitializeProfiling();
}

VOID
HalpInitPhase0(IN PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    DPRINT1("Using HAL: APIC %s %s\n",
            (HalpBuildType & PRCB_BUILD_UNIPROCESSOR) ? "UP" : "SMP",
            (HalpBuildType & PRCB_BUILD_DEBUG) ? "DBG" : "REL");

    HalpPrintApicTables();

    HalpInterruptControllerType = HALP_INTERRUPT_CONTROLLER_APIC;

    /* Measure the profile timer of the boot processor against the TSC */
    HalInitializeProfiling();

    HalpInterruptControllerType = HALP_INTERRUPT_CONTROLLER_APIC;

    /* Set up message-signaled interrupt support */
    HalpInitializeMessageInterrupts();

    /* Enable clock interrupt handler */
    HalpEnableInterruptHandler(IDT_INTERNAL,
                               0,
                               APIC_CLOCK_VECTOR,
                               CLOCK2_LEVEL,
                               HalpClockInterrupt,
                               Latched);

    /* Enable profile interrupt handler */
    HalpEnableInterruptHandler(IDT_DEVICE,
                               0,
                               APIC_PROFILE_VECTOR,
                               APIC_PROFILE_LEVEL,
                               HalpProfileInterrupt,
                               Latched);
}

VOID
HalpInitPhase1(VOID)
{
    /* Initialize DMA. NT does this in Phase 0 */
    HalpInitDma();

    /* Tell if the clock interrupt or the TSC do not keep time */
    HalpCheckClockRate();
}

/* EOF */
