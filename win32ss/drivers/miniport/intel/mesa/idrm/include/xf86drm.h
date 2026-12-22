/* SPDX-License-Identifier: MIT
 * The part of libdrm's xf86drm.h that Mesa's iris driver calls, for
 * Windows. idrm.c answers it through the display driver escape. The
 * names are idrm's own, so that rosmesa.dll can also hold rosdrm (the
 * radeon one) without the two clashing.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <fcntl.h>
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#include "drm-uapi/drm.h"

#define drmIoctl idrmIoctl
#define drmCommandWrite idrmCommandWrite
#define drmCommandWriteRead idrmCommandWriteRead
#define drmGetVersion idrmGetVersion
#define drmFreeVersion idrmFreeVersion
#define drmGetDevice2 idrmGetDevice2
#define drmFreeDevice idrmFreeDevice
#define drmCloseBufferHandle idrmCloseBufferHandle
#define drmPrimeHandleToFD idrmPrimeHandleToFD
#define drmPrimeFDToHandle idrmPrimeFDToHandle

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

#define DRM_BUS_PCI 0
#define DRM_DEVICE_GET_PCI_REVISION (1 << 0)
typedef struct _drmPciBusInfo
{
    uint16_t domain;
    uint8_t bus, dev, func;
} drmPciBusInfo, *drmPciBusInfoPtr;
typedef struct _drmPciDeviceInfo
{
    uint16_t vendor_id, device_id, subvendor_id, subdevice_id;
    uint8_t revision_id;
} drmPciDeviceInfo, *drmPciDeviceInfoPtr;
typedef struct _drmDevice
{
    char **nodes;
    int available_nodes;
    int bustype;
    union { drmPciBusInfoPtr pci; } businfo;
    union { drmPciDeviceInfoPtr pci; } deviceinfo;
} drmDevice, *drmDevicePtr;

/* -1 and errno on failure, as libdrm. */
int drmIoctl(int fd, unsigned long request, void *arg);
/* 0 or -errno, as libdrm. */
int drmCommandWrite(int fd, unsigned long index, void *data, unsigned long size);
int drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size);
drmVersionPtr drmGetVersion(int fd);
void drmFreeVersion(drmVersionPtr version);
int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device);
void drmFreeDevice(drmDevicePtr *device);
int drmCloseBufferHandle(int fd, uint32_t handle);
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd);
int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle);

#ifdef __cplusplus
}
#endif
