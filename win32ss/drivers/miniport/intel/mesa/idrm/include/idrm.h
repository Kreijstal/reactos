/* SPDX-License-Identifier: MIT */
#pragma once
/* A descriptor for iris_drm_screen_create(), or -1 without an Intel GPU whose
 * display driver takes the requests. */
int idrm_open(void);
