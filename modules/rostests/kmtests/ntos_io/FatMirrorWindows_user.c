/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     FAT1-only allocations in every FAT32 bitmap window of a dirty volume
 * COPYRIGHT:   Copyright 2026 ReactOS Developers
 *
 * A crash between the writes of the two FAT copies can leave a chain in FAT1
 * that FAT0 marks free. FastFat mounts a volume that is marked dirty with the
 * union of both copies allocated, so that it never hands such a cluster to a
 * new file. A FAT32 volume with more than 64K clusters keeps its free-cluster
 * bitmap one window of 64K clusters at a time; the reservation must cover all
 * windows, not only the one allocation starts in.
 *
 * The test writes a FAT32 volume with 512-byte clusters (eight windows) on the
 * dedicated 255 MiB NTFS test partition, with a FAT1-only chain in window 3,
 * mounts it clean and dirty, then formats the partition back to NTFS.
 */

#include <kmt_test.h>
#include <winioctl.h>
#include <fmifs/fmifs.h>

typedef VOID (NTAPI *FORMAT_EX)(PWCHAR, FMIFS_MEDIA_FLAG, PWCHAR, PWCHAR,
                               BOOLEAN, ULONG, PFMIFSCALLBACK);

#define SECTOR              512
#define RESERVED_SECTORS    32
#define WINDOW_CLUSTERS     65536
#define CHAIN_FIRST         (3 * WINDOW_CLUSTERS + 2 + 100)
#define CHAIN_LENGTH        46

static BOOLEAN FormatDone;

static BOOLEAN NTAPI
FormatCallback(CALLBACKCOMMAND Command, ULONG SubAction, PVOID Argument)
{
    if (Command == DONE)
        FormatDone = *(PBOOLEAN)Argument;
    return TRUE;
}

/* The 255 MiB partition at 1 MiB on the NTFS data disk, never the system one */
static BOOLEAN
FindFixture(PWCHAR Root, PWCHAR Volume, PWCHAR Label, ULONG LabelLength, PULONGLONG Sectors)
{
    WCHAR Drive, FileSystem[32], Windows[MAX_PATH];
    PARTITION_INFORMATION_EX Partition;
    GET_LENGTH_INFORMATION Length;
    HANDLE Handle;
    DWORD Bytes;
    BOOLEAN Match;

    if (!GetWindowsDirectoryW(Windows, RTL_NUMBER_OF(Windows)))
        return FALSE;
    for (Drive = L'D'; Drive <= L'Z'; ++Drive)
    {
        Root[0] = Drive; Root[1] = L':'; Root[2] = L'\\'; Root[3] = 0;
        if (Drive == Windows[0] ||
            !GetVolumeInformationW(Root, Label, LabelLength, NULL, NULL, NULL,
                                   FileSystem, RTL_NUMBER_OF(FileSystem)) ||
            wcscmp(FileSystem, L"NTFS") ||
            (wcscmp(Label, L"KMTNTFS") && wcscmp(Label, L"ROSTESTNTFS")))
            continue;
        swprintf(Volume, 16, L"\\\\.\\%c:", Drive);
        Handle = CreateFileW(Volume, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             NULL, OPEN_EXISTING, 0, NULL);
        if (Handle == INVALID_HANDLE_VALUE)
            continue;
        Match = DeviceIoControl(Handle, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0,
                                &Length, sizeof(Length), &Bytes, NULL) &&
                Length.Length.QuadPart >= 250LL * 1024 * 1024 &&
                Length.Length.QuadPart < 256LL * 1024 * 1024 &&
                DeviceIoControl(Handle, IOCTL_DISK_GET_PARTITION_INFO_EX, NULL, 0,
                                &Partition, sizeof(Partition), &Bytes, NULL) &&
                Partition.StartingOffset.QuadPart == 1024 * 1024;
        CloseHandle(Handle);
        if (Match)
        {
            *Sectors = Length.Length.QuadPart / SECTOR;
            return TRUE;
        }
    }
    return FALSE;
}

static BOOLEAN
WriteSectors(HANDLE Handle, ULONGLONG Sector, PVOID Buffer, ULONG Count)
{
    LARGE_INTEGER Offset;
    DWORD Bytes;

    Offset.QuadPart = Sector * SECTOR;
    return SetFilePointerEx(Handle, Offset, NULL, FILE_BEGIN) &&
           WriteFile(Handle, Buffer, Count * SECTOR, &Bytes, NULL) &&
           Bytes == Count * SECTOR;
}

/* Write the whole file system; returns its cluster count, 0 on failure */
static ULONG
WriteFat32(PWCHAR Volume, ULONG Sectors, BOOLEAN Dirty)
{
    ULONG FatSectors, Clusters, Fat, i, Cluster;
    PUCHAR Boot, Info, Chunk;
    HANDLE Handle;
    DWORD Bytes;
    BOOLEAN Success = FALSE;
    BOOL Done;
    const ULONG ChunkSectors = 128;

    /* Smallest FAT that describes every data cluster */
    for (FatSectors = 1;; ++FatSectors)
    {
        Clusters = Sectors - RESERVED_SECTORS - 2 * FatSectors;
        if ((Clusters + 2) * 4 <= FatSectors * SECTOR)
            break;
    }

    Boot = VirtualAlloc(NULL, 2 * SECTOR + ChunkSectors * SECTOR, MEM_COMMIT, PAGE_READWRITE);
    if (!Boot)
        return 0;
    Info = Boot + SECTOR;
    Chunk = Info + SECTOR;

    Boot[0] = 0xEB; Boot[1] = 0x58; Boot[2] = 0x90;
    memcpy(Boot + 3, "MSWIN4.1", 8);
    *(PUSHORT)(Boot + 0x0B) = SECTOR;
    Boot[0x0D] = 1;
    *(PUSHORT)(Boot + 0x0E) = RESERVED_SECTORS;
    Boot[0x10] = 2;
    Boot[0x15] = 0xF8;
    *(PUSHORT)(Boot + 0x18) = 63;
    *(PUSHORT)(Boot + 0x1A) = 255;
    *(PULONG)(Boot + 0x1C) = 2048;
    *(PULONG)(Boot + 0x20) = Sectors;
    *(PULONG)(Boot + 0x24) = FatSectors;
    *(PULONG)(Boot + 0x2C) = 2;
    *(PUSHORT)(Boot + 0x30) = 1;
    *(PUSHORT)(Boot + 0x32) = 6;
    Boot[0x40] = 0x80;
    Boot[0x41] = Dirty ? 0x01 : 0x00;
    Boot[0x42] = 0x29;
    *(PULONG)(Boot + 0x43) = 0x17061706;
    memcpy(Boot + 0x47, "FATMIRROR  ", 11);
    memcpy(Boot + 0x52, "FAT32   ", 8);
    Boot[0x1FE] = 0x55; Boot[0x1FF] = 0xAA;

    *(PULONG)(Info + 0) = 0x41615252;
    *(PULONG)(Info + 484) = 0x61417272;
    *(PULONG)(Info + 488) = 0xFFFFFFFF;
    *(PULONG)(Info + 492) = 0xFFFFFFFF;
    *(PULONG)(Info + 508) = 0xAA550000;

    Handle = CreateFileW(Volume, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, 0, NULL);
    ok(Handle != INVALID_HANDLE_VALUE, "Cannot open the volume: %lu\n", GetLastError());
    if (Handle == INVALID_HANDLE_VALUE)
        goto Free;
    /* Nobody else has it open: lock and dismount it, so that the file
     * system's sectors can be written */
    Done = DeviceIoControl(Handle, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &Bytes, NULL);
    ok(Done, "Cannot lock the volume: %lu\n", GetLastError());
    Done = DeviceIoControl(Handle, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &Bytes, NULL);
    ok(Done, "Cannot dismount the volume: %lu\n", GetLastError());

    if (!WriteSectors(Handle, 0, Boot, 2) || !WriteSectors(Handle, 6, Boot, 2))
        goto Close;

    /* Both FATs: the media entry, the clean bit and the root directory's cluster.
     * FAT1 alone chains CHAIN_LENGTH clusters in window 3. */
    for (Fat = 0; Fat < 2; ++Fat)
    {
        for (i = 0; i < FatSectors; i += ChunkSectors)
        {
            ULONG Count = min(ChunkSectors, FatSectors - i);
            PULONG Entries = (PULONG)Chunk;
            ULONG First = i * (SECTOR / 4);

            ZeroMemory(Chunk, ChunkSectors * SECTOR);
            if (i == 0)
            {
                Entries[0] = 0x0FFFFFF8;
                Entries[1] = 0x0FFFFFFF;
                Entries[2] = 0x0FFFFFFF;
            }
            if (Fat == 1)
            {
                for (Cluster = CHAIN_FIRST; Cluster < CHAIN_FIRST + CHAIN_LENGTH; ++Cluster)
                {
                    if (Cluster >= First && Cluster < First + Count * (SECTOR / 4))
                        Entries[Cluster - First] = Cluster + 1 < CHAIN_FIRST + CHAIN_LENGTH ?
                                                   Cluster + 1 : 0x0FFFFFFF;
                }
            }
            if (!WriteSectors(Handle, RESERVED_SECTORS + Fat * FatSectors + i, Chunk, Count))
                goto Close;
        }
    }

    /* An empty root directory */
    ZeroMemory(Chunk, SECTOR);
    if (!WriteSectors(Handle, RESERVED_SECTORS + 2 * FatSectors, Chunk, 1))
        goto Close;
    Success = TRUE;

Close:
    ok(Success, "Cannot write the FAT32 volume: %lu\n", GetLastError());
    CloseHandle(Handle);
Free:
    VirtualFree(Boot, 0, MEM_RELEASE);
    return Success ? Clusters : 0;
}

static VOID
CheckFreeClusters(PWCHAR Root, ULONG Clusters, ULONG ExpectedFree)
{
    DWORD SectorsPerCluster, BytesPerSector, FreeClusters, TotalClusters;
    WCHAR FileSystem[32];

    ok(GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FileSystem, RTL_NUMBER_OF(FileSystem)),
       "Cannot query the volume: %lu\n", GetLastError());
    ok(!wcscmp(FileSystem, L"FAT32"), "Mounted as %ls\n", FileSystem);
    ok(GetDiskFreeSpaceW(Root, &SectorsPerCluster, &BytesPerSector, &FreeClusters, &TotalClusters),
       "Cannot query free space: %lu\n", GetLastError());
    ok_eq_ulong(SectorsPerCluster, 1UL);
    ok_eq_ulong(TotalClusters, Clusters);
    ok_eq_ulong(FreeClusters, ExpectedFree);
}

START_TEST(FatMirrorWindows)
{
    WCHAR Root[4], Volume[16], Label[64];
    ULONGLONG Sectors;
    ULONG Clusters;
    HMODULE Module;
    FORMAT_EX FormatEx;

    if (!FindFixture(Root, Volume, Label, RTL_NUMBER_OF(Label), &Sectors))
    {
        skip(FALSE, "No dedicated 255 MiB NTFS test partition\n");
        return;
    }
    Module = LoadLibraryW(L"fmifs.dll");
    FormatEx = Module ? (FORMAT_EX)GetProcAddress(Module, "FormatEx") : NULL;
    ok(FormatEx != NULL, "No fmifs!FormatEx\n");
    if (FormatEx == NULL)
        goto Cleanup;

    /* A clean volume is mounted from FAT0 alone */
    Clusters = WriteFat32(Volume, (ULONG)Sectors, FALSE);
    if (Clusters == 0)
        goto Restore;
    ok(Clusters > 4 * WINDOW_CLUSTERS, "Only %lu clusters\n", Clusters);
    CheckFreeClusters(Root, Clusters, Clusters - 1);

    /* A dirty one keeps FAT1's chain allocated, though allocation starts in window 0 */
    Clusters = WriteFat32(Volume, (ULONG)Sectors, TRUE);
    if (Clusters == 0)
        goto Restore;
    CheckFreeClusters(Root, Clusters, Clusters - 1 - CHAIN_LENGTH);

Restore:
    FormatDone = FALSE;
    FormatEx(Root, FMIFS_HARDDISK, L"NTFS", Label, TRUE, 4096, FormatCallback);
    ok(FormatDone, "Cannot format the partition back to NTFS\n");
Cleanup:
    if (Module)
        FreeLibrary(Module);
}
