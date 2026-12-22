/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for an interrupt that nobody is connected to
 * COPYRIGHT:   Copyright 2026 ReactOS Project
 */

#include <kmt_test.h>

#ifdef _M_AMD64

#define APIC_PAGE       0xFFFFFFFFFFFE0000ULL
#define APIC_EOI_REG    (*(volatile ULONG *)(APIC_PAGE + 0xB0))
#define APIC_ISR_REG(v) (*(volatile ULONG *)(APIC_PAGE + 0x100 + ((v) / 32) * 0x10))
#define APIC_ICR_LOW    (*(volatile ULONG *)(APIC_PAGE + 0x300))
#define ICR_PENDING     0x00001000
#define ICR_SELF        0x00040000

#include <pshpack2.h>
typedef struct _IDT_REGISTER
{
    USHORT Limit;
    ULONG64 Base;
} IDT_REGISTER;
#include <poppack.h>

/* The handlers of unconnected vectors all start with push (Vector - 128); jmp */
static
BOOLEAN
IsUnconnected(
    _In_ ULONG Vector)
{
    IDT_REGISTER Idt;
    PULONG Entry;
    PUCHAR Code;

    __sidt(&Idt);
    Entry = (PULONG)(Idt.Base + Vector * 16);
    Code = (PUCHAR)(((ULONG64)Entry[2] << 32) | (Entry[1] & 0xFFFF0000) | (Entry[0] & 0xFFFF));

    return Code[0] == 0x6A && Code[1] == (UCHAR)(Vector - 128) && Code[2] == 0xE9;
}

/* A device can signal a message before its driver connects it. The interrupt has
 * to be ended all the same, or the APIC holds back all those of a lower priority */
START_TEST(KeUnexpectedInterrupt)
{
    KIRQL OldIrql;
    ULONG Vector, Spin;
    BOOLEAN InService;

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);

    for (Vector = 0x5F; Vector > 0x40; Vector--)
    {
        if (IsUnconnected(Vector))
            break;
    }

    if (skip(Vector > 0x40, "No unconnected vector\n"))
    {
        KeLowerIrql(OldIrql);
        return;
    }

    APIC_ICR_LOW = ICR_SELF | Vector;
    for (Spin = 0; Spin < 1000 && (APIC_ICR_LOW & ICR_PENDING); Spin++)
        YieldProcessor();
    KeStallExecutionProcessor(100);

    InService = (APIC_ISR_REG(Vector) & (1UL << (Vector % 32))) != 0;
    if (InService)
        APIC_EOI_REG = 0;

    KeLowerIrql(OldIrql);

    ok(!InService, "Vector 0x%lx is still in service\n", Vector);
}

#else

START_TEST(KeUnexpectedInterrupt)
{
    skip(FALSE, "The test is for the local APIC of amd64\n");
}

#endif
