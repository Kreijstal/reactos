/*
 * PROJECT:         ReactOS api tests
 * LICENSE:         See COPYING in the top level directory
 * PURPOSE:         Test for NtCreateFile
 * PROGRAMMER:      Aleksandar Andrejevic <theflash AT sdf DOT lonestar DOT org>
 */

#include "precomp.h"

static NTSTATUS
OpenTestFile(PUNICODE_STRING Name, PHANDLE Handle, ACCESS_MASK Access,
             ULONG Share, ULONG Disposition, ULONG Options)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK StatusBlock;

    InitializeObjectAttributes(&ObjectAttributes, Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    *Handle = NULL;
    return NtCreateFile(Handle,
                        Access | SYNCHRONIZE,
                        &ObjectAttributes,
                        &StatusBlock,
                        NULL,
                        FILE_ATTRIBUTE_NORMAL,
                        Share,
                        Disposition,
                        Options | FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT,
                        NULL,
                        0);
}

/* An open for backup intent gets its access from the backup and restore
 * privileges.  The file system must still see the whole access the caller
 * gets, for the share access of the file and for its own checks: a file
 * opened that way for writing denies an open that does not share writing,
 * and an extending write-through write goes through (fastfat asserted that
 * the file object has write access, #1515) */
static void
TestBackupIntentAccess(void)
{
    WCHAR TempPath[MAX_PATH], FileName[MAX_PATH];
    UNICODE_STRING Name;
    HANDLE Handle, Handle2;
    IO_STATUS_BLOCK StatusBlock;
    LARGE_INTEGER Offset;
    BOOLEAN WasBackup, WasRestore;
    NTSTATUS Status, BackupStatus, RestoreStatus;
    CHAR Data[512];

    BackupStatus = RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, TRUE, FALSE, &WasBackup);
    RestoreStatus = RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, TRUE, FALSE, &WasRestore);
    if (!NT_SUCCESS(BackupStatus) || !NT_SUCCESS(RestoreStatus))
    {
        skip("No backup and restore privileges (0x%lx, 0x%lx)\n", BackupStatus, RestoreStatus);
        goto Restore;
    }

    /* The temporary directory, else the current one */
    if ((!GetTempPathW(_countof(TempPath), TempPath) ||
         !GetTempFileNameW(TempPath, L"bki", 0, FileName)) &&
        (!GetCurrentDirectoryW(_countof(TempPath), TempPath) ||
         !GetTempFileNameW(TempPath, L"bki", 0, FileName)))
    {
        skip("No temporary file (%lu)\n", GetLastError());
        goto Restore;
    }
    if (!RtlDosPathNameToNtPathName_U(FileName, &Name, NULL, NULL))
    {
        skip("RtlDosPathNameToNtPathName_U failed\n");
        goto Restore;
    }
    trace("Backup intent test file %ls\n", Name.Buffer);

    /* Write access granted by the restore privilege */
    Status = OpenTestFile(&Name, &Handle, FILE_GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OVERWRITE_IF,
                          FILE_OPEN_FOR_BACKUP_INTENT | FILE_WRITE_THROUGH);
    ok_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Status = OpenTestFile(&Name, &Handle2, FILE_GENERIC_READ, FILE_SHARE_READ, FILE_OPEN, 0);
        ok_hex(Status, STATUS_SHARING_VIOLATION);
        if (NT_SUCCESS(Status))
            NtClose(Handle2);

        /* Extend the file, write-through */
        RtlFillMemory(Data, sizeof(Data), 'b');
        Offset.QuadPart = 0;
        Status = NtWriteFile(Handle, NULL, NULL, NULL, &StatusBlock, Data, sizeof(Data), &Offset, NULL);
        ok_hex(Status, STATUS_SUCCESS);
        ok_eq_ulongptr(StatusBlock.Information, sizeof(Data));
        NtClose(Handle);
    }

    /* Read access granted by the backup privilege */
    Status = OpenTestFile(&Name, &Handle, FILE_GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                          FILE_OPEN_FOR_BACKUP_INTENT);
    ok_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Status = OpenTestFile(&Name, &Handle2, FILE_GENERIC_WRITE, FILE_SHARE_WRITE, FILE_OPEN, 0);
        ok_hex(Status, STATUS_SHARING_VIOLATION);
        if (NT_SUCCESS(Status))
            NtClose(Handle2);
        NtClose(Handle);
    }

    RtlFreeUnicodeString(&Name);
    DeleteFileW(FileName);

Restore:
    if (NT_SUCCESS(BackupStatus))
        RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, WasBackup, FALSE, &WasBackup);
    if (NT_SUCCESS(RestoreStatus))
        RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, WasRestore, FALSE, &WasRestore);
}

START_TEST(NtCreateFile)
{
    NTSTATUS Status;
    HANDLE FileHandle;
    IO_STATUS_BLOCK StatusBlock;

    Status = NtCreateFile(&FileHandle,
                          FILE_READ_DATA,
                          (POBJECT_ATTRIBUTES)(ULONG_PTR)0xCCCCCCCCCCCCCCC8ULL,
                          &StatusBlock,
                          NULL,
                          FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ,
                          FILE_OPEN_IF,
                          FILE_NON_DIRECTORY_FILE,
                          NULL,
                          0);

    ok_hex(Status, STATUS_ACCESS_VIOLATION);

    Status = NtCreateFile(&FileHandle,
                          FILE_READ_DATA,
                          (POBJECT_ATTRIBUTES)(ULONG_PTR)0xCCCCCCCCCCCCCCCFULL,
                          &StatusBlock,
                          NULL,
                          FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ,
                          FILE_OPEN_IF,
                          FILE_NON_DIRECTORY_FILE,
                          NULL,
                          0);

    ok_hex(Status, STATUS_DATATYPE_MISALIGNMENT);

    TestBackupIntentAccess();
}
