/*
 * PROJECT:     ReactOS Realtek rtw88 USB Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     The miniport's view of the vendored rtw88 hardware layer
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * The NDIS side never sees struct rtw_dev or anything from rtw_compat.h:
 * it drives the chip through these calls, which stand where mac80211's
 * ieee80211_ops would (start, add_interface, config, bss_info_changed,
 * sta_add, set_key, sw_scan_start/complete, mgd_prepare_tx) and do what
 * those do upstream, in glue.c.  The bus underneath is equally opaque: the
 * miniport hands in register and bulk-out primitives (RTW88_BUS) and feeds
 * completed bulk-in buffers to Rtw88HwReceive().
 *
 * Every call except Rtw88HwFillTxDesc() and Rtw88HwReceive()'s frame
 * callback must be made at PASSIVE_LEVEL from one thread at a time: each
 * register access is a USB control transfer.  The miniport's chip worker
 * is that thread.
 *
 * Plain C types only, so the host test (tool/host) includes it too.
 */

#ifndef _RTW88_HW_H_
#define _RTW88_HW_H_

typedef struct rtw88_hw RTW88_HW;

/* The bus: what the adapter's USB interface offers the hardware layer. */
typedef struct _RTW88_BUS
{
    void *Context;
    /* Vendor request 0x05: read/write Length (1..254) bytes at Address.
     * Zero on success. */
    int (*ReadReg)(void *Context, unsigned int Address, void *Buffer,
                   unsigned int Length);
    int (*WriteReg)(void *Context, unsigned int Address, const void *Buffer,
                    unsigned int Length);
    /* One bulk-out transfer on out-pipe index Pipe, synchronously (the
     * reserved-page and H2C packets the firmware download and commands
     * send; never data).  Zero on success. */
    int (*BulkOutSync)(void *Context, unsigned int Pipe, const void *Buffer,
                       unsigned int Length);
    /* Begin copies the packet. Finish consumes a non-NULL token exactly
     * once, returning zero only after a full successful transfer. */
    void *(*BeginStartupTx)(void *Context, unsigned int Pipe, const void *Buffer,
                            unsigned int Length);
    int (*FinishStartupTx)(void *Token);
} RTW88_BUS;

#define RTW88_USB_SPEED_HIGH    2
#define RTW88_USB_SPEED_SUPER   3

/* The chips this layer drives: Linux rtw88's rtw8821c_hw_spec and
 * rtw8814a_hw_spec. */
#define RTW88_CHIP_8821C        0   /* RTL8811CU, RTL8821CU */
#define RTW88_CHIP_8814A        1   /* RTL8814AU */

/* What probe learned, for the bring-up log and the OID surface. */
typedef struct _RTW88_HW_INFO
{
    unsigned int ChipVersion;       /* REG_SYS_CFG1 */
    unsigned char CutVersion;       /* 0 = A cut, 1 = B, ... */
    unsigned char RfPathNum;
    unsigned char RfeOption;
    unsigned char PackageType;
    unsigned char CrystalCap;
    unsigned char ChannelPlan;
    unsigned char Regd;
    unsigned char BtCoex;
    unsigned char HwCapNss;
    unsigned char HwCapBw;
    unsigned char HwCapPtcl;
    unsigned char MacAddress[6];
    unsigned char MacValid;
    unsigned short FwVersion;
    unsigned char FwSubVersion;
    unsigned char FwSubIndex;
    unsigned short FwH2cVersion;
    unsigned int FwFeature;
    unsigned int BulkOutPipes;
} RTW88_HW_INFO, *PRTW88_HW_INFO;

/* Frame kinds for Rtw88HwFillTxDesc. */
#define RTW88_TX_MGMT           0   /* management/control: lowest basic rate */
#define RTW88_TX_DATA           1   /* data: firmware rate adaptation */
#define RTW88_TX_DATA_LOWRATE   2   /* data at the management rate (EAPOL, null) */

/* Security for Rtw88HwFillTxDesc: what the MAC must do to the frame, whose
 * IV the caller has already written. */
#define RTW88_SEC_NONE          0
#define RTW88_SEC_TKIP          1
#define RTW88_SEC_CCMP          3

/* Cipher for Rtw88HwSetKey (the security CAM's key types). */
#define RTW88_CIPHER_WEP40      1
#define RTW88_CIPHER_TKIP       2
#define RTW88_CIPHER_CCMP       4
#define RTW88_CIPHER_WEP104     5

/* The largest transmit descriptor that precedes a bulk-out frame (48
 * bytes on the 8821C, 40 on the 8814A: Rtw88HwTxDescSize()). */
#define RTW88_TX_DESC_SIZE      48

/* One received frame, as the hardware's receive descriptor describes it. */
typedef struct _RTW88_RX_INFO
{
    unsigned int Frequency;     /* MHz of the channel the radio was on */
    int Rssi;                   /* dBm, or -100 without PHY status */
    unsigned char Rate;         /* DESC_RATE* */
    unsigned char Decrypted;    /* the MAC decrypted it; IV and trailer remain */
    unsigned char IcvError;
    unsigned char CrcError;
} RTW88_RX_INFO;

/* Frame callback for Rtw88HwReceive: Frame is the 802.11 frame including
 * its 4-byte FCS. */
typedef void (*RTW88_RX_FRAME_CALLBACK)(void *Context, unsigned char *Frame,
                                        unsigned int Length,
                                        const RTW88_RX_INFO *Info);

/* Firmware transmit report for a frame sent with Report set. */
typedef void (*RTW88_TX_REPORT_CALLBACK)(void *Context, unsigned char Sn,
                                         int Acked);

/* Lifetime --------------------------------------------------------------- */

/* Allocate the hardware state for Chip (RTW88_CHIP_*) and take the
 * firmware image (which must stay valid until Rtw88HwDestroy).
 * BulkOutPipes is the interface's bulk-out endpoint count, which decides
 * the queue-to-pipe mapping. */
RTW88_HW *Rtw88HwCreate(const RTW88_BUS *Bus, unsigned int Chip,
                        unsigned int BulkOutPipes, unsigned int UsbSpeed,
                        const void *Firmware, unsigned int FirmwareLength);
void Rtw88HwDestroy(RTW88_HW *Hw);

/* rtw_usb_probe(): read the chip version and the efuse (which powers the
 * MAC up, loads the firmware once and powers it down again), parse the
 * board tables, apply the USB PHY parameters.  Zero on success. */
int Rtw88HwProbe(RTW88_HW *Hw, RTW88_HW_INFO *Info);

/* ieee80211_ops start + add_interface(station): full power-on with the
 * firmware download, MAC/BB/RF init, security engine, receive filter.
 * Zero on success.  Rtw88HwStop() powers the chip off again. */
int Rtw88HwStart(RTW88_HW *Hw, const unsigned char *MacAddress);
/* After a failed start, returns the failed USB H2C pipe or -1. */
int Rtw88HwFailedStartupPipe(RTW88_HW *Hw);
void Rtw88HwStop(RTW88_HW *Hw);

/* Callbacks for things the firmware reports. */
void Rtw88HwSetTxReportCallback(RTW88_HW *Hw, RTW88_TX_REPORT_CALLBACK Callback,
                                void *Context);

/* Radio ----------------------------------------------------------------- */

/* Tune to Channel (1..14, 36..177) at 20 MHz: rtw_set_channel(). */
void Rtw88HwSetChannel(RTW88_HW *Hw, unsigned int Channel);
unsigned int Rtw88HwChannelToFrequency(unsigned int Channel);

/* sw_scan_start / sw_scan_complete: receive every BSS's beacons and probe
 * responses, then go back to filtering by our own BSSID. */
void Rtw88HwScanStart(RTW88_HW *Hw);
void Rtw88HwScanComplete(RTW88_HW *Hw);

/* Link ------------------------------------------------------------------ */

/* bss_info_changed(BSSID): Bssid NULL clears it. */
void Rtw88HwSetBssid(RTW88_HW *Hw, const unsigned char *Bssid);

/* mgd_prepare_tx: RF calibration on the channel we are about to join on. */
void Rtw88HwPrepareJoin(RTW88_HW *Hw);

/* bss_info_changed(ASSOC) + sta_add: AID into the port, media status and
 * rate-adaptation info to the firmware.  Rates are the AP's supported
 * rates in 500 kbit/s units (bit 7 = basic), as the IEs carry them. */
void Rtw88HwAssociated(RTW88_HW *Hw, unsigned short Aid,
                       const unsigned char *Rates, unsigned int RateCount);
void Rtw88HwDisassociated(RTW88_HW *Hw);

/* Keys ------------------------------------------------------------------ */

/* Write one security CAM entry.  Pairwise keys go above the four default
 * (group) slots and are matched by the peer address; group keys sit at
 * their key ID.  Returns the CAM index used, or -1. */
int Rtw88HwSetKey(RTW88_HW *Hw, int Pairwise, unsigned int KeyId,
                  unsigned int Cipher, const unsigned char *Key,
                  unsigned int KeyLength, const unsigned char *PeerAddress);
void Rtw88HwClearKey(RTW88_HW *Hw, int CamIndex);

/* Data path ------------------------------------------------------------- */

/* The chip's transmit descriptor size: the frame follows it at this
 * offset in every bulk-out transfer. */
unsigned int Rtw88HwTxDescSize(RTW88_HW *Hw);

/*
 * Build the transmit descriptor for one frame of Length bytes and
 * say which bulk-out pipe it goes on.  Callable at DISPATCH_LEVEL (no
 * register access).  Report asks the firmware for a transmit report, whose
 * sequence number is returned in *Sn.  Returns the pipe index, or -1.
 */
int Rtw88HwFillTxDesc(RTW88_HW *Hw, unsigned char *Desc,
                      const unsigned char *Frame, unsigned int Length,
                      unsigned int Kind, unsigned int Security,
                      int Report, unsigned char *Sn);

/* Walk one completed bulk-in buffer (several aggregated packets), hand each
 * 802.11 frame to Callback and queue firmware C2H packets for
 * Rtw88HwService().  Returns the number of frames delivered. */
unsigned int Rtw88HwReceive(RTW88_HW *Hw, unsigned char *Buffer,
                            unsigned int Length,
                            RTW88_RX_FRAME_CALLBACK Callback, void *Context);

/* Housekeeping on the chip thread: process queued C2H packets, and every
 * two seconds run the dynamic mechanisms (DIG, rate adaptation info,
 * power tracking, CFO) the way rtw_watch_dog_work() does. */
void Rtw88HwService(RTW88_HW *Hw);

/* Counters for the bring-up log. */
unsigned int Rtw88HwRegisterErrors(RTW88_HW *Hw);

#endif /* _RTW88_HW_H_ */
