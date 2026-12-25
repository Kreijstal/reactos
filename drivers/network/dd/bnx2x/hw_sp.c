/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Status blocks, the slow path (ramrods), loading and unloading
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *              Ported from Linux bnx2x_main.c, bnx2x_cmn.c and bnx2x_sp.c:
 *              Copyright (c) 2007-2013 Broadcom Corporation,
 *              Copyright (c) 2014 QLogic Corporation
 *
 * Linux sends ramrods through state machines of objects (bnx2x_sp.c). With one
 * queue and one MAC address the driver does without them: a ramrod is posted,
 * and the caller polls for its completion. Who polls is the one thread of
 * main.c that manages the hardware; it consumes the event queue itself. The
 * completions that come on the receive completion queue are found by the DPC
 * while the data path runs, and by Bnx2xPollReceive otherwise.
 */

#include "hw_internal.h"

#define SM_RX_ID		0
#define SM_TX_ID		1
#define ATTENTION_ID		4
#define HC_INDEX_ETH_FIRST_TX_CQ_CONS	HC_INDEX_ETH_TX_CQ_CONS_COS0
#define FIRST_TX_COS_INDEX	0
#define BNX2X_DEF_SB_ATT_IDX	0x0001
#define BNX2X_DEF_SB_IDX	0x0002
#define BNX2X_VF_ID_INVALID	0xFF
#define MULTI_MASK		0x7f

#define BNX2X_PMF_LINK_ASSERT \
	GENERAL_ATTEN_OFFSET(LINK_SYNC_ATTENTION_BIT_FUNC_0 + BP_FUNC(bp))
#define BNX2X_MC_ASSERT_BITS \
	(GENERAL_ATTEN_OFFSET(TSTORM_FATAL_ASSERT_ATTENTION_BIT) | \
	 GENERAL_ATTEN_OFFSET(USTORM_FATAL_ASSERT_ATTENTION_BIT) | \
	 GENERAL_ATTEN_OFFSET(CSTORM_FATAL_ASSERT_ATTENTION_BIT) | \
	 GENERAL_ATTEN_OFFSET(XSTORM_FATAL_ASSERT_ATTENTION_BIT))
#define BNX2X_MCP_ASSERT \
	GENERAL_ATTEN_OFFSET(MCP_FATAL_ASSERT_ATTENTION_BIT)

/* How long a ramrod may take, as Linux waits */
#define BNX2X_RAMROD_TIMEOUT_MS	5000

/* main.c, data.c: the receive completions, while the data path does not run */
void Bnx2xPollReceive(struct bnx2x *bp);

/* INTERRUPT BLOCK ************************************************************/

static void bnx2x_igu_ack_sb(struct bnx2x *bp, u8 igu_sb_id, u8 segment,
			     u16 index, u8 op, u8 update)
{
	u32 igu_addr = BAR_IGU_INTMEM + (IGU_CMD_INT_ACK_BASE + igu_sb_id)*8;
	struct igu_regular cmd_data = {0};

	cmd_data.sb_id_and_flags =
			((index << IGU_REGULAR_SB_INDEX_SHIFT) |
			 (segment << IGU_REGULAR_SEGMENT_ACCESS_SHIFT) |
			 (update << IGU_REGULAR_BUPDATE_SHIFT) |
			 (op << IGU_REGULAR_ENABLE_INT_SHIFT));

	REG_WR(bp, igu_addr, cmd_data.sb_id_and_flags);

	/* Make sure that ACK is written */
	barrier();
}

void bnx2x_ack_sb(struct bnx2x *bp, u8 igu_sb_id, u8 storm,
		  u16 index, u8 op, u8 update)
{
	u8 segment;

	if (CHIP_INT_MODE_IS_BC(bp))
		segment = storm;
	else if (igu_sb_id != bp->igu_dsb_id)
		segment = IGU_SEG_ACCESS_DEF;
	else if (storm == ATTENTION_ID)
		segment = IGU_SEG_ACCESS_ATTN;
	else
		segment = IGU_SEG_ACCESS_DEF;
	bnx2x_igu_ack_sb(bp, igu_sb_id, segment, index, op, update);
}

/* Linux bnx2x_igu_ack_int: which status blocks interrupt. Reading it masks them
 * until they are acknowledged with IGU_INT_ENABLE. Bit 0 is the default status
 * block, bit 1 the one of the queue. */
u32 bnx2x_read_isr(struct bnx2x *bp)
{
	u32 igu_addr = (BAR_IGU_INTMEM + IGU_REG_SISR_MDPC_WMASK_LSB_UPPER*8);

	return REG_RD(bp, igu_addr);
}

/* Lets the status block of the queue interrupt again, or not */
void bnx2x_ack_fp(struct bnx2x *bp, bool enable)
{
	struct bnx2x_fastpath *fp = &bp->fp;

	bnx2x_ack_sb(bp, fp->igu_sb_id, USTORM_ID,
		     le16_to_cpu(fp->status_blk->sb.running_index[SM_RX_ID]),
		     enable ? IGU_INT_ENABLE : IGU_INT_DISABLE, 1);
}

/* Masks the default status block, as Linux bnx2x_msix_sp_int does */
void bnx2x_ack_dsb_disable(struct bnx2x *bp)
{
	bnx2x_ack_sb(bp, bp->igu_dsb_id, USTORM_ID, 0, IGU_INT_DISABLE, 0);
}

void bnx2x_update_rx_prod(struct bnx2x *bp, struct bnx2x_fastpath *fp,
			  u16 bd_prod, u16 rx_comp_prod, u16 rx_sge_prod)
{
	struct ustorm_eth_rx_producers rx_prods = {0};
	u32 i;

	rx_prods.bd_prod = bd_prod;
	rx_prods.cqe_prod = rx_comp_prod;
	rx_prods.sge_prod = rx_sge_prod;

	/* The firmware may read the BDs right after the producers change */
	wmb();

	for (i = 0; i < sizeof(rx_prods)/4; i++)
		REG_WR_RELAXED(bp, fp->ustorm_rx_prods_offset + i * 4,
			       ((u32 *)&rx_prods)[i]);
}

static void bnx2x_igu_int_enable(struct bnx2x *bp)
{
	u32 val;
	bool msix = (bp->flags & USING_MSIX_FLAG) ? true : false;
	bool single_msix = (bp->flags & USING_SINGLE_MSIX_FLAG) ? true : false;
	bool msi = (bp->flags & USING_MSI_FLAG) ? true : false;

	val = REG_RD(bp, IGU_REG_PF_CONFIGURATION);

	if (msix) {
		val &= ~(IGU_PF_CONF_INT_LINE_EN |
			 IGU_PF_CONF_SINGLE_ISR_EN);
		val |= (IGU_PF_CONF_MSI_MSIX_EN |
			IGU_PF_CONF_ATTN_BIT_EN);

		if (single_msix)
			val |= IGU_PF_CONF_SINGLE_ISR_EN;
	} else if (msi) {
		val &= ~IGU_PF_CONF_INT_LINE_EN;
		val |= (IGU_PF_CONF_MSI_MSIX_EN |
			IGU_PF_CONF_ATTN_BIT_EN |
			IGU_PF_CONF_SINGLE_ISR_EN);
	} else {
		val &= ~IGU_PF_CONF_MSI_MSIX_EN;
		val |= (IGU_PF_CONF_INT_LINE_EN |
			IGU_PF_CONF_ATTN_BIT_EN |
			IGU_PF_CONF_SINGLE_ISR_EN);
	}

	/* Clean previous status - need to configure igu prior to ack*/
	if ((!msix) || single_msix) {
		REG_WR(bp, IGU_REG_PF_CONFIGURATION, val);
		bnx2x_read_isr(bp);
	}

	val |= IGU_PF_CONF_FUNC_EN;

	BNX2X_DEV_INFO("write 0x%x to IGU, mode %s\n",
		       val, (msix ? "MSI-X" : (msi ? "MSI" : "INTx")));

	REG_WR(bp, IGU_REG_PF_CONFIGURATION, val);

	/* The command register of PCI enables the line: NDIS left it so */
	barrier();

	/* init leading/trailing edge */
	val = 0xffff;
	REG_WR(bp, IGU_REG_TRAILING_EDGE_LATCH, val);
	REG_WR(bp, IGU_REG_LEADING_EDGE_LATCH, val);
}

static void bnx2x_igu_int_disable(struct bnx2x *bp)
{
	u32 val = REG_RD(bp, IGU_REG_PF_CONFIGURATION);

	val &= ~(IGU_PF_CONF_MSI_MSIX_EN |
		 IGU_PF_CONF_INT_LINE_EN |
		 IGU_PF_CONF_ATTN_BIT_EN);

	REG_WR(bp, IGU_REG_PF_CONFIGURATION, val);
	if (REG_RD(bp, IGU_REG_PF_CONFIGURATION) != val)
		BNX2X_ERR("BUG! Proper val not read from IGU!\n");
}

/* STATUS BLOCKS **************************************************************/

static void bnx2x_wr_fp_sb_data(struct bnx2x *bp, int fw_sb_id,
				u32 *sb_data_p, u32 data_size)
{
	u32 index;

	for (index = 0; index < data_size; index++)
		REG_WR(bp, BAR_CSTRORM_INTMEM +
			CSTORM_STATUS_BLOCK_DATA_OFFSET(fw_sb_id) +
			sizeof(u32)*index,
			*(sb_data_p + index));
}

static void bnx2x_zero_fp_sb(struct bnx2x *bp, int fw_sb_id)
{
	u32 *sb_data_p;
	u32 data_size = 0;
	struct hc_status_block_data_e2 sb_data_e2;

	/* disable the function first */
	memset(&sb_data_e2, 0, sizeof(struct hc_status_block_data_e2));
	sb_data_e2.common.state = SB_DISABLED;
	sb_data_e2.common.p_func.vf_valid = false;
	sb_data_p = (u32 *)&sb_data_e2;
	data_size = sizeof(struct hc_status_block_data_e2)/sizeof(u32);

	bnx2x_wr_fp_sb_data(bp, fw_sb_id, sb_data_p, data_size);

	bnx2x_fill(bp, BAR_CSTRORM_INTMEM +
			CSTORM_STATUS_BLOCK_OFFSET(fw_sb_id), 0,
			CSTORM_STATUS_BLOCK_SIZE);
	bnx2x_fill(bp, BAR_CSTRORM_INTMEM +
			CSTORM_SYNC_BLOCK_OFFSET(fw_sb_id), 0,
			CSTORM_SYNC_BLOCK_SIZE);
}

static void bnx2x_wr_sp_sb_data(struct bnx2x *bp,
		struct hc_sp_status_block_data *sp_sb_data)
{
	int func = BP_FUNC(bp);
	u32 i;

	for (i = 0; i < sizeof(struct hc_sp_status_block_data)/sizeof(u32); i++)
		REG_WR(bp, BAR_CSTRORM_INTMEM +
			CSTORM_SP_STATUS_BLOCK_DATA_OFFSET(func) +
			i*sizeof(u32),
			*((u32 *)sp_sb_data + i));
}

static void bnx2x_zero_sp_sb(struct bnx2x *bp)
{
	int func = BP_FUNC(bp);
	struct hc_sp_status_block_data sp_sb_data;

	memset(&sp_sb_data, 0, sizeof(struct hc_sp_status_block_data));

	sp_sb_data.state = SB_DISABLED;
	sp_sb_data.p_func.vf_valid = false;

	bnx2x_wr_sp_sb_data(bp, &sp_sb_data);

	bnx2x_fill(bp, BAR_CSTRORM_INTMEM +
			CSTORM_SP_STATUS_BLOCK_OFFSET(func), 0,
			CSTORM_SP_STATUS_BLOCK_SIZE);
	bnx2x_fill(bp, BAR_CSTRORM_INTMEM +
			CSTORM_SP_SYNC_BLOCK_OFFSET(func), 0,
			CSTORM_SP_SYNC_BLOCK_SIZE);
}

static void bnx2x_setup_ndsb_state_machine(struct hc_status_block_sm *hc_sm,
					   int igu_sb_id, int igu_seg_id)
{
	hc_sm->igu_sb_id = igu_sb_id;
	hc_sm->igu_seg_id = igu_seg_id;
	hc_sm->timer_value = 0xFF;
	hc_sm->time_to_expire = 0xFFFFFFFF;
}

static void bnx2x_map_sb_state_machines(struct hc_index_data *index_data)
{
	/* zero out state machine indices */
	/* rx indices */
	index_data[HC_INDEX_ETH_RX_CQ_CONS].flags &= ~HC_INDEX_DATA_SM_ID;

	/* tx indices */
	index_data[HC_INDEX_OOO_TX_CQ_CONS].flags &= ~HC_INDEX_DATA_SM_ID;
	index_data[HC_INDEX_ETH_TX_CQ_CONS_COS0].flags &= ~HC_INDEX_DATA_SM_ID;
	index_data[HC_INDEX_ETH_TX_CQ_CONS_COS1].flags &= ~HC_INDEX_DATA_SM_ID;
	index_data[HC_INDEX_ETH_TX_CQ_CONS_COS2].flags &= ~HC_INDEX_DATA_SM_ID;

	/* map indices */
	/* rx indices */
	index_data[HC_INDEX_ETH_RX_CQ_CONS].flags |=
		SM_RX_ID << HC_INDEX_DATA_SM_ID_SHIFT;

	/* tx indices */
	index_data[HC_INDEX_OOO_TX_CQ_CONS].flags |=
		SM_TX_ID << HC_INDEX_DATA_SM_ID_SHIFT;
	index_data[HC_INDEX_ETH_TX_CQ_CONS_COS0].flags |=
		SM_TX_ID << HC_INDEX_DATA_SM_ID_SHIFT;
	index_data[HC_INDEX_ETH_TX_CQ_CONS_COS1].flags |=
		SM_TX_ID << HC_INDEX_DATA_SM_ID_SHIFT;
	index_data[HC_INDEX_ETH_TX_CQ_CONS_COS2].flags |=
		SM_TX_ID << HC_INDEX_DATA_SM_ID_SHIFT;
}

static void bnx2x_init_sb(struct bnx2x *bp, dma_addr_t mapping, int vfid,
			  u8 vf_valid, int fw_sb_id, int igu_sb_id)
{
	int igu_seg_id;
	struct hc_status_block_data_e2 sb_data_e2;
	struct hc_status_block_sm  *hc_sm_p;
	int data_size;
	u32 *sb_data_p;

	if (CHIP_INT_MODE_IS_BC(bp))
		igu_seg_id = HC_SEG_ACCESS_NORM;
	else
		igu_seg_id = IGU_SEG_ACCESS_NORM;

	bnx2x_zero_fp_sb(bp, fw_sb_id);

	memset(&sb_data_e2, 0, sizeof(struct hc_status_block_data_e2));
	sb_data_e2.common.state = SB_ENABLED;
	sb_data_e2.common.p_func.pf_id = BP_FUNC(bp);
	sb_data_e2.common.p_func.vf_id = vfid;
	sb_data_e2.common.p_func.vf_valid = vf_valid;
	sb_data_e2.common.p_func.vnic_id = BP_VN(bp);
	sb_data_e2.common.same_igu_sb_1b = true;
	sb_data_e2.common.host_sb_addr.hi = U64_HI(mapping);
	sb_data_e2.common.host_sb_addr.lo = U64_LO(mapping);
	hc_sm_p = sb_data_e2.common.state_machine;
	sb_data_p = (u32 *)&sb_data_e2;
	data_size = sizeof(struct hc_status_block_data_e2)/sizeof(u32);
	bnx2x_map_sb_state_machines(sb_data_e2.index_data);

	bnx2x_setup_ndsb_state_machine(&hc_sm_p[SM_RX_ID],
				       igu_sb_id, igu_seg_id);
	bnx2x_setup_ndsb_state_machine(&hc_sm_p[SM_TX_ID],
				       igu_sb_id, igu_seg_id);

	/* write indices to HW - PCI guarantees endianity of regpairs */
	bnx2x_wr_fp_sb_data(bp, fw_sb_id, sb_data_p, data_size);
}

static void storm_memset_hc_timeout(struct bnx2x *bp, u8 fw_sb_id,
				    u8 sb_index, u8 ticks)
{
	u32 addr = BAR_CSTRORM_INTMEM +
		   CSTORM_STATUS_BLOCK_DATA_TIMEOUT_OFFSET(fw_sb_id, sb_index);

	REG_WR8(bp, addr, ticks);
}

static void storm_memset_hc_disable(struct bnx2x *bp, u16 fw_sb_id,
				    u8 sb_index, u8 disable)
{
	u32 enable_flag = disable ? 0 : (1 << HC_INDEX_DATA_HC_ENABLED_SHIFT);
	u32 addr = BAR_CSTRORM_INTMEM +
		   CSTORM_STATUS_BLOCK_DATA_FLAGS_OFFSET(fw_sb_id, sb_index);
	u8 flags = REG_RD8(bp, addr);

	/* clear and set */
	flags &= ~HC_INDEX_DATA_HC_ENABLED;
	flags |= enable_flag;
	REG_WR8(bp, addr, flags);
}

static void bnx2x_update_coalesce_sb_index(struct bnx2x *bp, u8 fw_sb_id,
					   u8 sb_index, u8 disable, u16 usec)
{
	u8 ticks = (u8)(usec / BNX2X_BTR);

	storm_memset_hc_timeout(bp, fw_sb_id, sb_index, ticks);

	disable = disable ? 1 : (usec ? 0 : 1);
	storm_memset_hc_disable(bp, fw_sb_id, sb_index, disable);
}

static void bnx2x_update_coalesce_sb(struct bnx2x *bp, u8 fw_sb_id,
				     u16 tx_usec, u16 rx_usec)
{
	bnx2x_update_coalesce_sb_index(bp, fw_sb_id, HC_INDEX_ETH_RX_CQ_CONS,
				       false, rx_usec);
	bnx2x_update_coalesce_sb_index(bp, fw_sb_id,
				       HC_INDEX_ETH_TX_CQ_CONS_COS0, false,
				       tx_usec);
	bnx2x_update_coalesce_sb_index(bp, fw_sb_id,
				       HC_INDEX_ETH_TX_CQ_CONS_COS1, false,
				       tx_usec);
	bnx2x_update_coalesce_sb_index(bp, fw_sb_id,
				       HC_INDEX_ETH_TX_CQ_CONS_COS2, false,
				       tx_usec);
}

static void bnx2x_init_def_sb(struct bnx2x *bp)
{
	struct host_sp_status_block *def_sb = bp->def_status_blk;
	dma_addr_t mapping = bp->def_status_blk_mapping;
	int igu_sp_sb_index;
	int igu_seg_id;
	int port = BP_PORT(bp);
	int func = BP_FUNC(bp);
	int reg_offset, reg_offset_en5;
	u64 section;
	int index;
	struct hc_sp_status_block_data sp_sb_data;

	memset(&sp_sb_data, 0, sizeof(struct hc_sp_status_block_data));

	if (CHIP_INT_MODE_IS_BC(bp)) {
		igu_sp_sb_index = DEF_SB_IGU_ID;
		igu_seg_id = HC_SEG_ACCESS_DEF;
	} else {
		igu_sp_sb_index = bp->igu_dsb_id;
		igu_seg_id = IGU_SEG_ACCESS_DEF;
	}

	/* ATTN */
	section = ((u64)mapping) + offsetof(struct host_sp_status_block,
					    atten_status_block);
	def_sb->atten_status_block.status_block_id = igu_sp_sb_index;

	bp->attn_state = 0;

	reg_offset = (port ? MISC_REG_AEU_ENABLE1_FUNC_1_OUT_0 :
			     MISC_REG_AEU_ENABLE1_FUNC_0_OUT_0);
	reg_offset_en5 = (port ? MISC_REG_AEU_ENABLE5_FUNC_1_OUT_0 :
				 MISC_REG_AEU_ENABLE5_FUNC_0_OUT_0);
	for (index = 0; index < MAX_DYNAMIC_ATTN_GRPS; index++) {
		int sindex;
		/* take care of sig[0]..sig[4] */
		for (sindex = 0; sindex < 4; sindex++)
			bp->attn_group[index].sig[sindex] =
			   REG_RD(bp, reg_offset + sindex*0x4 + 0x10*index);

		/*
		 * enable5 is separate from the rest of the registers,
		 * and therefore the address skip is 4
		 * and not 16 between the different groups
		 */
		bp->attn_group[index].sig[4] = REG_RD(bp,
					reg_offset_en5 + 0x4*index);
	}

	REG_WR(bp, IGU_REG_ATTN_MSG_ADDR_L, U64_LO(section));
	REG_WR(bp, IGU_REG_ATTN_MSG_ADDR_H, U64_HI(section));

	section = ((u64)mapping) + offsetof(struct host_sp_status_block,
					    sp_sb);

	bnx2x_zero_sp_sb(bp);

	/* PCI guarantees endianity of regpairs */
	sp_sb_data.state		= SB_ENABLED;
	sp_sb_data.host_sb_addr.lo	= U64_LO(section);
	sp_sb_data.host_sb_addr.hi	= U64_HI(section);
	sp_sb_data.igu_sb_id		= igu_sp_sb_index;
	sp_sb_data.igu_seg_id		= igu_seg_id;
	sp_sb_data.p_func.pf_id		= func;
	sp_sb_data.p_func.vnic_id	= BP_VN(bp);
	sp_sb_data.p_func.vf_id		= 0xff;

	bnx2x_wr_sp_sb_data(bp, &sp_sb_data);

	bnx2x_ack_sb(bp, bp->igu_dsb_id, USTORM_ID, 0, IGU_INT_ENABLE, 0);
}

static u16 bnx2x_update_dsb_idx(struct bnx2x *bp)
{
	struct host_sp_status_block *def_sb = bp->def_status_blk;
	u16 rc = 0;

	barrier(); /* status block is written to by the chip */
	if (bp->def_att_idx != def_sb->atten_status_block.attn_bits_index) {
		bp->def_att_idx = def_sb->atten_status_block.attn_bits_index;
		rc |= BNX2X_DEF_SB_ATT_IDX;
	}

	if (bp->def_idx != def_sb->sp_sb.running_index) {
		bp->def_idx = def_sb->sp_sb.running_index;
		rc |= BNX2X_DEF_SB_IDX;
	}

	/* Do not reorder: indices reading should complete before handling */
	barrier();
	return rc;
}

/* Whether the default status block moved since it was last handled: the chip
 * writes it whether or not its interrupt is armed */
bool bnx2x_dsb_pending(struct bnx2x *bp)
{
	struct host_sp_status_block *def_sb = bp->def_status_blk;

	barrier();
	return bp->def_att_idx != def_sb->atten_status_block.attn_bits_index ||
	       bp->def_idx != def_sb->sp_sb.running_index;
}

/* THE QUEUE AND ITS RINGS ****************************************************/

/* Linux bnx2x_init_eth_fp, bnx2x_init_rx_rings and bnx2x_init_tx_ring_one, for
 * the rings themselves. data.c puts the buffers in. */
static void bnx2x_init_eth_fp(struct bnx2x *bp)
{
	struct bnx2x_fastpath *fp = &bp->fp;
	int i;

	fp->cid = 0;
	fp->igu_sb_id = bp->igu_base_sb;
	fp->fw_sb_id = bp->base_fw_ndsb;
	/* We want Client ID to be the same as IGU SB ID for 57712 */
	fp->cl_id = fp->igu_sb_id;
	fp->cl_qzone_id = fp->cl_id;
	fp->ustorm_rx_prods_offset = BAR_USTRORM_INTMEM +
				     USTORM_RX_PRODS_E2_OFFSET(fp->cl_qzone_id);
	fp->rx_cons_sb = &fp->status_blk->sb.index_values[HC_INDEX_ETH_RX_CQ_CONS];
	fp->tx_cons_sb = &fp->status_blk->sb.index_values[HC_INDEX_ETH_FIRST_TX_CQ_CONS];

	memset(fp->status_blk, 0, sizeof(*fp->status_blk));
	bnx2x_init_sb(bp, fp->status_blk_mapping, BNX2X_VF_ID_INVALID, false,
		      fp->fw_sb_id, fp->igu_sb_id);

	/* "next page" elements of the BD rings */
	for (i = 1; i <= NUM_RX_RINGS; i++) {
		struct eth_rx_bd *rx_bd;

		rx_bd = &fp->rx_desc_ring[RX_DESC_CNT * i - 2];
		rx_bd->addr_hi =
			cpu_to_le32(U64_HI(fp->rx_desc_mapping +
				    BCM_PAGE_SIZE*(i % NUM_RX_RINGS)));
		rx_bd->addr_lo =
			cpu_to_le32(U64_LO(fp->rx_desc_mapping +
				    BCM_PAGE_SIZE*(i % NUM_RX_RINGS)));
	}

	for (i = 1; i <= NUM_RCQ_RINGS; i++) {
		struct eth_rx_cqe_next_page *nextpg;

		nextpg = (struct eth_rx_cqe_next_page *)
			&fp->rx_comp_ring[RCQ_DESC_CNT * i - 1];
		nextpg->addr_hi =
			cpu_to_le32(U64_HI(fp->rx_comp_mapping +
				   BCM_PAGE_SIZE*(i % NUM_RCQ_RINGS)));
		nextpg->addr_lo =
			cpu_to_le32(U64_LO(fp->rx_comp_mapping +
				   BCM_PAGE_SIZE*(i % NUM_RCQ_RINGS)));
	}

	/* Every completion is "not written yet" until the chip writes it */
	for (i = 0; i < (int)NUM_RCQ_BD; i++) {
		if ((i & MAX_RCQ_DESC_CNT) != MAX_RCQ_DESC_CNT)
			BNX2X_SEED_CQE(&fp->rx_comp_ring[i].fast_path_cqe);
	}
	fp->rx_bd_cons = 0;
	fp->rx_comp_cons = 0;

	for (i = 1; i <= NUM_TX_RINGS; i++) {
		struct eth_tx_next_bd *tx_next_bd =
			&fp->tx_desc_ring[TX_DESC_CNT * i - 1].next_bd;

		tx_next_bd->addr_hi =
			cpu_to_le32(U64_HI(fp->tx_desc_mapping +
				    BCM_PAGE_SIZE*(i % NUM_TX_RINGS)));
		tx_next_bd->addr_lo =
			cpu_to_le32(U64_LO(fp->tx_desc_mapping +
				    BCM_PAGE_SIZE*(i % NUM_TX_RINGS)));
	}

	*fp->tx_cons_sb = cpu_to_le16(0);
	fp->tx_db.raw = 0;
	SET_FLAG(fp->tx_db.data.header.header, DOORBELL_HDR_DB_TYPE, 1);
	fp->tx_db.data.zero_fill1 = 0;
	fp->tx_db.data.prod = 0;
	fp->tx_pkt_prod = 0;
	fp->tx_pkt_cons = 0;
	fp->tx_bd_prod = 0;
	fp->tx_bd_cons = 0;
}

static void bnx2x_set_ctx_validation(struct bnx2x *bp, struct eth_context *cxt,
				     u32 cid)
{
	/* ustorm cxt validation */
	cxt->ustorm_ag_context.cdu_usage =
		CDU_RSRVD_VALUE_TYPE_A(HW_CID(bp, cid),
			CDU_REGION_NUMBER_UCM_AG, ETH_CONNECTION_TYPE);
	/* xcontext validation */
	cxt->xstorm_ag_context.cdu_reserved =
		CDU_RSRVD_VALUE_TYPE_A(HW_CID(bp, cid),
			CDU_REGION_NUMBER_XCM_AG, ETH_CONNECTION_TYPE);
}

/* SLOW PATH QUEUE AND EVENT QUEUE ********************************************/

static void __storm_memset_struct(struct bnx2x *bp, u32 addr, size_t size,
				  u32 *data)
{
	size_t i;

	for (i = 0; i < size/4; i++)
		REG_WR(bp, addr + (i * 4), data[i]);
}

static void storm_memset_spq_addr(struct bnx2x *bp, dma_addr_t mapping,
				  u16 abs_fid)
{
	u32 addr = XSEM_REG_FAST_MEMORY + XSTORM_SPQ_PAGE_BASE_OFFSET(abs_fid);

	REG_WR(bp, addr, U64_LO(mapping));
	REG_WR(bp, addr + 4, U64_HI(mapping));
}

static void storm_memset_vf_to_pf(struct bnx2x *bp, u16 abs_fid, u16 pf_id)
{
	REG_WR8(bp, BAR_XSTRORM_INTMEM + XSTORM_VF_TO_PF_OFFSET(abs_fid), pf_id);
	REG_WR8(bp, BAR_CSTRORM_INTMEM + CSTORM_VF_TO_PF_OFFSET(abs_fid), pf_id);
	REG_WR8(bp, BAR_TSTRORM_INTMEM + TSTORM_VF_TO_PF_OFFSET(abs_fid), pf_id);
	REG_WR8(bp, BAR_USTRORM_INTMEM + USTORM_VF_TO_PF_OFFSET(abs_fid), pf_id);
}

static void storm_memset_func_en(struct bnx2x *bp, u16 abs_fid, u8 enable)
{
	REG_WR8(bp, BAR_XSTRORM_INTMEM + XSTORM_FUNC_EN_OFFSET(abs_fid), enable);
	REG_WR8(bp, BAR_CSTRORM_INTMEM + CSTORM_FUNC_EN_OFFSET(abs_fid), enable);
	REG_WR8(bp, BAR_TSTRORM_INTMEM + TSTORM_FUNC_EN_OFFSET(abs_fid), enable);
	REG_WR8(bp, BAR_USTRORM_INTMEM + USTORM_FUNC_EN_OFFSET(abs_fid), enable);
}

static void storm_memset_eq_data(struct bnx2x *bp,
				 struct event_ring_data *eq_data, u16 pfid)
{
	size_t size = sizeof(struct event_ring_data);
	u32 addr = BAR_CSTRORM_INTMEM + CSTORM_EVENT_RING_DATA_OFFSET(pfid);

	__storm_memset_struct(bp, addr, size, (u32 *)eq_data);
}

static void storm_memset_eq_prod(struct bnx2x *bp, u16 eq_prod, u16 pfid)
{
	u32 addr = BAR_CSTRORM_INTMEM + CSTORM_EVENT_RING_PROD_OFFSET(pfid);

	REG_WR16(bp, addr, eq_prod);
}

static void bnx2x_init_sp_ring(struct bnx2x *bp)
{
	InterlockedExchange(&bp->cq_spq_left, MAX_SPQ_PENDING);

	bp->spq_prod_idx = 0;
	bp->dsb_sp_prod = BNX2X_SP_DSB_INDEX;
	bp->spq_prod_bd = bp->spq;
	bp->spq_last_bd = bp->spq_prod_bd + MAX_SP_DESC_CNT;
}

static void bnx2x_init_eq_ring(struct bnx2x *bp)
{
	int i;

	for (i = 1; i <= NUM_EQ_PAGES; i++) {
		union event_ring_elem *elem =
			&bp->eq_ring[EQ_DESC_CNT_PAGE * i - 1];

		elem->next_page.addr.hi =
			cpu_to_le32(U64_HI(bp->eq_mapping +
				   BCM_PAGE_SIZE * (i % NUM_EQ_PAGES)));
		elem->next_page.addr.lo =
			cpu_to_le32(U64_LO(bp->eq_mapping +
				   BCM_PAGE_SIZE*(i % NUM_EQ_PAGES)));
	}
	bp->eq_cons = 0;
	bp->eq_prod = NUM_EQ_DESC;
	bp->eq_cons_sb = BNX2X_EQ_INDEX;
	/* we want a warning message before it gets wrought... */
	InterlockedExchange(&bp->eq_spq_left,
		min_t(int, MAX_SP_DESC_CNT - MAX_SPQ_PENDING, NUM_EQ_DESC) - 1);
}

static struct eth_spe *bnx2x_sp_get_next(struct bnx2x *bp)
{
	struct eth_spe *next_spe = bp->spq_prod_bd;

	if (bp->spq_prod_bd == bp->spq_last_bd) {
		bp->spq_prod_bd = bp->spq;
		bp->spq_prod_idx = 0;
	} else {
		bp->spq_prod_bd++;
		bp->spq_prod_idx++;
	}
	return next_spe;
}

static void bnx2x_sp_prod_update(struct bnx2x *bp)
{
	int func = BP_FUNC(bp);

	/* The element is in memory before the producer is */
	mb();

	REG_WR16_RELAXED(bp, BAR_XSTRORM_INTMEM + XSTORM_SPQ_PROD_OFFSET(func),
			 bp->spq_prod_idx);
}

static bool bnx2x_is_contextless_ramrod(int cmd, int cmd_type)
{
	if ((cmd_type == NONE_CONNECTION_TYPE) ||
	    (cmd == RAMROD_CMD_ID_ETH_FORWARD_SETUP) ||
	    (cmd == RAMROD_CMD_ID_ETH_CLASSIFICATION_RULES) ||
	    (cmd == RAMROD_CMD_ID_ETH_FILTER_RULES) ||
	    (cmd == RAMROD_CMD_ID_ETH_MULTICAST_RULES) ||
	    (cmd == RAMROD_CMD_ID_ETH_SET_MAC) ||
	    (cmd == RAMROD_CMD_ID_ETH_RSS_UPDATE))
		return true;
	else
		return false;
}

/* Posts a ramrod. Only the thread that manages the hardware calls it. */
static int bnx2x_sp_post(struct bnx2x *bp, int command, int cid,
			 u32 data_hi, u32 data_lo, int cmd_type)
{
	struct eth_spe *spe;
	u16 type;
	bool common = bnx2x_is_contextless_ramrod(command, cmd_type);

	if (common) {
		if (!bp->eq_spq_left) {
			BNX2X_ERR("BUG! EQ ring full!\n");
			return -EBUSY;
		}
	} else if (!bp->cq_spq_left) {
		BNX2X_ERR("BUG! SPQ ring full!\n");
		return -EBUSY;
	}

	spe = bnx2x_sp_get_next(bp);

	/* CID needs port number to be encoded int it */
	spe->hdr.conn_and_cmd_data =
			cpu_to_le32((command << SPE_HDR_CMD_ID_SHIFT) |
				    HW_CID(bp, cid));

	type = (cmd_type << SPE_HDR_CONN_TYPE_SHIFT) & SPE_HDR_CONN_TYPE;
	type |= ((BP_FUNC(bp) << SPE_HDR_FUNCTION_ID_SHIFT) &
		 SPE_HDR_FUNCTION_ID);

	spe->hdr.type = cpu_to_le16(type);

	spe->data.update_data_addr.hi = cpu_to_le32(data_hi);
	spe->data.update_data_addr.lo = cpu_to_le32(data_lo);

	if (common)
		InterlockedDecrement(&bp->eq_spq_left);
	else
		InterlockedDecrement(&bp->cq_spq_left);

	bnx2x_sp_prod_update(bp);
	return 0;
}

/* A ramrod of the queue completed on the receive completion queue. Linux
 * bnx2x_sp_event, called by whoever consumes that queue. */
void bnx2x_fastpath_sp_events(struct bnx2x *bp, union eth_rx_cqe *rr_cqe)
{
	int command = CQE_CMD(rr_cqe->ramrod_cqe.conn_and_cmd_data);
	LONG bit;

	switch (command) {
	case RAMROD_CMD_ID_ETH_CLIENT_SETUP:
		bit = BNX2X_SP_Q_SETUP;
		break;
	case RAMROD_CMD_ID_ETH_HALT:
		bit = BNX2X_SP_Q_HALT;
		break;
	case RAMROD_CMD_ID_ETH_TERMINATE:
		bit = BNX2X_SP_Q_TERMINATE;
		break;
	default:
		BNX2X_ERR("unexpected MC reply (%d) on the queue\n", command);
		return;
	}

	InterlockedIncrement(&bp->cq_spq_left);
	InterlockedOr(&bp->sp_state, bit);
}

static void bnx2x_update_eq_prod(struct bnx2x *bp, u16 prod)
{
	storm_memset_eq_prod(bp, prod, BP_FUNC(bp));
}

/* Linux bnx2x_eq_int: the completions of the event queue */
static void bnx2x_eq_int(struct bnx2x *bp)
{
	u16 hw_cons, sw_cons, sw_prod;
	union event_ring_elem *elem;
	u8 opcode;
	int spqe_cnt = 0;
	LONG bit;

	hw_cons = le16_to_cpu(*(volatile __le16 *)bp->eq_cons_sb);

	/* The hw_cos range is 1-255, 257 - the sw_cons range is 0-254, 256.
	 * when we get the next-page we need to adjust so the loop
	 * condition below will be met. The next element is the size of a
	 * regular element and hence incrementing by 1
	 */
	if ((hw_cons & EQ_DESC_MAX_PAGE) == EQ_DESC_MAX_PAGE)
		hw_cons++;

	sw_cons = bp->eq_cons;
	sw_prod = bp->eq_prod;

	rmb();

	for (; sw_cons != hw_cons;
	      sw_prod = NEXT_EQ_IDX(sw_prod), sw_cons = NEXT_EQ_IDX(sw_cons)) {

		elem = &bp->eq_ring[EQ_DESC(sw_cons)];
		opcode = elem->message.opcode;
		bit = 0;

		switch (opcode) {
		case EVENT_RING_OPCODE_STAT_QUERY:
			break;
		case EVENT_RING_OPCODE_CFC_DEL:
			bit = BNX2X_SP_Q_CFC_DEL;
			break;
		case EVENT_RING_OPCODE_FUNCTION_START:
			bit = BNX2X_SP_FUNC_START;
			break;
		case EVENT_RING_OPCODE_FUNCTION_STOP:
			bit = BNX2X_SP_FUNC_STOP;
			break;
		case EVENT_RING_OPCODE_RSS_UPDATE_RULES:
			bit = BNX2X_SP_RSS;
			break;
		case EVENT_RING_OPCODE_CLASSIFICATION_RULES:
			bit = BNX2X_SP_MAC;
			break;
		case EVENT_RING_OPCODE_FILTERS_RULES:
			bit = BNX2X_SP_RX_MODE;
			break;
		default:
			BNX2X_ERR("Unknown EQ event %d\n", elem->message.opcode);
			break;
		}
		if (bit)
			InterlockedOr(&bp->sp_state, bit);
		spqe_cnt++;
	}

	InterlockedExchangeAdd(&bp->eq_spq_left, spqe_cnt);

	bp->eq_cons = sw_cons;
	bp->eq_prod = sw_prod;

	/* Make sure that above mem writes were issued towards the memory */
	wmb();

	/* update producer */
	bnx2x_update_eq_prod(bp, bp->eq_prod);
}

/* Waits for a ramrod to complete, as Linux bnx2x_state_wait does */
static int bnx2x_wait_ramrod(struct bnx2x *bp, LONG bit, const char *what)
{
	int ms;

	for (ms = 0; ms < BNX2X_RAMROD_TIMEOUT_MS; ms++) {
		bnx2x_eq_int(bp);
		Bnx2xPollReceive(bp);
		if (InterlockedAnd(&bp->sp_state, ~bit) & bit)
			return 0;
		if (ms < 10)
			udelay(100);
		else
			msleep(1);
	}

	BNX2X_ERR("timeout waiting for the %s ramrod (EQ cons %u, SB %u)\n",
		  what, bp->eq_cons, le16_to_cpu(*bp->eq_cons_sb));
	return -EBUSY;
}

/* FUNCTION *******************************************************************/

static void bnx2x_init_internal_common(struct bnx2x *bp)
{
	int i;

	/* Zero this manually as its initialization is
	   currently missing in the initTool */
	for (i = 0; i < (USTORM_AGG_DATA_SIZE >> 2); i++)
		REG_WR(bp, BAR_USTRORM_INTMEM +
		       USTORM_AGG_DATA_OFFSET + i * 4, 0);

	REG_WR8(bp, BAR_CSTRORM_INTMEM + CSTORM_IGU_MODE_OFFSET,
		CHIP_INT_MODE_IS_BC(bp) ?
		HC_IGU_BC_MODE : HC_IGU_NBC_MODE);
}

/* Linux bnx2x_pf_init and bnx2x_func_init. Without multi-function there is
 * no congestion management to set up. */
static void bnx2x_pf_init(struct bnx2x *bp)
{
	struct event_ring_data eq_data = { {0} };
	int func = BP_FUNC(bp);

	/* reset IGU PF statistics: MSIX + ATTN */
	/* PF */
	REG_WR(bp, IGU_REG_STATISTIC_NUM_MESSAGE_SENT +
		   BNX2X_IGU_STAS_MSG_VF_CNT*4 +
		   (CHIP_MODE_IS_4_PORT(bp) ?
			BP_FUNC(bp) : BP_VN(bp))*4, 0);
	/* ATTN */
	REG_WR(bp, IGU_REG_STATISTIC_NUM_MESSAGE_SENT +
		   BNX2X_IGU_STAS_MSG_VF_CNT*4 +
		   BNX2X_IGU_STAS_MSG_PF_CNT*4 +
		   (CHIP_MODE_IS_4_PORT(bp) ?
			BP_FUNC(bp) : BP_VN(bp))*4, 0);

	/* Enable the function in the FW */
	storm_memset_vf_to_pf(bp, func, func);
	storm_memset_func_en(bp, func, 1);

	/* spq */
	storm_memset_spq_addr(bp, bp->spq_mapping, func);
	REG_WR(bp, XSEM_REG_FAST_MEMORY + XSTORM_SPQ_PROD_OFFSET(func),
	       bp->spq_prod_idx);

	/* The rate is not known before the link is up: 10 Gb/s, as Linux */
	bp->link_vars.line_speed = SPEED_10000;

	/* init Event Queue - PCI bus guarantees correct endianity*/
	eq_data.base_addr.hi = U64_HI(bp->eq_mapping);
	eq_data.base_addr.lo = U64_LO(bp->eq_mapping);
	eq_data.producer = bp->eq_prod;
	eq_data.index_id = HC_SP_INDEX_EQ_CONS;
	eq_data.sb_id = DEF_SB_ID;
	storm_memset_eq_data(bp, &eq_data, BP_FUNC(bp));
}

static int bnx2x_func_start(struct bnx2x *bp)
{
	struct function_start_data *rdata = &bp->slowpath->func_rdata.func_start;
	dma_addr_t data_mapping = bnx2x_sp_mapping(bp, func_rdata);
	int rc;

	memset(rdata, 0, sizeof(*rdata));

	/* Fill the ramrod data with provided parameters */
	rdata->function_mode	= (u8)bp->mf_mode;
	rdata->sd_vlan_tag	= cpu_to_le16(bp->mf_ov);
	rdata->path_id		= BP_PATH(bp);
	rdata->network_cos_mode	= STATIC_COS;
	rdata->dmae_cmd_id	= BNX2X_FW_DMAE_C;
	rdata->inner_rss	= 1;
	rdata->sd_vlan_eth_type	= cpu_to_le16(0x8100);

	rc = bnx2x_sp_post(bp, RAMROD_CMD_ID_COMMON_FUNCTION_START, 0,
			   U64_HI(data_mapping), U64_LO(data_mapping),
			   NONE_CONNECTION_TYPE);
	if (rc)
		return rc;
	return bnx2x_wait_ramrod(bp, BNX2X_SP_FUNC_START, "FUNCTION_START");
}

static int bnx2x_func_stop(struct bnx2x *bp)
{
	int rc;

	rc = bnx2x_sp_post(bp, RAMROD_CMD_ID_COMMON_FUNCTION_STOP, 0, 0, 0,
			   NONE_CONNECTION_TYPE);
	if (rc)
		return rc;
	return bnx2x_wait_ramrod(bp, BNX2X_SP_FUNC_STOP, "FUNCTION_STOP");
}

/* Linux bnx2x_setup_queue for the leading queue: INIT (no ramrod), then SETUP.
 * No TPA; VLAN stripping as configured (Linux always strips). */
static int bnx2x_setup_queue(struct bnx2x *bp)
{
	struct bnx2x_fastpath *fp = &bp->fp;
	struct client_init_ramrod_data *data = &bp->slowpath->q_rdata;
	dma_addr_t data_mapping = bnx2x_sp_mapping(bp, q_rdata);
	u16 hc_usec;
	int rc;

	/* reset IGU state */
	bnx2x_ack_sb(bp, fp->igu_sb_id, USTORM_ID, 0, IGU_INT_ENABLE, 0);

	/* INIT: host coalescing and the context validation */
	hc_usec = bp->tx_ticks;
	bnx2x_update_coalesce_sb_index(bp, fp->fw_sb_id,
				       HC_INDEX_ETH_FIRST_TX_CQ_CONS, false,
				       hc_usec);
	hc_usec = bp->rx_ticks;
	bnx2x_update_coalesce_sb_index(bp, fp->fw_sb_id,
				       HC_INDEX_ETH_RX_CQ_CONS, false, hc_usec);
	bnx2x_set_ctx_validation(bp, &bp->context[fp->cid].eth, fp->cid);
	mb();

	/* SETUP */
	memset(data, 0, sizeof(*data));

	/* general */
	data->general.client_id = fp->cl_id;
	data->general.statistics_counter_id = fp->cl_id;
	data->general.statistics_en_flg = 1;
	data->general.statistics_zero_flg = 1;
	data->general.is_fcoe_flg = 0;
	data->general.activate_flg = 1;
	data->general.sp_client_id = fp->cl_id;
	data->general.mtu = cpu_to_le16(bp->mtu);
	data->general.func_id = BP_FUNC(bp);
	data->general.cos = FIRST_TX_COS_INDEX;
	data->general.traffic_type = LLFC_TRAFFIC_TYPE_NW;
	data->general.fp_hsi_ver = ETH_FP_HSI_VERSION;

	/* tx */
	data->tx.tunnel_lso_inc_ip_id = 1;
	data->tx.tunnel_non_lso_pcsum_location = CSUM_ON_PKT;
	data->tx.tx_status_block_id = fp->fw_sb_id;
	data->tx.tx_sb_index_number = HC_INDEX_ETH_FIRST_TX_CQ_CONS;
	data->tx.tss_leading_client_id = fp->cl_id;
	data->tx.tx_bd_page_base.lo = cpu_to_le32(U64_LO(fp->tx_desc_mapping));
	data->tx.tx_bd_page_base.hi = cpu_to_le32(U64_HI(fp->tx_desc_mapping));
	data->tx.state = 0;

	/* rx */
	data->rx.cache_line_alignment_log_size = BNX2X_RX_ALIGN_SHIFT;
	data->rx.enable_dynamic_hc = 0;
	data->rx.max_sges_for_packet = 0;
	data->rx.client_qzone_id = fp->cl_qzone_id;
	data->rx.inner_vlan_removal_enable_flg = bp->vlan_removal;
	data->rx.max_agg_size = 0;
	/* Always start in DROP_ALL mode */
	data->rx.state = cpu_to_le16(CLIENT_INIT_RX_DATA_UCAST_DROP_ALL |
				     CLIENT_INIT_RX_DATA_MCAST_DROP_ALL);
	data->rx.status_block_id = fp->fw_sb_id;
	data->rx.rx_sb_index_number = HC_INDEX_ETH_RX_CQ_CONS;
	data->rx.max_tpa_queues = MAX_AGG_QS(bp);
	data->rx.max_bytes_on_bd = cpu_to_le16(fp->rx_buf_size -
					       BNX2X_FW_RX_ALIGN_START -
					       BNX2X_FW_RX_ALIGN_END -
					       IP_HEADER_ALIGNMENT_PADDING);
	data->rx.sge_buff_size = 0;
	data->rx.bd_page_base.lo = cpu_to_le32(U64_LO(fp->rx_desc_mapping));
	data->rx.bd_page_base.hi = cpu_to_le32(U64_HI(fp->rx_desc_mapping));
	data->rx.cqe_page_base.lo = cpu_to_le32(U64_LO(fp->rx_comp_mapping));
	data->rx.cqe_page_base.hi = cpu_to_le32(U64_HI(fp->rx_comp_mapping));
	data->rx.is_leading_rss = 1;
	data->rx.approx_mcast_engine_id = BP_FUNC(bp);
	data->rx.is_approx_mcast = 1;
	data->rx.rss_engine_id = BP_FUNC(bp);

	/* pause thresholds: only used when the firmware sends pause frames,
	 * which this driver does not ask for (no "dropless" flow control) */
	data->rx.cqe_pause_thr_low = cpu_to_le16(RCQ_TH_LO(bp));
	data->rx.cqe_pause_thr_high = cpu_to_le16(RCQ_TH_HI(bp));
	data->rx.bd_pause_thr_low = cpu_to_le16(BD_TH_LO(bp));
	data->rx.bd_pause_thr_high = cpu_to_le16(BD_TH_HI(bp));
	data->rx.rx_cos_mask = cpu_to_le16(1);

	rc = bnx2x_sp_post(bp, RAMROD_CMD_ID_ETH_CLIENT_SETUP, fp->cid,
			   U64_HI(data_mapping), U64_LO(data_mapping),
			   ETH_CONNECTION_TYPE);
	if (rc)
		return rc;
	return bnx2x_wait_ramrod(bp, BNX2X_SP_Q_SETUP, "CLIENT_SETUP");
}

/* Linux bnx2x_stop_queue: HALT, TERMINATE and CFC_DEL */
static int bnx2x_stop_queue(struct bnx2x *bp)
{
	struct bnx2x_fastpath *fp = &bp->fp;
	int rc;

	rc = bnx2x_sp_post(bp, RAMROD_CMD_ID_ETH_HALT, fp->cid, 0, fp->cl_id,
			   ETH_CONNECTION_TYPE);
	if (!rc)
		rc = bnx2x_wait_ramrod(bp, BNX2X_SP_Q_HALT, "HALT");
	if (rc)
		return rc;

	rc = bnx2x_sp_post(bp, RAMROD_CMD_ID_ETH_TERMINATE, fp->cid, 0, 0,
			   ETH_CONNECTION_TYPE);
	if (!rc)
		rc = bnx2x_wait_ramrod(bp, BNX2X_SP_Q_TERMINATE, "TERMINATE");
	if (rc)
		return rc;

	rc = bnx2x_sp_post(bp, RAMROD_CMD_ID_COMMON_CFC_DEL, fp->cid, 0, 0,
			   NONE_CONNECTION_TYPE);
	if (!rc)
		rc = bnx2x_wait_ramrod(bp, BNX2X_SP_Q_CFC_DEL, "CFC_DEL");
	return rc;
}

/* Linux bnx2x_rss with one queue: "although RSS is meaningless when there is
 * a single HW queue we still need it enabled" */
static int bnx2x_init_rss(struct bnx2x *bp)
{
	/* The key Microsoft documents for RSS verification */
	static const u8 key[T_ETH_RSS_KEY * 4] = {
		0x6d, 0x5a, 0x56, 0xda, 0x25, 0x5b, 0x0e, 0xc2,
		0x41, 0x67, 0x25, 0x3d, 0x43, 0xa3, 0x8f, 0xb0,
		0xd0, 0xca, 0x2b, 0xcb, 0xae, 0x7b, 0x30, 0xb4,
		0x77, 0xcb, 0x2d, 0xa3, 0x80, 0x30, 0xf2, 0x0c,
		0x6a, 0x42, 0xb7, 0x3b, 0xbe, 0xac, 0x01, 0xfa,
	};
	struct eth_rss_update_ramrod_data *data = &bp->slowpath->rss_rdata;
	dma_addr_t data_mapping = bnx2x_sp_mapping(bp, rss_rdata);
	u8 *dst = (u8 *)(data->rss_key) + sizeof(data->rss_key);
	u16 caps;
	int i, rc;

	memset(data, 0, sizeof(*data));
	data->echo = cpu_to_le32((bp->fp.cid & BNX2X_SWCID_MASK) |
				 (0 << BNX2X_SWCID_SHIFT));
	data->rss_mode = ETH_RSS_MODE_REGULAR;

	caps = ETH_RSS_UPDATE_RAMROD_DATA_IPV4_CAPABILITY |
	       ETH_RSS_UPDATE_RAMROD_DATA_IPV4_TCP_CAPABILITY |
	       ETH_RSS_UPDATE_RAMROD_DATA_IPV6_CAPABILITY |
	       ETH_RSS_UPDATE_RAMROD_DATA_IPV6_TCP_CAPABILITY |
	       ETH_RSS_UPDATE_RAMROD_DATA_IPV4_VXLAN_CAPABILITY |
	       ETH_RSS_UPDATE_RAMROD_DATA_IPV6_VXLAN_CAPABILITY |
	       ETH_RSS_UPDATE_RAMROD_DATA_TUNN_INNER_HDRS_CAPABILITY;

	/* bnx2x reads the key in reverse order */
	for (i = 0; i < (int)sizeof(data->rss_key); i++)
		*--dst = key[i];
	caps |= ETH_RSS_UPDATE_RAMROD_DATA_UPDATE_RSS_KEY;

	data->capabilities = cpu_to_le16(caps);
	data->rss_result_mask = MULTI_MASK;
	data->rss_engine_id = BP_FUNC(bp);
	for (i = 0; i < T_ETH_INDIRECTION_TABLE_SIZE; i++)
		data->indirection_table[i] = bp->fp.cl_id;

	rc = bnx2x_sp_post(bp, RAMROD_CMD_ID_ETH_RSS_UPDATE, bp->fp.cid,
			   U64_HI(data_mapping), U64_LO(data_mapping),
			   ETH_CONNECTION_TYPE);
	if (rc)
		return rc;
	return bnx2x_wait_ramrod(bp, BNX2X_SP_RSS, "RSS_UPDATE");
}

static void bnx2x_set_fw_mac_addr(__le16 *fw_hi, __le16 *fw_mid,
				  __le16 *fw_lo, const u8 *mac)
{
	((u8 *)fw_hi)[0]  = mac[1];
	((u8 *)fw_hi)[1]  = mac[0];
	((u8 *)fw_mid)[0] = mac[3];
	((u8 *)fw_mid)[1] = mac[2];
	((u8 *)fw_lo)[0]  = mac[5];
	((u8 *)fw_lo)[1]  = mac[4];
}

/* Linux bnx2x_set_one_mac_e2 for the one unicast address of the queue */
static int bnx2x_set_mac(struct bnx2x *bp, bool add)
{
	struct eth_classify_rules_ramrod_data *data = &bp->slowpath->mac_rdata;
	dma_addr_t data_mapping = bnx2x_sp_mapping(bp, mac_rdata);
	union eth_classify_rule_cmd *rule_entry = &data->rules[0];
	int rc;

	memset(data, 0, sizeof(*data));

	rule_entry->mac.header.client_id = bp->fp.cl_id;
	rule_entry->mac.header.func_id = BP_FUNC(bp);
	rule_entry->mac.header.cmd_general_data |=
		ETH_CLASSIFY_CMD_HEADER_RX_CMD | ETH_CLASSIFY_CMD_HEADER_TX_CMD;
	if (add)
		rule_entry->mac.header.cmd_general_data |=
			ETH_CLASSIFY_CMD_HEADER_IS_ADD;
	rule_entry->mac.header.cmd_general_data |=
		(CLASSIFY_RULE_OPCODE_MAC << ETH_CLASSIFY_CMD_HEADER_OPCODE_SHIFT);

	bnx2x_set_fw_mac_addr(&rule_entry->mac.mac_msb,
			      &rule_entry->mac.mac_mid,
			      &rule_entry->mac.mac_lsb, bp->mac_addr);
	rule_entry->mac.inner_mac = 0;

	data->header.echo = cpu_to_le32((bp->fp.cid & BNX2X_SWCID_MASK) |
				(BNX2X_FILTER_MAC_PENDING << BNX2X_SWCID_SHIFT));
	data->header.rule_cnt = 1;

	rc = bnx2x_sp_post(bp, RAMROD_CMD_ID_ETH_CLASSIFICATION_RULES, bp->fp.cid,
			   U64_HI(data_mapping), U64_LO(data_mapping),
			   ETH_CONNECTION_TYPE);
	if (rc)
		return rc;
	return bnx2x_wait_ramrod(bp, BNX2X_SP_MAC, "CLASSIFICATION_RULES");
}

static u16 bnx2x_rx_mode_state(unsigned long accept_flags)
{
	u16 state;

	/* start with 'drop-all' */
	state = ETH_FILTER_RULES_CMD_UCAST_DROP_ALL |
		ETH_FILTER_RULES_CMD_MCAST_DROP_ALL;

	if (accept_flags & BIT(BNX2X_ACCEPT_UNICAST))
		state &= ~ETH_FILTER_RULES_CMD_UCAST_DROP_ALL;

	if (accept_flags & BIT(BNX2X_ACCEPT_MULTICAST))
		state &= ~ETH_FILTER_RULES_CMD_MCAST_DROP_ALL;

	if (accept_flags & BIT(BNX2X_ACCEPT_ALL_UNICAST)) {
		state &= ~ETH_FILTER_RULES_CMD_UCAST_DROP_ALL;
		state |= ETH_FILTER_RULES_CMD_UCAST_ACCEPT_ALL;
	}

	if (accept_flags & BIT(BNX2X_ACCEPT_ALL_MULTICAST)) {
		state |= ETH_FILTER_RULES_CMD_MCAST_ACCEPT_ALL;
		state &= ~ETH_FILTER_RULES_CMD_MCAST_DROP_ALL;
	}

	if (accept_flags & BIT(BNX2X_ACCEPT_BROADCAST))
		state |= ETH_FILTER_RULES_CMD_BCAST_ACCEPT_ALL;

	if (accept_flags & BIT(BNX2X_ACCEPT_UNMATCHED)) {
		state &= ~ETH_FILTER_RULES_CMD_UCAST_DROP_ALL;
		state |= ETH_FILTER_RULES_CMD_UCAST_ACCEPT_UNMATCHED;
	}

	if (accept_flags & BIT(BNX2X_ACCEPT_ANY_VLAN))
		state |= ETH_FILTER_RULES_CMD_ACCEPT_ANY_VLAN;

	return state;
}

/*
 * Linux bnx2x_fill_accept_flags and bnx2x_set_rx_mode_e2. Multicast frames come
 * all or none: Linux programs an approximate (hash) filter, which this driver
 * does not, so "some multicast" is all multicast.
 */
int bnx2x_set_rx_mode(struct bnx2x *bp, bool promisc, bool allmulti,
		      bool bcast, bool unicast)
{
	struct eth_filter_rules_ramrod_data *data = &bp->slowpath->rx_mode_rdata;
	dma_addr_t data_mapping = bnx2x_sp_mapping(bp, rx_mode_rdata);
	unsigned long rx_accept = 0, tx_accept = 0;
	int rc;

	if (promisc) {
		rx_accept = BIT(BNX2X_ACCEPT_UNMATCHED) | BIT(BNX2X_ACCEPT_UNICAST) |
			    BIT(BNX2X_ACCEPT_ALL_MULTICAST) | BIT(BNX2X_ACCEPT_BROADCAST) |
			    BIT(BNX2X_ACCEPT_ANY_VLAN);
		tx_accept = BIT(BNX2X_ACCEPT_ALL_MULTICAST) | BIT(BNX2X_ACCEPT_BROADCAST) |
			    BIT(BNX2X_ACCEPT_UNICAST) | BIT(BNX2X_ACCEPT_ANY_VLAN);
	} else {
		if (unicast)
			rx_accept |= BIT(BNX2X_ACCEPT_UNICAST);
		if (allmulti)
			rx_accept |= BIT(BNX2X_ACCEPT_ALL_MULTICAST);
		if (bcast)
			rx_accept |= BIT(BNX2X_ACCEPT_BROADCAST);
		/* internal switching mode, as Linux in the normal modes */
		if (rx_accept)
			tx_accept = BIT(BNX2X_ACCEPT_UNICAST) |
				    BIT(BNX2X_ACCEPT_ALL_MULTICAST) |
				    BIT(BNX2X_ACCEPT_BROADCAST);
	}

	memset(data, 0, sizeof(*data));

	/* Tx (internal switching) */
	data->rules[0].client_id = bp->fp.cl_id;
	data->rules[0].func_id = BP_FUNC(bp);
	data->rules[0].cmd_general_data = ETH_FILTER_RULES_CMD_TX_CMD;
	data->rules[0].state = cpu_to_le16(bnx2x_rx_mode_state(tx_accept));

	/* Rx */
	data->rules[1].client_id = bp->fp.cl_id;
	data->rules[1].func_id = BP_FUNC(bp);
	data->rules[1].cmd_general_data = ETH_FILTER_RULES_CMD_RX_CMD;
	data->rules[1].state = cpu_to_le16(bnx2x_rx_mode_state(rx_accept));

	data->header.echo = cpu_to_le32(bp->fp.cid);
	data->header.rule_cnt = 2;

	rc = bnx2x_sp_post(bp, RAMROD_CMD_ID_ETH_FILTER_RULES, bp->fp.cid,
			   U64_HI(data_mapping), U64_LO(data_mapping),
			   ETH_CONNECTION_TYPE);
	if (rc)
		return rc;
	return bnx2x_wait_ramrod(bp, BNX2X_SP_RX_MODE, "FILTER_RULES");
}

/* ATTENTIONS AND THE LINK ****************************************************/

void bnx2x_link_attn(struct bnx2x *bp)
{
	bnx2x_link_update(&bp->link_params, &bp->link_vars);
	BNX2X_DEV_INFO("link %s, %u Mb/s, %s duplex, flow control 0x%x, status 0x%08x\n",
		       bp->link_vars.link_up ? "up" : "down",
		       bp->link_vars.line_speed,
		       bp->link_vars.duplex == DUPLEX_FULL ? "full" : "half",
		       bp->link_vars.flow_ctrl, bp->link_vars.link_status);
}

static void bnx2x_attn_int_asserted(struct bnx2x *bp, u32 asserted)
{
	int port = BP_PORT(bp);
	u32 aeu_addr = port ? MISC_REG_AEU_MASK_ATTN_FUNC_1 :
			      MISC_REG_AEU_MASK_ATTN_FUNC_0;
	u32 nig_int_mask_addr = port ? NIG_REG_MASK_INTERRUPT_PORT1 :
				       NIG_REG_MASK_INTERRUPT_PORT0;
	u32 aeu_mask;
	u32 nig_mask = 0;
	u32 reg_addr;

	if (bp->attn_state & asserted)
		BNX2X_ERR("IGU ERROR\n");

	bnx2x_acquire_hw_lock(bp, HW_LOCK_RESOURCE_PORT0_ATT_MASK + port);
	aeu_mask = REG_RD(bp, aeu_addr);
	aeu_mask &= ~(asserted & 0x3ff);
	REG_WR(bp, aeu_addr, aeu_mask);
	bnx2x_release_hw_lock(bp, HW_LOCK_RESOURCE_PORT0_ATT_MASK + port);

	bp->attn_state |= asserted;

	if (asserted & ATTN_HARD_WIRED_MASK) {
		if (asserted & ATTN_NIG_FOR_FUNC) {

			bnx2x_acquire_phy_lock(bp);

			/* save nig interrupt mask */
			nig_mask = REG_RD(bp, nig_int_mask_addr);

			/* If nig_mask is not set, no need to call the update
			 * function.
			 */
			if (nig_mask) {
				REG_WR(bp, nig_int_mask_addr, 0);

				bnx2x_link_attn(bp);
			}

			/* handle unicore attn? */
		}

		if (port == 0) {
			if (asserted & ATTN_GENERAL_ATTN_1)
				REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_1, 0x0);
			if (asserted & ATTN_GENERAL_ATTN_2)
				REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_2, 0x0);
			if (asserted & ATTN_GENERAL_ATTN_3)
				REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_3, 0x0);
		} else {
			if (asserted & ATTN_GENERAL_ATTN_4)
				REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_4, 0x0);
			if (asserted & ATTN_GENERAL_ATTN_5)
				REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_5, 0x0);
			if (asserted & ATTN_GENERAL_ATTN_6)
				REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_6, 0x0);
		}

	} /* if hardwired */

	reg_addr = (BAR_IGU_INTMEM + IGU_CMD_ATTN_BIT_SET_UPPER*8);
	REG_WR(bp, reg_addr, asserted);

	/* now set back the mask */
	if (asserted & ATTN_NIG_FOR_FUNC) {
		/* Verify that IGU ack through BAR was written before restoring
		 * NIG mask. This loop should exit after 2-3 iterations max.
		 */
		u32 cnt = 0, igu_acked;

		do {
			igu_acked = REG_RD(bp, IGU_REG_ATTENTION_ACK_BITS);
		} while (((igu_acked & ATTN_NIG_FOR_FUNC) == 0) &&
			 (++cnt < MAX_IGU_ATTN_ACK_TO));
		if (!igu_acked)
			BNX2X_ERR("Failed to verify IGU ack on time\n");
		barrier();

		REG_WR(bp, nig_int_mask_addr, nig_mask);
		bnx2x_release_phy_lock(bp);
	}
}

static void bnx2x_attn_int_deasserted0(struct bnx2x *bp, u32 attn)
{
	int port = BP_PORT(bp);
	int reg_offset;
	u32 val;

	reg_offset = (port ? MISC_REG_AEU_ENABLE1_FUNC_1_OUT_0 :
			     MISC_REG_AEU_ENABLE1_FUNC_0_OUT_0);

	if (attn & AEU_INPUTS_ATTN_BITS_SPIO5) {

		val = REG_RD(bp, reg_offset);
		val &= ~AEU_INPUTS_ATTN_BITS_SPIO5;
		REG_WR(bp, reg_offset, val);

		BNX2X_ERR("SPIO5 hw attention: the fan failed, the PHY is put in reset\n");

		/* Fan failure attention */
		bnx2x_hw_reset_phy(&bp->link_params);
	}

	if ((attn & bp->link_vars.aeu_int_mask) && bp->port.pmf) {
		bnx2x_acquire_phy_lock(bp);
		bnx2x_handle_module_detect_int(&bp->link_params);
		bnx2x_release_phy_lock(bp);
	}

	if (attn & HW_INTERRUPT_ASSERT_SET_0) {

		val = REG_RD(bp, reg_offset);
		val &= ~(attn & HW_INTERRUPT_ASSERT_SET_0);
		REG_WR(bp, reg_offset, val);

		BNX2X_ERR("FATAL HW block attention set0 0x%x\n",
			  (u32)(attn & HW_INTERRUPT_ASSERT_SET_0));
	}
}

/* Linux bnx2x_attn_int_deasserted1, 2 and 4 decode which block failed. This
 * driver masks the source, as they do, and reports it. */
static void bnx2x_attn_int_deasserted_hw(struct bnx2x *bp, int set, u32 attn,
					 u32 mask)
{
	int port = BP_PORT(bp);
	int reg_offset;
	u32 val;

	if (!(attn & mask))
		return;

	if (set == 4)
		reg_offset = (port ? MISC_REG_AEU_ENABLE5_FUNC_1_OUT_0 :
				     MISC_REG_AEU_ENABLE5_FUNC_0_OUT_0);
	else
		reg_offset = (port ? MISC_REG_AEU_ENABLE1_FUNC_1_OUT_0 :
				     MISC_REG_AEU_ENABLE1_FUNC_0_OUT_0) + set * 4;

	val = REG_RD(bp, reg_offset);
	val &= ~(attn & mask);
	REG_WR(bp, reg_offset, val);
	BNX2X_ERR("FATAL HW block attention set%d 0x%x\n", set, attn & mask);
}

static void bnx2x_attn_int_deasserted3(struct bnx2x *bp, u32 attn)
{
	u32 val;

	if (attn & EVEREST_GEN_ATTN_IN_USE_MASK) {

		if (attn & BNX2X_PMF_LINK_ASSERT) {
			int func = BP_FUNC(bp);

			REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_12 + func*4, 0);
			val = SHMEM_RD(bp,
				       func_mb[BP_FW_MB_IDX(bp)].drv_status);
			BNX2X_DEV_INFO("bootcode event, driver status 0x%08x\n", val);
			if (bp->link_vars.periodic_flags &
			    PERIODIC_FLAGS_LINK_EVENT) {
				/*  sync with link */
				bnx2x_acquire_phy_lock(bp);
				bp->link_vars.periodic_flags &=
					~PERIODIC_FLAGS_LINK_EVENT;
				bnx2x_release_phy_lock(bp);
			}
			/* Linux bnx2x__link_status_update */
			bnx2x_link_status_update(&bp->link_params, &bp->link_vars);

		} else if (attn & BNX2X_MC_ASSERT_BITS) {

			BNX2X_ERR("MC assert!\n");
			REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_10, 0);
			REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_9, 0);
			REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_8, 0);
			REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_7, 0);

		} else if (attn & BNX2X_MCP_ASSERT) {

			BNX2X_ERR("MCP assert!\n");
			REG_WR(bp, MISC_REG_AEU_GENERAL_ATTN_11, 0);

		} else
			BNX2X_ERR("Unknown HW assert! (attn 0x%x)\n", attn);
	}

	if (attn & EVEREST_LATCHED_ATTN_IN_USE_MASK) {
		BNX2X_ERR("LATCHED attention 0x%08x (masked)\n", attn);
		REG_WR(bp, MISC_REG_AEU_CLR_LATCH_SIGNAL, 0x7ff);
	}
}

static void bnx2x_attn_int_deasserted(struct bnx2x *bp, u32 deasserted)
{
	struct attn_route attn, *group_mask;
	int port = BP_PORT(bp);
	int index;
	u32 reg_addr;
	u32 val;
	u32 aeu_mask;

	/* need to take HW lock because MCP or other port might also
	   try to handle this event */
	bnx2x_acquire_alr(bp);

	attn.sig[0] = REG_RD(bp, MISC_REG_AEU_AFTER_INVERT_1_FUNC_0 + port*4);
	attn.sig[1] = REG_RD(bp, MISC_REG_AEU_AFTER_INVERT_2_FUNC_0 + port*4);
	attn.sig[2] = REG_RD(bp, MISC_REG_AEU_AFTER_INVERT_3_FUNC_0 + port*4);
	attn.sig[3] = REG_RD(bp, MISC_REG_AEU_AFTER_INVERT_4_FUNC_0 + port*4);
	attn.sig[4] = REG_RD(bp, MISC_REG_AEU_AFTER_INVERT_5_FUNC_0 + port*4);

	for (index = 0; index < MAX_DYNAMIC_ATTN_GRPS; index++) {
		if (deasserted & (1 << index)) {
			group_mask = &bp->attn_group[index];

			bnx2x_attn_int_deasserted_hw(bp, 4,
					attn.sig[4] & group_mask->sig[4],
					0xffffffff);
			bnx2x_attn_int_deasserted3(bp,
					attn.sig[3] & group_mask->sig[3]);
			bnx2x_attn_int_deasserted_hw(bp, 1,
					attn.sig[1] & group_mask->sig[1],
					HW_INTERRUPT_ASSERT_SET_1);
			bnx2x_attn_int_deasserted_hw(bp, 2,
					attn.sig[2] & group_mask->sig[2],
					HW_INTERRUPT_ASSERT_SET_2);
			bnx2x_attn_int_deasserted0(bp,
					attn.sig[0] & group_mask->sig[0]);
		}
	}

	bnx2x_release_alr(bp);

	reg_addr = (BAR_IGU_INTMEM + IGU_CMD_ATTN_BIT_CLR_UPPER*8);

	val = ~deasserted;
	REG_WR(bp, reg_addr, val);

	if (~bp->attn_state & deasserted)
		BNX2X_ERR("IGU ERROR\n");

	reg_addr = port ? MISC_REG_AEU_MASK_ATTN_FUNC_1 :
			  MISC_REG_AEU_MASK_ATTN_FUNC_0;

	bnx2x_acquire_hw_lock(bp, HW_LOCK_RESOURCE_PORT0_ATT_MASK + port);
	aeu_mask = REG_RD(bp, reg_addr);
	aeu_mask |= (deasserted & 0x3ff);
	REG_WR(bp, reg_addr, aeu_mask);
	bnx2x_release_hw_lock(bp, HW_LOCK_RESOURCE_PORT0_ATT_MASK + port);

	bp->attn_state &= ~deasserted;
}

static void bnx2x_attn_int(struct bnx2x *bp)
{
	/* read local copy of bits */
	u32 attn_bits = le32_to_cpu(bp->def_status_blk->atten_status_block.
								attn_bits);
	u32 attn_ack = le32_to_cpu(bp->def_status_blk->atten_status_block.
								attn_bits_ack);
	u32 attn_state = bp->attn_state;

	/* look for changed bits */
	u32 asserted   =  attn_bits & ~attn_ack & ~attn_state;
	u32 deasserted = ~attn_bits &  attn_ack &  attn_state;

	if (~(attn_bits ^ attn_ack) & (attn_bits ^ attn_state))
		BNX2X_ERR("BAD attention state\n");

	/* handle bits that were raised */
	if (asserted)
		bnx2x_attn_int_asserted(bp, asserted);

	if (deasserted)
		bnx2x_attn_int_deasserted(bp, deasserted);
}

/*
 * Linux bnx2x_sp_task: what the default status block tells. Called by the
 * thread that manages the hardware, after an interrupt of the default status
 * block (which is masked then) and every now and then.
 */
void bnx2x_slowpath_work(struct bnx2x *bp)
{
	u16 status = bnx2x_update_dsb_idx(bp);

	/* HW attentions */
	if (status & BNX2X_DEF_SB_ATT_IDX) {
		bnx2x_attn_int(bp);
		status &= ~BNX2X_DEF_SB_ATT_IDX;
	}

	/* SP events */
	if (status & BNX2X_DEF_SB_IDX) {
		/* Handle EQ completions */
		bnx2x_eq_int(bp);
		bnx2x_ack_sb(bp, bp->igu_dsb_id, USTORM_ID,
			     le16_to_cpu(bp->def_idx), IGU_INT_NOP, 1);
		status &= ~BNX2X_DEF_SB_IDX;
	}

	/* ack status block only if something was actually handled */
	bnx2x_ack_sb(bp, bp->igu_dsb_id, ATTENTION_ID,
		     le16_to_cpu(bp->def_att_idx), IGU_INT_ENABLE, 1);
}

/* Linux bnx2x_timer and bnx2x_period_task: once a second */
void bnx2x_periodic(struct bnx2x *bp)
{
	int mb_idx = BP_FW_MB_IDX(bp);
	u16 drv_pulse;
	u16 mcp_pulse;

	++bp->fw_drv_pulse_wr_seq;
	bp->fw_drv_pulse_wr_seq &= DRV_PULSE_SEQ_MASK;
	drv_pulse = bp->fw_drv_pulse_wr_seq;
	SHMEM_WR(bp, func_mb[mb_idx].drv_pulse_mb, bp->fw_drv_pulse_wr_seq);

	mcp_pulse = (SHMEM_RD(bp, func_mb[mb_idx].mcp_pulse_mb) &
		     MCP_PULSE_SEQ_MASK);
	/* The delta between driver pulse and mcp response
	 * should not get too big. If the MFW is more than 5 pulses
	 * behind, we should worry about it enough to generate an error
	 * log.
	 */
	if (((drv_pulse - mcp_pulse) & MCP_PULSE_SEQ_MASK) > 5)
		BNX2X_ERR("MFW seems hanged: drv_pulse (0x%x) != mcp_pulse (0x%x)\n",
			  drv_pulse, mcp_pulse);

	if (bp->port.pmf) {
		bnx2x_acquire_phy_lock(bp);
		bnx2x_period_func(&bp->link_params, &bp->link_vars);
		bnx2x_release_phy_lock(bp);
	}
}

/* For when interrupts do not come: asks the PHY, as the NIG attention would */
void bnx2x_poll_link(struct bnx2x *bp)
{
	if (!bp->port.pmf) {
		bnx2x_link_status_update(&bp->link_params, &bp->link_vars);
		return;
	}
	bnx2x_acquire_phy_lock(bp);
	bnx2x_link_attn(bp);
	bnx2x_release_phy_lock(bp);
}

/* PROBE, LOAD AND UNLOAD *****************************************************/

int bnx2x_probe(struct bnx2x *bp)
{
	u32 val;
	int rc;

	/* E2 and later: the PCI function, as the chip numbers them */
	val = Bnx2xReadConfig(bp, PCICFG_ME_REGISTER, 4);
	bp->pf_num = (u8)((val & ME_REG_ABS_PF_NUM) >> ME_REG_ABS_PF_NUM_SHIFT);
	BNX2X_DEV_INFO("me reg PF num: %d\n", bp->pf_num);

	/* clean indirect addresses */
	Bnx2xWriteConfig(bp, PCICFG_GRC_ADDRESS, 4, PCICFG_VENDOR_ID_OFFSET);
	REG_WR(bp, PXP2_REG_PGL_ADDR_88_F0, 0);
	REG_WR(bp, PXP2_REG_PGL_ADDR_8C_F0, 0);
	REG_WR(bp, PXP2_REG_PGL_ADDR_90_F0, 0);
	REG_WR(bp, PXP2_REG_PGL_ADDR_94_F0, 0);

	/* Enable internal target-read (in case we are probed after PF FLR) */
	REG_WR(bp, PGLUE_B_REG_INTERNAL_PFID_ENABLE_TARGET_READ, 1);

	bp->mrrs = -1;
	/* Linux's defaults, in microseconds */
	bp->tx_ticks = (50 / BNX2X_BTR) * BNX2X_BTR;
	bp->rx_ticks = (25 / BNX2X_BTR) * BNX2X_BTR;
	/* Linux bnx2x_set_qm_cid_count: the L2 connections, rounded */
	bp->qm_cid_count = QM_CID_ROUND;

	rc = bnx2x_get_hwinfo(bp);
	if (rc)
		return rc;

	return bnx2x_prev_unload(bp);
}

/*
 * Linux bnx2x_nic_load, for one queue. main.c has the memory in place and the
 * receive buffers in the BD ring, and the interrupt connected.
 */
int bnx2x_nic_load(struct bnx2x *bp, bool msi, bool msix)
{
	u32 load_code;
	int rc;

	/* How the interrupt was connected: the IGU signals the same way */
	bp->flags &= ~(USING_MSIX_FLAG | USING_SINGLE_MSIX_FLAG | USING_MSI_FLAG);
	if (msix)
		bp->flags |= USING_MSIX_FLAG | USING_SINGLE_MSIX_FLAG;
	else if (msi)
		bp->flags |= USING_MSI_FLAG;
	bp->sp_state = 0;
	bp->def_idx = 0;
	bp->def_att_idx = 0;

	bnx2x_ilt_set_info(bp);

	/* Linux bnx2x_nic_load_request */
	bp->fw_seq = (SHMEM_RD(bp, func_mb[BP_FW_MB_IDX(bp)].drv_mb_header) &
		      DRV_MSG_SEQ_NUMBER_MASK);
	bp->fw_drv_pulse_wr_seq = (SHMEM_RD(bp, func_mb[BP_FW_MB_IDX(bp)].drv_pulse_mb) &
				   DRV_PULSE_SEQ_MASK);
	load_code = bnx2x_fw_command(bp, DRV_MSG_CODE_LOAD_REQ,
				     DRV_MSG_CODE_LOAD_REQ_WITH_LFA);
	if (!load_code) {
		BNX2X_ERR("MCP response failure, aborting\n");
		return -EBUSY;
	}
	if (load_code == FW_MSG_CODE_DRV_LOAD_REFUSED) {
		BNX2X_ERR("MCP refused load request, aborting\n");
		return -EBUSY;
	}
	BNX2X_DEV_INFO("load request answered 0x%08x\n", load_code);

	rc = bnx2x_compare_fw_ver(bp, load_code, true);
	if (rc)
		goto load_error;

	bp->load_code = load_code;
	bp->port.pmf = (load_code == FW_MSG_CODE_DRV_LOAD_COMMON ||
			load_code == FW_MSG_CODE_DRV_LOAD_COMMON_CHIP ||
			load_code == FW_MSG_CODE_DRV_LOAD_PORT);

	/* Init HW according to load code */
	rc = bnx2x_init_hw(bp, load_code);
	if (rc) {
		BNX2X_ERR("HW init failed, aborting\n");
		goto load_error;
	}

	/* Linux bnx2x_pre_irq_nic_init */
	bnx2x_init_eth_fp(bp);
	bnx2x_init_mod_abs_int(bp, &bp->link_vars, bp->common.chip_id,
			       bp->common.shmem_base, bp->common.shmem2_base,
			       BP_PORT(bp));
	memset(bp->def_status_blk, 0, sizeof(*bp->def_status_blk));
	bnx2x_init_def_sb(bp);
	bnx2x_update_dsb_idx(bp);
	bnx2x_init_sp_ring(bp);

	/* Linux bnx2x_post_irq_nic_init */
	bnx2x_init_eq_ring(bp);
	if (load_code == FW_MSG_CODE_DRV_LOAD_COMMON ||
	    load_code == FW_MSG_CODE_DRV_LOAD_COMMON_CHIP)
		bnx2x_init_internal_common(bp);
	bnx2x_pf_init(bp);
	mb();
	bnx2x_igu_int_enable(bp);
	bp->int_enabled = true;
	bnx2x_attn_int_deasserted0(bp,
		REG_RD(bp, MISC_REG_AEU_AFTER_INVERT_1_FUNC_0 + BP_PORT(bp)*4) &
				   AEU_INPUTS_ATTN_BITS_SPIO5);

	rc = bnx2x_func_start(bp);
	if (rc) {
		BNX2X_ERR("Function start failed!\n");
		goto load_error_int;
	}

	/* Send LOAD_DONE command to MCP */
	if (!bnx2x_fw_command(bp, DRV_MSG_CODE_LOAD_DONE, 0)) {
		BNX2X_ERR("MCP response failure, aborting\n");
		rc = -EBUSY;
		goto load_error_func;
	}

	/* initialize FW coalescing state machines in RAM */
	bnx2x_update_coalesce_sb(bp, bp->fp.fw_sb_id, bp->tx_ticks, bp->rx_ticks);

	/* The receive buffers are posted: tell the firmware */
	bnx2x_update_rx_prod(bp, &bp->fp, bp->fp.rx_bd_prod,
			     bp->fp.rx_comp_prod, 0);

	rc = bnx2x_setup_queue(bp);
	if (rc) {
		BNX2X_ERR("Setting up the queue failed\n");
		goto load_error_func;
	}

	rc = bnx2x_init_rss(bp);
	if (rc)
		goto load_error_queue;

	rc = bnx2x_set_mac(bp, true);
	if (rc) {
		BNX2X_ERR("Setting Ethernet MAC failed\n");
		goto load_error_queue;
	}

	if (bp->port.pmf) {
		/* Linux bnx2x_initial_phy_init */
		bnx2x_set_requested_fc(bp);
		bnx2x_acquire_phy_lock(bp);
		rc = bnx2x_phy_init(&bp->link_params, &bp->link_vars);
		bnx2x_release_phy_lock(bp);
		if (rc)
			BNX2X_ERR("PHY init failed, %d\n", rc);
		rc = 0;
	} else {
		bnx2x_link_status_update(&bp->link_params, &bp->link_vars);
	}
	bp->link_params.feature_config_flags &= ~FEATURE_CONFIG_BOOT_FROM_SAN;

	BNX2X_DEV_INFO("loaded: PMF %u, link %s %u Mb/s\n", bp->port.pmf,
		       bp->link_vars.link_up ? "up" : "down", bp->link_vars.line_speed);
	return 0;

load_error_queue:
	bnx2x_stop_queue(bp);
load_error_func:
	bnx2x_func_stop(bp);
load_error_int:
	bp->int_enabled = false;
	bnx2x_igu_int_disable(bp);
	bnx2x_reset_hw(bp, load_code == FW_MSG_CODE_DRV_LOAD_COMMON ||
			   load_code == FW_MSG_CODE_DRV_LOAD_COMMON_CHIP ?
				FW_MSG_CODE_DRV_UNLOAD_COMMON :
			   load_code == FW_MSG_CODE_DRV_LOAD_PORT ?
				FW_MSG_CODE_DRV_UNLOAD_PORT :
				FW_MSG_CODE_DRV_UNLOAD_FUNCTION);
load_error:
	/* Linux sends UNLOAD_REQ and UNLOAD_DONE after a refused load too */
	bnx2x_fw_command(bp, DRV_MSG_CODE_UNLOAD_REQ_WOL_DIS, 0);
	bnx2x_fw_command(bp, DRV_MSG_CODE_UNLOAD_DONE, 0);
	bp->port.pmf = 0;
	return rc ? rc : -EBUSY;
}

/* Linux bnx2x_nic_unload and bnx2x_chip_cleanup. The data path is stopped. */
void bnx2x_nic_unload(struct bnx2x *bp)
{
	u32 reset_code;
	int rc;

	/* Stop Rx: drop all */
	bnx2x_set_rx_mode(bp, false, false, false, false);

	/* Clean the ETH MAC */
	rc = bnx2x_set_mac(bp, false);
	if (rc)
		BNX2X_ERR("Failed to delete the MAC: %d\n", rc);

	reset_code = bnx2x_fw_command(bp, DRV_MSG_CODE_UNLOAD_REQ_WOL_DIS, 0);
	BNX2X_DEV_INFO("unload request answered 0x%08x\n", reset_code);

	if (bnx2x_stop_queue(bp))
		BNX2X_ERR("Failed to stop the queue\n");

	if (bnx2x_func_stop(bp))
		BNX2X_ERR("Function stop failed!\n");

	bp->int_enabled = false;
	bnx2x_igu_int_disable(bp);

	if (!reset_code)
		reset_code = FW_MSG_CODE_DRV_UNLOAD_FUNCTION;
	bnx2x_reset_hw(bp, reset_code);

	/* Report UNLOAD_DONE to MCP */
	bnx2x_fw_command(bp, DRV_MSG_CODE_UNLOAD_DONE, 0);
	bp->port.pmf = 0;
	bp->link_vars.link_up = 0;
}

/* The system goes down: no ramrods, the device just stops what it does */
void bnx2x_quiesce(struct bnx2x *bp)
{
	REG_WR(bp, IGU_REG_PF_CONFIGURATION, 0);
	REG_WR(bp, PGLUE_B_REG_INTERNAL_PFID_ENABLE_MASTER, 0);
}
