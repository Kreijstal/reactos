/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* DriverSpecificAttributeFlags opt-in for framebuf's 64x64 ARGB pointer.
 * Other miniports may not support the pointer capability query. */
#define FRAMEBUF_ARGB_CURSOR 0x43555236UL
