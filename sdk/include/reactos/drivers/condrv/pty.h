/* SPDX-License-Identifier: GPL-2.0-or-later
 * Private ReactOS headless console rendezvous. No global session names.
 */
#pragma once

#define IOCTL_CONDRV_BIND_HOST CTL_CODE(FILE_DEVICE_UNKNOWN, 0x810, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_CONDRV_GET_HOST  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x811, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_CONDRV_HAS_REFERENCE CTL_CODE(FILE_DEVICE_UNKNOWN, 0x812, METHOD_BUFFERED, FILE_READ_ACCESS)

/* Private startup flag, set by conhost.exe before it allocates a headless console. */
#define PTY_HOST_STARTUP_FLAG 0x10000000u

/* Limit snapshot allocation and the size of one CSRSS transfer. */
#define PTY_MAX_CELLS   (4 * 1024 * 1024)
#define PTY_MAX_COLUMNS 8192

/* Wire format shared with Terminal's src/winconpty. The signal ID and
 * dimensions are 16-bit integers. The reparent payload is a packed UINT64. */
#define PTY_SIGNAL_SHOWHIDE 1
#define PTY_SIGNAL_CLEAR    2
#define PTY_SIGNAL_REPARENT 3
#define PTY_SIGNAL_RESIZE   8
