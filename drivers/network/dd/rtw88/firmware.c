/*
 * PROJECT:     ReactOS Realtek RTL8821CU Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Read the rtw88 firmware image from disk
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Linux gets rtw88/rtw8821c_fw.bin through request_firmware(); this driver
 * reads the same file, shipped from firmware/ next to this source (see the
 * README there for its provenance and licence), from
 * \SystemRoot\System32\drivers\.  Done once, at initialisation, at
 * PASSIVE_LEVEL; the image stays in memory for the adapter's lifetime
 * because rtw88 downloads it twice -- once to read the efuse, once to run.
 */

#include "rtw88.h"

#define NDEBUG
#include <debug.h>

#define RTW88_FW_PATH       L"\\SystemRoot\\System32\\drivers\\rtw8821c_fw.bin"
#define RTW88_FW_MAX_SIZE   (512 * 1024)
/* rtw_fw_hdr is 64 bytes; anything shorter cannot be an image. */
#define RTW88_FW_MIN_SIZE   64

NDIS_STATUS
RTW88LoadFirmware(_In_ PRTW88_ADAPTER Adapter)
{
    UNICODE_STRING Path = RTL_CONSTANT_STRING(RTW88_FW_PATH);
    OBJECT_ATTRIBUTES Attributes;
    FILE_STANDARD_INFORMATION Info;
    IO_STATUS_BLOCK Iosb;
    HANDLE File;
    NTSTATUS Status;
    PVOID Image;
    ULONG Length;

    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);

    InitializeObjectAttributes(&Attributes, &Path,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateFile(&File, GENERIC_READ | SYNCHRONIZE, &Attributes, &Iosb,
                          NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                          NULL, 0);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("rtw88: firmware %wZ not found: 0x%08lx\n", &Path, Status);
        return NDIS_STATUS_FILE_NOT_FOUND;
    }

    Status = ZwQueryInformationFile(File, &Iosb, &Info, sizeof(Info),
                                    FileStandardInformation);
    if (!NT_SUCCESS(Status) || Info.EndOfFile.HighPart != 0 ||
        Info.EndOfFile.LowPart < RTW88_FW_MIN_SIZE ||
        Info.EndOfFile.LowPart > RTW88_FW_MAX_SIZE)
    {
        DPRINT1("rtw88: firmware has an implausible size (0x%08lx, %lu bytes)\n",
                Status, Info.EndOfFile.LowPart);
        ZwClose(File);
        return NDIS_STATUS_FILE_NOT_FOUND;
    }
    Length = Info.EndOfFile.LowPart;

    /* Nonpaged: the hardware layer copies from it while holding a mutex. */
    Image = ExAllocatePoolWithTag(NonPagedPool, Length, RTW88_TAG);
    if (Image == NULL)
    {
        ZwClose(File);
        return NDIS_STATUS_RESOURCES;
    }

    Status = ZwReadFile(File, NULL, NULL, NULL, &Iosb, Image, Length, NULL, NULL);
    ZwClose(File);
    if (!NT_SUCCESS(Status) || Iosb.Information != Length)
    {
        DPRINT1("rtw88: firmware read failed: 0x%08lx (%Iu of %lu bytes)\n",
                Status, Iosb.Information, Length);
        ExFreePoolWithTag(Image, RTW88_TAG);
        return NDIS_STATUS_FILE_NOT_FOUND;
    }

    Adapter->Firmware = Image;
    Adapter->FirmwareLength = Length;
    DPRINT1("rtw88: firmware %wZ loaded, %lu bytes\n", &Path, Length);
    return NDIS_STATUS_SUCCESS;
}

VOID
RTW88FreeFirmware(_In_ PRTW88_ADAPTER Adapter)
{
    if (Adapter->Firmware != NULL)
        ExFreePoolWithTag(Adapter->Firmware, RTW88_TAG);
    Adapter->Firmware = NULL;
    Adapter->FirmwareLength = 0;
}
