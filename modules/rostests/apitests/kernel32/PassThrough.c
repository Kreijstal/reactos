/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the SCSI and ATA pass-through requests, buffered and direct
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 *
 * The structures of these requests hold a pointer or a pointer-sized offset, so
 * a 32-bit program on 64-bit Windows sends others: run this in both widths.
 */

#include "precomp.h"

#include <winioctl.h>
#include <ntddscsi.h>
#include <strsafe.h>

#define DATA_SIZE 512
#define SHORT_SIZE 8

typedef struct
{
    SCSI_PASS_THROUGH Spt;
    UCHAR Sense[32];
    DECLSPEC_ALIGN(16) UCHAR Data[96];
} SPT_BUFFERED;

typedef struct
{
    SCSI_PASS_THROUGH_DIRECT Spt;
    UCHAR Sense[32];
} SPT_DIRECT;

typedef struct
{
    ATA_PASS_THROUGH_EX Apt;
    DECLSPEC_ALIGN(16) UCHAR Data[DATA_SIZE];
} APT_BUFFERED;

static
void
Test_Scsi(
    _In_ HANDLE Device,
    _In_ PCWSTR Name,
    _Out_ PUCHAR Buffer)
{
    SPT_BUFFERED Buffered;
    SPT_DIRECT Direct;
    DWORD Size, i;
    BOOL Ret;

    ZeroMemory(&Buffered, sizeof(Buffered));
    Buffered.Spt.Length = sizeof(Buffered.Spt);
    Buffered.Spt.CdbLength = 6;
    Buffered.Spt.SenseInfoLength = sizeof(Buffered.Sense);
    Buffered.Spt.DataIn = SCSI_IOCTL_DATA_IN;
    Buffered.Spt.DataTransferLength = sizeof(Buffered.Data);
    Buffered.Spt.TimeOutValue = 10;
    Buffered.Spt.DataBufferOffset = FIELD_OFFSET(SPT_BUFFERED, Data);
    Buffered.Spt.SenseInfoOffset = FIELD_OFFSET(SPT_BUFFERED, Sense);
    Buffered.Spt.Cdb[0] = 0x12; /* SCSIOP_INQUIRY */
    Buffered.Spt.Cdb[4] = sizeof(Buffered.Data);
    Ret = DeviceIoControl(Device, IOCTL_SCSI_PASS_THROUGH, &Buffered, sizeof(Buffered),
                          &Buffered, sizeof(Buffered), &Size, NULL);
    ok(Ret, "%ls: buffered INQUIRY failed with %lu\n", Name, GetLastError());
    if (!Ret)
        return;
    ok(Buffered.Spt.ScsiStatus == 0, "%ls: ScsiStatus 0x%x\n", Name, Buffered.Spt.ScsiStatus);
    ok(Buffered.Spt.DataTransferLength >= 36, "%ls: %lu bytes\n", Name, Buffered.Spt.DataTransferLength);
    ok(Buffered.Data[8] != 0, "%ls: no vendor\n", Name);

    FillMemory(Buffer, DATA_SIZE, 0xCC);
    ZeroMemory(&Direct, sizeof(Direct));
    Direct.Spt.Length = sizeof(Direct.Spt);
    Direct.Spt.CdbLength = 6;
    Direct.Spt.SenseInfoLength = sizeof(Direct.Sense);
    Direct.Spt.DataIn = SCSI_IOCTL_DATA_IN;
    Direct.Spt.DataTransferLength = sizeof(Buffered.Data);
    Direct.Spt.TimeOutValue = 10;
    Direct.Spt.DataBuffer = Buffer;
    Direct.Spt.SenseInfoOffset = FIELD_OFFSET(SPT_DIRECT, Sense);
    Direct.Spt.Cdb[0] = 0x12; /* SCSIOP_INQUIRY */
    Direct.Spt.Cdb[4] = sizeof(Buffered.Data);
    Ret = DeviceIoControl(Device, IOCTL_SCSI_PASS_THROUGH_DIRECT, &Direct, sizeof(Direct),
                          &Direct, sizeof(Direct), &Size, NULL);
    ok(Ret, "%ls: direct INQUIRY failed with %lu\n", Name, GetLastError());
    if (!Ret)
        return;
    ok(Direct.Spt.ScsiStatus == 0, "%ls: ScsiStatus 0x%x\n", Name, Direct.Spt.ScsiStatus);
    ok(Direct.Spt.DataBuffer == Buffer, "%ls: DataBuffer %p, expected %p\n", Name, Direct.Spt.DataBuffer, Buffer);
    ok(!memcmp(Buffer, Buffered.Data, 36), "%ls: other data than with the buffered request\n", Name);

    /* A short buffer gets the start of the data and nothing behind it is touched */
    FillMemory(Buffer, DATA_SIZE, 0xCC);
    Direct.Spt.DataTransferLength = SHORT_SIZE;
    Direct.Spt.SenseInfoLength = sizeof(Direct.Sense);
    Direct.Spt.Cdb[4] = SHORT_SIZE;
    Ret = DeviceIoControl(Device, IOCTL_SCSI_PASS_THROUGH_DIRECT, &Direct, sizeof(Direct),
                          &Direct, sizeof(Direct), &Size, NULL);
    ok(Ret, "%ls: short INQUIRY failed with %lu\n", Name, GetLastError());
    ok(Direct.Spt.DataTransferLength <= SHORT_SIZE, "%ls: %lu bytes\n", Name, Direct.Spt.DataTransferLength);
    if (Ret)
        ok(!memcmp(Buffer, Buffered.Data, SHORT_SIZE), "%ls: other data in the short buffer\n", Name);
    for (i = SHORT_SIZE; i < DATA_SIZE && Buffer[i] == 0xCC; i++);
    ok(i == DATA_SIZE, "%ls: byte %lu behind the buffer was overwritten\n", Name, i);
}

static
void
Test_Ata(
    _In_ HANDLE Device,
    _In_ PCWSTR Name,
    _In_ BOOL IsCdRom,
    _Out_ PUCHAR Buffer)
{
    /* IDENTIFY PACKET DEVICE and IDENTIFY DEVICE */
    const UCHAR Command = IsCdRom ? 0xA1 : 0xEC;
    static APT_BUFFERED Buffered;
    ATA_PASS_THROUGH_DIRECT Direct;
    DWORD Size, Error;
    BOOL Ret;

    ZeroMemory(&Buffered, sizeof(Buffered));
    Buffered.Apt.Length = sizeof(Buffered.Apt);
    Buffered.Apt.AtaFlags = ATA_FLAGS_DRDY_REQUIRED | ATA_FLAGS_DATA_IN;
    if (IsCdRom)
        Buffered.Apt.AtaFlags = ATA_FLAGS_DATA_IN;
    Buffered.Apt.DataTransferLength = DATA_SIZE;
    Buffered.Apt.TimeOutValue = 10;
    Buffered.Apt.DataBufferOffset = FIELD_OFFSET(APT_BUFFERED, Data);
    Buffered.Apt.CurrentTaskFile[6] = Command;
    Ret = DeviceIoControl(Device, IOCTL_ATA_PASS_THROUGH, &Buffered, sizeof(Buffered),
                          &Buffered, sizeof(Buffered), &Size, NULL);
    Error = GetLastError();
    if (!Ret && Error != ERROR_INVALID_PARAMETER)
    {
        skip("%ls: no ATA pass-through (%lu)\n", Name, Error);
        return;
    }
    ok(Ret, "%ls: buffered IDENTIFY failed with %lu\n", Name, Error);
    if (!Ret)
        return;
    ok(Buffered.Apt.DataTransferLength == DATA_SIZE, "%ls: %lu bytes\n", Name, Buffered.Apt.DataTransferLength);
    /* The model number starts at word 27 */
    ok(Buffered.Data[54] != 0, "%ls: no model number\n", Name);

    FillMemory(Buffer, DATA_SIZE, 0xCC);
    ZeroMemory(&Direct, sizeof(Direct));
    Direct.Length = sizeof(Direct);
    Direct.AtaFlags = Buffered.Apt.AtaFlags;
    Direct.DataTransferLength = DATA_SIZE;
    Direct.TimeOutValue = 10;
    Direct.DataBuffer = Buffer;
    Direct.CurrentTaskFile[6] = Command;
    Ret = DeviceIoControl(Device, IOCTL_ATA_PASS_THROUGH_DIRECT, &Direct, sizeof(Direct),
                          &Direct, sizeof(Direct), &Size, NULL);
    ok(Ret, "%ls: direct IDENTIFY failed with %lu\n", Name, GetLastError());
    if (Ret)
        ok(!memcmp(Buffer + 54, Buffered.Data + 54, 40), "%ls: other model than with the buffered request\n", Name);
}

START_TEST(PassThrough)
{
    static const PCWSTR Formats[] = { L"\\\\.\\PhysicalDrive%d", L"\\\\.\\CdRom%d" };
    int Format, Number, Found = 0;
    WCHAR Name[32];
    HANDLE Device;
    PUCHAR Buffer;

    /* Aligned for every adapter */
    Buffer = VirtualAlloc(NULL, DATA_SIZE, MEM_COMMIT, PAGE_READWRITE);
    ok(Buffer != NULL, "No memory\n");
    if (!Buffer)
        return;

    for (Format = 0; Format < _countof(Formats); Format++)
    {
        for (Number = 0; Number < 16; Number++)
        {
            StringCchPrintfW(Name, _countof(Name), Formats[Format], Number);
            Device = CreateFileW(Name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 NULL, OPEN_EXISTING, 0, NULL);
            if (Device == INVALID_HANDLE_VALUE)
                continue;
            Found++;
            Test_Scsi(Device, Name, Buffer);
            Test_Ata(Device, Name, Format == 1, Buffer);
            CloseHandle(Device);
        }
    }

    if (!Found)
        skip("No storage unit found\n");
    VirtualFree(Buffer, 0, MEM_RELEASE);
}
