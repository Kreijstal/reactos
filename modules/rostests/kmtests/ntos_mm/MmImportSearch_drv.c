/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Where drivers find what they import, importing driver
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <ntddk.h>

NTKERNELAPI ULONG NTAPI MmImportLibValue(VOID);

DRIVER_INITIALIZE DriverEntry;
static DRIVER_UNLOAD DriverUnload;

static
VOID
NTAPI
DriverUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);

    DriverObject->DriverUnload = DriverUnload;
    return MmImportLibValue() == 297 ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}
