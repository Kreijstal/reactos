/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel-Mode Test Suite ExGetSystemFirmwareTable test
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

typedef NTSTATUS (NTAPI *PFN_EX_GET_SYSTEM_FIRMWARE_TABLE)(ULONG, ULONG, PVOID, ULONG, PULONG);

#define SIG_RSMB 'RSMB'

START_TEST(ExFirmwareTable)
{
    PFN_EX_GET_SYSTEM_FIRMWARE_TABLE pExGetSystemFirmwareTable;
    PSYSTEM_FIRMWARE_TABLE_INFORMATION Info;
    ULONG Length, Length2, InfoLength;
    PUCHAR Table;
    NTSTATUS Status;

    pExGetSystemFirmwareTable = (PFN_EX_GET_SYSTEM_FIRMWARE_TABLE)
        KmtGetSystemRoutineAddress(L"ExGetSystemFirmwareTable");

    if (GetNTVersion() < _WIN32_WINNT_WIN8)
    {
        ok(pExGetSystemFirmwareTable == NULL, "ExGetSystemFirmwareTable is exported before Windows 8\n");
        return;
    }
    ok(pExGetSystemFirmwareTable != NULL, "ExGetSystemFirmwareTable is not exported\n");
    if (pExGetSystemFirmwareTable == NULL)
        return;

    /* The size query */
    Length = 0xdeadbeef;
    Status = pExGetSystemFirmwareTable(SIG_RSMB, 0, NULL, 0, &Length);
    ok_eq_hex(Status, STATUS_BUFFER_TOO_SMALL);
    ok(Length > 8 && Length < 0x100000, "Length = %lu\n", Length);
    if (Status != STATUS_BUFFER_TOO_SMALL || Length <= 8 || Length >= 0x100000)
        return;

    Table = ExAllocatePoolWithTag(NonPagedPool, Length, 'tFmK');
    ok(Table != NULL, "allocation failed\n");
    if (Table == NULL)
        return;

    /* Too small a buffer reports the size again */
    Length2 = 0;
    Status = pExGetSystemFirmwareTable(SIG_RSMB, 0, Table, Length - 1, &Length2);
    ok_eq_hex(Status, STATUS_BUFFER_TOO_SMALL);
    ok_eq_ulong(Length2, Length);

    Length2 = 0;
    Status = pExGetSystemFirmwareTable(SIG_RSMB, 0, Table, Length, &Length2);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Length2, Length);

    /* It is the same table NtQuerySystemInformation returns */
    InfoLength = FIELD_OFFSET(SYSTEM_FIRMWARE_TABLE_INFORMATION, TableBuffer) + Length;
    Info = ExAllocatePoolWithTag(NonPagedPool, InfoLength, 'tFmK');
    ok(Info != NULL, "allocation failed\n");
    if (Info != NULL)
    {
        RtlZeroMemory(Info, InfoLength);
        Info->ProviderSignature = SIG_RSMB;
        Info->Action = SystemFirmwareTable_Get;
        Info->TableID = 0;
        Info->TableBufferLength = Length;
        Status = ZwQuerySystemInformation(SystemFirmwareTableInformation, Info, InfoLength, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok_eq_ulong(Info->TableBufferLength, Length);
        if (NT_SUCCESS(Status) && Info->TableBufferLength == Length)
            ok(RtlCompareMemory(Info->TableBuffer, Table, Length) == Length, "tables differ\n");
        ExFreePoolWithTag(Info, 'tFmK');
    }

    ExFreePoolWithTag(Table, 'tFmK');
}
