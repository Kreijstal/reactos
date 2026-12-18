/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that every disk takes SYNCHRONIZE CACHE
 * COPYRIGHT:   ReactOS Developers
 *
 * disk.sys writes a disk's cache back with SCSI SYNCHRONIZE CACHE, followed
 * by SRB_FUNCTION_FLUSH (IRP_MJ_FLUSH_BUFFERS) or SRB_FUNCTION_SHUTDOWN
 * (IRP_MJ_SHUTDOWN). An ATA miniport has to translate it to FLUSH CACHE
 * (EXT); storahci refused it, so no AHCI disk's cache was ever written back,
 * not even at shutdown.
 */

#include "precomp.h"

#include <winioctl.h>
#include <ntddscsi.h>
#include <strsafe.h>

typedef struct
{
    SCSI_PASS_THROUGH Spt;
    ULONG Filler;
    UCHAR Sense[32];
} SPT_SENSE;

static
void
TestDisk(HANDLE Disk, PCWSTR Name)
{
    SPT_SENSE Sync;
    DWORD Size;
    BOOL Ret;

    ZeroMemory(&Sync, sizeof(Sync));
    Sync.Spt.Length = sizeof(SCSI_PASS_THROUGH);
    Sync.Spt.CdbLength = 10;
    Sync.Spt.SenseInfoLength = sizeof(Sync.Sense);
    Sync.Spt.DataIn = SCSI_IOCTL_DATA_UNSPECIFIED;
    Sync.Spt.TimeOutValue = 30;
    Sync.Spt.SenseInfoOffset = FIELD_OFFSET(SPT_SENSE, Sense);
    Sync.Spt.Cdb[0] = 0x35; /* SCSIOP_SYNCHRONIZE_CACHE, whole medium */

    Ret = DeviceIoControl(Disk, IOCTL_SCSI_PASS_THROUGH, &Sync, sizeof(Sync), &Sync, sizeof(Sync), &Size, NULL);
    ok(Ret, "%ls: IOCTL_SCSI_PASS_THROUGH failed with %lu\n", Name, GetLastError());
    if (!Ret)
        return;

    ok(Sync.Spt.ScsiStatus == 0, "%ls: SYNCHRONIZE CACHE ScsiStatus 0x%x, sense %x/%02x/%02x\n",
       Name, Sync.Spt.ScsiStatus, Sync.Sense[2] & 0x0F, Sync.Sense[12], Sync.Sense[13]);

    /* The raw volume on the disk passes IRP_MJ_FLUSH_BUFFERS down to the disk */
    Ret = FlushFileBuffers(Disk);
    ok(Ret, "%ls: FlushFileBuffers failed with %lu\n", Name, GetLastError());
}

START_TEST(DiskFlush)
{
    WCHAR Name[32];
    HANDLE Disk;
    ULONG i, Tested = 0;

    for (i = 0; i < 16; i++)
    {
        StringCchPrintfW(Name, _countof(Name), L"\\\\.\\PhysicalDrive%lu", i);
        Disk = CreateFileW(Name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0, NULL);
        if (Disk == INVALID_HANDLE_VALUE)
            continue;
        TestDisk(Disk, Name);
        CloseHandle(Disk);
        Tested++;
    }
    if (!Tested)
        skip("No disk\n");
}
