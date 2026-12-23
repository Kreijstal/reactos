/*
 * PROJECT:     ReactOS Intel HD Graphics (Broadwell) miniport
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Gen8 register definitions
 * COPYRIGHT:   Copyright (c) 2003-2024 Intel Corporation (Linux drivers/gpu/drm/i915)
 *              Copyright 2026 Kreijstal
 */
#pragma once

/* PCI configuration space of the graphics device */
#define PCI_GGC                 0x50
#define PCI_BDSM                0x5c
#define PCI_ASLS                0xfc

/* Global GTT: the upper half of BAR 0 */
#define GTT_OFFSET              0x800000
#define PTE_PRESENT             0x001
#define PTE_WRITE               0x002
#define PTE_PWT                 0x008
#define PTE_PCD                 0x010
#define PTE_UNCACHED            (PTE_PWT | PTE_PCD)     /* PPAT entry 3 */

#define STOLEN_RESERVED         0x1082c0
#define GFX_FLSH_CNTL           0x101008
#define FORCEWAKE_MT            0x0a188
#define FORCEWAKE_ACK           0x130044
#define FORCEWAKE_KERNEL        0x1
#define GEN8_PPAT_LO            0x040e0
#define GEN8_PPAT_HI            0x040e4
#define GEN6_GDRST              0x0941c
#define  GRDOM_BLT              (1 << 3)

/* Engines, relative to the ring base */
#define BLT_RING                0x22000
#define RING_HWS_PGA            0x080
#define RING_HWSTAM             0x098
#define RING_MI_MODE            0x09c
#define  MODE_IDLE              (1 << 9)
#define  STOP_RING              (1 << 8)
#define RING_IMR                0x0a8
#define RING_RESET_CTL          0x0d0
#define RING_ELSP               0x230
#define RING_EXECLIST_STATUS    0x234
#define RING_MODE               0x29c
#define  GFX_RUN_LIST_ENABLE    (1 << 15)
#define RING_CSB_PTR            0x3a0
#define RING_ACTHD              0x074
#define RING_IPEHR              0x068
#define MASKED_ENABLE(b)        (((b) << 16) | (b))
#define MASKED_DISABLE(b)       ((b) << 16)

/* Interrupts */
#define MASTER_IRQ              0x44200
#define FPGA_DBG                0x42300
#define  FPGA_DBG_RM_NOCLAIM    (1u << 31)
#define SDEISR                  0xc4000
#define  SDE_PORT_HOTPLUG(p)    (1u << (20 + (p)))      /* DDI B to D */
#define PCH_PORT_HOTPLUG        0xc4030
#define SFUSE_STRAP             0xc2014
#define  SFUSE_DDI_DETECTED(p)  (1u << (3 - (p)))       /* DDI B to D */
#define PCH_RAWCLK_FREQ         0xc6204

/* Things the firmware may have turned on that hold on to old pictures */
#define PCODE_MAILBOX           0x138124
#define  PCODE_READY            (1u << 31)
#define  PCODE_IPS_CONTROL      0x19
#define PCODE_DATA              0x138128
#define PCODE_DATA1             0x13812c
#define IPS_CTL                 0x43408
#define  IPS_ENABLE             (1u << 31)
#define FBC_CTL                 0x43208
#define  FBC_ENABLE             (1u << 31)
#define PSR_CTL_EDP             0x6f800
#define  PSR_ENABLE             (1u << 31)
#define PSR_STATUS_EDP          0x6f840
#define  PSR_STATE_MASK         (7u << 29)

/* Clocks and power */
#define LCPLL_CTL               0x130040
#define  LCPLL_PLL_DISABLE      (1u << 31)
#define  LCPLL_PLL_LOCK         (1u << 30)
#define  LCPLL_CLK_FREQ(v)      (((v) >> 26) & 3)
#define  LCPLL_CD_SOURCE_FCLK   (1u << 21)
#define FUSE_STRAP              0x42014
#define  FUSE_CDCLK_LIMIT       (1u << 24)
#define PWR_WELL_BIOS           0x45400
#define PWR_WELL_DRIVER         0x45404
#define  PWR_WELL_REQUEST       (1u << 31)
#define  PWR_WELL_STATE         (1u << 30)
#define WRPLL_CTL(i)            (0x46040 + 0x20 * (i))
#define  WRPLL_ENABLE           (1u << 31)
#define  WRPLL_REF_LCPLL        (3u << 28)
#define PORT_CLK_SEL(p)         (0x46100 + 4 * (p))
#define  PORT_CLK_LCPLL_2700    (0u << 29)
#define  PORT_CLK_LCPLL_1350    (1u << 29)
#define  PORT_CLK_LCPLL_810     (2u << 29)
#define  PORT_CLK_WRPLL(i)      ((4u + (i)) << 29)
#define  PORT_CLK_NONE          (7u << 29)
#define TRANS_CLK_SEL(t)        (0x46140 + 4 * (t))
#define  TRANS_CLK_PORT(p)      (((p) + 1u) << 29)

/* Transcoders: A to C at 0x60000 + n * 0x1000, the eDP one at 0x6f000 */
#define TRANS_EDP               15
#define TRANS(t, r)             (0x60000 + (t) * 0x1000 + (r))
#define  T_HTOTAL               0x00
#define  T_HBLANK               0x04
#define  T_HSYNC                0x08
#define  T_VTOTAL               0x0c
#define  T_VBLANK               0x10
#define  T_VSYNC                0x14
#define  T_VSYNCSHIFT           0x28
#define  T_MULT                 0x2c
#define  T_DATA_M1              0x30
#define  T_DATA_N1              0x34
#define  T_LINK_M1              0x40
#define  T_LINK_N1              0x44
#define  T_DIP_CTL              0x200
#define   DIP_ENABLE_AVI        (1 << 12)
#define  T_DIP_AVI_DATA         0x220
#define  T_DDI_FUNC_CTL         0x400
#define   DDI_FUNC_ENABLE       (1u << 31)
#define   DDI_FUNC_PORT(p)      ((p) << 28)
#define   DDI_MODE_HDMI         (0 << 24)
#define   DDI_MODE_DVI          (1 << 24)
#define   DDI_MODE_DP_SST       (2 << 24)
#define   DDI_MODE_MASK         (7 << 24)
#define   DDI_BPC_8             (0 << 20)
#define   DDI_BPC_6             (2 << 20)
#define   DDI_BPC_MASK          (7 << 20)
#define   DDI_PVSYNC            (1 << 17)
#define   DDI_PHSYNC            (1 << 16)
#define   DDI_EDP_INPUT_MASK    (7 << 12)
#define   DDI_EDP_INPUT_A_ON    (0 << 12)
#define   DDI_EDP_INPUT_A_ONOFF (4 << 12)
#define   DDI_WIDTH(n)          (((n) - 1) << 1)
#define TRANS_CONF(t)           (0x70008 + (t) * 0x1000)
#define  TRANS_CONF_ENABLE      (1u << 31)
#define  TRANS_CONF_STATE       (1u << 30)
#define PIPESRC(p)              (0x6001c + (p) * 0x1000)

/* Pipes */
#define PIPE(p, r)              ((r) + (p) * 0x1000)
#define PIPE_DSL                0x70000
#define PIPE_MISC               0x70030
#define  PIPE_MISC_BPC_6        (2 << 5)
#define  PIPE_MISC_DITHER       (1 << 4)
#define PIPE_FRMCNT             0x70040
#define CURCNTR                 0x70080
#define  CUR_MODE_64_ARGB       0x27
#define CURBASE                 0x70084
#define CURPOS                  0x70088
#define  CUR_NEG_X              (1u << 15)
#define  CUR_NEG_Y              (1u << 31)
#define VGA_CONTROL             0x41000
#define  VGA_DISABLE            (1u << 31)
/* The first plane of pipes A to D, generation 12 */
#define PLANE_CTL(p)            (0x70180 + (p) * 0x1000)
#define  PLANE_ENABLE           (1u << 31)
#define  PLANE_FORMAT_MASK      (0x1fu << 23)
#define  PLANE_FORMAT_XRGB      (8u << 23)
#define  PLANE_ORDER_RGB        (1 << 20)
#define  PLANE_NOT_LINEAR       (7 << 10 | 3)   /* tiled or rotated */
#define PLANE_STRIDE(p)         (0x70188 + (p) * 0x1000)
#define PLANE_SIZE(p)           (0x70190 + (p) * 0x1000)
#define PLANE_SURF(p)           (0x7019c + (p) * 0x1000)
#define PLANE_OFFSET(p)         (0x701a4 + (p) * 0x1000)
#define PIPE_WELL_ON(p)         (1u << (2 * (5 + (p))))
#define GEN11_MASTER_IRQ        0x190010

#define DSPCNTR                 0x70180
#define  DSP_ENABLE             (1u << 31)
#define  DSP_FORMAT_XRGB        (6 << 26)
#define DSPSTRIDE               0x70188
#define DSPSURF                 0x7019c
#define DSPOFFSET               0x701a4
#define DSPSURFLIVE             0x701ac
#define SPRCTL                  0x70280
#define SPRSURF                 0x7029c
#define PF(p, r)                (0x68000 + (p) * 0x800 + (r))
#define  PF_WIN_POS             0x70
#define  PF_WIN_SZ              0x74
#define  PF_CTL                 0x80
#define   PF_ENABLE             (1u << 31)
#define   PF_FILTER_MED_3X3     (1 << 23)
#define WM0_PIPE(p)             ((p) == 2 ? 0x45200 : 0x45100 + 4 * (p))
#define WM_LP(n)                (0x45104 + 4 * (n))     /* 1 to 3 */
#define  WM_LP_ENABLE           (1u << 31)
#define WM_LINETIME(p)          (0x45270 + 4 * (p))
#define MCH_SSKPD_HI            0x145d14

/* DDI ports */
#define DDI_BUF_CTL(p)          (0x64000 + 0x100 * (p))
#define  DDI_BUF_ENABLE         (1u << 31)
#define  DDI_BUF_LEVEL(n)       ((n) << 24)
#define  DDI_BUF_REVERSAL       (1 << 16)
#define  DDI_BUF_IS_IDLE        (1 << 7)
#define  DDI_A_4_LANES          (1 << 4)
#define  DDI_BUF_WIDTH(n)       (((n) - 1) << 1)
#define  DDI_BUF_DETECTED       (1 << 0)
#define DP_TP_CTL(p)            (0x64040 + 0x100 * (p))
#define  DP_TP_ENABLE           (1u << 31)
#define  DP_TP_ENHANCED         (1 << 18)
#define  DP_TP_PAT1             (0 << 8)
#define  DP_TP_PAT2             (1 << 8)
#define  DP_TP_IDLE             (2 << 8)
#define  DP_TP_NORMAL           (3 << 8)
#define  DP_TP_PAT3             (4 << 8)
#define  DP_TP_PAT_MASK         (7 << 8)
#define DP_TP_STATUS(p)         (0x64044 + 0x100 * (p))
#define  DP_TP_IDLE_DONE        (1 << 25)
#define DDI_BUF_TRANS(p, i)     (0x64e00 + 0x60 * (p) + 4 * (i))
#define DDI_BUF_TRANS_ENTRIES   10

/* AUX channel: A next to DDI A, the others in the PCH */
#define AUX_CTL(p)              ((p) == 0 ? 0x64010 : 0xe4010 + 0x100 * (p))
#define  AUX_SEND_BUSY          (1u << 31)
#define  AUX_DONE               (1u << 30)
#define  AUX_TIMEOUT            (1u << 28)
#define  AUX_TIMEOUT_600US      (1u << 26)
#define  AUX_RECEIVE_ERROR      (1u << 25)
#define  AUX_SIZE(n)            ((n) << 20)
#define  AUX_PRECHARGE(n)       ((n) << 16)

/* GMBUS */
#define GMBUS0                  0xc5100
#define GMBUS1                  0xc5104
#define  GMBUS_SW_CLR_INT       (1u << 31)
#define  GMBUS_SW_RDY           (1 << 30)
#define  GMBUS_CYCLE_WAIT       (1 << 25)
#define  GMBUS_CYCLE_INDEX      (2 << 25)
#define  GMBUS_CYCLE_STOP       (4 << 25)
#define GMBUS2                  0xc5108
#define  GMBUS_INUSE            (1 << 15)
#define  GMBUS_HW_WAIT          (1 << 14)
#define  GMBUS_HW_RDY           (1 << 11)
#define  GMBUS_NAK              (1 << 10)
#define  GMBUS_ACTIVE           (1 << 9)
#define GMBUS3                  0xc510c
#define GMBUS4                  0xc5110
#define GMBUS5                  0xc5120

/* Panel power sequencer and backlight */
#define PP_STATUS               0xc7200
#define  PP_ON                  (1u << 31)
#define  PP_SEQUENCE_MASK       (3 << 28)
#define  PP_CYCLE_ACTIVE        (1 << 27)
#define  PP_STATE_MASK          0xf
#define  PP_STATE_ON_IDLE       0x8
#define PP_CONTROL              0xc7204
#define  PP_UNLOCK              0xabcd0000
#define  PP_FORCE_VDD           (1 << 3)
#define  PP_BACKLIGHT           (1 << 2)
#define  PP_RESET               (1 << 1)
#define  PP_POWER_ON            (1 << 0)
#define PP_ON_DELAYS            0xc7208
#define PP_OFF_DELAYS           0xc720c
#define PP_DIVISOR              0xc7210
#define BLC_CPU_CTL2            0x48250
#define BLC_CPU_CTL             0x48254
#define BLC_PCH_CTL1            0xc8250
#define  BLC_ENABLE             (1u << 31)
#define  BLC_PCH_OVERRIDE       (1 << 30)
#define  BLC_PCH_POLARITY       (1 << 29)
#define BLC_PCH_CTL2            0xc8254
#define SOUTH_CHICKEN2          0xc2004
#define  LPT_PWM_GRANULARITY    (1 << 5)

/* Commands */
#define MI_NOOP                 0
#define MI_BATCH_BUFFER_END     (0x0a << 23)
#define MI_LOAD_REGISTER_IMM(n) ((0x22 << 23) | (2 * (n) - 1))
#define  MI_LRI_FORCE_POSTED    (1 << 12)
#define MI_FLUSH_DW             ((0x26 << 23) | 2)
#define  MI_FLUSH_DW_STOREDW    (1 << 14)
#define  MI_FLUSH_DW_GGTT       (1 << 2)
#define XY_COLOR_BLT            ((2u << 29) | (0x50 << 22) | 5)
#define XY_SRC_COPY_BLT         ((2u << 29) | (0x53 << 22) | 8)
#define  BLT_WRITE_RGBA         (3 << 20)
#define  BLT_DEPTH_32           (3 << 24)
#define  BLT_ROP_COPY           (0xcc << 16)
#define  BLT_ROP_FILL           (0xf0 << 16)
