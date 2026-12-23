/*
 * PROJECT:     ReactOS Realtek rtw88 USB Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     A behavioural model of the RTL8821CU and the RTL8814AU, for
 *              host tests and the QEMU usbredir device
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * What the model does is what the driver's bring-up depends on the chip
 * doing, and nothing it could get right by accident:
 *
 *   - a 64 KiB register file behind the vendor request, with the bits the
 *     driver polls behaving like hardware (power-state handshakes clear,
 *     DMA "own" bits drop, the LLT auto-init finishes, mailboxes free up);
 *   - a 512-byte physical efuse encoded in the real block/word-enable
 *     format, built from a logical map, so the driver's decoder is tested
 *     against an encoder written from the format and not from its code;
 *   - the firmware download machinery: reserved-page packets land in the
 *     TX buffer at the BCNQ head, the DDMA engine copies them into DMEM/IMEM
 *     by OCP address, and the firmware only reports ready when the right
 *     bytes went to the right places;
 *   - RF registers written through the SIPI port and read back through the
 *     direct-mapped window, so the tuned channel can be read off RF 0x18
 *     (one path on the 8821C, four on the 8814A);
 *   - on the 8814A, the IQK engine (NCTL at 0x1b00) the driver runs its own
 *     calibration on: a one-shot completes and reports success;
 *   - the H2C mailboxes and the H2C packet queue, recorded for inspection;
 *   - "the air": an access point on one channel that beacons, answers probe
 *     requests, Open System authentication and association, and behind it
 *     a small network at 192.168.88.1 (DHCP, ARP, ICMP echo; replies partly
 *     as QoS data), with frames delivered on the bulk-in pipe in the
 *     hardware's receive descriptor format with the chip's PHY status
 *     (8821C: page 1 OFDM report; 8814A: the Jaguar report), aggregated
 *     the way the chip aggregates them;
 *   - the firmware's transmit reports (C2H CCX) for frames that ask.
 */

#ifndef _RTW88_SIM_H_
#define _RTW88_SIM_H_

#include <stdint.h>
#include <stddef.h>

#include "rtw88_hw.h"           /* RTW88_CHIP_* */

#define SIM_REG_SIZE        0x10000
#define SIM_EFUSE_PHYS      1024
#define SIM_EFUSE_LOG       512
#define SIM_TXBUF_SIZE      (256 * 1024)
#define SIM_RXQ_SIZE        (64 * 1024)
#define SIM_MAX_H2C         256

typedef struct sim_ap
{
    int present;
    unsigned int channel;
    uint8_t bssid[6];
    char ssid[33];
    uint16_t beacon_interval;
    uint64_t next_beacon_us;
    uint16_t seq;
    unsigned int beacons_sent;
    unsigned int probe_responses;
    unsigned int auth_responses;
    unsigned int assoc_responses;
    int associated;
    uint8_t sta[6];
    unsigned int data_frames;
    unsigned int dhcp_offers;
    unsigned int dhcp_acks;
    unsigned int arp_replies;
    unsigned int echo_replies;
} sim_ap;

typedef struct rtw88_sim
{
    unsigned int chip;              /* RTW88_CHIP_* */
    unsigned int tx_desc_size;      /* 48 (8821C) or 40 (8814A) */
    unsigned int rf_paths;
    uint8_t reg[SIM_REG_SIZE];
    uint8_t efuse[SIM_EFUSE_PHYS];
    uint32_t rf[4][256];

    /* 8814A IQK engine: one-shots run (LOK, TX, RX) */
    unsigned int iqk_shots;

    /* Firmware memories by OCP address window. */
    uint8_t txbuf[SIM_TXBUF_SIZE];
    uint8_t dmem[256 * 1024];
    uint8_t imem[256 * 1024];
    uint8_t emem[256 * 1024];
    uint32_t imem_base;             /* OCP address of IMEM */
    uint32_t dmem_max, imem_max, emem_max;
    unsigned int ddma_ops;
    unsigned int rsvd_pages;
    const uint8_t *expect_fw;       /* if set, firmware is checked */
    size_t expect_fw_len;
    int fw_ok;                      /* sections verified at FW_DW_RDY */
    int fw_running;

    /* H2C traffic */
    unsigned int h2c_box_writes;
    unsigned int h2c_pkts;
    unsigned int fail_h2c;
    unsigned int fifo_reads, hide_fifo, queue_busy, busy_reads;
    uint16_t saved_window;
    uint8_t saved_clock, fifo_header_xor;
    int window_restored;
    unsigned int startup_info, info_at_rf_enable;
    int mac_asleep, wake_requests, ignore_wake;
    uint8_t h2c_last[64];
    uint8_t h2c_ids[SIM_MAX_H2C];
    unsigned int h2c_id_count;

    /* Security CAM (32 entries x 8 words) */
    uint32_t cam[32][8];

    /* Counters */
    unsigned long reg_reads, reg_writes;
    unsigned int bulk_out[4];
    unsigned int tx_frames;
    unsigned int tx_mgmt;
    unsigned int tx_bad_desc;
    uint8_t last_tx[2400];
    unsigned int last_tx_len;
    uint32_t last_tx_desc[12];

    /* Receive side: bytes waiting for the next bulk-in transfer. */
    uint8_t rxq[SIM_RXQ_SIZE];
    unsigned int rxq_len;
    unsigned int rx_packets;
    unsigned int rx_dropped;
    unsigned int tx_reports;

    sim_ap ap;
    uint64_t now_us;                /* advanced by the caller */

    int verbose;
} rtw88_sim;

/* Build the chip (RTW88_CHIP_*): Mac is what the efuse holds, Rfe the RFE
 * option byte, Cut the silicon cut (0 = A, 1 = B, ...). */
void sim_init(rtw88_sim *s, unsigned int chip, const uint8_t mac[6], uint8_t rfe,
              uint8_t cut);

/* Put an access point on the air. */
void sim_ap_init(rtw88_sim *s, unsigned int channel, const uint8_t bssid[6],
                 const char *ssid);

/* The vendor request (bRequest 0x05): returns 0 on success. */
int sim_reg_read(rtw88_sim *s, uint32_t addr, void *buf, unsigned int len);
int sim_reg_write(rtw88_sim *s, uint32_t addr, const void *buf, unsigned int len);

/* One bulk-out transfer on out-pipe index pipe. */
int sim_bulk_out(rtw88_sim *s, unsigned int pipe, const uint8_t *buf,
                 unsigned int len);

/* Let simulated time pass: the AP beacons. */
void sim_advance(rtw88_sim *s, uint64_t us);

/* Fill a bulk-in transfer of at most maxlen bytes; returns its length
 * (0 = nothing pending). */
unsigned int sim_bulk_in(rtw88_sim *s, uint8_t *buf, unsigned int maxlen);

/* The channel path A's RF is tuned to (RF 0x18 bits 7:0). */
unsigned int sim_rf_channel(const rtw88_sim *s);
/* The same for one path. */
unsigned int sim_rf_path_channel(const rtw88_sim *s, unsigned int path);

/* Physical efuse encoder (exposed for the test). */
int sim_efuse_encode(const uint8_t *logical, unsigned int log_size,
                     uint8_t *phys, unsigned int phys_size);

#endif
