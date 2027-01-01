/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the requests of \Device\KsecDD
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <drivers/ksecdd/ksecioctl.h>

START_TEST(KsecDevice)
{
    /* Requests that do not exist, one for each way to pass the buffers */
    static const ULONG Codes[] =
    {
        CTL_CODE(FILE_DEVICE_KSEC, 0x7F0, METHOD_BUFFERED, FILE_ANY_ACCESS),
        CTL_CODE(FILE_DEVICE_KSEC, 0x7F0, METHOD_IN_DIRECT, FILE_ANY_ACCESS),
        CTL_CODE(FILE_DEVICE_KSEC, 0x7F0, METHOD_OUT_DIRECT, FILE_ANY_ACCESS),
        CTL_CODE(FILE_DEVICE_KSEC, 0x7F0, METHOD_NEITHER, FILE_ANY_ACCESS)
    };
    UNICODE_STRING DeviceName = RTL_CONSTANT_STRING(L"\\Device\\KsecDD");
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    UCHAR Buffer[64], Original[64];
    HANDLE Device;
    NTSTATUS Status;
    ULONG i;

    InitializeObjectAttributes(&ObjectAttributes, &DeviceName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(&Device, FILE_READ_DATA | SYNCHRONIZE, &ObjectAttributes, &IoStatus,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_SYNCHRONOUS_IO_NONALERT);
    ok(NT_SUCCESS(Status), "Open failed: 0x%lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;

    for (i = 0; i < RTL_NUMBER_OF(Codes); i++)
    {
        Status = NtDeviceIoControlFile(Device, NULL, NULL, NULL, &IoStatus, Codes[i], NULL, 0, NULL, 0);
        ok(!NT_SUCCESS(Status), "Request 0x%lx: 0x%lx\n", Codes[i], Status);
        RtlFillMemory(Buffer, sizeof(Buffer), 0x55);
        Status = NtDeviceIoControlFile(Device, NULL, NULL, NULL, &IoStatus, Codes[i],
                                       Buffer, 8, Buffer, sizeof(Buffer));
        ok(!NT_SUCCESS(Status), "Request 0x%lx: 0x%lx\n", Codes[i], Status);
    }

    /* The requests that do exist still work */
    for (i = 0; i < sizeof(Original); i++)
        Original[i] = (UCHAR)i;
    RtlCopyMemory(Buffer, Original, sizeof(Buffer));
    Status = NtDeviceIoControlFile(Device, NULL, NULL, NULL, &IoStatus, IOCTL_KSEC_ENCRYPT_SAME_PROCESS,
                                   Buffer, sizeof(Buffer), Buffer, sizeof(Buffer));
    ok(Status == STATUS_SUCCESS, "Encryption: 0x%lx\n", Status);
    ok(RtlCompareMemory(Buffer, Original, sizeof(Buffer)) != sizeof(Buffer), "Nothing was encrypted\n");
    Status = NtDeviceIoControlFile(Device, NULL, NULL, NULL, &IoStatus, IOCTL_KSEC_DECRYPT_SAME_PROCESS,
                                   Buffer, sizeof(Buffer), Buffer, sizeof(Buffer));
    ok(Status == STATUS_SUCCESS, "Decryption: 0x%lx\n", Status);
    ok(RtlCompareMemory(Buffer, Original, sizeof(Buffer)) == sizeof(Buffer), "Wrong data\n");

    /* Only whole blocks of 8 bytes can be encrypted */
    Status = NtDeviceIoControlFile(Device, NULL, NULL, NULL, &IoStatus, IOCTL_KSEC_ENCRYPT_SAME_PROCESS,
                                   Buffer, 7, Buffer, 7);
    ok(Status == STATUS_INVALID_PARAMETER, "7 bytes: 0x%lx\n", Status);

    NtClose(Device);
}
