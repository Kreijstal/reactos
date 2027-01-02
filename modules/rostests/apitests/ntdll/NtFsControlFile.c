/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for the buffers of NtFsControlFile on every file system
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <winioctl.h>

/* What our <winioctl.h> does not have */
#ifndef FSCTL_QUERY_ALLOCATED_RANGES
#define FSCTL_GET_OBJECT_ID             CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 39, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define FSCTL_CREATE_OR_GET_OBJECT_ID   CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 48, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define FSCTL_SET_ZERO_DATA             CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 50, METHOD_BUFFERED, FILE_WRITE_DATA)
#define FSCTL_QUERY_ALLOCATED_RANGES    CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 51, METHOD_NEITHER, FILE_READ_DATA)
#endif

#ifndef FSCTL_IS_VOLUME_MOUNTED
#define FSCTL_IS_VOLUME_MOUNTED         CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 10, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

/* FILE_ALLOCATED_RANGE_BUFFER */
typedef struct
{
    LARGE_INTEGER FileOffset;
    LARGE_INTEGER Length;
} RANGE;

/* FILE_ZERO_DATA_INFORMATION */
typedef struct
{
    LARGE_INTEGER FileOffset;
    LARGE_INTEGER BeyondFinalZero;
} ZERO_DATA;

#define FILE_LENGTH    (1024 * 1024)

static NTSTATUS Control(HANDLE File, ULONG Code, PVOID In, ULONG InLength, PVOID Out, ULONG OutLength, PULONG_PTR Info)
{
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    HANDLE Event = CreateEventW(NULL, TRUE, FALSE, NULL);

    Io.Status = STATUS_PENDING;
    Io.Information = 0;
    Status = NtFsControlFile(File, Event, NULL, NULL, &Io, Code, In, InLength, Out, OutLength);
    if (Status == STATUS_PENDING)
    {
        WaitForSingleObject(Event, INFINITE);
        Status = Io.Status;
    }
    CloseHandle(Event);
    if (Info)
        *Info = Io.Information;
    return Status;
}

static BOOL IsUnsupported(NTSTATUS Status)
{
    return Status == STATUS_INVALID_DEVICE_REQUEST || Status == STATUS_NOT_IMPLEMENTED ||
           Status == STATUS_NOT_SUPPORTED;
}

/* FAT has its own status for it, on Windows too */
static BOOL IsBadAddress(NTSTATUS Status)
{
    return Status == STATUS_ACCESS_VIOLATION || Status == STATUS_INVALID_USER_BUFFER;
}

static VOID TestObjectId(PCSTR Fs, HANDLE File)
{
    BYTE First[64], Second[64];
    ULONG_PTR Info;
    NTSTATUS Status;

    Status = Control(File, FSCTL_CREATE_OR_GET_OBJECT_ID, NULL, 0, First, sizeof(First), &Info);
    if (!NT_SUCCESS(Status))
        return;
    ok(Info == sizeof(First), "%s: %lu bytes\n", Fs, (ULONG)Info);
    memset(Second, 0xCC, sizeof(Second));
    Status = Control(File, FSCTL_GET_OBJECT_ID, NULL, 0, Second, sizeof(Second), &Info);
    ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Fs, Status);
    ok(Info == sizeof(Second), "%s: %lu bytes\n", Fs, (ULONG)Info);
    ok(!memcmp(First, Second, sizeof(First)), "%s: two IDs for a file\n", Fs);

    if (!_strnicmp(Fs, "btrfs", 5))
    {
        static const BYTE Zero[48];
        BY_HANDLE_FILE_INFORMATION File1;

        ok(GetFileInformationByHandle(File, &File1), "%s: error %lu\n", Fs, GetLastError());
        ok(*(PULONG)Second == File1.nFileIndexLow, "%s: ID 0x%lx of file 0x%lx\n", Fs, *(PULONG)Second, File1.nFileIndexLow);
        ok(!memcmp(Second + 16, Zero, sizeof(Zero)), "%s: garbage behind the ID\n", Fs);
    }
}

static VOID TestRanges(PCSTR Fs, HANDLE File)
{
    RANGE In, Out[8];
    ULONG_PTR Info;
    NTSTATUS Status;
    ULONG i;
    LONGLONG End;

    In.FileOffset.QuadPart = 0;
    In.Length.QuadPart = MAXLONGLONG;
    Status = Control(File, FSCTL_QUERY_ALLOCATED_RANGES, &In, sizeof(In), Out, sizeof(Out), &Info);
    if (IsUnsupported(Status))
        return;
    ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Fs, Status);
    ok(Info == sizeof(Out[0]), "%s: %lu bytes\n", Fs, (ULONG)Info);
    ok(Out[0].FileOffset.QuadPart == 0 && Out[0].Length.QuadPart == FILE_LENGTH, "%s: %I64d + %I64d\n",
       Fs, Out[0].FileOffset.QuadPart, Out[0].Length.QuadPart);

    /* Only the part that was asked for */
    In.FileOffset.QuadPart = 65536;
    In.Length.QuadPart = 131072;
    Status = Control(File, FSCTL_QUERY_ALLOCATED_RANGES, &In, sizeof(In), Out, sizeof(Out), &Info);
    ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Fs, Status);
    ok(Info == sizeof(Out[0]) && Out[0].FileOffset.QuadPart == 65536 && Out[0].Length.QuadPart == 131072,
       "%s: %lu bytes, %I64d + %I64d\n", Fs, (ULONG)Info, Out[0].FileOffset.QuadPart, Out[0].Length.QuadPart);
    In.FileOffset.QuadPart = FILE_LENGTH;
    Status = Control(File, FSCTL_QUERY_ALLOCATED_RANGES, &In, sizeof(In), Out, sizeof(Out), &Info);
    ok(Status == STATUS_SUCCESS && Info == 0, "%s: behind the end: 0x%lx, %lu bytes\n", Fs, Status, (ULONG)Info);
    In.FileOffset.QuadPart = 0;
    Status = Control(File, FSCTL_QUERY_ALLOCATED_RANGES, &In, sizeof(In), Out, sizeof(Out[0]) - 1, &Info);
    ok(Status == STATUS_BUFFER_TOO_SMALL, "%s: 0x%lx\n", Fs, Status);
    In.Length.QuadPart = -1;
    Status = Control(File, FSCTL_QUERY_ALLOCATED_RANGES, &In, sizeof(In), Out, sizeof(Out), &Info);
    ok(Status == STATUS_INVALID_PARAMETER, "%s: 0x%lx\n", Fs, Status);
    Status = Control(File, FSCTL_QUERY_ALLOCATED_RANGES, &In, sizeof(In) - 1, Out, sizeof(Out), &Info);
    ok(Status == STATUS_INVALID_PARAMETER, "%s: 0x%lx\n", Fs, Status);

    /* Holes */
    Status = Control(File, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, NULL);
    if (!NT_SUCCESS(Status))
        return;
    {
        ZERO_DATA Zero;

        for (i = 0; i < 3; i++)
        {
            Zero.FileOffset.QuadPart = 65536 + i * 262144;
            Zero.BeyondFinalZero.QuadPart = Zero.FileOffset.QuadPart + 131072;
            Status = Control(File, FSCTL_SET_ZERO_DATA, &Zero, sizeof(Zero), NULL, 0, NULL);
            ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Fs, Status);
        }
    }
    In.FileOffset.QuadPart = 0;
    In.Length.QuadPart = MAXLONGLONG;
    Status = Control(File, FSCTL_QUERY_ALLOCATED_RANGES, &In, sizeof(In), Out, sizeof(Out), &Info);
    ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Fs, Status);
    ok(Info == 4 * sizeof(Out[0]), "%s: %lu bytes\n", Fs, (ULONG)Info);
    for (i = 0, End = 0; i < Info / sizeof(Out[0]); i++)
    {
        ok(Out[i].FileOffset.QuadPart == (i ? i * 262144 - 65536 : 0), "%s: %lu: %I64d\n", Fs, i, Out[i].FileOffset.QuadPart);
        End = Out[i].FileOffset.QuadPart + Out[i].Length.QuadPart;
    }
    ok(End == FILE_LENGTH, "%s: end %I64d\n", Fs, End);
    Status = Control(File, FSCTL_QUERY_ALLOCATED_RANGES, &In, sizeof(In), Out, 2 * sizeof(Out[0]), &Info);
    ok(Status == STATUS_BUFFER_OVERFLOW, "%s: 0x%lx\n", Fs, Status);
    ok(Info == 2 * sizeof(Out[0]), "%s: %lu bytes\n", Fs, (ULONG)Info);
}

static VOID TestAddresses(PCSTR Fs, HANDLE File)
{
    static const struct { ULONG Code; PCSTR Name; } Codes[] =
    {
        { FSCTL_GET_RETRIEVAL_POINTERS, "retrieval pointers" },
        { FSCTL_QUERY_ALLOCATED_RANGES, "ranges" },
    };
    PVOID Bad[3];
    RANGE In = { { { 0 } } }, Out[16];
    NTSTATUS Status;
    ULONG i, j;

    In.Length.QuadPart = FILE_LENGTH;
    Bad[0] = VirtualAlloc(NULL, 4096, MEM_RESERVE, PAGE_NOACCESS);
    Bad[1] = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY);
    Bad[2] = (PVOID)((ULONG_PTR)-1 & ~(ULONG_PTR)0xFFFF); /* in the kernel */

    for (i = 0; i < _countof(Codes); i++)
    {
        /* STARTING_VCN_INPUT_BUFFER is the first field of the other one */
        Status = Control(File, Codes[i].Code, &In, sizeof(In), Out, sizeof(Out), NULL);
        if (!NT_SUCCESS(Status))
        {
            trace("%s: no %s: 0x%lx\n", Fs, Codes[i].Name, Status);
            continue;
        }
        for (j = 0; j < _countof(Bad); j++)
        {
            trace("%s: %s %p\n", Fs, Codes[i].Name, Bad[j]);
            if (j != 1)
            {
                Status = Control(File, Codes[i].Code, Bad[j], sizeof(In), Out, sizeof(Out), NULL);
                ok(IsBadAddress(Status), "%s: %s from %p: 0x%lx\n", Fs, Codes[i].Name, Bad[j], Status);
            }
            Status = Control(File, Codes[i].Code, &In, sizeof(In), Bad[j], sizeof(Out), NULL);
            ok(IsBadAddress(Status), "%s: %s to %p: 0x%lx\n", Fs, Codes[i].Name, Bad[j], Status);
        }
    }
    VirtualFree(Bad[0], 0, MEM_RELEASE);
    VirtualFree(Bad[1], 0, MEM_RELEASE);
}

/* Requests about a file must not stop the system when they go to something else */
static VOID TestNoFile(PCSTR Fs, HANDLE Handle)
{
    static const ULONG Codes[] =
    {
        FSCTL_GET_COMPRESSION, FSCTL_GET_RETRIEVAL_POINTERS, FSCTL_QUERY_ALLOCATED_RANGES, FSCTL_GET_OBJECT_ID,
        FSCTL_CREATE_OR_GET_OBJECT_ID, FSCTL_GET_REPARSE_POINT, FSCTL_SET_SPARSE,
        CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 159, METHOD_BUFFERED, FILE_ANY_ACCESS), /* FSCTL_GET_INTEGRITY_INFORMATION */
        CTL_CODE(FILE_DEVICE_UNKNOWN, 0x829, METHOD_OUT_DIRECT, FILE_ANY_ACCESS), /* FSCTL_BTRFS_GET_FILE_IDS */
        CTL_CODE(FILE_DEVICE_UNKNOWN, 0x82c, METHOD_OUT_DIRECT, FILE_ANY_ACCESS), /* FSCTL_BTRFS_GET_INODE_INFO */
        CTL_CODE(FILE_DEVICE_UNKNOWN, 0x842, METHOD_BUFFERED, FILE_ANY_ACCESS),   /* FSCTL_BTRFS_GET_XATTRS */
    };
    LONGLONG In[2] = { 0, 4096 };
    static BYTE Out[4096];
    NTSTATUS Status;
    ULONG i;

    for (i = 0; i < _countof(Codes); i++)
    {
        trace("%s: 0x%lx\n", Fs, Codes[i]);
        Status = Control(Handle, Codes[i], In, sizeof(In), Out, sizeof(Out), NULL);
        ok(!NT_SUCCESS(Status), "%s: 0x%lx: 0x%lx\n", Fs, Codes[i], Status);
    }
}

static VOID TestVolume(PCSTR Root)
{
    CHAR Path[MAX_PATH], Volume[] = "\\\\.\\?:", Name[32] = "", Fs[64];
    DWORD Flags, Written;
    PVOID Data;
    HANDLE File;

    if (!GetVolumeInformationA(Root, NULL, 0, NULL, NULL, &Flags, Name, sizeof(Name)) || (Flags & FILE_READ_ONLY_VOLUME))
        return;
    sprintf(Fs, "%s on %s", Name, Root);
    sprintf(Path, "%sfsctl.tmp", Root);
    File = CreateFileA(Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (File == INVALID_HANDLE_VALUE)
        return;
    trace("Testing %s\n", Fs);
    Data = HeapAlloc(GetProcessHeap(), 0, FILE_LENGTH);
    memset(Data, 'x', FILE_LENGTH);
    ok(WriteFile(File, Data, FILE_LENGTH, &Written, NULL), "%s: error %lu\n", Fs, GetLastError());
    HeapFree(GetProcessHeap(), 0, Data);
    FlushFileBuffers(File);

    TestObjectId(Fs, File);
    TestRanges(Fs, File);
    TestAddresses(Fs, File);
    CloseHandle(File);

    Volume[4] = Root[0];
    File = CreateFileA(Volume, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (File != INVALID_HANDLE_VALUE)
    {
        TestNoFile(Volume, File);
        CloseHandle(File);
    }
}

START_TEST(NtFsControlFile)
{
    DWORD Drives = GetLogicalDrives();
    CHAR Root[] = "A:\\";
    HANDLE Device;
    UINT Type;

    for (; Root[0] <= 'Z'; Root[0]++)
    {
        if (!(Drives & (1 << (Root[0] - 'A'))))
            continue;
        Type = GetDriveTypeA(Root);
        if (Type == DRIVE_FIXED || Type == DRIVE_RAMDISK || (Type == DRIVE_REMOVABLE && Root[0] > 'B'))
            TestVolume(Root);
    }

    Device = CreateFileA("\\\\.\\Btrfs", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (Device != INVALID_HANDLE_VALUE)
    {
        TestNoFile("The btrfs driver", Device);
        ok(!NT_SUCCESS(Control(Device, FSCTL_IS_VOLUME_MOUNTED, NULL, 0, NULL, 0, NULL)), "The driver is no volume\n");
        ok(!NT_SUCCESS(Control(Device, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, NULL)), "The driver is no volume\n");
        ok(!NT_SUCCESS(Control(Device, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, NULL)), "The driver is no volume\n");
        CloseHandle(Device);
    }
}
