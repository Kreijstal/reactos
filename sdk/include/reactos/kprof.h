/*
 * PROJECT:     ReactOS kernel profiler
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Interface of the stack sampling driver (kprofdrv.sys) and its
 *              collector (kprof.exe)
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 */

#pragma once

/* User mode opens \\.\KProf */
#define KPROF_DEVICE_NAME       L"\\Device\\KProf"
#define KPROF_SYMLINK_NAME      L"\\DosDevices\\KProf"
#define KPROF_SERVICE_NAME      L"kprofdrv"

#define KPROF_VERSION           1

/* in: KPROF_START */
#define IOCTL_KPROF_START       CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_KPROF_STOP        CTL_CODE(FILE_DEVICE_UNKNOWN, 0x901, METHOD_BUFFERED, FILE_ANY_ACCESS)
/* out: whole records, from every processor */
#define IOCTL_KPROF_READ        CTL_CODE(FILE_DEVICE_UNKNOWN, 0x902, METHOD_OUT_DIRECT, FILE_ANY_ACCESS)
/* out: KPROF_STATS */
#define IOCTL_KPROF_STATS       CTL_CODE(FILE_DEVICE_UNKNOWN, 0x903, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define KPROF_MAX_FRAMES        128

typedef struct _KPROF_START
{
    ULONG Version;
    /* Only sample this process (0: all) */
    ULONG ProcessId;
    /* Only sample processes with this image name, as the kernel keeps it
     * (EPROCESS ImageFileName, case-insensitive; empty: all) */
    CHAR ImageName[16];
    ULONG MaxKernelFrames;
    ULONG MaxUserFrames;
    /* Ring buffer size per processor, in bytes */
    ULONG BufferSize;
    ULONG Flags;
    /* Processors to sample (0: all) */
    ULONGLONG Affinity;
} KPROF_START, *PKPROF_START;

/*
 * Do not read the unwind data of user mode images in when they load. The
 * sampler only unwinds through resident pages, and the unwind data of an
 * image is usually not touched before an exception, so without this the user
 * stacks mostly end at the first frame.
 */
#define KPROF_FLAG_NO_PREFAULT  0x1

typedef struct _KPROF_STATS
{
    ULONG Processors;
    ULONG Reserved;
    ULONGLONG Samples;
    ULONGLONG Filtered;
    ULONGLONG Dropped;
    ULONGLONG KernelUnwindStops;
    ULONGLONG UserUnwindStops;
} KPROF_STATS, *PKPROF_STATS;

/* Every record starts with this header, and is a multiple of 8 bytes */
typedef struct _KPROF_RECORD
{
    USHORT Size;
    USHORT Type;
} KPROF_RECORD, *PKPROF_RECORD;

#define KPROF_RECORD_PAD        0
#define KPROF_RECORD_SAMPLE     1
#define KPROF_RECORD_IMAGE      2

/* The interrupted code ran in user mode */
#define KPROF_SAMPLE_USER_MODE      0x01
/* A DPC was running */
#define KPROF_SAMPLE_DPC            0x02
/* The idle thread was running */
#define KPROF_SAMPLE_IDLE           0x04
/* The user frames come from the thread's last trap frame, not from the
 * interrupted kernel stack */
#define KPROF_SAMPLE_USER_FROM_THREAD 0x08
/* The kernel stack unwind stopped at something it could not read */
#define KPROF_SAMPLE_KERNEL_TRUNCATED 0x10
#define KPROF_SAMPLE_USER_TRUNCATED   0x20

typedef struct _KPROF_SAMPLE
{
    KPROF_RECORD Header;
    UCHAR Cpu;
    /* IRQL of the interrupted code */
    UCHAR Irql;
    UCHAR Flags;
    UCHAR Reserved;
    USHORT KernelFrames;
    USHORT UserFrames;
    ULONG ProcessId;
    ULONG ThreadId;
    ULONG Reserved2;
    /* Interrupt time, 100 ns units */
    ULONGLONG Time;
    CHAR ImageName[16];
    /* Kernel frames, innermost first, then user frames, innermost first.
     * The first of each is the interrupted program counter, the others
     * return addresses. */
    ULONGLONG Frames[ANYSIZE_ARRAY];
} KPROF_SAMPLE, *PKPROF_SAMPLE;

/* An image (driver or user mode module) that is or was mapped */
typedef struct _KPROF_IMAGE
{
    KPROF_RECORD Header;
    /* 0 for kernel mode images */
    ULONG ProcessId;
    ULONGLONG Base;
    ULONGLONG Size;
    ULONGLONG Time;
    USHORT NameLength;          /* in bytes */
    USHORT Reserved[3];
    WCHAR Name[ANYSIZE_ARRAY];
} KPROF_IMAGE, *PKPROF_IMAGE;

/* kprof.exe sample files: this header, then the records as read */
#define KPROF_FILE_MAGIC        0x5346524B /* 'KRFS' */

typedef struct _KPROF_FILE_HEADER
{
    ULONG Magic;
    ULONG Version;
    ULONG Interval;             /* 100 ns units */
    ULONG Processors;
    ULONGLONG StartTime;        /* interrupt time */
    ULONGLONG Reserved;
} KPROF_FILE_HEADER, *PKPROF_FILE_HEADER;
