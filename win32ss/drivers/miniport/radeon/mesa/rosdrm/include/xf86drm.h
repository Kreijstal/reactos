/* SPDX-License-Identifier: MIT
 * The part of libdrm's xf86drm.h that Mesa's radeon winsys calls, for
 * Windows. rosdrm.c answers it through the display driver escape.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "drm-uapi/drm.h"

#ifdef __cplusplus
extern "C" {
#endif


typedef struct _drmVersion
{
    int version_major, version_minor, version_patchlevel;
    int name_len;
    char *name;
    int date_len;
    char *date;
    int desc_len;
    char *desc;
} drmVersion, *drmVersionPtr;

/* -1 and errno on failure, as libdrm. */
int drmIoctl(int fd, unsigned long request, void *arg);
/* 0 or -errno, as libdrm. */
int drmCommandWrite(int fd, unsigned long index, void *data, unsigned long size);
int drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size);
drmVersionPtr drmGetVersion(int fd);
void drmFreeVersion(drmVersionPtr version);
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd);
int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle);

#ifdef __cplusplus
}
#endif
