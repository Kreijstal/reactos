/*
 * PROJECT:     ReactOS ACPI bus driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Vectors of message signaled interrupts
 * COPYRIGHT:   Copyright 2026 ReactOS Project
 */

/*
 * A bus driver asks for messages with a range that ends at the message token,
 * the same one for every device. The interrupt translator turns such a
 * requirement into a range of message IDs, so the arbiter gives each assigned
 * descriptor an ID of its own. When the assignment is translated, the ID gets
 * its vectors from the HAL. It keeps them until the arbiter gives the ID to
 * another device, so a device that is stopped and started again finds the same
 * vectors.
 */

#include <ntifs.h>
#include <ndk/haltypes.h>
#include <ndk/halfuncs.h>

#include "msi.h"

#define NDEBUG
#include <debug.h>

/* Below the message token, and far above any global system interrupt */
#define ACPI_MESSAGE_ID_BASE    0xFFFFFD00
#define ACPI_MESSAGE_ID_COUNT   256

typedef struct _ACPI_MESSAGE_GRANT
{
    PDEVICE_OBJECT Owner;
    ULONG Count;
    ULONG Vector;
    KIRQL Irql;
} ACPI_MESSAGE_GRANT;

static ACPI_MESSAGE_GRANT AcpiMessageGrants[ACPI_MESSAGE_ID_COUNT];
static KGUARDED_MUTEX AcpiMessageLock;
static BOOLEAN AcpiMessagesSupported;

static
NTSTATUS
AcpiAllocateMessageVectors(
    _In_opt_ PDEVICE_OBJECT Owner,
    _In_ ULONG Count,
    _Out_ PULONG Vector,
    _Out_ PKIRQL Irql)
{
    ULONG IdtEntry;
#if (NTDDI_VERSION >= NTDDI_WIN7)
    GROUP_AFFINITY Affinity = { 0 };

    Affinity.Mask = KeQueryActiveProcessors();
#else
    KAFFINITY Affinity = KeQueryActiveProcessors();
#endif

    if (HalAllocateMessageTargetOverride == NULL || HalFreeMessageTargetOverride == NULL)
        return STATUS_NOT_SUPPORTED;

    return HalAllocateMessageTargetOverride(Owner,
#if (NTDDI_VERSION >= NTDDI_WIN7)
                                            &Affinity,
#else
                                            Affinity,
#endif
                                            Count,
                                            Latched,
                                            FALSE,
                                            Vector,
                                            Irql,
                                            &IdtEntry);
}

static
VOID
AcpiFreeMessageVectors(
    _In_opt_ PDEVICE_OBJECT Owner,
    _In_ ULONG Vector)
{
#if (NTDDI_VERSION >= NTDDI_WIN7)
    GROUP_AFFINITY Affinity = { 0 };

    Affinity.Mask = KeQueryActiveProcessors();
    HalFreeMessageTargetOverride(Owner, Vector, &Affinity);
#else
    HalFreeMessageTargetOverride(Owner, Vector, KeQueryActiveProcessors());
#endif
}

/* A HAL without an APIC has no messages, and neither has an old processor */
VOID
AcpiInitializeMessages(VOID)
{
    ULONG Vector;
    KIRQL Irql;

    KeInitializeGuardedMutex(&AcpiMessageLock);

    if (NT_SUCCESS(AcpiAllocateMessageVectors(NULL, 1, &Vector, &Irql)))
    {
        AcpiFreeMessageVectors(NULL, Vector);
        AcpiMessagesSupported = TRUE;
    }
}

/* Asks for a message ID; nothing fits the requirement if there are no messages,
 * and the device gets the alternative, its interrupt line */
VOID
AcpiTranslateMessageRequirement(
    _Inout_ PIO_RESOURCE_DESCRIPTOR Descriptor)
{
    if (AcpiMessagesSupported)
    {
        Descriptor->u.Interrupt.MinimumVector = ACPI_MESSAGE_ID_BASE;
        Descriptor->u.Interrupt.MaximumVector = ACPI_MESSAGE_ID_BASE + ACPI_MESSAGE_ID_COUNT - 1;
    }
    else
    {
        Descriptor->u.Interrupt.MinimumVector = 2;
        Descriptor->u.Interrupt.MaximumVector = 1;
    }
}

/* Turns the ID the arbiter assigned into the raw resource of the device, which
 * is u.MessageInterrupt.Raw: the level holds the message count in its upper half */
NTSTATUS
AcpiAssignMessages(
    _In_ ULONG AlternativesCount,
    _In_reads_(AlternativesCount) PIO_RESOURCE_DESCRIPTOR Alternatives,
    _Inout_ PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor)
{
    ULONG Index, Count;

    for (Index = 0; Index < AlternativesCount; Index++)
    {
        PIO_RESOURCE_DESCRIPTOR Requirement = &Alternatives[Index];

        if (Requirement->Type != CmResourceTypeInterrupt ||
            !(Requirement->Flags & CM_RESOURCE_INTERRUPT_MESSAGE))
        {
            continue;
        }

        Count = Requirement->u.Interrupt.MaximumVector - Requirement->u.Interrupt.MinimumVector + 1;
        Descriptor->u.Interrupt.Level = Count << 16;
        Descriptor->u.Interrupt.Affinity = 0;
#if (NTDDI_VERSION >= NTDDI_VISTA)
        if ((Requirement->Flags & CM_RESOURCE_INTERRUPT_POLICY_INCLUDED) &&
            Requirement->u.Interrupt.AffinityPolicy == IrqPolicySpecifiedProcessors)
        {
            Descriptor->u.Interrupt.Affinity = Requirement->u.Interrupt.TargetedProcessors;
        }
#endif
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_PARAMETER;
}

/* The HAL only aims a message at several processors in the flat APIC mode */
static
KAFFINITY
AcpiMessageProcessors(
    _In_ ULONG Vector,
    _In_ KAFFINITY Wanted)
{
    KAFFINITY Active = KeQueryActiveProcessors();
    KAFFINITY Processors = (Wanted & Active) ? (Wanted & Active) : Active;
#if defined(_M_IX86) || defined(_M_AMD64)
    HAL_MESSAGE_SIGNAL_TARGET_REQUEST Request;
    INTERRUPT_CONNECTION_DATA Routed;

    if (Processors & (Processors - 1))
    {
        RtlZeroMemory(&Request, sizeof(Request));
        Request.InterruptTargetType = TargetApic;
        Request.ApicTarget.InterruptVector = Vector;
#if (NTDDI_VERSION >= NTDDI_WIN7)
        Request.ApicTarget.TargetProcessors.Mask = Processors;
#else
        Request.ApicTarget.TargetProcessors = Processors;
#endif
        Request.ApicTarget.ApicDestinationMode = ApicDestinationModeLogicalFlat;
        if (NT_SUCCESS(HalGetMessageRoutingInfo(&Request, &Routed)))
            return Processors;
    }
#endif

    return Processors & (~Processors + 1);
}

/* Turns the raw resource of the device into its vectors */
NTSTATUS
AcpiTranslateMessages(
    _In_ PDEVICE_OBJECT Owner,
    _Inout_ PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor)
{
    ULONG Count = Descriptor->u.Interrupt.Level >> 16;
    ULONG Id = Descriptor->u.Interrupt.Vector - ACPI_MESSAGE_ID_BASE;
    ACPI_MESSAGE_GRANT *Grant;
    NTSTATUS Status = STATUS_SUCCESS;

    if (Id >= ACPI_MESSAGE_ID_COUNT || Count == 0)
        return STATUS_INVALID_PARAMETER;

    Grant = &AcpiMessageGrants[Id];
    KeAcquireGuardedMutex(&AcpiMessageLock);

    if (Grant->Count != 0 && (Grant->Owner != Owner || Grant->Count != Count))
    {
        AcpiFreeMessageVectors(Grant->Owner, Grant->Vector);
        Grant->Count = 0;
    }

    if (Grant->Count == 0)
    {
        Status = AcpiAllocateMessageVectors(Owner, Count, &Grant->Vector, &Grant->Irql);
        if (NT_SUCCESS(Status))
        {
            Grant->Owner = Owner;
            Grant->Count = Count;
        }
        else
        {
            DPRINT1("No vectors for %lu message(s) of %p (0x%lx)\n", Count, Owner, Status);
        }
    }

    if (NT_SUCCESS(Status))
    {
        Descriptor->u.Interrupt.Level = Grant->Irql;
        Descriptor->u.Interrupt.Vector = Grant->Vector;
        Descriptor->u.Interrupt.Affinity = AcpiMessageProcessors(Grant->Vector,
                                                                 Descriptor->u.Interrupt.Affinity);
    }

    KeReleaseGuardedMutex(&AcpiMessageLock);
    return Status;
}
