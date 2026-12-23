/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     What hw_init.c and hw_sp.c share
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#pragma once

#include "bnx2x.h"

/* hw_init.c */
int bnx2x_get_hwinfo(struct bnx2x *bp);
int bnx2x_prev_unload(struct bnx2x *bp);
int bnx2x_init_hw(struct bnx2x *bp, u32 load_code);
void bnx2x_reset_hw(struct bnx2x *bp, u32 reset_code);
int bnx2x_compare_fw_ver(struct bnx2x *bp, u32 load_code, bool print_err);
void bnx2x_ilt_set_info(struct bnx2x *bp);
void bnx2x_acquire_phy_lock(struct bnx2x *bp);
void bnx2x_release_phy_lock(struct bnx2x *bp);
void bnx2x_fill(struct bnx2x *bp, u32 addr, int fill, u32 len);
int bnx2x_acquire_alr(struct bnx2x *bp);
void bnx2x_set_requested_fc(struct bnx2x *bp);
void bnx2x_release_alr(struct bnx2x *bp);

/* hw_sp.c */
void bnx2x_ack_sb(struct bnx2x *bp, u8 igu_sb_id, u8 storm, u16 index, u8 op, u8 update);
void bnx2x_link_attn(struct bnx2x *bp);
