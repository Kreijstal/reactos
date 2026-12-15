/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         BSD - See COPYING.ARM in the top level directory
 * FILE:            ntoskrnl/io/iomgr/ramdisk.c
 * PURPOSE:         Allows booting from RAM disk
 * PROGRAMMERS:     ReactOS Portable Systems Group
 */

/* INCLUDES *******************************************************************/

#include <ntoskrnl.h>
#include <initguid.h>
#include <ntddrdsk.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

extern KEVENT PiEnumerationFinished;

/* FUNCTIONS ******************************************************************/

CODE_SEG("INIT")
NTSTATUS
NTAPI
IopStartRamdisk(IN PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PMEMORY_ALLOCATION_DESCRIPTOR MemoryDescriptor;
    NTSTATUS Status;
    PCHAR CommandLine, Offset, OffsetValue, Length, LengthValue;
    HANDLE DriverHandle;
    RAMDISK_CREATE_INPUT RamdiskCreate;
    IO_STATUS_BLOCK IoStatusBlock;
    UNICODE_STRING GuidString, SymbolicLinkName, ObjectName, DeviceString;
    PLIST_ENTRY ListHead, NextEntry;
    OBJECT_ATTRIBUTES ObjectAttributes;
    WCHAR SourceString[54];

    //
    // Scan memory descriptors
    //
    MemoryDescriptor = NULL;
    ListHead = &LoaderBlock->MemoryDescriptorListHead;
    NextEntry = ListHead->Flink;
    while (NextEntry != ListHead)
    {
        //
        // Get the descriptor
        //
        MemoryDescriptor = CONTAINING_RECORD(NextEntry,
                                             MEMORY_ALLOCATION_DESCRIPTOR,
                                             ListEntry);

        //
        // Needs to be a ROM/RAM descriptor
        //
        if (MemoryDescriptor->MemoryType == LoaderXIPRom) break;

        //
        // Keep trying
        //
        NextEntry = NextEntry->Flink;
    }

    //
    // Nothing found?
    //
    if (NextEntry == ListHead)
    {
        //
        // Bugcheck -- no data
        //
        KeBugCheckEx(RAMDISK_BOOT_INITIALIZATION_FAILED,
                     RD_NO_XIPROM_DESCRIPTOR,
                     STATUS_INVALID_PARAMETER,
                     0,
                     0);
    }

    //
    // Setup the input buffer
    //
    RtlZeroMemory(&RamdiskCreate, sizeof(RamdiskCreate));
    RamdiskCreate.Version = sizeof(RamdiskCreate);
    RamdiskCreate.DiskType = RAMDISK_BOOT_DISK;
    RamdiskCreate.BasePage = MemoryDescriptor->BasePage;
    RamdiskCreate.DiskOffset = 0;
    RamdiskCreate.DiskLength.QuadPart = MemoryDescriptor->PageCount << PAGE_SHIFT;
    RamdiskCreate.DiskGuid = RAMDISK_BOOTDISK_GUID;
    RamdiskCreate.DriveLetter = L'C';
    RamdiskCreate.Options.Fixed = TRUE;

    //
    // Check for commandline parameters
    //
    CommandLine = LoaderBlock->LoadOptions;
    if (CommandLine)
    {
        //
        // Make everything upper case
        //
        _strupr(CommandLine);

        //
        // Check for offset parameter
        //
        Offset = strstr(CommandLine, "RDIMAGEOFFSET");
        if (Offset)
        {
            //
            // Get to the actual value
            //
            OffsetValue = strstr(Offset, "=");
            if (OffsetValue)
            {
                //
                // Set the offset
                //
                RamdiskCreate.DiskOffset = atol(OffsetValue + 1);
            }
        }

        //
        // Reduce the disk length
        //
        RamdiskCreate.DiskLength.QuadPart -= RamdiskCreate.DiskOffset;

        //
        // Check for length parameter
        //
        Length = strstr(CommandLine, "RDIMAGELENGTH");
        if (Length)
        {
            //
            // Get to the actual value
            //
            LengthValue = strstr(Length, "=");
            if (LengthValue)
            {
                //
                // Set the offset
                //
                RamdiskCreate.DiskLength.QuadPart = _atoi64(LengthValue + 1);
            }
        }
    }

    //
    // Setup object attributes
    //
    RtlInitUnicodeString(&ObjectName, L"\\Device\\Ramdisk");
    InitializeObjectAttributes(&ObjectAttributes,
                               &ObjectName,
                               OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);

    //
    // Open a handle to the driver
    //
    Status = ZwOpenFile(&DriverHandle,
                        GENERIC_ALL | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        FILE_SYNCHRONOUS_IO_NONALERT);
    if (!(NT_SUCCESS(Status)) || !(NT_SUCCESS(IoStatusBlock.Status)))
    {
        //
        // Bugcheck -- no driver
        //
        KeBugCheckEx(RAMDISK_BOOT_INITIALIZATION_FAILED,
                     RD_NO_RAMDISK_DRIVER,
                     IoStatusBlock.Status,
                     0,
                     0);
    }

    //
    // Send create command
    //
    Status = ZwDeviceIoControlFile(DriverHandle,
                                   NULL,
                                   NULL,
                                   NULL,
                                   &IoStatusBlock,
                                   FSCTL_CREATE_RAM_DISK,
                                   &RamdiskCreate,
                                   sizeof(RamdiskCreate),
                                   NULL,
                                   0);
    ZwClose(DriverHandle);
    if (!(NT_SUCCESS(Status)) || !(NT_SUCCESS(IoStatusBlock.Status)))
    {
        //
        // Bugcheck -- driver failed
        //
        KeBugCheckEx(RAMDISK_BOOT_INITIALIZATION_FAILED,
                     RD_FSCTL_FAILED,
                     IoStatusBlock.Status,
                     0,
                     0);
    }

    //
    // Convert the GUID
    //
    Status = RtlStringFromGUID(&RamdiskCreate.DiskGuid, &GuidString);
    if (!NT_SUCCESS(Status))
    {
        //
        // Bugcheck -- GUID convert failed
        //
        KeBugCheckEx(RAMDISK_BOOT_INITIALIZATION_FAILED,
                     RD_GUID_CONVERT_FAILED,
                     Status,
                     0,
                     0);
    }

    //
    // Build the symbolic link name and target
    //
    _snwprintf(SourceString,
               sizeof(SourceString)/sizeof(WCHAR),
               L"\\Device\\Ramdisk%wZ",
               &GuidString);
    SymbolicLinkName.Length = 38;
    SymbolicLinkName.MaximumLength = 38 + sizeof(UNICODE_NULL);
    SymbolicLinkName.Buffer = L"\\ArcName\\ramdisk(0)";

    //
    // Create the symbolic link
    //
    RtlInitUnicodeString(&DeviceString, SourceString);
    Status = IoCreateSymbolicLink(&SymbolicLinkName, &DeviceString);
    RtlFreeUnicodeString(&GuidString);
    if (!NT_SUCCESS(Status))
    {
        //
        // Bugcheck -- symlink create failed
        //
        KeBugCheckEx(RAMDISK_BOOT_INITIALIZATION_FAILED,
                     RD_SYMLINK_CREATE_FAILED,
                     Status,
                     0,
                     0);
    }

    //
    // ReactOS hack (drive letter should not be hardcoded, and maybe set by mountmgr.sys)
    //
    {
        ANSI_STRING AnsiPath;
        CHAR Buffer[256];
        UNICODE_STRING NtSystemRoot;
        UNICODE_STRING DriveLetter = RTL_CONSTANT_STRING(L"\\??\\X:");

        AnsiPath.Length = sprintf(Buffer, "X:%s", LoaderBlock->NtBootPathName);
        AnsiPath.MaximumLength = AnsiPath.Length + 1;
        AnsiPath.Buffer = Buffer;
        RtlInitEmptyUnicodeString(&NtSystemRoot,
                                  SharedUserData->NtSystemRoot,
                                  sizeof(SharedUserData->NtSystemRoot));
        Status = RtlAnsiStringToUnicodeString(&NtSystemRoot, &AnsiPath, FALSE);
        if (!NT_SUCCESS(Status))
        {
            KeBugCheckEx(RAMDISK_BOOT_INITIALIZATION_FAILED,
                         RD_SYSROOT_INIT_FAILED,
                         Status,
                         0,
                         0);
        }
        IoCreateSymbolicLink(&DriveLetter, &DeviceString);
    }

    //
    // Wait for ramdisk relations being initialized
    //

    KeWaitForSingleObject(&PiEnumerationFinished, Executive, KernelMode, FALSE, NULL);

    //
    // We made it
    //
    return STATUS_SUCCESS;
}

/* Print on the debug output and, when it shows text, on the boot screen */
static
VOID
IopRamdiskSourceMessage(
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...)
{
    CHAR Buffer[512];
    va_list Args;

    va_start(Args, Format);
    _vsnprintf(Buffer, sizeof(Buffer) - 1, Format, Args);
    va_end(Args);
    Buffer[sizeof(Buffer) - 1] = ANSI_NULL;

    DbgPrint("%s", Buffer);
    if (InbvIsBootDriverInstalled())
        InbvDisplayString(Buffer);
}

/* "2 (Harddisk0: 1 2 3, Harddisk1: none)": the disks and partitions seen */
static
PCSTR
IopRamdiskSourceDisks(
    _In_ PRAMDISK_SOURCE_STATUS Found,
    _Out_writes_z_(Size) PCHAR Buffer,
    _In_ SIZE_T Size)
{
    SIZE_T Used;
    ULONG Disk, Partition;
    BOOLEAN First = TRUE;

    Used = _snprintf(Buffer, Size, "%lu", Found->Disks);
    for (Disk = 0; Disk < RAMDISK_SOURCE_MAX_DISKS && Used < Size; Disk++)
    {
        if (!Found->PartitionMask[Disk])
            continue;
        Used += _snprintf(Buffer + Used, Size - Used, "%sHarddisk%lu:",
                          First ? " (" : ", ", Disk);
        First = FALSE;
        if (Used < Size && !(Found->PartitionMask[Disk] & ~1UL))
            Used += _snprintf(Buffer + Used, Size - Used, " no partitions");
        for (Partition = 1; Partition <= RAMDISK_SOURCE_MAX_PARTS && Used < Size; Partition++)
        {
            if (Found->PartitionMask[Disk] & (1UL << Partition))
                Used += _snprintf(Buffer + Used, Size - Used, " %lu", Partition);
        }
    }
    if (!First && Used < Size)
        _snprintf(Buffer + Used, Size - Used, ")");
    Buffer[Size - 1] = ANSI_NULL;
    return Buffer;
}

/* Milliseconds since the start. The clock interrupt may be dead on a machine
 * that the HAL does not know well, so also count with the time stamp counter,
 * whose rate is measured against the stall loop. */
static
ULONGLONG
IopRamdiskSourceElapsed(
    _In_ ULONGLONG StartTime,
    _In_ ULONGLONG StartTsc,
    _In_ ULONGLONG TscPerMs)
{
    ULONGLONG Clock, Tsc = 0;

    Clock = (KeQueryInterruptTime() - StartTime) / 10000;
#if defined(_M_IX86) || defined(_M_AMD64)
    if (TscPerMs)
        Tsc = (__rdtsc() - StartTsc) / TscPerMs;
#endif
    return max(Clock, Tsc);
}

/*
 * The loader put only a part of the boot image in memory (it said
 * RDSOURCELENGTH=): the rest is read from the image file, which ramdisk.sys
 * first has to find on a disk. Nothing may read that part before then. A read
 * of it that waits holds, through CDFS, the volume-wide file resource of the
 * boot volume, which every other open and close on that volume needs too --
 * loading the drivers that bring up the disk holding the file among them, so
 * the read would wait forever. The disk is enumerated by the PnP worker, and
 * from IopInitializeSystemDrivers on that same worker loads the drivers of
 * other devices from the boot volume: loading i8042prt.sys for the keyboard,
 * whose image was not in memory, stopped it there for good, so that a stick
 * behind a USB hub was never enumerated. So wait for the file right after
 * the boot volume is known, while the PnP manager still only uses the boot
 * drivers the loader put in memory: they bring up the disk, and the file
 * system recognizer, loaded here, brings up its file system. Its image, and
 * that of the file system it loads, have to be in the part in memory.
 */
CODE_SEG("INIT")
VOID
NTAPI
IopWaitForRamdiskSource(IN PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    UNICODE_STRING ObjectName = RTL_CONSTANT_STRING(DD_RAMDISK_DEVICE_NAME_U);
    UNICODE_STRING FsRecName =
        RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\Fs_Rec");
    static UNICODE_STRING FileName;
    static RAMDISK_SOURCE_STATUS Found;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    HANDLE DriverHandle;
    CHAR Disks[200];
    PCHAR Option;
    ULONG Timeout = 60, Seconds, Report = 10, i;
    ULONGLONG StartTime, StartTsc = 0, TscPerMs = 0, Elapsed;
    BOOLEAN ClockStopped;
    NTSTATUS Status;

    if (!LoaderBlock->LoadOptions ||
        !strstr(LoaderBlock->LoadOptions, "RDSOURCELENGTH="))
    {
        return;
    }

    /* /RDWAITTIMEOUT=<seconds>: how long to wait, 0 for ever */
    Option = strstr(LoaderBlock->LoadOptions, "RDWAITTIMEOUT=");
    if (Option)
    {
        for (Timeout = 0, Option += 14; *Option >= '0' && *Option <= '9'; Option++)
            Timeout = Timeout * 10 + (*Option - '0');
    }

    InitializeObjectAttributes(&ObjectAttributes,
                               &ObjectName,
                               OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);
    Status = ZwOpenFile(&DriverHandle,
                        GENERIC_ALL | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("No RAM disk driver (0x%lx): reading the rest of the boot image will wait\n", Status);
        return;
    }

    /* Opening the file mounts the file system of its partition */
    Status = ZwLoadDriver(&FsRecName);
    if (!NT_SUCCESS(Status) && Status != STATUS_IMAGE_ALREADY_LOADED)
        DPRINT1("Loading the file system recognizer failed: 0x%lx\n", Status);

    /* Is the clock interrupt alive? And how fast is the TSC? */
    StartTime = KeQueryInterruptTime();
#if defined(_M_IX86) || defined(_M_AMD64)
    StartTsc = __rdtsc();
#endif
    KeStallExecutionProcessor(20000);
    ClockStopped = (KeQueryInterruptTime() - StartTime < 10 * 10000);
#if defined(_M_IX86) || defined(_M_AMD64)
    TscPerMs = (__rdtsc() - StartTsc) / 20;
#endif
    if (ClockStopped)
        DPRINT1("The clock does not run: counting the wait for the boot image with the TSC\n");

    for (;;)
    {
        /* Wait a second for the file. Without a clock a timed wait would
         * never end: just look, and count the second with stalls. */
        Seconds = ClockStopped ? 0 : 1;
        RtlZeroMemory(&Found, sizeof(Found));
        Status = ZwDeviceIoControlFile(DriverHandle,
                                       NULL,
                                       NULL,
                                       NULL,
                                       &IoStatusBlock,
                                       FSCTL_WAIT_RAM_DISK_SOURCE,
                                       &Seconds,
                                       sizeof(Seconds),
                                       &Found,
                                       sizeof(Found));
        if (Status != STATUS_TIMEOUT)
            break;
        if (ClockStopped)
        {
            for (i = 0; i < 100; i++)
            {
                KeStallExecutionProcessor(10000);
                ZwYieldExecution();
            }
        }

        Found.FileName[RTL_NUMBER_OF(Found.FileName) - 1] = UNICODE_NULL;
        Found.LastPath[RTL_NUMBER_OF(Found.LastPath) - 1] = UNICODE_NULL;
        Elapsed = IopRamdiskSourceElapsed(StartTime, StartTsc, TscPerMs) / 1000;
        if (Timeout && Elapsed >= Timeout)
            break;
        if (Elapsed >= Report)
        {
            IopRamdiskSourceMessage("Ramdisk: still waiting for %S (%I64u s of %lu), disks seen: %s, last error 0x%08lx on %S\n",
                                    Found.FileName, Elapsed, Timeout,
                                    IopRamdiskSourceDisks(&Found, Disks, sizeof(Disks)),
                                    Found.LastStatus, Found.LastPath[0] ? Found.LastPath : L"-");
            Report = (ULONG)Elapsed + 10;
        }
    }
    ZwClose(DriverHandle);

    if (Status == STATUS_SUCCESS)
        return;
    if (Status != STATUS_TIMEOUT)
    {
        DPRINT1("Waiting for the rest of the boot image failed (0x%lx): reading it will wait\n", Status);
        return;
    }

    /* Like Windows when it cannot find its boot volume: give up, saying why */
    IopRamdiskSourceMessage("\n*** The boot image file %S was not found within %lu s (/RDWAITTIMEOUT=).\n"
                            "*** Only the first part of the boot image is in memory (/RDLOADLENGTH=); the rest has to be read from that file.\n"
                            "*** Looked for it %lu times on \\Device\\Harddisk0-%u\\Partition1-%u%S\n"
                            "*** Disks seen: %s, partitions: %lu, files of that name that were not the image: %lu\n"
                            "*** Last error: 0x%08lx on %S\n"
                            "*** %s\n",
                            Found.FileName, Timeout, Found.Searches,
                            RAMDISK_SOURCE_MAX_DISKS - 1, RAMDISK_SOURCE_MAX_PARTS, Found.FileName,
                            IopRamdiskSourceDisks(&Found, Disks, sizeof(Disks)),
                            Found.Partitions, Found.NotImage,
                            Found.LastStatus, Found.LastPath[0] ? Found.LastPath : L"-",
                            Found.Disks ? "None of these disks holds it: is the file there, under that name?" :
                                          "No disk showed up: the controller of the boot disk (USB?) or its driver did not start.");
    RtlInitUnicodeString(&FileName, Found.FileName);
    KeBugCheckEx(INACCESSIBLE_BOOT_DEVICE,
                 (ULONG_PTR)&FileName,
                 (ULONG_PTR)Found.LastStatus,
                 Found.Disks,
                 Found.Partitions);
}

/* EOF */
