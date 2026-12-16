/* SPDX-License-Identifier: MIT
 * rosdrm: the radeon KMS subset of radeonfb.sys for Mesa on ReactOS.
 */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
/* A descriptor for radeon_drm_winsys_create when radeonfb's GFX ring is
 * up and not lost, else -1. Every descriptor reaches the same device. */
int rosdrm_open(void);
#ifdef __cplusplus
}
#endif
