/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Read the rtl8723be firmware images from disk
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Linux gets rtlwifi/rtl8723befw_36.bin (falling back to
 * rtlwifi/rtl8723befw.bin) through request_firmware(); this driver reads
 * the same files, shipped from firmware/ next to this source (see the
 * README there for their provenance and licence), from
 * \SystemRoot\System32\drivers\, once, at initialisation, at
 * PASSIVE_LEVEL, and hands both to the hardware layer, whose
 * request_firmware() answers rtl8723be_init_sw_vars() from them.  The
 * images can go once probe has copied the one it took.
 */

#include "rtl8723be.h"

#define NDEBUG
#include <debug.h>

#define RTL8723BE_FW_PATH       L"\\SystemRoot\\System32\\drivers\\rtl8723befw_36.bin"
#define RTL8723BE_ALT_FW_PATH   L"\\SystemRoot\\System32\\drivers\\rtl8723befw.bin"
/* rtl8723be_init_sw_vars() allocates 0x8000 bytes for the image. */
#define RTL8723BE_FW_MAX_SIZE   0x8000
/* rtlwifi_firmware_header is 32 bytes; anything shorter cannot be an image. */
#define RTL8723BE_FW_MIN_SIZE   64

static NDIS_STATUS
RTL8723BEReadFile(_In_ PCWSTR Name, _Out_ PVOID *ImageOut, _Out_ PULONG LengthOut)
{
    UNICODE_STRING Path;
    OBJECT_ATTRIBUTES Attributes;
    FILE_STANDARD_INFORMATION Info;
    IO_STATUS_BLOCK Iosb;
    HANDLE File;
    NTSTATUS Status;
    PVOID Image;
    ULONG Length;

    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    *ImageOut = NULL;
    *LengthOut = 0;
    RtlInitUnicodeString(&Path, Name);

    InitializeObjectAttributes(&Attributes, &Path,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateFile(&File, GENERIC_READ | SYNCHRONIZE, &Attributes, &Iosb,
                          NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                          NULL, 0);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RTL8723BE: firmware %wZ not found: 0x%08lx\n", &Path, Status);
        return NDIS_STATUS_FILE_NOT_FOUND;
    }

    Status = ZwQueryInformationFile(File, &Iosb, &Info, sizeof(Info),
                                    FileStandardInformation);
    if (!NT_SUCCESS(Status) || Info.EndOfFile.HighPart != 0 ||
        Info.EndOfFile.LowPart < RTL8723BE_FW_MIN_SIZE ||
        Info.EndOfFile.LowPart > RTL8723BE_FW_MAX_SIZE)
    {
        DPRINT1("RTL8723BE: firmware has an implausible size (0x%08lx, %lu bytes)\n",
                Status, Info.EndOfFile.LowPart);
        ZwClose(File);
        return NDIS_STATUS_FILE_NOT_FOUND;
    }
    Length = Info.EndOfFile.LowPart;

    /* Nonpaged: the hardware layer copies from it with a spin lock held. */
    Image = ExAllocatePoolWithTag(NonPagedPool, Length, RTL8723BE_TAG);
    if (Image == NULL)
    {
        ZwClose(File);
        return NDIS_STATUS_RESOURCES;
    }

    Status = ZwReadFile(File, NULL, NULL, NULL, &Iosb, Image, Length, NULL, NULL);
    ZwClose(File);
    if (!NT_SUCCESS(Status) || Iosb.Information != Length)
    {
        DPRINT1("RTL8723BE: firmware read failed: 0x%08lx (%Iu of %lu bytes)\n",
                Status, Iosb.Information, Length);
        ExFreePoolWithTag(Image, RTL8723BE_TAG);
        return NDIS_STATUS_FILE_NOT_FOUND;
    }

    *ImageOut = Image;
    *LengthOut = Length;
    DPRINT1("RTL8723BE: firmware file %wZ read, %lu bytes\n", &Path, Length);
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS
RTL8723BELoadFirmware(_In_ PRTL8723BE_ADAPTER Adapter)
{
    NDIS_STATUS Status, AltStatus;

    Status = RTL8723BEReadFile(RTL8723BE_FW_PATH, &Adapter->Firmware,
                               &Adapter->FirmwareLength);
    AltStatus = RTL8723BEReadFile(RTL8723BE_ALT_FW_PATH, &Adapter->AltFirmware,
                                  &Adapter->AltFirmwareLength);
    if (Status != NDIS_STATUS_SUCCESS && AltStatus != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("RTL8723BE: neither rtl8723befw_36.bin nor rtl8723befw.bin "
                "is in System32\\drivers: the chip cannot run without firmware\n");
        return NDIS_STATUS_FILE_NOT_FOUND;
    }
    return NDIS_STATUS_SUCCESS;
}

VOID
RTL8723BEFreeFirmware(_In_ PRTL8723BE_ADAPTER Adapter)
{
    if (Adapter->Firmware != NULL)
        ExFreePoolWithTag(Adapter->Firmware, RTL8723BE_TAG);
    Adapter->Firmware = NULL;
    Adapter->FirmwareLength = 0;
    if (Adapter->AltFirmware != NULL)
        ExFreePoolWithTag(Adapter->AltFirmware, RTL8723BE_TAG);
    Adapter->AltFirmware = NULL;
    Adapter->AltFirmwareLength = 0;
}
