/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Kernel streaming test declarations
 * COPYRIGHT:   Copyright 2026 The ReactOS Project
 */

#pragma once

#define IOCTL_TEST_DEVICE_HEADER 1
#define IOCTL_TEST_CANCELABLE_QUEUE 2
#define IOCTL_TEST_PIN_CLOSE 3
#define IOCTL_TEST_PIN_REMOVAL 4
#define IOCTL_TEST_PIN_NO_DISPATCH 5
#define IOCTL_TEST_PIN_CREATE 6
#define IOCTL_TEST_PIN_OBJECTS 7
#define IOCTL_TEST_PROPERTY_SIZE 8
#define IOCTL_TEST_REQUEST_DEVICE 9     /* creates the device, or deletes it */
#define IOCTL_TEST_FILTER_DEVICE 10     /* the same with the AVStream device */
#define IOCTL_TEST_STREAM_POINTERS 11

/* For the request device: what the owner of its clock does */
#define IOCTL_KSTEST_SET_CLOCK CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_ANY_ACCESS)
typedef struct
{
    LONGLONG Time;                      /* -1: only the state */
    ULONG State;
    ULONG Reserved;
} KSTEST_CLOCK;

/* For the request device: signals the events with this id, of all sets or only the test set */
#define IOCTL_KSTEST_GENERATE CTL_CODE(FILE_DEVICE_UNKNOWN, 0x901, METHOD_BUFFERED, FILE_ANY_ACCESS)
typedef struct
{
    ULONG Id;
    ULONG TestSetOnly;
} KSTEST_GENERATE;
#define KSTEST_EVENT_REMOVE 1           /* has a remove handler, which counts in the value */

#define KSTEST_REQUEST_DEVICE L"\\Device\\KmtestKsRequest"
#define KSTEST_PDO L"\\Device\\KmtestKsPdo"
#define KSTEST_FILTER KSTEST_PDO L"\\{5E0C5A3D-1C62-4B0F-9E57-8A3F7D2B6C11}"

#define STATIC_KSTEST_SET \
    0x2f0c8a10, 0x5d6b, 0x4c0e, { 0x9a, 0x11, 0x3d, 0x52, 0x60, 0x7e, 0x01, 0x01 }
#define STATIC_KSTEST_OTHER_SET \
    0x2f0c8a10, 0x5d6b, 0x4c0e, { 0x9a, 0x11, 0x3d, 0x52, 0x60, 0x7e, 0x01, 0x02 }

#define KSTEST_PROPERTY_VALUE 0
#define KSTEST_METHOD_READ 0
#define KSTEST_METHOD_WRITE 1
#define KSTEST_METHOD_MODIFY 2
#define KSTEST_METHOD_SOURCE 3
#define KSTEST_METHOD_SIZE 4            /* reports more bytes than the buffer has */
#define KSTEST_SAMPLE_SIZE 7            /* the data range that intersects */
