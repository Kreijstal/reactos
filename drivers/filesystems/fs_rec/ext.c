/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS File System Recognizer
 * FILE:             drivers/filesystems/fs_rec/ext.c
 * PURPOSE:          EXT Recognizer
 * PROGRAMMER:       Eric Kohl
 *                   Pierre Schweitzer (pierre@reactos.org)
 */

/* INCLUDES *****************************************************************/

#include "fs_rec.h"
#include "ext.h"

#define NDEBUG
#include <debug.h>

/* FUNCTIONS ****************************************************************/

BOOLEAN
NTAPI
FsRecIsExtVolume(IN PEXT_SUPER_BLOCK SuperBlock)
{
    /* Just check for magic */
    return (SuperBlock->Magic == EXT_SUPER_MAGIC);
}

NTSTATUS
NTAPI
FsRecExtFsControl(IN PDEVICE_OBJECT DeviceObject,
                  IN PIRP Irp)
{
    PIO_STACK_LOCATION Stack;
    NTSTATUS Status;
    PDEVICE_OBJECT MountDevice;
    PUCHAR Buffer = NULL;
    ULONG Displacement;
    ULONG SectorSize;
    LARGE_INTEGER Offset;
    BOOLEAN DeviceError = FALSE;
    PAGED_CODE();

    /* Get the I/O Stack and check the function type */
    Stack = IoGetCurrentIrpStackLocation(Irp);
    switch (Stack->MinorFunction)
    {
        case IRP_MN_MOUNT_VOLUME:

            /* Assume failure */
            Status = STATUS_UNRECOGNIZED_VOLUME;

            /* Get the device object and request the sector size */
            MountDevice = Stack->Parameters.MountVolume.DeviceObject;
            if (FsRecGetDeviceSectorSize(MountDevice, &SectorSize))
            {
                /* The superblock at byte 1024 can lie inside a 4K sector. */
                Displacement = EXT_SB_OFFSET % SectorSize;
                Offset.QuadPart = EXT_SB_OFFSET - Displacement;
                if (FsRecReadBlock(MountDevice,
                                   &Offset,
                                   Displacement + EXT_SB_SIZE,
                                   SectorSize,
                                   (PVOID*)&Buffer,
                                   &DeviceError))
                {
                    /* Check if it's an actual EXT volume */
                    if (FsRecIsExtVolume((PEXT_SUPER_BLOCK)(Buffer + Displacement)))
                    {
                        /* It is! */
                        Status = STATUS_FS_DRIVER_REQUIRED;
                    }
                }

                /* Free the boot sector if we have one */
                if (Buffer) ExFreePool(Buffer);
            }
            else
            {
                /* We have some sort of failure in the storage stack */
                DeviceError = TRUE;
            }

            break;

        case IRP_MN_LOAD_FILE_SYSTEM:

            /* Load the file system */
            Status = FsRecLoadFileSystem(DeviceObject,
#ifdef LIBERNT_EXT4
                                         L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\ext4");
#else
                                         L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\Ext2fs");
#endif
            break;

        default:

            /* Invalid request */
            Status = STATUS_INVALID_DEVICE_REQUEST;
    }

    /* Return Status */
    return Status;
}

/* EOF */
