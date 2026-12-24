/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS kernel
 * FILE:            ntoskrnl/kd/kdio.c
 * PURPOSE:         NT Kernel Debugger Input/Output Functions
 *
 * PROGRAMMERS:     Alex Ionescu (alex@relsoft.net)
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#include <reactos/buildno.h>
#include "kd.h"
#include "kdterminal.h"
#ifdef KDBG
#include "../kdbg/kdb.h"
#endif
#include <cportlib/uartinfo.h>
#include <reactos/ramlog.h>

#define NDEBUG
#include <debug.h>

#undef KdSendPacket
#undef KdReceivePacket

/* GLOBALS *******************************************************************/

#define KdpBufferSize  (1024 * 512)
static BOOLEAN KdpLoggingEnabled = FALSE;
static PCHAR KdpDebugBuffer = NULL;
static volatile ULONG KdpCurrentPosition = 0;
static volatile ULONG KdpFreeBytes = 0;
static KSPIN_LOCK KdpDebugLogSpinLock;
static KEVENT KdpLoggerThreadEvent;
static KDPC KdpLoggerDpc;
static HANDLE KdpLogFileHandle;
static volatile BOOLEAN KdpLogShutdown = FALSE;
static KEVENT KdpLogClosedEvent;

/* Until the buffer above can be allocated, in phase 1, the output is kept
 * here, so that the log has the boot from its start (the HAL phase 1 and
 * everything before it) */
#define KdpEarlyBufferSize  (64 * 1024)
static CHAR KdpEarlyBuffer[KdpEarlyBufferSize];
static ULONG KdpEarlyLength = 0;
static ULONG KdpEarlyDropped = 0;

/* How often at most the written log is flushed to the disk (100 ns units) */
#define KdpLogFlushInterval  (10000000LL)
ANSI_STRING KdpLogFileName = RTL_CONSTANT_STRING("\\SystemRoot\\debug.log");

static KSPIN_LOCK KdpSerialSpinLock;
ULONG  SerialPortNumber = DEFAULT_DEBUG_PORT;
CPPORT SerialPortInfo   = {0, DEFAULT_DEBUG_BAUD_RATE, 0};

#define KdpScreenLineLengthDefault 80
static CHAR KdpScreenLineBuffer[KdpScreenLineLengthDefault + 1] = "";
static ULONG KdpScreenLineBufferPos = 0, KdpScreenLineLength = 0;

KDP_DEBUG_MODE KdpDebugMode;
LIST_ENTRY KdProviders = {&KdProviders, &KdProviders};
KD_DISPATCH_TABLE DispatchTable[KdMax] = {0};

PKDP_INIT_ROUTINE InitRoutines[KdMax] =
{
    KdpRamLogInit, // First: it keeps the output if another provider hangs
    KdpScreenInit,
    KdpSerialInit,
    KdpDebugLogInit,
#ifdef KDBG // See kdb_cli.c
    KdpKdbgInit
#endif
};

/* LOCKING FUNCTIONS *********************************************************/

KIRQL
NTAPI
KdbpAcquireLock(
    _In_ PKSPIN_LOCK SpinLock)
{
    KIRQL OldIrql;

    /* Acquire the spinlock without waiting at raised IRQL */
    while (TRUE)
    {
        /* Loop until the spinlock becomes available */
        while (!KeTestSpinLock(SpinLock));

        /* Spinlock is free, raise IRQL to high level */
        KeRaiseIrql(HIGH_LEVEL, &OldIrql);

#if defined(_M_AMD64) && defined(CONFIG_SMP)
        /* The freeze is an NMI and comes at any IRQL. The processor that
         * freezes us goes on to print, and would wait for our lock forever. */
        KiDeferFreeze();
#endif

        /* Try to get the spinlock */
        if (KeTryToAcquireSpinLockAtDpcLevel(SpinLock))
            break;

#if defined(_M_AMD64) && defined(CONFIG_SMP)
        KiAllowFreeze();
#endif

        /* Someone else got the spinlock, lower IRQL back */
        KeLowerIrql(OldIrql);
    }

    return OldIrql;
}

VOID
NTAPI
KdbpReleaseLock(
    _In_ PKSPIN_LOCK SpinLock,
    _In_ KIRQL OldIrql)
{
    /* Release the spinlock */
    KiReleaseSpinLock(SpinLock);
    // KeReleaseSpinLockFromDpcLevel(SpinLock);

#if defined(_M_AMD64) && defined(CONFIG_SMP)
    /* If we were to be frozen meanwhile, this is where it happens */
    KiAllowFreeze();
#endif

    /* Restore the old IRQL */
    KeLowerIrql(OldIrql);
}

/* FILE DEBUG LOG FUNCTIONS **************************************************/

/*
 * The producer, KdpPrintToLogFile, mostly runs at HIGH_LEVEL: DbgPrint goes
 * through KdEnterDebugger, which freezes the other processors at HIGH_LEVEL.
 * It cannot set the logger thread's event there, so it queues this DPC,
 * which does it once the IRQL drops.
 */
static VOID
NTAPI
KdpLoggerDpcRoutine(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    KeSetEvent(&KdpLoggerThreadEvent, IO_NO_INCREMENT, FALSE);
}

static NTSTATUS
KdpCreateLogFile(
    _In_ PANSI_STRING Path,
    _Out_ PHANDLE Handle)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK Iosb;
    FILE_STANDARD_INFORMATION FileInfo;
    FILE_POSITION_INFORMATION FilePosInfo;
    NTSTATUS Status;

    Status = RtlAnsiStringToUnicodeString(&Name, Path, TRUE);
    if (!NT_SUCCESS(Status))
        return Status;
    InitializeObjectAttributes(&ObjectAttributes, &Name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateFile(Handle,
                          FILE_APPEND_DATA | SYNCHRONIZE,
                          &ObjectAttributes,
                          &Iosb,
                          NULL,
                          FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ,
                          FILE_OPEN_IF,
                          FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT |
                            FILE_SEQUENTIAL_ONLY | FILE_WRITE_THROUGH,
                          NULL,
                          0);
    RtlFreeUnicodeString(&Name);
    if (!NT_SUCCESS(Status))
        return Status;

    /**    HACK for FILE_APPEND_DATA     **
     ** Remove once CORE-18789 is fixed. **
     ** Enforce to go to the end of file **/
    if (NT_SUCCESS(ZwQueryInformationFile(*Handle, &Iosb, &FileInfo, sizeof(FileInfo),
                                          FileStandardInformation)))
    {
        FilePosInfo.CurrentByteOffset.QuadPart = FileInfo.EndOfFile.QuadPart;
        ZwSetInformationFile(*Handle, &Iosb, &FilePosInfo, sizeof(FilePosInfo),
                             FilePositionInformation);
    }
    /** END OF HACK **/

    return STATUS_SUCCESS;
}

/*
 * /DEBUGPORT=FILE:*\dir\name.log puts the log on whichever partition has the
 * marker file \dir\name.tag (\Device\HarddiskN\PartitionM, N < 32, M < 17),
 * so that it does not depend on how the disks are numbered: a USB stick may
 * come before or after the internal disks. Any partition that a file system
 * mounts on will do, an EFI system partition included. If the log cannot be
 * created on a partition with the marker, the next one is tried.
 * A plain path is used as given.
 */
static NTSTATUS
KdpOpenLogFile(
    _Out_ PHANDLE Handle)
{
    CHAR Path[260];
    ANSI_STRING Ansi;
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK Iosb;
    HANDLE Marker;
    NTSTATUS Status, Result;
    ULONG Disk, Partition, Len, Stem;
    PCSTR Rest;

    if (KdpLogFileName.Length <= 1 || KdpLogFileName.Buffer[0] != '*')
        return KdpCreateLogFile(&KdpLogFileName, Handle);

    Rest = KdpLogFileName.Buffer + 1;
    Len = KdpLogFileName.Length - 1;

    /* The marker: the log name with the extension .tag */
    Stem = Len;
    while (Stem > 0 && Rest[Stem - 1] != '.' && Rest[Stem - 1] != '\\') Stem--;
    Stem = (Stem > 0 && Rest[Stem - 1] == '.') ? Stem - 1 : Len;

    Result = STATUS_OBJECT_PATH_NOT_FOUND;
    for (Disk = 0; Disk < 32; Disk++)
    {
        for (Partition = 1; Partition < 17; Partition++)
        {
            RtlStringCbPrintfA(Path, sizeof(Path), "\\Device\\Harddisk%lu\\Partition%lu%.*s.tag",
                               Disk, Partition, (int)Stem, Rest);
            RtlInitAnsiString(&Ansi, Path);
            if (!NT_SUCCESS(RtlAnsiStringToUnicodeString(&Name, &Ansi, TRUE)))
                return STATUS_NO_MEMORY;
            InitializeObjectAttributes(&ObjectAttributes, &Name,
                                       OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
            Status = ZwOpenFile(&Marker, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &ObjectAttributes, &Iosb,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
            RtlFreeUnicodeString(&Name);
            if (!NT_SUCCESS(Status))
                continue;
            ZwClose(Marker);

            RtlStringCbPrintfA(Path, sizeof(Path), "\\Device\\Harddisk%lu\\Partition%lu%.*s",
                               Disk, Partition, (int)Len, Rest);
            RtlInitAnsiString(&Ansi, Path);
            Status = KdpCreateLogFile(&Ansi, Handle);
            if (NT_SUCCESS(Status))
            {
                DPRINT1("KD: the debug log goes to %s\n", Path);
                return Status;
            }
            DPRINT1("KD: cannot create %s: 0x%08lx\n", Path, Status);
            Result = Status;
        }
    }
    return Result;
}

/* Write out what the buffer holds; on failure, what was not written stays */
static NTSTATUS
KdpFlushLogBuffer(
    _Out_ PBOOLEAN Wrote)
{
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    KIRQL OldIrql;
    ULONG beg, num, chunk;

    *Wrote = FALSE;

    /* Take the position and the free space together: the producer
     * changes both under the lock */
    OldIrql = KdbpAcquireLock(&KdpDebugLogSpinLock);
    beg = (KdpCurrentPosition + KdpFreeBytes) % KdpBufferSize;
    num = KdpBufferSize - KdpFreeBytes;
    KdbpReleaseLock(&KdpDebugLogSpinLock, OldIrql);

    while (num != 0)
    {
        chunk = min(num, KdpBufferSize - beg);
        Status = ZwWriteFile(KdpLogFileHandle, NULL, NULL, NULL, &Iosb,
                             KdpDebugBuffer + beg, chunk, NULL, NULL);
        if (!NT_SUCCESS(Status))
            return Status;

        *Wrote = TRUE;
        (VOID)InterlockedExchangeAddUL(&KdpFreeBytes, chunk);
        beg = (beg + chunk) % KdpBufferSize;
        num -= chunk;
    }
    return STATUS_SUCCESS;
}

/*
 * Opens the log file and writes the buffer out to it. The file may not be
 * there yet (USB disks come up long after the driver reinitializations,
 * file systems load on demand), and may go away (the stick is pulled, a
 * write fails): then the thread looks for it again every 2 seconds for
 * 5 minutes, and every 30 seconds after that. Nothing is lost meanwhile
 * as long as the buffer does not fill up.
 *
 * What is written is flushed to the disk, file size and all: right after
 * the file is opened, then at most once a second, so that a reset or a
 * power cut loses at most the last second of the log. At shutdown, see
 * KdpLogShutdownDispatch, the thread writes out and closes the file.
 */
static VOID
NTAPI
KdpLoggerThread(PVOID Context)
{
    LARGE_INTEGER Delay, Timeout;
    NTSTATUS Status, LastStatus = STATUS_SUCCESS, LastFlushStatus = STATUS_SUCCESS;
    IO_STATUS_BLOCK Iosb;
    HANDLE Handle;
    ULONG Tries = 0;
    BOOLEAN Wrote, Unflushed = FALSE, FlushNow = FALSE, Closing;
    ULONGLONG LastFlush = 0, Now;

    ASSERT(ExGetPreviousMode() == KernelMode);

    KdpLoggingEnabled = TRUE;

    while (TRUE)
    {
        /* Once for the whole pass: the shutdown notification sets it and
         * then wakes the thread up, so that the last pass sees all output
         * printed up to then */
        Closing = KdpLogShutdown;

        if (KdpLogFileHandle == NULL)
        {
            if (Closing)
                break;

            Status = KdpOpenLogFile(&Handle);
            if (NT_SUCCESS(Status))
            {
                KdpLogFileHandle = Handle;
                LastStatus = STATUS_SUCCESS;
                Tries = 0;
                FlushNow = TRUE;
            }
            else
            {
                if (Status != LastStatus)
                    DPRINT1("KD: cannot open the debug log file yet: 0x%08lx\n", Status);
                LastStatus = Status;
                Delay.QuadPart = (Tries++ < 150) ? -20000000LL : -300000000LL;
                KeDelayExecutionThread(KernelMode, FALSE, &Delay);
                continue;
            }
        }

        if (Closing)
            DPRINT1("KD: closing the debug log file for shutdown\n");

        Status = KdpFlushLogBuffer(&Wrote);
        Unflushed = Unflushed || Wrote;
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("KD: writing the debug log failed: 0x%08lx, opening it again\n", Status);
            ZwClose(KdpLogFileHandle);
            KdpLogFileHandle = NULL;
            LastStatus = Status;
            Unflushed = FALSE;
            if (Closing)
                break;
            Delay.QuadPart = -20000000LL;
            KeDelayExecutionThread(KernelMode, FALSE, &Delay);
            continue;
        }

        /* Get the data, the file size and the allocation to the disk */
        Now = KeQueryInterruptTime();
        if (Unflushed &&
            (FlushNow || Closing || (Now - LastFlush >= KdpLogFlushInterval)))
        {
            Status = ZwFlushBuffersFile(KdpLogFileHandle, &Iosb);
            if (!NT_SUCCESS(Status) && (Status != LastFlushStatus))
                DPRINT1("KD: flushing the debug log failed: 0x%08lx\n", Status);
            LastFlushStatus = Status;
            LastFlush = Now;
            Unflushed = FALSE;
            FlushNow = FALSE;
        }

        if (Closing)
        {
            ZwClose(KdpLogFileHandle);
            KdpLogFileHandle = NULL;
            break;
        }

        /* Wait for more output, or until it is time to flush what was written */
        if (Unflushed)
        {
            Timeout.QuadPart = -(LONGLONG)(KdpLogFlushInterval - min(Now - LastFlush, KdpLogFlushInterval)) - 1;
            KeWaitForSingleObject(&KdpLoggerThreadEvent, Executive, KernelMode, FALSE, &Timeout);
        }
        else
        {
            KeWaitForSingleObject(&KdpLoggerThreadEvent, Executive, KernelMode, FALSE, NULL);
        }
    }

    /* The output from here on stays in the buffer */
    KeSetEvent(&KdpLogClosedEvent, IO_NO_INCREMENT, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/*
 * Shutdown notification, before the file systems are shut down: has the
 * logger thread write out and close the log file, so that it is complete on
 * the disk and the file system shuts down cleanly. What is printed later
 * does not reach the file.
 */
static NTSTATUS
NTAPI
KdpLogShutdownDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    LARGE_INTEGER Timeout;

    UNREFERENCED_PARAMETER(DeviceObject);

    KdpLogShutdown = TRUE;
    KeSetEvent(&KdpLoggerThreadEvent, IO_NO_INCREMENT, FALSE);

    /* The thread may be stuck on a disk that went away */
    Timeout.QuadPart = -100000000LL;
    KeWaitForSingleObject(&KdpLogClosedEvent, Executive, KernelMode, FALSE, &Timeout);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS
NTAPI
KdpLogDriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    PDEVICE_OBJECT DeviceObject;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(RegistryPath);

    DriverObject->MajorFunction[IRP_MJ_SHUTDOWN] = KdpLogShutdownDispatch;

    Status = IoCreateDevice(DriverObject, 0, NULL, FILE_DEVICE_UNKNOWN,
                            0, FALSE, &DeviceObject);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = IoRegisterShutdownNotification(DeviceObject);
    if (!NT_SUCCESS(Status))
    {
        IoDeleteDevice(DeviceObject);
        return Status;
    }

    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID
NTAPI
KdpPrintToLogFile(
    _In_ PCCH String,
    _In_ ULONG Length)
{
    KIRQL OldIrql;
    ULONG beg, end, num;

    /* Acquire the printing spinlock without waiting at raised IRQL */
    OldIrql = KdbpAcquireLock(&KdpDebugLogSpinLock);

    if (KdpDebugBuffer == NULL)
    {
        /* Not allocated yet: keep what fits for KdpDebugLogInit phase 1 */
        num = min(Length, KdpEarlyBufferSize - KdpEarlyLength);
        RtlCopyMemory(KdpEarlyBuffer + KdpEarlyLength, String, num);
        KdpEarlyLength += num;
        KdpEarlyDropped += Length - num;
        KdbpReleaseLock(&KdpDebugLogSpinLock, OldIrql);
        return;
    }

    beg = KdpCurrentPosition;
    num = min(Length, KdpFreeBytes);
    if (num != 0)
    {
        end = (beg + num) % KdpBufferSize;
        KdpCurrentPosition = end;
        KdpFreeBytes -= num;

        if (end > beg)
        {
            RtlCopyMemory(KdpDebugBuffer + beg, String, num);
        }
        else
        {
            RtlCopyMemory(KdpDebugBuffer + beg, String, KdpBufferSize - beg);
            RtlCopyMemory(KdpDebugBuffer, String + KdpBufferSize - beg, end);
        }
    }

    /* Release the spinlock */
    KdbpReleaseLock(&KdpDebugLogSpinLock, OldIrql);

    /* Signal the logger thread, through a DPC above DISPATCH_LEVEL. KDBG
     * prints at DISPATCH_LEVEL while the other processors are frozen, and one
     * of them may hold the dispatcher lock: it needs the DPC as well. */
    if (KdpLoggingEnabled)
    {
        if (OldIrql <= DISPATCH_LEVEL && !KdEnteredDebugger)
            KeSetEvent(&KdpLoggerThreadEvent, IO_NO_INCREMENT, FALSE);
        else
            KeInsertQueueDpc(&KdpLoggerDpc, NULL, NULL);
    }
}

NTSTATUS
NTAPI
KdpDebugLogInit(
    _In_ PKD_DISPATCH_TABLE DispatchTable,
    _In_ ULONG BootPhase)
{
    NTSTATUS Status = STATUS_SUCCESS;

    if (!KdpDebugMode.File)
        return STATUS_PORT_DISCONNECTED;

    if (BootPhase == 0)
    {
        /* The output is kept from now on, see KdpPrintToLogFile */
        KeInitializeSpinLock(&KdpDebugLogSpinLock);

        /* Write out the functions that we support for now */
        DispatchTable->KdpPrintRoutine = KdpPrintToLogFile;

        /* Register for BootPhase 1 initialization and as a Provider */
        DispatchTable->KdpInitRoutine = KdpDebugLogInit;
        InsertTailList(&KdProviders, &DispatchTable->KdProvidersList);
    }
    else if (BootPhase == 1)
    {
        PCHAR Buffer;
        KIRQL OldIrql;
        ULONG Length;

        /* What wakes up the logger thread */
        KeInitializeEvent(&KdpLoggerThreadEvent, SynchronizationEvent, FALSE);
        KeInitializeDpc(&KdpLoggerDpc, KdpLoggerDpcRoutine, NULL);
        KeInitializeEvent(&KdpLogClosedEvent, NotificationEvent, FALSE);

        /* Allocate a buffer for debug log */
        Buffer = ExAllocatePoolZero(NonPagedPool, KdpBufferSize, TAG_KDBG);
        if (!Buffer)
        {
            KdpDebugMode.File = FALSE;
            RemoveEntryList(&DispatchTable->KdProvidersList);
            return STATUS_NO_MEMORY;
        }

        /* Start it with the output so far */
        OldIrql = KdbpAcquireLock(&KdpDebugLogSpinLock);
        Length = KdpEarlyLength;
        RtlCopyMemory(Buffer, KdpEarlyBuffer, Length);
        if (KdpEarlyDropped != 0)
        {
            CHAR Note[80];
            size_t Rest;

            RtlStringCbPrintfExA(Note, sizeof(Note), NULL, &Rest, 0,
                                 "\n(KD: %lu bytes of early output did not fit and are not in this log)\n",
                                 KdpEarlyDropped);
            RtlCopyMemory(Buffer + Length, Note, sizeof(Note) - Rest);
            Length += (ULONG)(sizeof(Note) - Rest);
        }
        KdpCurrentPosition = Length;
        KdpFreeBytes = KdpBufferSize - Length;
        KdpDebugBuffer = Buffer;
        KdbpReleaseLock(&KdpDebugLogSpinLock, OldIrql);

        /* Register for later BootPhase 2 reinitialization */
        DispatchTable->KdpInitRoutine = KdpDebugLogInit;

        /* Announce ourselves */
        HalDisplayString("   File log debugging enabled\r\n");
    }
    else if (BootPhase >= 2)
    {
        HANDLE ThreadHandle;
        KPRIORITY Priority;

        /* Create the logger thread: it opens the log file, once it is there */
        Status = PsCreateSystemThread(&ThreadHandle,
                                      THREAD_ALL_ACCESS,
                                      NULL,
                                      NULL,
                                      NULL,
                                      KdpLoggerThread,
                                      NULL);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Failed to create log file thread: 0x%08lx\n", Status);
            KdpFreeBytes = 0;
            ExFreePoolWithTag(KdpDebugBuffer, TAG_KDBG);
            KdpDebugBuffer = NULL;
            KdpDebugMode.File = FALSE;
            RemoveEntryList(&DispatchTable->KdProvidersList);
            return Status;
        }

        Priority = HIGH_PRIORITY;
        ZwSetInformationThread(ThreadHandle,
                               ThreadPriority,
                               &Priority,
                               sizeof(Priority));

        ZwClose(ThreadHandle);

        /* Close the file at shutdown, see KdpLogShutdownDispatch */
        {
            UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\KdLogFile");
            NTSTATUS DrvStatus;

            DrvStatus = IoCreateDriver(&DriverName, KdpLogDriverEntry);
            if (!NT_SUCCESS(DrvStatus))
                DPRINT1("KD: no shutdown notification for the debug log: 0x%08lx\n", DrvStatus);
        }
    }

    return Status;
}

/* RAM LOG FUNCTIONS *********************************************************/

/*
 * /DEBUGPORT=RAM appends the debug output to the region the UEFI loader
 * keeps across resets (see sdk/include/reactos/ramlog.h); the loader saves
 * it to disk at the next boot. It works from the first debug print on: the
 * loader maps the region at KSEG0_BASE + its physical address, and nothing
 * is allocated. Every write is flushed out of the caches, since a reset may
 * drop dirty cache lines. Once memory management is up, the region is mapped
 * on its own, so that it does not depend on the loader mappings any more.
 */
ULONGLONG KdpRamLogPhysical;
ULONG KdpRamLogSize;
static PRAMLOG_HEADER KdpRamLog;
static KSPIN_LOCK KdpRamLogSpinLock;

static VOID
NTAPI
KdpRamLogPrint(
    _In_ PCCH String,
    _In_ ULONG Length)
{
    KIRQL OldIrql;
    PRAMLOG_HEADER Log;

    OldIrql = KdbpAcquireLock(&KdpRamLogSpinLock);
    Log = KdpRamLog;
    if (Log)
        RamLogAppend(Log, (PUCHAR)Log + Log->HeaderSize, String, Length);
    KdbpReleaseLock(&KdpRamLogSpinLock, OldIrql);
}

NTSTATUS
NTAPI
KdpRamLogInit(
    _In_ PKD_DISPATCH_TABLE DispatchTable,
    _In_ ULONG BootPhase)
{
    PRAMLOG_HEADER Log;
    KIRQL OldIrql;

    if (!KdpDebugMode.Ram)
        return STATUS_PORT_DISCONNECTED;

    if (BootPhase == 0)
    {
#ifdef _M_AMD64
        ULONG Offset;

        /* The loader mapping, checked page by page */
        if ((KdpRamLogSize < 2 * RAMLOG_HEADER_SIZE) ||
            (KdpRamLogPhysical & (PAGE_SIZE - 1)) ||
            (KdpRamLogPhysical + KdpRamLogSize > 512ULL * 1024 * 1024 * 1024))
        {
            KdpDebugMode.Ram = FALSE;
            return STATUS_INVALID_PARAMETER;
        }
        Log = (PRAMLOG_HEADER)(KSEG0_BASE + KdpRamLogPhysical);
        for (Offset = 0; Offset < KdpRamLogSize; Offset += PAGE_SIZE)
        {
            if (!MmIsAddressValid((PUCHAR)Log + Offset))
            {
                KdpDebugMode.Ram = FALSE;
                return STATUS_DEVICE_DOES_NOT_EXIST;
            }
        }
        if (!RamLogIsValid(Log, KdpRamLogPhysical, KdpRamLogSize))
        {
            KdpDebugMode.Ram = FALSE;
            return STATUS_DEVICE_DOES_NOT_EXIST;
        }
#else
        /* Only the amd64 UEFI loader provides the region */
        KdpDebugMode.Ram = FALSE;
        return STATUS_NOT_SUPPORTED;
#endif

        KeInitializeSpinLock(&KdpRamLogSpinLock);
        Log->Flags |= RAMLOG_FLAG_KERNEL;
        RamLogFlush(&Log->Flags, sizeof(Log->Flags));
        KdpRamLog = Log;

        /* Write out the functions that we support for now */
        DispatchTable->KdpPrintRoutine = KdpRamLogPrint;

        /* Register for BootPhase 1 initialization and as a Provider */
        DispatchTable->KdpInitRoutine = KdpRamLogInit;
        InsertTailList(&KdProviders, &DispatchTable->KdProvidersList);
    }
    else if (BootPhase == 1)
    {
        PHYSICAL_ADDRESS PhysicalAddress;

        /* Our own mapping, now that we can have one */
        PhysicalAddress.QuadPart = KdpRamLogPhysical;
        Log = MmMapIoSpace(PhysicalAddress, KdpRamLogSize, MmCached);
        if (Log)
        {
            OldIrql = KdbpAcquireLock(&KdpRamLogSpinLock);
            KdpRamLog = Log;
            KdbpReleaseLock(&KdpRamLogSpinLock, OldIrql);
        }

        /* Announce ourselves */
        HalDisplayString("   RAM log debugging enabled\r\n");
    }

    return STATUS_SUCCESS;
}

/* SERIAL FUNCTIONS **********************************************************/

static VOID
NTAPI
KdpSerialPrint(
    _In_ PCCH String,
    _In_ ULONG Length)
{
    PCCH pch = String;
    KIRQL OldIrql;

    /* Acquire the printing spinlock without waiting at raised IRQL */
    OldIrql = KdbpAcquireLock(&KdpSerialSpinLock);

    /* Output the string */
    while (pch < String + Length && *pch)
    {
        if (*pch == '\n')
        {
            KdPortPutByteEx(&SerialPortInfo, '\r');
        }
        KdPortPutByteEx(&SerialPortInfo, *pch);
        ++pch;
    }

    /* Release the spinlock */
    KdbpReleaseLock(&KdpSerialSpinLock, OldIrql);
}

NTSTATUS
NTAPI
KdpSerialInit(
    _In_ PKD_DISPATCH_TABLE DispatchTable,
    _In_ ULONG BootPhase)
{
    if (!KdpDebugMode.Serial)
        return STATUS_PORT_DISCONNECTED;

    if (BootPhase == 0)
    {
        /* Write out the functions that we support for now */
        DispatchTable->KdpPrintRoutine = KdpSerialPrint;

        /* Initialize the Port */
        if (!KdPortInitializeEx(&SerialPortInfo, SerialPortNumber))
        {
            KdpDebugMode.Serial = FALSE;
            return STATUS_DEVICE_DOES_NOT_EXIST;
        }
        KdComPortInUse = SerialPortInfo.Address;

        /* Initialize spinlock */
        KeInitializeSpinLock(&KdpSerialSpinLock);

        /* Register for BootPhase 1 initialization and as a Provider */
        DispatchTable->KdpInitRoutine = KdpSerialInit;
        InsertTailList(&KdProviders, &DispatchTable->KdProvidersList);
    }
    else if (BootPhase == 1)
    {
        /* Announce ourselves */
        HalDisplayString("   Serial debugging enabled\r\n");
    }

    return STATUS_SUCCESS;
}

/* SCREEN FUNCTIONS **********************************************************/

VOID
KdpScreenAcquire(VOID)
{
    if (InbvIsBootDriverInstalled() /* &&
        !InbvCheckDisplayOwnership() */)
    {
        /* Acquire ownership and reset the display */
        InbvAcquireDisplayOwnership();
        InbvResetDisplay();
        InbvSolidColorFill(0, 0, SCREEN_WIDTH - 1, SCREEN_HEIGHT - 1, BV_COLOR_BLACK);
        InbvSetTextColor(BV_COLOR_WHITE);
        InbvInstallDisplayStringFilter(NULL);
        InbvEnableDisplayString(TRUE);
        InbvSetScrollRegion(0, 0, SCREEN_WIDTH - 1, SCREEN_HEIGHT - 1);
    }
}

// extern VOID NTAPI InbvSetDisplayOwnership(IN BOOLEAN DisplayOwned);

VOID
KdpScreenRelease(VOID)
{
    if (InbvIsBootDriverInstalled()&&
        InbvCheckDisplayOwnership())
    {
        /* Release the display */
        // InbvSetDisplayOwnership(FALSE);
        InbvNotifyDisplayOwnershipLost(NULL);
    }
}

static VOID
NTAPI
KdpScreenPrint(
    _In_ PCCH String,
    _In_ ULONG Length)
{
    PCCH pch = String;

    while (pch < String + Length && *pch)
    {
        if (*pch == '\b')
        {
            /* HalDisplayString does not support '\b'. Workaround it and use '\r' */
            if (KdpScreenLineLength > 0)
            {
                /* Remove last character from buffer */
                KdpScreenLineBuffer[--KdpScreenLineLength] = '\0';
                KdpScreenLineBufferPos = KdpScreenLineLength;

                /* Clear row and print line again */
                HalDisplayString("\r");
                HalDisplayString(KdpScreenLineBuffer);
            }
        }
        else
        {
            KdpScreenLineBuffer[KdpScreenLineLength++] = *pch;
            KdpScreenLineBuffer[KdpScreenLineLength] = '\0';
        }

        if (*pch == '\n' || KdpScreenLineLength == KdpScreenLineLengthDefault)
        {
            /* Print buffered characters */
            if (KdpScreenLineBufferPos != KdpScreenLineLength)
                HalDisplayString(KdpScreenLineBuffer + KdpScreenLineBufferPos);

            /* Clear line buffer */
            KdpScreenLineBuffer[0] = '\0';
            KdpScreenLineLength = KdpScreenLineBufferPos = 0;
        }

        ++pch;
    }

    /* Print buffered characters */
    if (KdpScreenLineBufferPos != KdpScreenLineLength)
    {
        HalDisplayString(KdpScreenLineBuffer + KdpScreenLineBufferPos);
        KdpScreenLineBufferPos = KdpScreenLineLength;
    }
}

NTSTATUS
NTAPI
KdpScreenInit(
    _In_ PKD_DISPATCH_TABLE DispatchTable,
    _In_ ULONG BootPhase)
{
    if (!KdpDebugMode.Screen)
        return STATUS_PORT_DISCONNECTED;

    if (BootPhase == 0)
    {
        /* Write out the functions that we support for now */
        DispatchTable->KdpPrintRoutine = KdpScreenPrint;

        /* Register for BootPhase 1 initialization and as a Provider */
        DispatchTable->KdpInitRoutine = KdpScreenInit;
        InsertTailList(&KdProviders, &DispatchTable->KdProvidersList);
    }
    else if (BootPhase == 1)
    {
        /* Take control of the display */
        KdpScreenAcquire();

        /* Announce ourselves */
        HalDisplayString("   Screen debugging enabled\r\n");
    }

    return STATUS_SUCCESS;
}


/* GENERAL FUNCTIONS *********************************************************/

static VOID
KdIoPrintString(
    _In_ PCCH String,
    _In_ ULONG Length)
{
    PLIST_ENTRY CurrentEntry;
    PKD_DISPATCH_TABLE CurrentTable;

    /* Call the registered providers */
    for (CurrentEntry = KdProviders.Flink;
         CurrentEntry != &KdProviders;
         CurrentEntry = CurrentEntry->Flink)
    {
        CurrentTable = CONTAINING_RECORD(CurrentEntry,
                                         KD_DISPATCH_TABLE,
                                         KdProvidersList);

        CurrentTable->KdpPrintRoutine(String, Length);
    }
}

VOID
KdIoPuts(
    _In_ PCSTR String)
{
    KdIoPrintString(String, (ULONG)strlen(String));
}

VOID
__cdecl
KdIoPrintf(
    _In_ PCSTR Format,
    ...)
{
    va_list ap;
    ULONG Length;
    CHAR Buffer[512];

    /* Format the string */
    va_start(ap, Format);
    Length = (ULONG)_vsnprintf(Buffer,
                               sizeof(Buffer),
                               Format,
                               ap);
    va_end(ap);

    /* Send it to the display providers */
    KdIoPrintString(Buffer, Length);
}

#ifdef KDBG
extern const CSTRING KdbPromptStr;
extern SIZE_T KdbpAutoAnswerPrompt(_Out_writes_(Size) PCHAR Buffer, _In_ SIZE_T Size);
#endif

VOID
NTAPI
KdSendPacket(
    _In_ ULONG PacketType,
    _In_ PSTRING MessageHeader,
    _In_opt_ PSTRING MessageData,
    _Inout_ PKD_CONTEXT Context)
{
    PDBGKD_DEBUG_IO DebugIo;

    if (PacketType == PACKET_TYPE_KD_STATE_CHANGE32 ||
        PacketType == PACKET_TYPE_KD_STATE_CHANGE64)
    {
        PDBGKD_ANY_WAIT_STATE_CHANGE WaitStateChange = (PDBGKD_ANY_WAIT_STATE_CHANGE)MessageHeader->Buffer;

        if (WaitStateChange->NewState == DbgKdLoadSymbolsStateChange)
            return; // Ignore: invoked anytime a new module is loaded.

        /* We should not get there, unless an exception has been raised */
        if (WaitStateChange->NewState == DbgKdExceptionStateChange)
        {
            PEXCEPTION_RECORD64 ExceptionRecord = &WaitStateChange->u.Exception.ExceptionRecord;

            /*
             * Claim the debugger to be present, so that KdpSendWaitContinue()
             * can call back KdReceivePacket(PACKET_TYPE_KD_STATE_MANIPULATE),
             * which, in turn, informs KD that the exception cannot be handled.
             */
            KD_DEBUGGER_NOT_PRESENT = FALSE;
            SharedUserData->KdDebuggerEnabled |= 0x00000002;

            KdIoPrintf("%s: Got exception 0x%08lx @ 0x%p, Flags 0x%08x, %s - Info[0]: 0x%p\n",
                       __FUNCTION__,
                       ExceptionRecord->ExceptionCode,
                       (PVOID)(ULONG_PTR)ExceptionRecord->ExceptionAddress,
                       ExceptionRecord->ExceptionFlags,
                       WaitStateChange->u.Exception.FirstChance ? "FirstChance" : "LastChance",
                       ExceptionRecord->ExceptionInformation[0]);
#if defined(_M_IX86) || defined(_M_AMD64) || defined(_M_ARM) || defined(_M_ARM64)
extern VOID NTAPI RtlpBreakWithStatusInstruction(VOID);
            if ((ExceptionRecord->ExceptionCode == STATUS_BREAKPOINT) &&
                ((PVOID)(ULONG_PTR)ExceptionRecord->ExceptionAddress == (PVOID)RtlpBreakWithStatusInstruction))
            {
                PCONTEXT ContextRecord = &KeGetCurrentPrcb()->ProcessorState.ContextFrame;
                ULONG Status =
#if defined(_M_IX86)
                    ContextRecord->Eax;
#elif defined(_M_AMD64)
                    (ULONG)ContextRecord->Rcx;
#elif defined(_M_ARM)
                    ContextRecord->R0;
#else // defined(_M_ARM64)
                    (ULONG)ContextRecord->X0;
#endif
                KdIoPrintf("STATUS_BREAKPOINT Status 0x%08lx\n", Status);
            }
// #else
// #error Unknown architecture
#endif
            return;
        }

        KdIoPrintf("%s: PACKET_TYPE_KD_STATE_CHANGE32/64 NewState %d is UNIMPLEMENTED\n",
                   __FUNCTION__, WaitStateChange->NewState);
        return;
    }
    else
    if (PacketType == PACKET_TYPE_KD_STATE_MANIPULATE)
    {
        PDBGKD_MANIPULATE_STATE64 ManipulateState = (PDBGKD_MANIPULATE_STATE64)MessageHeader->Buffer;
        KdIoPrintf("%s: PACKET_TYPE_KD_STATE_MANIPULATE for ApiNumber %lu\n",
                   __FUNCTION__, ManipulateState->ApiNumber);
        return;
    }

    if (PacketType != PACKET_TYPE_KD_DEBUG_IO)
    {
        KdIoPrintf("%s: PacketType %d is UNIMPLEMENTED\n", __FUNCTION__, PacketType);
        return;
    }

    DebugIo = (PDBGKD_DEBUG_IO)MessageHeader->Buffer;

    /* Validate API call */
    if (MessageHeader->Length != sizeof(DBGKD_DEBUG_IO))
        return;
    if ((DebugIo->ApiNumber != DbgKdPrintStringApi) &&
        (DebugIo->ApiNumber != DbgKdGetStringApi))
    {
        return;
    }
    if (!MessageData)
        return;

    /* NOTE: MessageData->Length should be equal to
     * DebugIo.u.PrintString.LengthOfString, or to
     * DebugIo.u.GetString.LengthOfPromptString */

    if (!KdpDebugMode.Value)
        return;

    /* Print the string proper */
    KdIoPrintString(MessageData->Buffer, MessageData->Length);
}

KDSTATUS
NTAPI
KdReceivePacket(
    _In_ ULONG PacketType,
    _Out_ PSTRING MessageHeader,
    _Out_ PSTRING MessageData,
    _Out_ PULONG DataLength,
    _Inout_ PKD_CONTEXT Context)
{
#ifdef KDBG
    PDBGKD_DEBUG_IO DebugIo;
    STRING ResponseString;
    CHAR MessageBuffer[512];
#endif

    if (PacketType == PACKET_TYPE_KD_POLL_BREAKIN)
    {
        /* We don't support breaks-in */
        return KdPacketTimedOut;
    }

    if (PacketType == PACKET_TYPE_KD_STATE_MANIPULATE)
    {
        PDBGKD_MANIPULATE_STATE64 ManipulateState = (PDBGKD_MANIPULATE_STATE64)MessageHeader->Buffer;
        RtlZeroMemory(MessageHeader->Buffer, MessageHeader->MaximumLength);

        /* The exception (notified via DbgKdExceptionStateChange in
         * KdSendPacket()) cannot be handled: return a failure code */
        ManipulateState->ApiNumber = DbgKdContinueApi;
        ManipulateState->u.Continue.ContinueStatus = DBG_EXCEPTION_NOT_HANDLED;
        return KdPacketReceived;
    }

    if (PacketType != PACKET_TYPE_KD_DEBUG_IO)
    {
        KdIoPrintf("%s: PacketType %d is UNIMPLEMENTED\n", __FUNCTION__, PacketType);
        return KdPacketTimedOut;
    }

#ifdef KDBG
    DebugIo = (PDBGKD_DEBUG_IO)MessageHeader->Buffer;

    /* Validate API call */
    if (MessageHeader->MaximumLength != sizeof(DBGKD_DEBUG_IO))
        return KdPacketNeedsResend;
    if (DebugIo->ApiNumber != DbgKdGetStringApi)
        return KdPacketNeedsResend;

    /* NOTE: We cannot use directly MessageData->Buffer here as it points
     * to the temporary KdpMessageBuffer scratch buffer that is being
     * shared with all the possible I/O KD operations that may happen. */
    ResponseString.Buffer = MessageBuffer;
    ResponseString.Length = 0;
    ResponseString.MaximumLength = min(sizeof(MessageBuffer),
                                       MessageData->MaximumLength);
    ResponseString.MaximumLength = min(ResponseString.MaximumLength,
                                       DebugIo->u.GetString.LengthOfStringRead);

    /* The prompt string has been printed by KdSendPacket; go to
     * new line and print the kdb prompt -- for SYSREG2 support. */
    KdIoPrintString("\n", 1);
    KdIoPuts(KdbPromptStr.Buffer); // Alternatively, use "Input> "

    /* Nobody can type the answer: let KDBG answer it */
    ResponseString.Length =
        (USHORT)KdbpAutoAnswerPrompt(ResponseString.Buffer,
                                     ResponseString.MaximumLength);
    if (ResponseString.Length)
        goto Answered;

    if (!(KdbDebugState & KD_DEBUG_KDSERIAL))
        KbdDisableMouse();

    /*
     * Read a NULL-terminated line of user input and retrieve its length.
     * Official documentation states that DbgPrompt() includes a terminating
     * newline character but does not NULL-terminate. However, experiments
     * show that this behaviour is left at the discretion of WinDbg itself.
     * WinDbg NULL-terminates the string unless its buffer is too short,
     * in which case the string is simply truncated without NULL-termination.
     */
    ResponseString.Length =
        (USHORT)KdIoReadLine(ResponseString.Buffer,
                             ResponseString.MaximumLength);

    if (!(KdbDebugState & KD_DEBUG_KDSERIAL))
        KbdEnableMouse();

Answered:
    /* Adjust and return the string length */
    *DataLength = min(ResponseString.Length + sizeof(ANSI_NULL),
                      DebugIo->u.GetString.LengthOfStringRead);
    MessageData->Length = DebugIo->u.GetString.LengthOfStringRead = *DataLength;

    /* Only now we can copy back the data into MessageData->Buffer */
    RtlCopyMemory(MessageData->Buffer, ResponseString.Buffer, *DataLength);
#endif

    return KdPacketReceived;
}

/* EOF */
