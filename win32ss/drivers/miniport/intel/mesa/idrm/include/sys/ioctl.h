/* SPDX-License-Identifier: MIT
 * ioctl() for Mesa's intel code on Windows: idrm.c answers the DRM requests.
 */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
int idrm_ioctl(int fd, unsigned long request, void *arg);
#ifdef __cplusplus
}
#endif
#define ioctl(fd, request, arg) idrm_ioctl(fd, request, arg)
