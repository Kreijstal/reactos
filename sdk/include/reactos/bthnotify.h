/* SPDX-License-Identifier: MIT
 * Private buffered protocol for the WINEBTHAUTH pairing PDO.
 * Both endpoints use a fixed-width event value for WoW64 callers.
 */
#pragma once

#define IOCTL_BTH_AUTH_EVENT CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x8c1, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_BTH_AUTH_NEXT  CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x8c2, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define BTH_AUTH_MAX_DATA 512

typedef struct _BTH_AUTH_EVENT
{
    GUID EventGuid;
    ULONG DataSize;
    UCHAR Data[BTH_AUTH_MAX_DATA];
} BTH_AUTH_EVENT;
