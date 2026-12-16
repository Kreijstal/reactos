/* SPDX-License-Identifier: MIT
 * ioctl() for the radeon winsys on Windows: rosdrm.c, as drmIoctl.
 */
#pragma once
#include "sys/ioccom.h"
#ifdef __cplusplus
extern "C" {
#endif
int ioctl(int fd, unsigned long request, ...);
#ifdef __cplusplus
}
#endif
