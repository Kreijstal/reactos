/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     The miniport's view of the vendored rtlwifi hardware layer
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * The NDIS side never sees struct rtl_priv or anything from rtl_compat.h:
 * it drives the chip through these calls, which stand where mac80211's
 * ieee80211_ops and rtlwifi's pci.c would (probe, start + add_interface,
 * config, bss_info_changed, sta_add, set_key, sw_scan_start/complete, the
 * interrupt handler and the TX/RX rings), and run the same rtlwifi calls
 * in the same order, in glue.c.  The bus underneath is opaque too: the
 * miniport hands in the mapped BAR, configuration-space access and an
 * allocator for memory the device can reach (RTL8723BE_BUS).
 *
 * Threading.  Rtl8723HwIsr() runs at device IRQL and touches only the
 * interrupt status registers.  Rtl8723HwTransmit() may be called at
 * DISPATCH_LEVEL from any thread; it takes the ring lock.  Every other
 * call must come from one thread at a time at PASSIVE_LEVEL (the chip
 * worker): the hardware layer sleeps in its calibration and firmware
 * steps.
 *
 * Plain C types only, so the host test (tool/host) includes it too.
 */

#ifndef _RTL8723BE_HW_H_
#define _RTL8723BE_HW_H_

typedef struct rtl8723be_hw RTL8723BE_HW;

typedef struct _RTL8723BE_BUS
{
    void *Context;
    /* BAR 2, mapped (the register file; rtlwifi's bar_id for the 8723BE). */
    volatile void *Mmio;
    unsigned int MmioLength;
    /* Memory the device can read and write by DMA: 32-bit addressable
     * (the 8723BE's descriptors hold 32-bit addresses), physically
     * contiguous, uncached.  NULL on failure. */
    void *(*AllocCommon)(void *Context, unsigned int Size,
                         unsigned long long *Physical);
    void (*FreeCommon)(void *Context, unsigned int Size, void *Virtual,
                       unsigned long long Physical);
    /* PCI configuration space.  Zero on success. */
    int (*ReadConfig)(void *Context, unsigned int Offset, void *Buffer,
                      unsigned int Length);
    int (*WriteConfig)(void *Context, unsigned int Offset,
                       const void *Buffer, unsigned int Length);
} RTL8723BE_BUS;

/* The device, as the bus driver identified it. */
typedef struct _RTL8723BE_PCI_ID
{
    unsigned short VendorId;
    unsigned short DeviceId;
    unsigned short SubsystemVendorId;
    unsigned short SubsystemId;
    unsigned char RevisionId;
} RTL8723BE_PCI_ID;

/* rtl8723be's module parameters that make sense to change on ReactOS. */
typedef struct _RTL8723BE_PARAMS
{
    int AntSel;                     /* ant_sel: 0 = from efuse, 1, 2 */
    int DebugLevel;                 /* debug_level: rtl_dbg() verbosity */
    unsigned long long DebugMask;   /* debug_mask: COMP_* */
} RTL8723BE_PARAMS;

/* What probe learned, for the bring-up log. */
typedef struct _RTL8723BE_HW_INFO
{
    unsigned int ChipVersion;       /* rtlhal->version (VERSION_8723B_*) */
    unsigned char CutVersion;       /* 0 = A cut, 1 = B, ... */
    unsigned char Smic;             /* manufactured by SMIC (else TSMC/UMC) */
    unsigned char AutoloadOk;       /* efuse holds a calibration map */
    unsigned char MacAddress[6];
    unsigned char MacValid;
    unsigned short EepromVid, EepromDid, EepromSvid, EepromSmid;
    unsigned char EepromVersion;
    unsigned char ChannelPlan;
    unsigned char CrystalCap;
    unsigned char BoardType;
    unsigned char ThermalMeter;
    unsigned char BtCoexist;        /* efuse says Wi-Fi/BT combo */
    unsigned char BtAntNum;         /* 1 or 2 antennas */
    unsigned char BtSingleAntPath;  /* 0 = main, 1 = aux */
    unsigned char AntSel;           /* the ant_sel in force */
    const char *FirmwareName;       /* the image rtl_fw_cb() took */
    unsigned int FirmwareSize;
    unsigned short FwVersion;       /* from the image header */
    unsigned short FwSubVersion;
} RTL8723BE_HW_INFO, *PRTL8723BE_HW_INFO;

/* Frame kinds for Rtl8723HwTransmit. */
#define RTL8723BE_TX_MGMT           0   /* management: MGNT queue, 1 Mbit/s */
#define RTL8723BE_TX_DATA           1   /* data: BE queue, firmware rate adaptation */
#define RTL8723BE_TX_DATA_LOWRATE   2   /* data at the lowest rate (EAPOL, null) */

/* Security for Rtl8723HwTransmit: what the MAC must do to the frame, whose
 * IV the caller has already written. */
#define RTL8723BE_SEC_NONE          0
#define RTL8723BE_SEC_TKIP          1
#define RTL8723BE_SEC_CCMP          3

/* Cipher for Rtl8723HwSetKey. */
#define RTL8723BE_CIPHER_WEP40      1
#define RTL8723BE_CIPHER_TKIP       2
#define RTL8723BE_CIPHER_CCMP       4
#define RTL8723BE_CIPHER_WEP104     5

/* The longest MPDU Rtl8723HwTransmit takes. */
#define RTL8723BE_MAX_TX_FRAME      2400

/* One received frame, as the hardware's receive descriptor describes it. */
typedef struct _RTL8723BE_RX_INFO
{
    unsigned int Frequency;     /* MHz of the channel the radio was on */
    int Rssi;                   /* dBm */
    unsigned char Rate;         /* DESC92C_RATE*: 0-3 CCK, 4-11 OFDM, 12+ MCS */
    unsigned char Decrypted;    /* the MAC decrypted it; IV and trailer remain */
    unsigned char IcvError;
    unsigned char CrcError;
} RTL8723BE_RX_INFO;

/* Frame callback for Rtl8723HwReceive: Frame is the 802.11 frame including
 * its 4-byte FCS. */
typedef void (*RTL8723BE_RX_FRAME_CALLBACK)(void *Context, unsigned char *Frame,
                                            unsigned int Length,
                                            const RTL8723BE_RX_INFO *Info);

/* A frame Rtl8723HwTransmit queued has left the ring (the DMA engine gave
 * its descriptor back); Cookie is what the caller passed in. */
typedef void (*RTL8723BE_TX_DONE_CALLBACK)(void *Context, void *Cookie);

/* Firmware transmit report (C2H TX report) for a frame sent with a report
 * sequence number: EAPOL and null-data frames get one, as on Linux. */
typedef void (*RTL8723BE_TX_REPORT_CALLBACK)(void *Context, unsigned short Sn,
                                             int Acked);

/* Lifetime --------------------------------------------------------------- */

/* Allocate the hardware state.  Firmware is rtl8723befw_36.bin and
 * AltFirmware rtl8723befw.bin (either may be NULL); both must stay valid
 * until Rtl8723HwProbe returns. */
RTL8723BE_HW *Rtl8723HwCreate(const RTL8723BE_BUS *Bus,
                              const RTL8723BE_PCI_ID *Id,
                              const RTL8723BE_PARAMS *Params,
                              const void *Firmware, unsigned int FirmwareLength,
                              const void *AltFirmware,
                              unsigned int AltFirmwareLength);
void Rtl8723HwDestroy(RTL8723BE_HW *Hw);

/* rtl_pci_probe(): PCI configuration, chip version, efuse (MAC address,
 * calibration, BT coexistence), rtl8723be_init_sw_vars() with the firmware
 * request, the DMA rings.  Zero on success. */
int Rtl8723HwProbe(RTL8723BE_HW *Hw, RTL8723BE_HW_INFO *Info);

/* mac80211 start + add_interface(station): rtl_pci_start() -- coex init,
 * rtl8723be_hw_init() (power-on, firmware download, MAC/BB/RF tables,
 * IQ/LC calibration), interrupts on -- then the station's address, the
 * network type and channel 1.  Zero on success; the reason for a failure
 * has been logged.  Rtl8723HwStop() is mac80211's stop. */
int Rtl8723HwStart(RTL8723BE_HW *Hw, const unsigned char *MacAddress);
void Rtl8723HwStop(RTL8723BE_HW *Hw);

/* Firmware version in the image that was downloaded (valid after Probe). */
void Rtl8723HwGetInfo(RTL8723BE_HW *Hw, RTL8723BE_HW_INFO *Info);

void Rtl8723HwSetCallbacks(RTL8723BE_HW *Hw,
                           RTL8723BE_TX_DONE_CALLBACK TxDone,
                           RTL8723BE_TX_REPORT_CALLBACK TxReport,
                           void *Context);

/* Interrupts ------------------------------------------------------------- */

/* The interrupt service routine's part: if the chip is up and interrupting,
 * read and acknowledge HISR/HISRE and return nonzero ("ours").  Device
 * IRQL. */
int Rtl8723HwIsr(RTL8723BE_HW *Hw);
/* Counters for the bring-up log: interrupts taken, and of those how many
 * had RX/TX-done bits. */
void Rtl8723HwInterruptCounts(RTL8723BE_HW *Hw, unsigned int *Total,
                              unsigned int *Rx, unsigned int *Tx);

/* Radio ------------------------------------------------------------------ */

/* Tune to Channel (1..14) at 20 MHz: rtl_op_config(CHANGE_CHANNEL). */
void Rtl8723HwSetChannel(RTL8723BE_HW *Hw, unsigned int Channel);

/* sw_scan_start / sw_scan_complete. */
void Rtl8723HwScanStart(RTL8723BE_HW *Hw);
void Rtl8723HwScanComplete(RTL8723BE_HW *Hw);

/* The hardware radio switch (GPIO): 1 on, 0 off, -1 the board has none. */
int Rtl8723HwRadioSwitch(RTL8723BE_HW *Hw);

/* Link ------------------------------------------------------------------- */

/* bss_info_changed(BSSID): Bssid NULL clears it. */
void Rtl8723HwSetBssid(RTL8723BE_HW *Hw, const unsigned char *Bssid);

/* Before authenticating: what rtl_tx_mgmt_proc() does for an auth frame. */
void Rtl8723HwPrepareJoin(RTL8723BE_HW *Hw);

/* sta_add + bss_info_changed(ASSOC | BASIC_RATES | ERP_*): the AP as a
 * station entry, the rate table and media status to the firmware, the
 * keep-alive.  Rates are the AP's supported rates in 500 kbit/s units
 * (bit 7 = basic), as the IEs carry them. */
void Rtl8723HwAssociated(RTL8723BE_HW *Hw, const unsigned char *Bssid,
                         unsigned short Aid, unsigned short Capability,
                         const unsigned char *Rates, unsigned int RateCount);
void Rtl8723HwDisassociated(RTL8723BE_HW *Hw);

/* Keys ------------------------------------------------------------------- */

/* rtl_op_set_key(SET_KEY): pairwise keys are matched by the peer address,
 * group keys sit at their key ID.  Returns a handle for
 * Rtl8723HwClearKey(), or -1. */
int Rtl8723HwSetKey(RTL8723BE_HW *Hw, int Pairwise, unsigned int KeyId,
                    unsigned int Cipher, const unsigned char *Key,
                    unsigned int KeyLength, const unsigned char *PeerAddress);
void Rtl8723HwClearKey(RTL8723BE_HW *Hw, int Handle);

/* Data path -------------------------------------------------------------- */

/*
 * rtl_pci_tx(): copy one 802.11 frame into the next descriptor of its
 * queue's ring, build the descriptor (rtl8723be_tx_fill_desc) and kick
 * the queue.  Cookie comes back through the TX-done callback.  If the
 * firmware will report on the frame, *ReportSn is its report sequence
 * number, else 0xffff.  Returns 0, or -1 if the ring is full or the chip
 * is down.  Any IRQL up to DISPATCH_LEVEL.
 */
int Rtl8723HwTransmit(RTL8723BE_HW *Hw, const unsigned char *Frame,
                      unsigned int Length, unsigned int Kind,
                      unsigned int Security, void *Cookie,
                      unsigned short *ReportSn);

/* Number of frames queued and not yet given back. */
unsigned int Rtl8723HwTxPending(RTL8723BE_HW *Hw);

/* The receive ring: hand every completed frame to Callback, queue firmware
 * C2H packets, give the descriptors back.  Then reclaim finished transmit
 * descriptors.  Returns the number of frames delivered. */
unsigned int Rtl8723HwReceive(RTL8723BE_HW *Hw,
                              RTL8723BE_RX_FRAME_CALLBACK Callback,
                              void *Context);

/* Housekeeping on the chip thread: process queued C2H packets (TX reports,
 * Bluetooth status for the coexistence code), and every two seconds the
 * rtlwifi watchdog (DIG, power tracking, rate adaptation, coexistence). */
void Rtl8723HwService(RTL8723BE_HW *Hw);

#endif /* _RTL8723BE_HW_H_ */
