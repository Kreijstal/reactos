/* ReactOS private mouse port interface. Shared by i8042prt, mouclass and main.cpl. */
#pragma once

#define IOCTL_MOUSE_QUERY_TOUCHPAD \
    CTL_CODE(FILE_DEVICE_MOUSE, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MOUSE_RELOAD_TOUCHPAD \
    CTL_CODE(FILE_DEVICE_MOUSE, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* A single DWORD so changes to the enabled methods and speed are atomic. */
#define TOUCHPAD_PARAMETERS L"i8042prt\\Parameters"
#define TOUCHPAD_SCROLL_VALUE L"TouchpadScroll"
#define TOUCHPAD_TWO_FINGER  0x01
#define TOUCHPAD_RIGHT_EDGE  0x02
#define TOUCHPAD_NATURAL     0x04
#define TOUCHPAD_INERTIA     0x08
#define TOUCHPAD_SPEED_SHIFT 8
#define TOUCHPAD_SPEED_MIN   1
#define TOUCHPAD_SPEED_DEFAULT 5
#define TOUCHPAD_SPEED_MAX   9
#define TOUCHPAD_DEFAULT (TOUCHPAD_TWO_FINGER | (TOUCHPAD_SPEED_DEFAULT << TOUCHPAD_SPEED_SHIFT))

typedef struct _TOUCHPAD_INFO
{
    ULONG Options;
    ULONG HardwareVersion;
    ULONG FirmwareVersion;
    ULONG EdgeStart;
    ULONG TwoFingerReports;
    ULONG WheelReports;
} TOUCHPAD_INFO, *PTOUCHPAD_INFO;
