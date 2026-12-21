/*
 * PROJECT:     LiberNT Bluetooth stack
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Private radio interface behind BluetoothSetLocalServiceInfo
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#pragma once

#define IOCTL_BTHMINI_SET_LOCAL_SERVICE CTL_CODE(FILE_DEVICE_BLUETOOTH, 0xb0, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BTHMINI_GET_RFCOMM_PORT CTL_CODE(FILE_DEVICE_BLUETOOTH, 0xb1, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

/* Paired Classic device + SDP service class in, local COM number (ULONG) out. */
typedef struct _BTHMINI_RFCOMM_SERVICE
{
    ULONGLONG Address;
    USHORT ServiceClass;
} BTHMINI_RFCOMM_SERVICE, *PBTHMINI_RFCOMM_SERVICE;

#define IOCTL_BTHMINI_SET_MEDIA CTL_CODE(FILE_DEVICE_BLUETOOTH, 0xb2, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define BTH_MEDIA_CALLBACK L"\\Callback\\BthMediaMetadata"

/* AVRCP player status and UTF-8 title, artist and album for one sink.
 * The strings and attribute headers fit in one AVCTP message. */
typedef struct _BTHMINI_MEDIA
{
    ULONGLONG Address;
    UCHAR State;
    UCHAR Length[3];
    UCHAR Text[3][96];
} BTHMINI_MEDIA, *PBTHMINI_MEDIA;

#define IOCTL_BTHMINI_SET_PAN CTL_CODE(FILE_DEVICE_BLUETOOTH, 0xb3, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define BTH_PAN_CALLBACK L"\\Callback\\BthPanConnection"

typedef struct _BTHMINI_PAN
{
    ULONGLONG Address;
    BOOLEAN Connect;
} BTHMINI_PAN, *PBTHMINI_PAN;

#define BTHMINI_LOCAL_SERVICE_NAME_SIZE 256
#define BTHMINI_MAX_LOCAL_SERVICES      100

/* The radio handle that starts a VDP source owns it until stop or cleanup.
 * The video payload is one H.263 baseline picture without RTP headers. */
#define IOCTL_BTHMINI_VIDEO CTL_CODE(FILE_DEVICE_BLUETOOTH, 0xb4, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define BTH_VIDEO_START 1
#define BTH_VIDEO_STATUS 2
#define BTH_VIDEO_FRAME 3
#define BTH_VIDEO_STOP 4
#define BTH_VIDEO_MAX_FRAME 1600
typedef struct _BTHMINI_VIDEO_REQUEST
{
    ULONGLONG Address;
    ULONG Operation;
    ULONG Clock90k;
    UCHAR Picture[1];
} BTHMINI_VIDEO_REQUEST, *PBTHMINI_VIDEO_REQUEST;

typedef struct _BTHMINI_LOCAL_SERVICE
{
    GUID ServiceClass;
    ULONG Instance;
    ULONG Enabled;
    ULONGLONG Address;
    WCHAR Name[BTHMINI_LOCAL_SERVICE_NAME_SIZE];
    WCHAR DeviceString[BTHMINI_LOCAL_SERVICE_NAME_SIZE];
} BTHMINI_LOCAL_SERVICE, *PBTHMINI_LOCAL_SERVICE;
