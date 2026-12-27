/*
 * PROJECT:         ReactOS kernel-mode tests
 * LICENSE:         LGPLv2+ - See COPYING.LIB in the top level directory
 * PURPOSE:         Kernel-Mode Test Suite - NTFS directory $I30 B-Tree index
 * PROGRAMMER:      ReactOS Team
 *
 * Populates a directory on a writable NTFS volume with enough scattered-order
 * entries to force a non-resident $INDEX_ALLOCATION B-Tree with several node
 * splits, then verifies every create succeeds, every name is found afterwards,
 * and a FILE_CREATE of an existing name reports STATUS_OBJECT_NAME_COLLISION
 * rather than re-inserting a duplicate key (which trips the NtfsInsertKey
 * ASSERT(Comparison != 0) in btree.c and corrupts the directory index).
 *
 * Does the same with a directory whose file record is so full that attributes,
 * the $INDEX_ROOT among them, live in extension records.
 */

#include <kmt_test.h>
#include "NtfsKmt.h"

#define FILE_COUNT       1500

/* Scatter insertion order the way a real archive extraction does, instead of
 * inserting in already-sorted order (which only ever appends to the rightmost
 * leaf and never exercises interior splits). 64-bit math is mandatory: a 32-bit
 * (i * 2654435761) overflows and stops being a bijection, fabricating duplicate
 * names. With gcd(2654435761,1500)==1 the 64-bit form is a true permutation. */
#define SCATTER(i)  ((ULONG)(((ULONGLONG)(i) * 2654435761ull) % FILE_COUNT))

/* Build the Nth test file name. The variable part is a bijective base-26 word
 * (a, b, ... z, aa, ab, ...), so names span several lengths and many are
 * prefixes of one another - exactly the shape of the ncurses man set that the
 * install extracts (curs_in.3x.gz, curs_inch.3x.gz, curs_inchstr.3x.gz, ...).
 * Mixed-length keys exercise the $I30 B-Tree's interior separator-key
 * navigation and the "shorter key is a prefix of the longer" comparison branch
 * that uniform fixed-width names never reach. */
static
VOID
BuildName(
    _Out_writes_(MAX_PATH) PWCHAR Path,
    _In_ PCWSTR Dir,
    _In_ ULONG Index)
{
    WCHAR rev[8];
    WCHAR word[8];
    WCHAR tail[64];
    ULONG n = Index + 1;   /* 1-based so index 0 maps to "a" */
    ULONG len = 0;
    ULONG tailLen;
    ULONG k;

    while (n > 0 && len < RTL_NUMBER_OF(rev))
    {
        rev[len++] = (WCHAR)(L'a' + (n - 1) % 26);
        n = (n - 1) / 26;
    }
    for (k = 0; k < len; k++)
        word[k] = rev[len - 1 - k];
    word[len] = UNICODE_NULL;

    /* The base-26 word is unique per index; append a 'x' run of index-dependent
     * length (delimited by '_' so it can never collide with another word) to
     * spread the full name length over 12..62 chars, matching the real man3
     * directory the install extracts. */
    tailLen = Index % 48;
    for (k = 0; k < tailLen; k++)
        tail[k] = L'x';
    tail[tailLen] = UNICODE_NULL;

    RtlStringCchPrintfW(Path, MAX_PATH, L"%ls\\curs_%ls_%ls.3x.gz", Dir, word, tail);
}

static
NTSTATUS
CreateOne(
    _In_ PCWSTR FullPath,
    _In_ ULONG Disposition,
    _In_ ULONG Options,
    _Out_opt_ PULONG_PTR Information)
{
    NTSTATUS Status;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE handle;

    RtlInitUnicodeString(&name, FullPath);
    InitializeObjectAttributes(&oa, &name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);
    iosb.Status = 0xFFFFFFFF;
    iosb.Information = 0xFFFFFFFF;
    Status = ZwCreateFile(&handle,
                          GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
                          &oa, &iosb, NULL,
                          FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ | FILE_SHARE_WRITE,
                          Disposition,
                          Options | FILE_SYNCHRONOUS_IO_NONALERT,
                          NULL, 0);
    if (Information != NULL)
        *Information = NT_SUCCESS(Status) ? iosb.Information : 0;
    if (NT_SUCCESS(Status))
        ZwClose(handle);
    return Status;
}

static
NTSTATUS
DeleteOne(
    _In_ PCWSTR FullPath)
{
    NTSTATUS Status;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE handle;

    FILE_DISPOSITION_INFORMATION disp;

    RtlInitUnicodeString(&name, FullPath);
    InitializeObjectAttributes(&oa, &name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);
    /* The canonical delete (what DeleteFileW / rmdir do): open with DELETE
     * access, set FileDispositionInformation.DeleteFile, close. The record and
     * its $I30 directory entry must be gone afterwards. */
    Status = ZwCreateFile(&handle,
                          DELETE | SYNCHRONIZE,
                          &oa, &iosb, NULL,
                          FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN,
                          FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT,
                          NULL, 0);
    if (!NT_SUCCESS(Status))
        return Status;

    disp.DeleteFile = TRUE;
    Status = ZwSetInformationFile(handle, &iosb, &disp, sizeof(disp),
                                  FileDispositionInformation);
    ZwClose(handle);
    return Status;
}

static
NTSTATUS
DeleteDirectoryOne(
    _In_ PCWSTR FullPath)
{
    NTSTATUS Status;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE handle;
    FILE_DISPOSITION_INFORMATION disp;

    RtlInitUnicodeString(&name, FullPath);
    InitializeObjectAttributes(&oa, &name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);
    Status = ZwCreateFile(&handle,
                          DELETE | SYNCHRONIZE,
                          &oa, &iosb, NULL,
                          FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN,
                          FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT,
                          NULL, 0);
    if (!NT_SUCCESS(Status))
        return Status;

    disp.DeleteFile = TRUE;
    Status = ZwSetInformationFile(handle, &iosb, &disp, sizeof(disp),
                                  FileDispositionInformation);
    ZwClose(handle);
    return Status;
}

static
NTSTATUS
RenameOne(
    _In_ PCWSTR SourcePath,
    _In_ PCWSTR TargetPath,
    _In_ ULONG Options)
{
    NTSTATUS Status;
    UNICODE_STRING sourceName;
    UNICODE_STRING targetName;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE handle;
    PFILE_RENAME_INFORMATION renameInfo;
    SIZE_T renameInfoSize;

    RtlInitUnicodeString(&sourceName, SourcePath);
    RtlInitUnicodeString(&targetName, TargetPath);
    InitializeObjectAttributes(&oa, &sourceName,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);
    Status = ZwCreateFile(&handle,
                          DELETE | SYNCHRONIZE,
                          &oa, &iosb, NULL,
                          FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN,
                          Options | FILE_SYNCHRONOUS_IO_NONALERT,
                          NULL, 0);
    if (!NT_SUCCESS(Status))
        return Status;

    renameInfoSize = FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName) +
                     targetName.Length;
    renameInfo = ExAllocatePoolWithTag(NonPagedPool, renameInfoSize, 'rftN');
    if (renameInfo == NULL)
    {
        ZwClose(handle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(renameInfo, renameInfoSize);
    renameInfo->ReplaceIfExists = FALSE;
    renameInfo->RootDirectory = NULL;
    renameInfo->FileNameLength = targetName.Length;
    RtlCopyMemory(renameInfo->FileName, targetName.Buffer, targetName.Length);

    Status = ZwSetInformationFile(handle, &iosb, renameInfo,
                                  (ULONG)renameInfoSize,
                                  FileRenameInformation);
    ExFreePoolWithTag(renameInfo, 'rftN');
    ZwClose(handle);
    return Status;
}

/* Open an existing file with FILE_DELETE_ON_CLOSE and close it: the record and
 * its $I30 entry must be gone afterwards (the alternate delete disposition,
 * relied on by cygwin/msys2 unlink and temp files). */
static
NTSTATUS
DeleteOnCloseOne(
    _In_ PCWSTR FullPath)
{
    NTSTATUS Status;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE handle;

    RtlInitUnicodeString(&name, FullPath);
    InitializeObjectAttributes(&oa, &name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);
    Status = ZwCreateFile(&handle,
                          DELETE | SYNCHRONIZE,
                          &oa, &iosb, NULL,
                          FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN,
                          FILE_NON_DIRECTORY_FILE | FILE_DELETE_ON_CLOSE |
                              FILE_SYNCHRONOUS_IO_NONALERT,
                          NULL, 0);
    if (NT_SUCCESS(Status))
        ZwClose(handle);
    return Status;
}

static
VOID
NtfsDirIndexTest(VOID)
{
    NTSTATUS Status;
    WCHAR root[MAX_PATH];
    WCHAR dirPath[MAX_PATH];
    WCHAR filePath[MAX_PATH];
    ULONG i;
    ULONG created = 0, createFail = 0;
    ULONG missing = 0, collisionOk = 0, collisionBad = 0;

    if (!NtfsKmtFindVolume(root, NULL))
    {
        ok(FALSE, "No writable NTFS volume found (attach an NTFS data disk)\n");
        return;
    }

    RtlStringCchPrintfW(dirPath, RTL_NUMBER_OF(dirPath), L"%lskmt_ntfs_idx", root);

    /* Create the test directory (open if it survived a prior run). */
    Status = CreateOne(dirPath, FILE_OPEN_IF, FILE_DIRECTORY_FILE, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    /* Remove any survivors of a previous run so the directory starts empty;
     * otherwise leftover entries make Phase 1's FILE_CREATE collide and mask
     * the real result. (The data disk is reused across runs.) */
    for (i = 0; i < FILE_COUNT; i++)
    {
        BuildName(filePath, dirPath, i);
        DeleteOne(filePath);
    }

    /* Phase 1: populate, scattered order, every create must succeed. This is
     * what the msys2 extraction does to the ncurses man directory. A buggy
     * NtfsInsertKey trips ASSERT(Comparison != 0) here (recorded as a FAIL by
     * the kmtest SEH wrapper under FLG_DISABLE_DEBUG_PROMPTS). */
    for (i = 0; i < FILE_COUNT; i++)
    {
        BuildName(filePath, dirPath, SCATTER(i));
        Status = CreateOne(filePath, FILE_CREATE, FILE_NON_DIRECTORY_FILE, NULL);
        if (NT_SUCCESS(Status))
            created++;
        else
        {
            createFail++;
            if (createFail <= 5)
                trace("create #%lu (%05u) failed: 0x%lx\n", i, SCATTER(i), Status);
        }
    }
    trace("Phase 1: created %lu/%u files (%lu failures)\n",
          created, FILE_COUNT, createFail);
    ok(created == FILE_COUNT, "Expected %u created, got %lu\n", FILE_COUNT, created);

    /* Phase 2: every name must be found by an open (lookup must agree with the
     * inserts). A miss here means the index lookup descends the B-Tree wrong. */
    for (i = 0; i < FILE_COUNT; i++)
    {
        BuildName(filePath, dirPath, i);
        Status = CreateOne(filePath, FILE_OPEN, FILE_NON_DIRECTORY_FILE, NULL);
        if (!NT_SUCCESS(Status))
        {
            missing++;
            if (missing <= 5)
                trace("lookup miss %05u: 0x%lx\n", i, Status);
        }
    }
    trace("Phase 2: %lu of %u names not found by lookup\n", missing, FILE_COUNT);
    ok(missing == 0, "Expected 0 lookup misses, got %lu\n", missing);

    /* Phase 3: FILE_CREATE of an existing name must report a collision, never
     * succeed (a success means lookup missed -> a duplicate key would be
     * inserted, exactly the install-time corruption). */
    for (i = 0; i < FILE_COUNT; i++)
    {
        BuildName(filePath, dirPath, i);
        Status = CreateOne(filePath, FILE_CREATE, FILE_NON_DIRECTORY_FILE, NULL);
        if (Status == STATUS_OBJECT_NAME_COLLISION)
            collisionOk++;
        else if (NT_SUCCESS(Status))
        {
            collisionBad++;
            if (collisionBad <= 5)
                trace("DUP-INSERT: FILE_CREATE of existing %05u SUCCEEDED\n", i);
        }
    }
    trace("Phase 3: %lu correct collisions, %lu wrong successes\n",
          collisionOk, collisionBad);
    ok(collisionBad == 0, "FILE_CREATE of existing name succeeded %lu times (duplicate key)\n",
       collisionBad);
    ok(collisionOk == FILE_COUNT, "Expected %u collisions, got %lu\n",
       FILE_COUNT, collisionOk);

    /* Phase 4: re-write every existing name with FILE_OVERWRITE_IF then
     * FILE_SUPERSEDE - this is what archive extraction does when the same path
     * is emitted twice (flattened hardlinks). Must OPEN the existing record and
     * NOT add a second $I30 key; a buggy path re-inserts and trips
     * NtfsInsertKey ASSERT(Comparison != 0) (the install-time crash). */
    {
        ULONG overOk = 0, overBad = 0, supOk = 0, supBad = 0;
        for (i = 0; i < FILE_COUNT; i++)
        {
            ULONG_PTR info = 0;
            BuildName(filePath, dirPath, i);
            Status = CreateOne(filePath, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE, &info);
            if (NT_SUCCESS(Status) && info == FILE_OVERWRITTEN)
                overOk++;
            else
            {
                overBad++;
                if (overBad <= 5)
                    trace("overwrite %05u: status=0x%lx info=%Iu\n", i, Status, info);
            }
        }
        for (i = 0; i < FILE_COUNT; i++)
        {
            ULONG_PTR info = 0;
            BuildName(filePath, dirPath, i);
            Status = CreateOne(filePath, FILE_SUPERSEDE, FILE_NON_DIRECTORY_FILE, &info);
            if (NT_SUCCESS(Status) && info == FILE_SUPERSEDED)
                supOk++;
            else
            {
                supBad++;
                if (supBad <= 5)
                    trace("supersede %05u: status=0x%lx info=%Iu\n", i, Status, info);
            }
        }
        trace("Phase 4: overwrite ok=%lu bad=%lu; supersede ok=%lu bad=%lu\n",
              overOk, overBad, supOk, supBad);
        ok(overBad == 0, "FILE_OVERWRITE_IF must succeed and report FILE_OVERWRITTEN, failed %lu times\n", overBad);
        ok(supBad == 0, "FILE_SUPERSEDE must succeed and report FILE_SUPERSEDED, failed %lu times\n", supBad);
    }

    /* Phase 5: the install's real shape - rmdir /s /q then re-extract. Delete
     * every entry, confirm each is gone (lookup must MISS, proving the $I30 key
     * was actually removed), then re-create all in scattered order. A
     * dangling-$I30 producer leaves a stale key behind: the re-create then
     * either collides on a name whose record was deleted (wrong COLLISION) or
     * lookup-misses a live entry and inserts a duplicate key -> the btree.c
     * ASSERT(Comparison != 0). Several cycles shake the producer out. */
    {
        ULONG cycle;
        ULONG delFail = 0, stale = 0, recreFail = 0, recreMiss = 0;

        for (cycle = 0; cycle < 4; cycle++)
        {
            for (i = 0; i < FILE_COUNT; i++)
            {
                BuildName(filePath, dirPath, i);
                Status = DeleteOne(filePath);
                if (!NT_SUCCESS(Status))
                {
                    delFail++;
                    if (delFail <= 5)
                        trace("cycle %lu delete %05u: 0x%lx\n", cycle, i, Status);
                }
            }
            /* every name must now be gone */
            for (i = 0; i < FILE_COUNT; i++)
            {
                BuildName(filePath, dirPath, i);
                Status = CreateOne(filePath, FILE_OPEN, FILE_NON_DIRECTORY_FILE, NULL);
                if (NT_SUCCESS(Status))
                {
                    stale++;
                    if (stale <= 5)
                        trace("cycle %lu STALE: %05u still openable after delete\n", cycle, i);
                }
            }
            /* re-extract: re-create all in scattered order */
            for (i = 0; i < FILE_COUNT; i++)
            {
                BuildName(filePath, dirPath, SCATTER(i));
                Status = CreateOne(filePath, FILE_CREATE, FILE_NON_DIRECTORY_FILE, NULL);
                if (!NT_SUCCESS(Status))
                {
                    recreFail++;
                    if (recreFail <= 5)
                        trace("cycle %lu re-create %05u: 0x%lx\n", cycle, SCATTER(i), Status);
                }
            }
            /* and every re-created name must be found again */
            for (i = 0; i < FILE_COUNT; i++)
            {
                BuildName(filePath, dirPath, i);
                Status = CreateOne(filePath, FILE_OPEN, FILE_NON_DIRECTORY_FILE, NULL);
                if (!NT_SUCCESS(Status))
                {
                    recreMiss++;
                    if (recreMiss <= 5)
                        trace("cycle %lu re-lookup miss %05u: 0x%lx\n", cycle, i, Status);
                }
            }
            trace("Phase 5 cycle %lu: delFail=%lu stale=%lu recreFail=%lu recreMiss=%lu\n",
                  cycle, delFail, stale, recreFail, recreMiss);
        }
        ok(delFail == 0, "delete failed %lu times across cycles\n", delFail);
        ok(stale == 0, "stale $I30 entry survived delete %lu times (dangling index)\n", stale);
        ok(recreFail == 0, "re-create failed %lu times (stale key collision / dup-insert)\n", recreFail);
        ok(recreMiss == 0, "re-created name not found %lu times\n", recreMiss);
    }

    /* Phase 6: FILE_DELETE_ON_CLOSE must actually remove the file (the records
     * still exist from Phase 5's last re-create). Delete each via delete-on-
     * close, then confirm each is gone - a create that ignored the disposition
     * leaves every entry behind (dangling $I30) and a same-name create collides. */
    {
        ULONG docFail = 0, docStale = 0;
        for (i = 0; i < FILE_COUNT; i++)
        {
            BuildName(filePath, dirPath, i);
            Status = DeleteOnCloseOne(filePath);
            if (!NT_SUCCESS(Status))
            {
                docFail++;
                if (docFail <= 5)
                    trace("delete-on-close %05u: 0x%lx\n", i, Status);
            }
        }
        for (i = 0; i < FILE_COUNT; i++)
        {
            BuildName(filePath, dirPath, i);
            Status = CreateOne(filePath, FILE_OPEN, FILE_NON_DIRECTORY_FILE, NULL);
            if (NT_SUCCESS(Status))
            {
                docStale++;
                if (docStale <= 5)
                    trace("delete-on-close STALE: %05u still openable\n", i);
            }
        }
        trace("Phase 6: delete-on-close fail=%lu stale=%lu\n", docFail, docStale);
        ok(docFail == 0, "delete-on-close open failed %lu times\n", docFail);
        ok(docStale == 0, "FILE_DELETE_ON_CLOSE left %lu files behind (disposition ignored)\n", docStale);
    }

    /* Phase 7: package installers commonly stage a populated .tmpUpdate
     * directory and then atomically rename it into place. Directory rename is
     * supported by Windows NTFS and must not fall back to copy/delete: the
     * fallback churn is exactly what exposed the MSYS2 install-time index
     * corruption on ReactOS. */
    {
        WCHAR tempDir[MAX_PATH];
        WCHAR finalDir[MAX_PATH];
        ULONG renameCreateFail = 0;
        ULONG renamedMissing = 0;

        RtlStringCchPrintfW(tempDir, RTL_NUMBER_OF(tempDir),
                            L"%ls\\.tmpUpdate", dirPath);
        RtlStringCchPrintfW(finalDir, RTL_NUMBER_OF(finalDir),
                            L"%ls\\pkg_final", dirPath);

        for (i = 0; i < 384; i++)
        {
            BuildName(filePath, tempDir, i);
            DeleteOne(filePath);
            BuildName(filePath, finalDir, i);
            DeleteOne(filePath);
        }
        DeleteDirectoryOne(finalDir);
        DeleteDirectoryOne(tempDir);

        Status = CreateOne(tempDir, FILE_CREATE, FILE_DIRECTORY_FILE, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            for (i = 0; i < 384; i++)
            {
                BuildName(filePath, tempDir, i);
                Status = CreateOne(filePath, FILE_CREATE,
                                   FILE_NON_DIRECTORY_FILE, NULL);
                if (!NT_SUCCESS(Status))
                {
                    renameCreateFail++;
                    if (renameCreateFail <= 5)
                        trace("rename staging create %05u: 0x%lx\n", i, Status);
                }
            }
            ok(renameCreateFail == 0,
               "creating staged .tmpUpdate entries failed %lu times\n",
               renameCreateFail);

            Status = RenameOne(tempDir, finalDir, FILE_DIRECTORY_FILE);
            ok_eq_hex(Status, STATUS_SUCCESS);
            if (NT_SUCCESS(Status))
            {
                Status = CreateOne(tempDir, FILE_OPEN, FILE_DIRECTORY_FILE, NULL);
                ok(Status == STATUS_OBJECT_NAME_NOT_FOUND ||
                   Status == STATUS_OBJECT_PATH_NOT_FOUND,
                   "old .tmpUpdate directory still opens after rename: 0x%lx\n",
                   Status);

                Status = CreateOne(finalDir, FILE_OPEN, FILE_DIRECTORY_FILE, NULL);
                ok_eq_hex(Status, STATUS_SUCCESS);
                for (i = 0; i < 384; i++)
                {
                    BuildName(filePath, finalDir, i);
                    Status = CreateOne(filePath, FILE_OPEN,
                                       FILE_NON_DIRECTORY_FILE, NULL);
                    if (!NT_SUCCESS(Status))
                    {
                        renamedMissing++;
                        if (renamedMissing <= 5)
                            trace("renamed child lookup miss %05u: 0x%lx\n", i, Status);
                    }
                }
                ok(renamedMissing == 0,
                   "renamed directory lost %lu staged children\n",
                   renamedMissing);

                for (i = 0; i < 384; i++)
                {
                    BuildName(filePath, finalDir, i);
                    DeleteOne(filePath);
                }
                DeleteDirectoryOne(finalDir);
            }
            else
            {
                for (i = 0; i < 384; i++)
                {
                    BuildName(filePath, tempDir, i);
                    DeleteOne(filePath);
                }
                DeleteDirectoryOne(tempDir);
            }
        }
    }
}

#define CROWDED_FILES   120
#define CROWDED_STREAMS 40

/* Number of the test's files that a scan of the directory returns, each of them once */
static
ULONG
CountFiles(
    _In_ PCWSTR Dir,
    _Out_writes_(CROWDED_FILES) PUCHAR Seen)
{
    PFILE_NAMES_INFORMATION Info, Buffer;
    IO_STATUS_BLOCK IoStatus;
    BOOLEAN Restart = TRUE;
    ULONG Count = 0, Number, Scans = 0;
    HANDLE Handle;
    NTSTATUS Status;

    RtlZeroMemory(Seen, CROWDED_FILES);
    Status = NtfsKmtOpen(&Handle, Dir, FILE_LIST_DIRECTORY | SYNCHRONIZE, FILE_DIRECTORY_FILE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return 0;

    Buffer = NtfsKmtAlloc(PAGE_SIZE);
    while (Buffer != NULL && Scans++ < 100)
    {
        Status = ZwQueryDirectoryFile(Handle, NULL, NULL, NULL, &IoStatus, Buffer, PAGE_SIZE,
                                      FileNamesInformation, FALSE, NULL, Restart);
        Restart = FALSE;
        if (!NT_SUCCESS(Status))
        {
            ok_eq_hex(Status, STATUS_NO_MORE_FILES);
            break;
        }

        for (Info = Buffer; ; Info = (PFILE_NAMES_INFORMATION)((PUCHAR)Info + Info->NextEntryOffset))
        {
            /* file_NNN... */
            if (Info->FileNameLength > 8 * sizeof(WCHAR) && Info->FileName[4] == L'_')
            {
                Number = (Info->FileName[5] - L'0') * 100 + (Info->FileName[6] - L'0') * 10 + Info->FileName[7] - L'0';
                ok(Number < CROWDED_FILES && !Seen[Number], "File %lu returned twice\n", Number);
                if (Number < CROWDED_FILES)
                    Seen[Number] = 1;
                Count++;
            }
            if (Info->NextEntryOffset == 0)
                break;
        }
    }

    if (Buffer != NULL)
        ExFreePoolWithTag(Buffer, NTFS_KMT_TAG);
    ZwClose(Handle);
    return Count;
}

/* The streams of a directory fill its file record, until attributes have to leave it for
 * another record. The index root is one that can: files must still come and go. */
static
VOID
TestCrowdedDirectory(
    _In_ PCWSTR Root,
    _In_ ULONG FilesBefore)
{
    static UCHAR Seen[CROWDED_FILES];
    WCHAR Dir[MAX_PATH], Path[MAX_PATH];
    UCHAR Data[60], Check[60];
    ULONG_PTR Length;
    ULONG i, j, Failed = 0, Count;
    HANDLE Handle;
    NTSTATUS Status;

    trace("%lu files before the streams\n", FilesBefore);
    Status = NtfsKmtPrepareDirectory(Root, L"kmt_ntfs_crowded", Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    for (i = 0; i < CROWDED_FILES; i++)
    {
        RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls\\file_%03lu_with_a_long_name", Dir, i);
        Status = NtfsKmtCreateFileWithData(Path, &i, sizeof(i));
        if (!NT_SUCCESS(Status) && Failed++ < 5)
            ok(FALSE, "Creating file %lu failed: 0x%lx\n", i, Status);

        for (j = 0; i + 1 == FilesBefore && j < CROWDED_STREAMS; j++)
        {
            NtfsKmtFillPattern(Data, sizeof(Data), j, 0);
            RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls:stream_%lu", Dir, j);
            Status = NtfsKmtCreateFileWithData(Path, Data, sizeof(Data));
            if (!NT_SUCCESS(Status) && Failed++ < 5)
                ok(FALSE, "Creating stream %lu failed: 0x%lx\n", j, Status);
        }

        if (i % 10 == 9)
        {
            Count = CountFiles(Dir, Seen);
            ok(Count == i + 1, "%lu files, expected %lu\n", Count, i + 1);
        }
    }
    ok_eq_ulong(Failed, 0UL);

    /* All are there by name, and the streams are as they were written */
    for (i = 0; i < CROWDED_FILES; i++)
    {
        RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls\\file_%03lu_with_a_long_name", Dir, i);
        Status = NtfsKmtOpen(&Handle, Path, FILE_READ_ATTRIBUTES | SYNCHRONIZE, FILE_NON_DIRECTORY_FILE);
        ok(NT_SUCCESS(Status), "Opening file %lu failed: 0x%lx\n", i, Status);
        if (NT_SUCCESS(Status))
            ZwClose(Handle);
    }
    for (i = 0; i < CROWDED_STREAMS; i++)
    {
        RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls:stream_%lu", Dir, i);
        Status = NtfsKmtOpen(&Handle, Path, FILE_READ_DATA | SYNCHRONIZE, 0);
        ok(NT_SUCCESS(Status), "Opening stream %lu failed: 0x%lx\n", i, Status);
        if (!NT_SUCCESS(Status))
            continue;
        Length = 0;
        Status = NtfsKmtRead(Handle, 0, Check, sizeof(Check), &Length);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok(Length == sizeof(Check) && NtfsKmtCheckPattern(Check, sizeof(Check), i, 0) == (SIZE_T)-1,
           "Stream %lu changed\n", i);
        ZwClose(Handle);
    }

    /* Every other file, then the rest */
    for (i = 0; i < CROWDED_FILES; i += 2)
    {
        RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls\\file_%03lu_with_a_long_name", Dir, i);
        Status = NtfsKmtDelete(Path);
        ok(NT_SUCCESS(Status), "Deleting file %lu failed: 0x%lx\n", i, Status);
    }
    Count = CountFiles(Dir, Seen);
    ok_eq_ulong(Count, (ULONG)CROWDED_FILES / 2);
    for (i = 0; i < CROWDED_FILES; i++)
        ok(Seen[i] == i % 2, "File %lu is %s\n", i, Seen[i] ? "still there" : "gone");

    for (i = 1; i < CROWDED_FILES; i += 2)
    {
        RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls\\file_%03lu_with_a_long_name", Dir, i);
        Status = NtfsKmtDelete(Path);
        ok(NT_SUCCESS(Status), "Deleting file %lu failed: 0x%lx\n", i, Status);
    }
    Count = CountFiles(Dir, Seen);
    ok_eq_ulong(Count, 0UL);

    Status = NtfsKmtDeleteTree(Dir);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

START_TEST(NtfsDirIndex)
{
    WCHAR Root[MAX_PATH];

    NtfsDirIndexTest();

    if (NtfsKmtFindVolume(Root, NULL))
    {
        /* The index root is small, big, or has given its entries to the allocation */
        TestCrowdedDirectory(Root, 1);
        TestCrowdedDirectory(Root, 4);
        TestCrowdedDirectory(Root, 20);
    }
}
