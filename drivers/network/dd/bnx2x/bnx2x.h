/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     What the Linux bnx2x code expects of its own bnx2x.h
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *              Macros and structures taken from Linux bnx2x.h, bnx2x_cmn.h and
 *              bnx2x_sp.h: Copyright (c) 2007-2013 Broadcom Corporation,
 *              Copyright (c) 2014 QLogic Corporation
 *
 * The files under linux/ are Linux drivers/net/ethernet/broadcom/bnx2x, unmodified.
 * They include "bnx2x.h" and "bnx2x_cmn.h" and find this file. It gives them
 * the Linux types and kernel functions they use, and the struct bnx2x of this
 * driver, which carries only what the code ported to hw.c and bnx2x_link.c needs.
 * hw.c includes it too. Nothing here knows of NDIS.
 */

#pragma once

#include <ntddk.h>

/* LINUX TYPES ****************************************************************/

typedef UCHAR u8;
typedef USHORT u16;
typedef ULONG u32;
typedef ULONG64 u64;
typedef CHAR s8;
typedef SHORT s16;
typedef LONG s32;
typedef LONG64 s64;
typedef u16 __le16;
typedef u32 __le32;
typedef u64 __le64;
typedef u16 __be16;
typedef u32 __be32;
typedef u64 dma_addr_t;
#ifndef __cplusplus
typedef UCHAR bool;
#define true 1
#define false 0
#endif

#define __LITTLE_ENDIAN 1234
#define __iomem
#define __force
#define __packed __attribute__((packed))
#define __always_unused
#define __maybe_unused

#define cpu_to_le16(x) ((u16)(x))
#define cpu_to_le32(x) ((u32)(x))
#define le16_to_cpu(x) ((u16)(x))
#define le32_to_cpu(x) ((u32)(x))
#define cpu_to_be16(x) RtlUshortByteSwap(x)
#define cpu_to_be32(x) RtlUlongByteSwap(x)
#define be16_to_cpu(x) RtlUshortByteSwap(x)
#define be32_to_cpu(x) RtlUlongByteSwap(x)
#define le16_add_cpu(p, v) (*(p) += (v))

#ifndef min
#define min(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) (((a) > (b)) ? (a) : (b))
#endif
#define min_t(t, a, b) min((t)(a), (t)(b))
#define max_t(t, a, b) max((t)(a), (t)(b))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define BIT(n) (1UL << (n))
#define L1_CACHE_SHIFT 6
#define ETH_ALEN 6
#define ETH_HLEN 14
#define ETH_ZLEN 60
#define ETH_DATA_LEN 1500

#define EINVAL 22
#define EBUSY 16
#define EAGAIN 11
#define EEXIST 17
#define EFAULT 14
#define ENODEV 19
#define ENOMEM 12
#ifndef EPERM
#define EPERM 1
#endif
#ifndef EIO
#define EIO 5
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif
#ifndef ENOTSUPP
#define ENOTSUPP 524
#endif

#define unlikely(x) (x)
#define likely(x) (x)
#define barrier() KeMemoryBarrier()
#define mb() KeMemoryBarrier()
#define wmb() KeMemoryBarrier()
#define rmb() KeMemoryBarrier()
#define smp_mb() KeMemoryBarrier()
#define smp_wmb() KeMemoryBarrier()
#define might_sleep()

/* The hardware is only touched by one thread at a time (see main.c) */
struct mutex { int unused; };
#define mutex_lock(m) ((void)(m))
#define mutex_unlock(m) ((void)(m))

/* bnx2x_link.c logs through these. DP is the Linux debug message: quiet. */
struct net_device { int unused; };
VOID Bnx2xLog(_In_ BOOLEAN Error, _In_z_ _Printf_format_string_ PCSTR Format, ...);
#define NETIF_MSG_LINK 0x0004
#define NETIF_MSG_HW 0x2000
#define NETIF_MSG_IFUP 0x0020
#define NETIF_MSG_IFDOWN 0x0010
#define NETIF_MSG_INTR 0x0200
#define BNX2X_MSG_MCP 0x0010000
#define BNX2X_MSG_SP 0x0100000
#define BNX2X_MSG_DMAE 0x0080000
#define DP(mask, fmt, ...) ((void)0)
#define DP_CONT(mask, fmt, ...) ((void)0)
#define BNX2X_ERR(fmt, ...) Bnx2xLog(TRUE, "bnx2x: " fmt, ##__VA_ARGS__)
#define BNX2X_ERROR(fmt, ...) Bnx2xLog(TRUE, "bnx2x: " fmt, ##__VA_ARGS__)
#define BNX2X_DEV_INFO(fmt, ...) Bnx2xLog(FALSE, "bnx2x: " fmt, ##__VA_ARGS__)
#define netdev_err(dev, fmt, ...) Bnx2xLog(TRUE, "bnx2x: " fmt, ##__VA_ARGS__)
#define netdev_info(dev, fmt, ...) Bnx2xLog(FALSE, "bnx2x: " fmt, ##__VA_ARGS__)
#define pr_err(fmt, ...) Bnx2xLog(TRUE, "bnx2x: " fmt, ##__VA_ARGS__)
#ifndef pr_fmt
#define pr_fmt(fmt) fmt
#endif
#define KBUILD_MODNAME "bnx2x"
int scnprintf(char *buf, size_t size, const char *fmt, ...);

/* Waiting. The hardware is set up at PASSIVE_LEVEL only. */
VOID Bnx2xSleep(_In_ ULONG Milliseconds);
#define udelay(us) KeStallExecutionProcessor(us)
#define msleep(ms) Bnx2xSleep(ms)
#define usleep_range(min_us, max_us) Bnx2xSleep(((min_us) + 999) / 1000)
u64 ktime_get_ns(void);

/* What Linux ethtool.h defines for the link code */
#define SPEED_10 10
#define SPEED_100 100
#define SPEED_1000 1000
#define SPEED_2500 2500
#define SPEED_10000 10000
#define SPEED_20000 20000
#define DUPLEX_HALF 0x00
#define DUPLEX_FULL 0x01
#define SUPPORTED_10baseT_Half BIT(0)
#define SUPPORTED_10baseT_Full BIT(1)
#define SUPPORTED_100baseT_Half BIT(2)
#define SUPPORTED_100baseT_Full BIT(3)
#define SUPPORTED_1000baseT_Half BIT(4)
#define SUPPORTED_1000baseT_Full BIT(5)
#define SUPPORTED_Autoneg BIT(6)
#define SUPPORTED_TP BIT(7)
#define SUPPORTED_AUI BIT(8)
#define SUPPORTED_MII BIT(9)
#define SUPPORTED_FIBRE BIT(10)
#define SUPPORTED_BNC BIT(11)
#define SUPPORTED_10000baseT_Full BIT(12)
#define SUPPORTED_Pause BIT(13)
#define SUPPORTED_Asym_Pause BIT(14)
#define SUPPORTED_2500baseX_Full BIT(15)
#define SUPPORTED_Backplane BIT(16)
#define SUPPORTED_1000baseKX_Full BIT(17)
#define SUPPORTED_10000baseKX4_Full BIT(18)
#define SUPPORTED_10000baseKR_Full BIT(19)
#define SUPPORTED_10000baseR_FEC BIT(20)
#define SUPPORTED_20000baseMLD2_Full BIT(21)
#define SUPPORTED_20000baseKR2_Full BIT(22)
#define ADVERTISED_10baseT_Half BIT(0)
#define ADVERTISED_10baseT_Full BIT(1)
#define ADVERTISED_100baseT_Half BIT(2)
#define ADVERTISED_100baseT_Full BIT(3)
#define ADVERTISED_1000baseT_Half BIT(4)
#define ADVERTISED_1000baseT_Full BIT(5)
#define ADVERTISED_Autoneg BIT(6)
#define ADVERTISED_TP BIT(7)
#define ADVERTISED_FIBRE BIT(10)
#define ADVERTISED_10000baseT_Full BIT(12)
#define ADVERTISED_Pause BIT(13)
#define ADVERTISED_Asym_Pause BIT(14)
#define ADVERTISED_2500baseX_Full BIT(15)
#define ADVERTISED_1000baseKX_Full BIT(17)
#define ADVERTISED_10000baseKR_Full BIT(19)
#define ADVERTISED_20000baseKR2_Full BIT(22)

#define ETH_MAX_JUMBO_PACKET_SIZE	9600
#define NSEC_PER_MSEC			1000000L
#define fallthrough			__attribute__((__fallthrough__))

/* Linux <linux/mdio.h>: the LASI registers of 10G PHYs */
#define MDIO_PMA_LASI_RXCTRL		0x9000
#define MDIO_PMA_LASI_TXCTRL		0x9001
#define MDIO_PMA_LASI_CTRL		0x9002
#define MDIO_PMA_LASI_RXSTAT		0x9003
#define MDIO_PMA_LASI_TXSTAT		0x9004
#define MDIO_PMA_LASI_STAT		0x9005

/* THE HARDWARE DESCRIPTION ***************************************************/

#include "linux/bnx2x_reg.h"
#include "linux/bnx2x_fw_defs.h"
#include "linux/bnx2x_hsi.h"
#include "linux/bnx2x_link.h"
#include "linux/bnx2x_fw_file_hdr.h"

struct bnx2x;

/* FROM LINUX bnx2x.h *********************************************************/

/* Linux bnx2x.h: status block indices, contexts, the doorbell */
#define HC_SP_INDEX_ETH_DEF_CONS	3
#define HC_SP_INDEX_EQ_CONS		7
#define HC_INDEX_ETH_RX_CQ_CONS		1
#define HC_INDEX_OOO_TX_CQ_CONS		4
#define HC_INDEX_ETH_TX_CQ_CONS_COS0	5
#define HC_INDEX_ETH_TX_CQ_CONS_COS1	6
#define HC_INDEX_ETH_TX_CQ_CONS_COS2	7
#define HC_SEG_ACCESS_DEF		0
#define HC_SEG_ACCESS_ATTN		4
#define HC_SEG_ACCESS_NORM		0
#define DEF_SB_IGU_ID			16
#define MAX_DYNAMIC_ATTN_GRPS		8
#define BNX2X_NVRAM_1MB_SIZE		0x20000
#define SUB_S32(a, b)			(s32)((s32)(a) - (s32)(b))
#define BITS_TO_BYTES(nr)		(((nr) + 7) / 8)
#define VIRT_WR_DMAE_LEN(bp, data, addr, len32, le32_swap) \
	do { \
		memcpy(GUNZIP_BUF(bp), data, (len32) * 4); \
		bnx2x_write_big_buf_wb(bp, addr, len32); \
	} while (0)

union db_prod {
	struct doorbell_set_prod data;
	u32 raw;
};

union cdu_context {
	struct eth_context eth;
	char pad[1024];
};


#define BCM_5710_FW_MAJOR_VERSION 7
#define BCM_5710_FW_MINOR_VERSION 13
#define BCM_5710_FW_REVISION_VERSION 21
#define BCM_5710_FW_REVISION_VERSION_V15 15
#define BCM_5710_FW_ENGINEERING_VERSION 0
#define BNX2X_BC_VER 0x040200

#define CHIP_ID(bp)			(bp->common.chip_id & 0xfffffff0)
#define CHIP_NUM(bp)			(bp->common.chip_id >> 16)
#define CHIP_NUM_57710			0x164e
#define CHIP_NUM_57711			0x164f
#define CHIP_NUM_57711E			0x1650
#define CHIP_NUM_57712			0x1662
#define CHIP_NUM_57712_MF		0x1663
#define CHIP_NUM_57712_VF		0x166f
#define CHIP_NUM_57800			0x168a
#define CHIP_NUM_57800_MF		0x16a5
#define CHIP_NUM_57800_VF		0x16a9
#define CHIP_NUM_57810			0x168e
#define CHIP_NUM_57810_MF		0x16ae
#define CHIP_NUM_57810_VF		0x16af
#define CHIP_NUM_57811			0x163d
#define CHIP_NUM_57811_MF		0x163e
#define CHIP_NUM_57811_VF		0x163f
#define CHIP_NUM_57840_OBSOLETE		0x168d
#define CHIP_NUM_57840_MF_OBSOLETE	0x16ab
#define CHIP_NUM_57840_4_10		0x16a1
#define CHIP_NUM_57840_2_20		0x16a2
#define CHIP_NUM_57840_MF		0x16a4
#define CHIP_NUM_57840_VF		0x16ad
#define CHIP_IS_E1(bp)			(CHIP_NUM(bp) == CHIP_NUM_57710)
#define CHIP_IS_57711(bp)		(CHIP_NUM(bp) == CHIP_NUM_57711)
#define CHIP_IS_57711E(bp)		(CHIP_NUM(bp) == CHIP_NUM_57711E)
#define CHIP_IS_E1H(bp)			(CHIP_IS_57711(bp) || \
					 CHIP_IS_57711E(bp))
#define CHIP_IS_57712(bp)		(CHIP_NUM(bp) == CHIP_NUM_57712)
#define CHIP_IS_57712_MF(bp)		(CHIP_NUM(bp) == CHIP_NUM_57712_MF)
#define CHIP_IS_57712_VF(bp)		(CHIP_NUM(bp) == CHIP_NUM_57712_VF)
#define CHIP_IS_57800(bp)		(CHIP_NUM(bp) == CHIP_NUM_57800)
#define CHIP_IS_57800_MF(bp)		(CHIP_NUM(bp) == CHIP_NUM_57800_MF)
#define CHIP_IS_57800_VF(bp)		(CHIP_NUM(bp) == CHIP_NUM_57800_VF)
#define CHIP_IS_57810(bp)		(CHIP_NUM(bp) == CHIP_NUM_57810)
#define CHIP_IS_57810_MF(bp)		(CHIP_NUM(bp) == CHIP_NUM_57810_MF)
#define CHIP_IS_57810_VF(bp)		(CHIP_NUM(bp) == CHIP_NUM_57810_VF)
#define CHIP_IS_57811(bp)		(CHIP_NUM(bp) == CHIP_NUM_57811)
#define CHIP_IS_57811_MF(bp)		(CHIP_NUM(bp) == CHIP_NUM_57811_MF)
#define CHIP_IS_57811_VF(bp)		(CHIP_NUM(bp) == CHIP_NUM_57811_VF)
#define CHIP_IS_57840(bp)		\
		((CHIP_NUM(bp) == CHIP_NUM_57840_4_10) || \
		 (CHIP_NUM(bp) == CHIP_NUM_57840_2_20) || \
		 (CHIP_NUM(bp) == CHIP_NUM_57840_OBSOLETE))
#define CHIP_IS_57840_MF(bp)	((CHIP_NUM(bp) == CHIP_NUM_57840_MF) || \
				 (CHIP_NUM(bp) == CHIP_NUM_57840_MF_OBSOLETE))
#define CHIP_IS_57840_VF(bp)		(CHIP_NUM(bp) == CHIP_NUM_57840_VF)
#define CHIP_IS_E1x(bp)			(CHIP_IS_E1((bp)) || CHIP_IS_E1H((bp)))
#define CHIP_IS_57811xx(bp)		(CHIP_IS_57811(bp) || \
					 CHIP_IS_57811_MF(bp) || \
					 CHIP_IS_57811_VF(bp))
#define CHIP_IS_E2(bp)			(CHIP_IS_57712(bp) || \
					 CHIP_IS_57712_MF(bp) || \
					 CHIP_IS_57712_VF(bp))
#define CHIP_IS_E3(bp)			(CHIP_IS_57800(bp) || \
					 CHIP_IS_57800_MF(bp) || \
					 CHIP_IS_57800_VF(bp) || \
					 CHIP_IS_57810(bp) || \
					 CHIP_IS_57810_MF(bp) || \
					 CHIP_IS_57810_VF(bp) || \
					 CHIP_IS_57811xx(bp) || \
					 CHIP_IS_57840(bp) || \
					 CHIP_IS_57840_MF(bp) || \
					 CHIP_IS_57840_VF(bp))
#define CHIP_REV_SHIFT			12
#define CHIP_REV_MASK			(0xF << CHIP_REV_SHIFT)
#define CHIP_REV_VAL(bp)		(bp->common.chip_id & CHIP_REV_MASK)
#define CHIP_REV_Ax			(0x0 << CHIP_REV_SHIFT)
#define CHIP_REV_Bx			(0x1 << CHIP_REV_SHIFT)
#define CHIP_REV_IS_SLOW(bp)		(CHIP_REV_VAL(bp) > 0x00005000)
#define CHIP_REV_IS_EMUL(bp)		((CHIP_REV_IS_SLOW(bp)) && \
					 !(CHIP_REV_VAL(bp) & 0x00001000))
#define CHIP_REV_IS_FPGA(bp)		((CHIP_REV_IS_SLOW(bp)) && \
					 (CHIP_REV_VAL(bp) & 0x00001000))
#define CHIP_REV_SIM(bp)		(((CHIP_REV_MASK - CHIP_REV_VAL(bp)) >>\
					   (CHIP_REV_SHIFT + 1)) \
						<< CHIP_REV_SHIFT)
#define CHIP_REV(bp)			(CHIP_REV_IS_SLOW(bp) ? \
						CHIP_REV_SIM(bp) :\
						CHIP_REV_VAL(bp))
#define CHIP_IS_E3B0(bp)		(CHIP_IS_E3(bp) && \
					 (CHIP_REV(bp) == CHIP_REV_Bx))
#define CHIP_IS_E3A0(bp)		(CHIP_IS_E3(bp) && \
					 (CHIP_REV(bp) == CHIP_REV_Ax))
#define CHIP_METAL(bp)			(bp->common.chip_id & 0x00000ff0)
#define CHIP_BOND_ID(bp)		(bp->common.chip_id & 0x0000000f)
#define CHIP_MODE(bp)			(bp->common.chip_port_mode)
#define CHIP_2_PORT_MODE			0x1
#define CHIP_4_PORT_MODE			0x0
#define CHIP_PORT_MODE_NONE			0x2
#define CHIP_MODE_IS_4_PORT(bp) (CHIP_MODE(bp) == CHIP_4_PORT_MODE)
#define INT_BLOCK_HC			0
#define INT_BLOCK_IGU			1
#define INT_BLOCK_MODE_NORMAL		0
#define INT_BLOCK_MODE_BW_COMP		2
#define CHIP_INT_MODE_IS_NBC(bp)		\
			(!CHIP_IS_E1x(bp) &&	\
			!((bp)->common.int_block & INT_BLOCK_MODE_BW_COMP))
#define CHIP_INT_MODE_IS_BC(bp) (!CHIP_INT_MODE_IS_NBC(bp))
#define USES_WARPCORE(bp)		(CHIP_IS_E3(bp))

#define BP_PATH(bp)			(CHIP_IS_E1x(bp) ? 0 : (bp->pf_num & 1))
#define BP_PORT(bp)			(bp->pfid & 1)
#define BP_FUNC(bp)			(bp->pfid)
#define BP_ABS_FUNC(bp)			(bp->pf_num)
#define BP_VN(bp)			((bp)->pfid >> 1)
#define BP_L_ID(bp)			(BP_VN(bp) << 2)
#define BP_FW_MB_IDX_VN(bp, vn)		(BP_PORT(bp) +\
	  (vn) * ((CHIP_IS_E1x(bp) || (CHIP_MODE_IS_4_PORT(bp))) ? 2  : 1))
#define BP_FW_MB_IDX(bp)		BP_FW_MB_IDX_VN(bp, BP_VN(bp))
#define BP_MAX_VN_NUM(bp)		(CHIP_MODE_IS_4_PORT(bp) ? 2 : 4)
#define BP_NOMCP(bp)			((bp)->flags & NO_MCP_FLAG)

#define SHMEM_ADDR(bp, field)		(bp->common.shmem_base + \
					 offsetof(struct shmem_region, field))
#define SHMEM_RD(bp, field)		REG_RD(bp, SHMEM_ADDR(bp, field))
#define SHMEM_WR(bp, field, val)	REG_WR(bp, SHMEM_ADDR(bp, field), val)
#define SHMEM2_ADDR(bp, field)		(bp->common.shmem2_base + \
					 offsetof(struct shmem2_region, field))
#define SHMEM2_RD(bp, field)		REG_RD(bp, SHMEM2_ADDR(bp, field))
#define SHMEM2_WR(bp, field, val)	REG_WR(bp, SHMEM2_ADDR(bp, field), val)
#define MF_CFG_ADDR(bp, field)		(bp->common.mf_cfg_base + \
					 offsetof(struct mf_cfg, field))
#define MF_CFG_RD(bp, field)		REG_RD(bp, MF_CFG_ADDR(bp, field))
#define SHMEM2_HAS(bp, field)		((bp)->common.shmem2_base &&	\
					 (SHMEM2_RD((bp), size) >	\
					 offsetof(struct shmem2_region, field)))
#define EMAC_RD(bp, reg)		REG_RD(bp, emac_base + reg)
#define EMAC_WR(bp, reg, val)		REG_WR(bp, emac_base + reg, val)

#define NO_MCP_FLAG			(1 << 9)
#define ONE_PORT_FLAG			(1 << 2)
#define NO_WOL_FLAG			(1 << 3)
#define USING_MSIX_FLAG			(1 << 5)
#define USING_MSI_FLAG			(1 << 6)
#define TX_SWITCHING			(1 << 18)
#define USING_SINGLE_MSIX_FLAG		(1 << 20)

#define IS_MF(bp)		(bp->mf_mode != 0)
#define IS_MF_SI(bp)		(bp->mf_mode == MULTI_FUNCTION_SI)
#define IS_MF_SD(bp)		(bp->mf_mode == MULTI_FUNCTION_SD)
#define IS_MF_AFEX(bp)		(bp->mf_mode == MULTI_FUNCTION_AFEX)
#define SUB_MF_MODE_UNKNOWN	0
#define SUB_MF_MODE_UFP		1
#define SUB_MF_MODE_NPAR1_DOT_5	2
#define SUB_MF_MODE_BD		3
#define IS_MF_UFP(bp)		(IS_MF_SD(bp) && \
				 bp->mf_sub_mode == SUB_MF_MODE_UFP)
#define CNIC_SUPPORT(bp)	0
#define CNIC_LOADED(bp)		0
#define IS_SRIOV(bp)		0
#define IS_PF(bp)		1
#define IS_VF(bp)		0
#define CONFIGURE_NIC_MODE(bp)	1

#define FP_SB_MAX_E1x		16
#define MAX_DMAE_C_PER_PORT		8
#define INIT_DMAE_C(bp)			(BP_PORT(bp) * MAX_DMAE_C_PER_PORT + \
					 BP_VN(bp))
#define DMAE_COMP_VAL			0x60d0d0ae /* E2 and on - upper bit
						    * indicates error
						    */
#define DMAE_PCI_ERR_FLAG		0x80000000
#define DMAE_TIMEOUT			-1
#define DMAE_PCI_ERROR			-2	/* E2 and onward */
#define DMAE_LEN32_WR_MAX(bp)		(CHIP_IS_E1(bp) ? 0x400 : 0x2000)
#define BNX2X_FW_DMAE_C                 13 /* Channel for FW DMAE operations */
#define DMAE_CMD_SRC_RESET		DMAE_COMMAND_SRC_RESET
#define DMAE_CMD_DST_RESET		DMAE_COMMAND_DST_RESET
#define DMAE_CMD_C_ENABLE		DMAE_COMMAND_C_TYPE_ENABLE
#define DMAE_CMD_PORT_0			0
#define DMAE_CMD_PORT_1			DMAE_COMMAND_PORT
#define DMAE_CMD_E1HVN_SHIFT		DMAE_COMMAND_E1HVN_SHIFT
#define DMAE_CMD_ENDIANITY_DW_SWAP	(0x2 << DMAE_COMMAND_ENDIANITY_SHIFT)
#define DMAE_SRC_PCI			0
#define DMAE_SRC_GRC			1
#define DMAE_DST_NONE			0
#define DMAE_DST_PCI			1
#define DMAE_DST_GRC			2
#define DMAE_COMP_PCI			0
#define DMAE_COMP_GRC			1
#define DMAE_COM_SET_ERR		1
#define MCP_TIMEOUT      5000   /* 5 seconds (in ms) */
#define MCP_ONE_TIMEOUT  100    /* 100 ms */

#define FW_BUF_SIZE			0x8000
#define GUNZIP_BUF(bp)			(bp->gunzip_buf)
#define GUNZIP_PHYS(bp)			(bp->gunzip_mapping)
#define GUNZIP_OUTLEN(bp)		(bp->gunzip_outlen)
#define INIT_OPS(bp)			(bp->init_ops)
#define INIT_OPS_OFFSETS(bp)		(bp->init_ops_offsets)
#define INIT_DATA(bp)			(bp->init_data)
#define INIT_MODE_FLAGS(bp)	(bp->init_mode_flags)
#define INIT_TSEM_INT_TABLE_DATA(bp)	(bp->tsem_int_table_data)
#define INIT_TSEM_PRAM_DATA(bp)		(bp->tsem_pram_data)
#define INIT_USEM_INT_TABLE_DATA(bp)	(bp->usem_int_table_data)
#define INIT_USEM_PRAM_DATA(bp)		(bp->usem_pram_data)
#define INIT_XSEM_INT_TABLE_DATA(bp)	(bp->xsem_int_table_data)
#define INIT_XSEM_PRAM_DATA(bp)		(bp->xsem_pram_data)
#define INIT_CSEM_INT_TABLE_DATA(bp)	(bp->csem_int_table_data)
#define INIT_CSEM_PRAM_DATA(bp)		(bp->csem_pram_data)
#define IRO (bp->iro_arr)
#define BP_ILT(bp)			((bp)->ilt)

#define bnx2x_sp(bp, var)		(&bp->slowpath->var)
#define bnx2x_sp_mapping(bp, var) \
		(bp->slowpath_mapping + offsetof(struct bnx2x_slowpath, var))
#define REG_RD_DMAE(bp, offset, valp, len32) \
	do { \
		bnx2x_read_dmae(bp, offset, len32);\
		memcpy(valp, bnx2x_sp(bp, wb_data[0]), (len32) * 4); \
	} while (0)
#define REG_WR_DMAE(bp, offset, valp, len32) \
	do { \
		memcpy(bnx2x_sp(bp, wb_data[0]), valp, (len32) * 4); \
		bnx2x_write_dmae(bp, bnx2x_sp_mapping(bp, wb_data), \
				 offset, len32); \
	} while (0)
#define REG_WR_DMAE_LEN(bp, offset, valp, len32) \
	REG_WR_DMAE(bp, offset, valp, len32)

#define U64_LO(x)			((u32)(((u64)(x)) & 0xffffffff))
#define U64_HI(x)			((u32)(((u64)(x)) >> 32))
#define HILO_U64(hi, lo)		((((u64)(hi)) << 32) + (lo))
#define SET_FLAG(value, mask, flag) \
	do {\
		(value) &= ~(mask);\
		(value) |= ((flag) << (mask##_SHIFT));\
	} while (0)
#define GET_FLAG(value, mask) \
	(((value) & (mask)) >> (mask##_SHIFT))
#define GET_FIELD(value, fname) \
	(((value) & (fname##_MASK)) >> (fname##_SHIFT))
#define SET_FLAGS(flags, bits)		((flags) |= (bits))

#define ILT_NUM_PAGE_ENTRIES	(3072)
#define ILT_PER_FUNC		(ILT_NUM_PAGE_ENTRIES/8)
#define FUNC_ILT_BASE(func)	(func * ILT_PER_FUNC)
#define ONCHIP_ADDR1(x)		((u32)(((u64)x >> 12) & 0xFFFFFFFF))
#define ONCHIP_ADDR2(x)		((u32)((1 << 20) | ((u64)x >> 44)))
#define CDU_ILT_PAGE_SZ_HW	2
#define CDU_ILT_PAGE_SZ		(8192 << CDU_ILT_PAGE_SZ_HW) /* 32K */
#define ILT_PAGE_CIDS		(CDU_ILT_PAGE_SZ / sizeof(union cdu_context))
#define QM_ILT_PAGE_SZ_HW	0
#define QM_ILT_PAGE_SZ		(4096 << QM_ILT_PAGE_SZ_HW) /* 4K */
#define QM_CID_ROUND		1024
#define SRC_ILT_PAGE_SZ_HW	0
#define TM_ILT_PAGE_SZ_HW	0
#define ILT_CLIENT_SKIP_INIT	0x1
#define ILT_CLIENT_SKIP_MEM	0x2
#define ILT_CLIENT_CDU	0
#define ILT_CLIENT_QM	1
#define ILT_CLIENT_SRC	2
#define ILT_CLIENT_TM	3

#define FLR_WAIT_USEC		10000	/* 10 milliseconds */
#define FLR_WAIT_INTERVAL	50	/* usec */
#define	FLR_POLL_CNT		(FLR_WAIT_USEC/FLR_WAIT_INTERVAL) /* 200 */

#define BNX2X_RX_ALIGN_SHIFT		max(6, min(8, L1_CACHE_SHIFT))
#define BNX2X_FW_RX_ALIGN_START	(1UL << BNX2X_RX_ALIGN_SHIFT)
#define BNX2X_FW_RX_ALIGN_END	(1UL << BNX2X_RX_ALIGN_SHIFT)
#define BNX2X_PXP_DRAM_ALIGN		(BNX2X_RX_ALIGN_SHIFT - 5)
#define ETH_OVERHEAD		(ETH_HLEN + 8 + 8)

#define BNX2X_SWCID_SHIFT	17
#define BNX2X_SWCID_MASK	((0x1 << BNX2X_SWCID_SHIFT) - 1)
#define SW_CID(x)			(le32_to_cpu(x) & BNX2X_SWCID_MASK)
#define CQE_CMD(x)			(le32_to_cpu(x) >> \
					COMMON_RAMROD_ETH_RX_CQE_CMD_ID_SHIFT)
#define HW_CID(bp, x)			((BP_PORT(bp) << 23) | \
					 (BP_VN(bp) << BNX2X_SWCID_SHIFT) | \
					 (x))
#define BNX2X_DB_SHIFT			3	/* 8 bytes*/

#define BCM_PAGE_SHIFT		12
#define BCM_PAGE_SIZE		(1 << BCM_PAGE_SHIFT)
#define NUM_EQ_PAGES		1
#define EQ_DESC_CNT_PAGE	(BCM_PAGE_SIZE / sizeof(union event_ring_elem))
#define EQ_DESC_MAX_PAGE	(EQ_DESC_CNT_PAGE - 1)
#define NUM_EQ_DESC		(EQ_DESC_CNT_PAGE * NUM_EQ_PAGES)
#define EQ_DESC_MASK		(NUM_EQ_DESC - 1)
#define NEXT_EQ_IDX(x)		((((x) & EQ_DESC_MAX_PAGE) == \
				  (EQ_DESC_MAX_PAGE - 1)) ? (x) + 2 : (x) + 1)
#define EQ_DESC(x)		((x) & EQ_DESC_MASK)
#define BNX2X_EQ_INDEX \
	(&bp->def_status_blk->sp_sb.\
	index_values[HC_SP_INDEX_EQ_CONS])
#define BNX2X_SP_DSB_INDEX \
		(&bp->def_status_blk->sp_sb.\
					index_values[HC_SP_INDEX_ETH_DEF_CONS])
#define SP_DESC_CNT		(BCM_PAGE_SIZE / sizeof(struct eth_spe))
#define MAX_SP_DESC_CNT			(SP_DESC_CNT - 1)
#define MAX_SPQ_PENDING			8
#define DEF_SB_ID			HC_SP_SB_ID
#define BNX2X_BTR			4
#define BNX2X_IGU_STAS_MSG_VF_CNT 64
#define BNX2X_IGU_STAS_MSG_PF_CNT 4
#define MAX_IGU_ATTN_ACK_TO       100
#define BNX2X_MAX_NUM_OF_VFS	64

#define ATTN_NIG_FOR_FUNC		(1L << 8)
#define ATTN_SW_TIMER_4_FUNC		(1L << 9)
#define GPIO_2_FUNC			(1L << 10)
#define GPIO_3_FUNC			(1L << 11)
#define GPIO_4_FUNC			(1L << 12)
#define ATTN_GENERAL_ATTN_1		(1L << 13)
#define ATTN_GENERAL_ATTN_2		(1L << 14)
#define ATTN_GENERAL_ATTN_3		(1L << 15)
#define ATTN_GENERAL_ATTN_4		(1L << 13)
#define ATTN_GENERAL_ATTN_5		(1L << 14)
#define ATTN_GENERAL_ATTN_6		(1L << 15)
#define ATTN_HARD_WIRED_MASK		0xff00
#define HW_INTERRUPT_ASSERT_SET_0 \
				(AEU_INPUTS_ATTN_BITS_TSDM_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_TCM_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_TSEMI_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_BRB_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_PBCLIENT_HW_INTERRUPT)
#define HW_INTERRUPT_ASSERT_SET_1 \
				(AEU_INPUTS_ATTN_BITS_QM_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_TIMERS_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_XSDM_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_XCM_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_XSEMI_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_USDM_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_UCM_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_USEMI_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_UPB_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_CSDM_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_CCM_HW_INTERRUPT)
#define HW_INTERRUPT_ASSERT_SET_2 \
				(AEU_INPUTS_ATTN_BITS_CSEMI_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_CDU_HW_INTERRUPT | \
				 AEU_INPUTS_ATTN_BITS_DMAE_HW_INTERRUPT | \
			AEU_INPUTS_ATTN_BITS_PXPPCICLOCKCLIENT_HW_INTERRUPT |\
				 AEU_INPUTS_ATTN_BITS_MISC_HW_INTERRUPT)

/* Rings: one Rx and one Tx queue, as Linux lays them out */
#define NUM_TX_RINGS		1
#define TX_DESC_CNT		(BCM_PAGE_SIZE / sizeof(union eth_tx_bd_types))
#define NEXT_PAGE_TX_DESC_CNT	1
#define MAX_TX_DESC_CNT		(TX_DESC_CNT - NEXT_PAGE_TX_DESC_CNT)
#define NUM_TX_BD		(TX_DESC_CNT * NUM_TX_RINGS)
#define MAX_TX_BD		(NUM_TX_BD - 1)
#define NEXT_TX_IDX(x)		((((x) & MAX_TX_DESC_CNT) == \
				  (MAX_TX_DESC_CNT - 1)) ? \
					(x) + 1 + NEXT_PAGE_TX_DESC_CNT : \
					(x) + 1)
#define TX_BD(x)		((x) & MAX_TX_BD)
#define TX_BD_POFF(x)		((x) & MAX_TX_DESC_CNT)

#define NUM_RX_RINGS		2
#define RX_DESC_CNT		(BCM_PAGE_SIZE / sizeof(struct eth_rx_bd))
#define NEXT_PAGE_RX_DESC_CNT	2
#define MAX_RX_DESC_CNT		(RX_DESC_CNT - NEXT_PAGE_RX_DESC_CNT)
#define RX_DESC_MASK		(RX_DESC_CNT - 1)
#define NUM_RX_BD		(RX_DESC_CNT * NUM_RX_RINGS)
#define MAX_RX_BD		(NUM_RX_BD - 1)
#define NEXT_RX_IDX(x)		((((x) & RX_DESC_MASK) == \
				  (MAX_RX_DESC_CNT - 1)) ? \
					(x) + 1 + NEXT_PAGE_RX_DESC_CNT : \
					(x) + 1)
#define RX_BD(x)		((x) & MAX_RX_BD)
#define CQE_BD_REL	(sizeof(union eth_rx_cqe) / sizeof(struct eth_rx_bd))
#define NUM_RCQ_RINGS		(NUM_RX_RINGS * CQE_BD_REL)
#define RCQ_DESC_CNT		(BCM_PAGE_SIZE / sizeof(union eth_rx_cqe))
#define NEXT_PAGE_RCQ_DESC_CNT	1
#define MAX_RCQ_DESC_CNT	(RCQ_DESC_CNT - NEXT_PAGE_RCQ_DESC_CNT)
#define NUM_RCQ_BD		(RCQ_DESC_CNT * NUM_RCQ_RINGS)
#define MAX_RCQ_BD		(NUM_RCQ_BD - 1)
#define NEXT_RCQ_IDX(x)		((((x) & MAX_RCQ_DESC_CNT) == \
				  (MAX_RCQ_DESC_CNT - 1)) ? \
					(x) + 1 + NEXT_PAGE_RCQ_DESC_CNT : \
					(x) + 1)
#define RCQ_BD(x)		((x) & MAX_RCQ_BD)
#define BRB_SIZE(bp)		(CHIP_IS_E3(bp) ? 1024 : 512)
#define MAX_AGG_QS(bp)		(CHIP_IS_E1(bp) ? \
					ETH_MAX_AGGREGATION_QUEUES_E1 :\
					ETH_MAX_AGGREGATION_QUEUES_E1H_E2)
#define FW_DROP_LEVEL(bp)	(3 + MAX_SPQ_PENDING + MAX_AGG_QS(bp))
#define DROPLESS_FC_HEADROOM	100
#define NUM_BD_REQ		BRB_SIZE(bp)
#define NUM_BD_PG_REQ		((NUM_BD_REQ + MAX_RX_DESC_CNT - 1) / \
					      MAX_RX_DESC_CNT)
#define BD_TH_LO(bp)		(NUM_BD_REQ + \
				 NUM_BD_PG_REQ * NEXT_PAGE_RX_DESC_CNT + \
				 FW_DROP_LEVEL(bp))
#define BD_TH_HI(bp)		(BD_TH_LO(bp) + DROPLESS_FC_HEADROOM)
#define NUM_RCQ_REQ		BRB_SIZE(bp)
#define NUM_RCQ_PG_REQ		((NUM_BD_REQ + MAX_RCQ_DESC_CNT - 1) / \
					      MAX_RCQ_DESC_CNT)
#define RCQ_TH_LO(bp)		(NUM_RCQ_REQ + \
				 NUM_RCQ_PG_REQ * NEXT_PAGE_RCQ_DESC_CNT + \
				 FW_DROP_LEVEL(bp))
#define RCQ_TH_HI(bp)		(RCQ_TH_LO(bp) + DROPLESS_FC_HEADROOM)
#define BNX2X_IS_CQE_COMPLETED(cqe_fp) ((cqe_fp)->marker == 0x0)
#define BNX2X_SEED_CQE(cqe_fp) ((cqe_fp)->marker = 0xFFFFFFFF)
#define CQE_TYPE(cqe_fp_flags)	 ((cqe_fp_flags) & ETH_FAST_PATH_RX_CQE_TYPE)
#define CQE_TYPE_SLOW(cqe_type)  ((cqe_type) == RX_ETH_CQE_TYPE_ETH_RAMROD)
#define CQE_TYPE_FAST(cqe_type)  ((cqe_type) == RX_ETH_CQE_TYPE_ETH_FASTPATH)

/* Linux bnx2x_sp.h: the Rx accept flags and the classification echo */
#define BNX2X_ACCEPT_UNICAST		0
#define BNX2X_ACCEPT_MULTICAST		1
#define BNX2X_ACCEPT_ALL_UNICAST	2
#define BNX2X_ACCEPT_ALL_MULTICAST	3
#define BNX2X_ACCEPT_BROADCAST		4
#define BNX2X_ACCEPT_UNMATCHED		5
#define BNX2X_ACCEPT_ANY_VLAN		6
#define BNX2X_FILTER_MAC_PENDING	0

/* THE DEVICE *****************************************************************/

/* The receive and transmit queue, Linux bnx2x_fastpath and bnx2x_fp_txdata */
struct bnx2x_fastpath {
	u8 cl_id;		/* client, also the statistics counter */
	u8 cl_qzone_id;
	u8 fw_sb_id;
	u8 igu_sb_id;
	u32 cid;

	struct host_hc_status_block_e2 *status_blk;
	dma_addr_t status_blk_mapping;
	__le16 *rx_cons_sb;
	__le16 *tx_cons_sb;
	u32 ustorm_rx_prods_offset;

	struct eth_rx_bd *rx_desc_ring;
	dma_addr_t rx_desc_mapping;
	union eth_rx_cqe *rx_comp_ring;
	dma_addr_t rx_comp_mapping;
	u16 rx_bd_prod;
	u16 rx_bd_cons;
	u16 rx_comp_prod;
	u16 rx_comp_cons;
	u32 rx_buf_size;

	union eth_tx_bd_types *tx_desc_ring;
	dma_addr_t tx_desc_mapping;
	u16 tx_pkt_prod;
	u16 tx_pkt_cons;
	u16 tx_bd_prod;
	u16 tx_bd_cons;
	union db_prod tx_db;
};

/* DMA memory the chip and the firmware use. Linux bnx2x_slowpath, in part. */
struct bnx2x_slowpath {
	union {
		struct function_start_data func_start;
	} func_rdata;
	struct client_init_ramrod_data q_rdata;
	struct eth_classify_rules_ramrod_data mac_rdata;
	struct eth_filter_rules_ramrod_data rx_mode_rdata;
	struct eth_rss_update_ramrod_data rss_rdata;
	u32 wb_comp;
	u32 wb_data[4];
};

struct bnx2x_common {
	u32 chip_id;
	u32 chip_port_mode;
	u32 int_block;
	u32 shmem_base;
	u32 shmem2_base;
	u32 mf_cfg_base;
	u32 hw_config;
	u32 bc_ver;
	u32 flash_size;
};

#define LINK_CONFIG_SIZE (MAX_PHYS - 1)
struct bnx2x_port {
	u32 pmf;
	u32 link_config[LINK_CONFIG_SIZE];
	u32 supported[LINK_CONFIG_SIZE];
	u32 advertising[LINK_CONFIG_SIZE];
	u32 phy_addr;
};

struct attn_route {
	u32 sig[5];
};

struct iro {
	u32 base;
	u16 m1;
	u16 m2;
	u16 m3;
	u16 size;
};

/* Completions of ramrods, set by the event queue and the receive completions */
#define BNX2X_SP_FUNC_START	BIT(0)
#define BNX2X_SP_FUNC_STOP	BIT(1)
#define BNX2X_SP_Q_SETUP	BIT(2)
#define BNX2X_SP_Q_HALT		BIT(3)
#define BNX2X_SP_Q_TERMINATE	BIT(4)
#define BNX2X_SP_Q_CFC_DEL	BIT(5)
#define BNX2X_SP_MAC		BIT(6)
#define BNX2X_SP_RX_MODE	BIT(7)
#define BNX2X_SP_RSS		BIT(8)

/* The CDU contexts: one ILT page, of which the one queue uses the first */
#define BNX2X_CONTEXT_SIZE	CDU_ILT_PAGE_SZ
#define BNX2X_ILT_LINES		17	/* CDU 1, QM 16 */

typedef struct z_stream_s z_stream;

struct bnx2x {
	u8 __iomem *regview;
	u8 __iomem *doorbells;
	u32 db_size;
	struct net_device *dev;
	void *context_os;	/* The NDIS adapter */

	u32 flags;
	u8 pf_num;
	u8 pfid;
	int mrrs;
	u8 mac_addr[ETH_ALEN];
	u32 mf_mode;
	u32 mf_sub_mode;
	u16 mf_ov;
	bool path_has_ovlan;
	struct bnx2x_common common;
	struct bnx2x_port port;
	struct link_params link_params;
	struct link_vars link_vars;
	u32 init_mode_flags;
	u32 load_code;
	int dmae_ready;
	u32 fw_seq;
	u16 fw_drv_pulse_wr_seq;
	u16 rx_ticks;
	u16 tx_ticks;
	u16 mtu;		/* of the client, as Linux dev->mtu */
	bool vlan_removal;	/* the chip strips 802.1Q tags it receives */
	int qm_cid_count;

	/* Interrupt block */
	u8 igu_dsb_id;
	u8 igu_base_sb;
	u8 igu_sb_cnt;
	u8 base_fw_ndsb;
	u32 attn_state;
	struct attn_route attn_group[MAX_DYNAMIC_ATTN_GRPS];
	u16 def_idx;
	u16 def_att_idx;

	/* The firmware file and what was made of it */
	const u8 *firmware;
	u32 firmware_size;
	u32 *init_data;
	struct raw_op *init_ops;
	u16 *init_ops_offsets;
	const u8 *tsem_int_table_data;
	const u8 *tsem_pram_data;
	const u8 *usem_int_table_data;
	const u8 *usem_pram_data;
	const u8 *xsem_int_table_data;
	const u8 *xsem_pram_data;
	const u8 *csem_int_table_data;
	const u8 *csem_pram_data;
	struct iro *iro_arr;
	void *gunzip_buf;
	dma_addr_t gunzip_mapping;
	int gunzip_outlen;
	z_stream *strm;

	/* In the adapter: their types come with bnx2x_init.h, which needs this one */
	struct bnx2x_ilt *ilt;
	struct ilt_line *ilt_lines;
	union cdu_context *context;
	dma_addr_t context_mapping;

	/* Slow path */
	struct bnx2x_slowpath *slowpath;
	dma_addr_t slowpath_mapping;
	struct host_sp_status_block *def_status_blk;
	dma_addr_t def_status_blk_mapping;
	struct eth_spe *spq;
	dma_addr_t spq_mapping;
	struct eth_spe *spq_prod_bd;
	struct eth_spe *spq_last_bd;
	u16 spq_prod_idx;
	__le16 *dsb_sp_prod;
	volatile LONG cq_spq_left;
	volatile LONG eq_spq_left;
	union event_ring_elem *eq_ring;
	dma_addr_t eq_mapping;
	u16 eq_cons;
	u16 eq_prod;
	__le16 *eq_cons_sb;
	volatile LONG sp_state;	/* BNX2X_SP_ bits: done */
	volatile bool int_enabled;	/* the IGU interrupts, and may be acknowledged */

	struct bnx2x_fastpath fp;
};

/* REGISTER ACCESS ************************************************************/

#define REG_RD(bp, offset)	READ_REGISTER_ULONG((PULONG)((bp)->regview + (offset)))
#define REG_RD8(bp, offset)	READ_REGISTER_UCHAR((PUCHAR)((bp)->regview + (offset)))
#define REG_RD16(bp, offset)	READ_REGISTER_USHORT((PUSHORT)((bp)->regview + (offset)))
#define REG_WR(bp, offset, val)	WRITE_REGISTER_ULONG((PULONG)((bp)->regview + (offset)), (u32)(val))
#define REG_WR8(bp, offset, val) WRITE_REGISTER_UCHAR((PUCHAR)((bp)->regview + (offset)), (u8)(val))
#define REG_WR16(bp, offset, val) WRITE_REGISTER_USHORT((PUSHORT)((bp)->regview + (offset)), (u16)(val))
#define REG_WR_RELAXED(bp, offset, val) REG_WR(bp, offset, val)
#define REG_WR16_RELAXED(bp, offset, val) REG_WR16(bp, offset, val)
#define DOORBELL_RELAXED(bp, cid, val) \
	WRITE_REGISTER_ULONG((PULONG)((bp)->doorbells + ((bp)->db_size * (cid))), (u32)(val))

/* PCI configuration space of the function, through NDIS (main.c) */
u32 Bnx2xReadConfig(struct bnx2x *bp, u32 offset, u32 size);
void Bnx2xWriteConfig(struct bnx2x *bp, u32 offset, u32 size, u32 value);

/* FUNCTIONS OF hw.c, FOR bnx2x_link.c ****************************************/

u32 bnx2x_fw_command(struct bnx2x *bp, u32 command, u32 param);
int bnx2x_get_gpio(struct bnx2x *bp, int gpio_num, u8 port);
int bnx2x_set_gpio(struct bnx2x *bp, int gpio_num, u32 mode, u8 port);
int bnx2x_set_mult_gpio(struct bnx2x *bp, u8 pins, u32 mode);
int bnx2x_set_gpio_int(struct bnx2x *bp, int gpio_num, u32 mode, u8 port);
void bnx2x_notify_link_changed(struct bnx2x *bp);
void bnx2x_read_dmae(struct bnx2x *bp, u32 src_addr, u32 len32);
void bnx2x_write_dmae(struct bnx2x *bp, dma_addr_t dma_addr, u32 dst_addr, u32 len32);
int bnx2x_acquire_hw_lock(struct bnx2x *bp, u32 resource);
int bnx2x_release_hw_lock(struct bnx2x *bp, u32 resource);

/* FUNCTIONS OF hw.c, FOR THE MINIPORT ****************************************/

/* The device, as the miniport sees it */
int bnx2x_probe(struct bnx2x *bp);
int bnx2x_load_firmware(struct bnx2x *bp, const u8 *data, u32 size);
void bnx2x_free_firmware(struct bnx2x *bp);
int bnx2x_nic_load(struct bnx2x *bp, bool msi, bool msix);
void bnx2x_nic_unload(struct bnx2x *bp);
void bnx2x_quiesce(struct bnx2x *bp);
void bnx2x_periodic(struct bnx2x *bp);
void bnx2x_poll_link(struct bnx2x *bp);
void bnx2x_slowpath_work(struct bnx2x *bp);
bool bnx2x_dsb_pending(struct bnx2x *bp);
void bnx2x_fastpath_sp_events(struct bnx2x *bp, union eth_rx_cqe *cqe);
int bnx2x_set_rx_mode(struct bnx2x *bp, bool promisc, bool allmulti, bool bcast, bool unicast);
void bnx2x_ack_fp(struct bnx2x *bp, bool enable);
void bnx2x_ack_dsb_disable(struct bnx2x *bp);
u32 bnx2x_read_isr(struct bnx2x *bp);
void bnx2x_update_rx_prod(struct bnx2x *bp, struct bnx2x_fastpath *fp,
			  u16 bd_prod, u16 rx_comp_prod, u16 rx_sge_prod);

static inline u32 reg_poll(struct bnx2x *bp, u32 reg, u32 expected, int ms, int wait)
{
	u32 val;

	do {
		val = REG_RD(bp, reg);
		if (val == expected)
			break;
		ms -= wait;
		msleep(wait);
	} while (ms > 0);

	return val;
}

/* Its inline functions need the definitions above */
#include "linux/bnx2x_init.h"
