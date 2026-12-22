/*
 * PROJECT:     ReactOS ACPI bus driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Vectors of message signaled interrupts
 * COPYRIGHT:   Copyright 2026 ReactOS Project
 */

#pragma once

VOID
AcpiInitializeMessages(VOID);

VOID
AcpiTranslateMessageRequirement(
    _Inout_ PIO_RESOURCE_DESCRIPTOR Descriptor);

NTSTATUS
AcpiAssignMessages(
    _In_ ULONG AlternativesCount,
    _In_reads_(AlternativesCount) PIO_RESOURCE_DESCRIPTOR Alternatives,
    _Inout_ PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor);

NTSTATUS
AcpiTranslateMessages(
    _In_ PDEVICE_OBJECT Owner,
    _Inout_ PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor);
