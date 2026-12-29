/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Where drivers find what they import, export driver
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <ntddk.h>

DRIVER_INITIALIZE DriverEntry;

/* The test asks for a failure with the value Fail in the service key */
NTSTATUS
NTAPI
DllInitialize(
    _In_ PUNICODE_STRING RegistryPath)
{
    RTL_QUERY_REGISTRY_TABLE Query[2];
    ULONG Fail = 0, Zero = 0;

    RtlZeroMemory(Query, sizeof(Query));
    Query[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Query[0].Name = L"Fail";
    Query[0].EntryContext = &Fail;
    Query[0].DefaultType = REG_DWORD;
    Query[0].DefaultData = &Zero;
    Query[0].DefaultLength = sizeof(Zero);
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE,
                                           RegistryPath->Buffer,
                                           Query,
                                           NULL,
                                           NULL)))
    {
        Fail = 0;
    }

    return Fail ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
}

NTSTATUS
NTAPI
DllUnload(VOID)
{
    return STATUS_SUCCESS;
}

ULONG
NTAPI
MmImportLibValue(VOID)
{
    return 297;
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);
    return STATUS_SUCCESS;
}
