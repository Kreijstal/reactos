/* SPDX-License-Identifier: MIT
 * nvdrm: the nouveau kernel ABI subset of nouveau.sys for Mesa on ReactOS.
 */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
/* A descriptor for nouveau_drm_screen_create when nouveau.sys serves the
 * subset and has not lost the GPU, else -1. Every descriptor reaches the
 * same device. */
int nvdrm_open(void);
#ifdef __cplusplus
}
#endif
