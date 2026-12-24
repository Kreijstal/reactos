/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that nobody but Mm can open the data of a paging file on NTFS
 */

#include <kmt_test.h>
#include <ndk/iofuncs.h>

/*
 * NTFS does the I/O of Mm to the clusters it looked up when the paging file
 * was created. So nobody may get at the file who could change them.
 */

static NTSTATUS
OpenPagingFile(PUNICODE_STRING Name, ACCESS_MASK Access, PHANDLE Handle)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;

    InitializeObjectAttributes(&ObjectAttributes, Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    return NtOpenFile(Handle,
                      Access | SYNCHRONIZE,
                      &ObjectAttributes,
                      &IoStatus,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                      FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
}

START_TEST(NtfsPagingFile)
{
    static const ACCESS_MASK DataAccess[] = { FILE_READ_DATA, FILE_WRITE_DATA, FILE_APPEND_DATA,
                                              FILE_READ_DATA | FILE_WRITE_DATA };
    /* The default name, on the drive of the system */
    WCHAR NameBuffer[] = L"\\??\\C:\\pagefile.sys";
    UNICODE_STRING Name;
    union
    {
        FILE_FS_ATTRIBUTE_INFORMATION Info;
        UCHAR Buffer[sizeof(FILE_FS_ATTRIBUTE_INFORMATION) + 32 * sizeof(WCHAR)];
    } Fs;
    IO_STATUS_BLOCK IoStatus;
    HANDLE Handle;
    NTSTATUS Status;
    ULONG i;

    NameBuffer[4] = SharedUserData->NtSystemRoot[0];
    RtlInitUnicodeString(&Name, NameBuffer);

    /* This much is allowed */
    Status = OpenPagingFile(&Name, FILE_READ_ATTRIBUTES, &Handle);
    if (skip(Status != STATUS_OBJECT_NAME_NOT_FOUND, "No paging file on the system drive\n"))
        return;
    ok(Status == STATUS_SUCCESS, "Opening %wZ gave 0x%lx\n", &Name, Status);
    if (!NT_SUCCESS(Status))
        return;

    Status = NtQueryVolumeInformationFile(Handle, &IoStatus, &Fs, sizeof(Fs), FileFsAttributeInformation);
    ok_eq_hex(Status, STATUS_SUCCESS);
    NtClose(Handle);
    if (skip(NT_SUCCESS(Status) &&
             Fs.Info.FileSystemNameLength == 4 * sizeof(WCHAR) &&
             !memcmp(Fs.Info.FileSystemName, L"NTFS", 4 * sizeof(WCHAR)),
             "The paging file is not on NTFS\n"))
    {
        return;
    }

    for (i = 0; i < RTL_NUMBER_OF(DataAccess); i++)
    {
        Status = OpenPagingFile(&Name, DataAccess[i], &Handle);
        ok(Status == STATUS_SHARING_VIOLATION, "Access 0x%lx gave 0x%lx\n", DataAccess[i], Status);
        if (NT_SUCCESS(Status))
            NtClose(Handle);
    }
}
