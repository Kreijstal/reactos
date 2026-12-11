/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     A behavioural model of the RTL8723BE for the host test
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Written from the hardware side, against what the chip is documented (by
 * its register headers) to do, not against what rtlwifi happens to poll:
 * a byte-addressed register file whose self-clearing and status bits
 * behave (power state machine, LLT, efuse reads, firmware download
 * checksum and 8051 start, H2C mailboxes, reserved-page download), the RF
 * registers behind the three-wire interface, the security CAM, the PCIe
 * DMA engines walking the descriptor rings in host memory (through a fake
 * 32-bit physical address space), and an access point on the air that
 * answers probe, authentication and association requests and reports the
 * firmware's TX status for frames that ask for one.
 */

#ifndef _RTL8723BE_SIM_H_
#define _RTL8723BE_SIM_H_

#include <stdint.h>
#include <stddef.h>

#define SIM_REG_SIZE    0x10000
#define SIM_MAX_DMA     512
#define SIM_MAX_TX_LOG  64

typedef struct sim_dma_block {
    uint8_t *va;
    uint64_t pa;
    uint64_t size;
} sim_dma_block;

typedef struct sim_tx_frame {
    uint8_t queue;
    uint8_t qsel;
    uint8_t sec;
    uint8_t use_rate;
    uint8_t rate;
    uint8_t spe_rpt;
    uint16_t sw_define;
    uint8_t macid;
    uint8_t rate_id;
    uint16_t len;
    uint8_t data[2400];
} sim_tx_frame;

typedef struct rtl8723be_sim {
    uint8_t reg[SIM_REG_SIZE];
    uint64_t now_us;

    /* efuse, physical */
    uint8_t efuse[512];

    /* firmware RAM, by page (REG_MCUFWDL+2 [2:0]) */
    uint8_t fwmem[8 * 4096];
    uint32_t fw_bytes_written;
    int fw_running;

    /* RF, path A and B */
    uint32_t rf[2][256];
    uint8_t rf_read_addr[2];
    uint8_t rf_read_edge[2];

    /* security CAM: 32 entries x 8 dwords */
    uint32_t cam[32][8];

    /* DMA */
    sim_dma_block dma[SIM_MAX_DMA];
    unsigned int dma_count;
    uint32_t next_pa;
    unsigned int tx_hw_idx[16];
    unsigned int rx_hw_idx;
    unsigned int rx_dropped;
    unsigned int bad_dma;

    /* what went out */
    sim_tx_frame tx[SIM_MAX_TX_LOG];
    unsigned int tx_count;
    unsigned int h2c_count;
    unsigned int rsvd_pages;

    /* the access point */
    uint8_t ap_bssid[6];
    uint8_t ap_channel;
    const char *ap_ssid;
    int ap_auth_seen;
    int ap_assoc_seen;
    int ap_associated;
    uint8_t ap_sta[6];
    uint16_t ap_seq;
    /* the AP's network (192.168.88.0/24) */
    unsigned int ap_data_frames;
    unsigned int dhcp_offers, dhcp_acks, arp_replies, echo_replies;
} rtl8723be_sim;

void sim_init(rtl8723be_sim *s, const uint8_t mac[6]);
void sim_advance(rtl8723be_sim *s, uint64_t us);
uint8_t sim_rf_channel(rtl8723be_sim *s);

uint32_t sim_read(rtl8723be_sim *s, uint32_t addr, int len);
void sim_write(rtl8723be_sim *s, uint32_t addr, uint32_t val, int len);

void *sim_alloc_dma(rtl8723be_sim *s, uint32_t size, uint32_t *pa);
void *sim_pa_to_va(rtl8723be_sim *s, uint64_t pa, uint32_t len);

/* Put one frame (without FCS; the model appends one) on the receive ring
 * at OFDM 6 Mbit/s or CCK 1 Mbit/s.  c2h makes it a firmware C2H packet.
 * Returns 0, or -1 if the ring had no free descriptor. */
int sim_rx(rtl8723be_sim *s, const uint8_t *frame, uint32_t len, int c2h,
           int decrypted);
void sim_beacon(rtl8723be_sim *s);

#endif
