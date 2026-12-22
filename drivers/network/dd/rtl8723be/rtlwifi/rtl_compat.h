/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux kernel and mac80211 primitives for the vendored
 *              rtlwifi sources
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * The files in this directory are Linux rtlwifi (drivers/net/wireless/
 * realtek/rtlwifi, GPL-2.0) with their <linux/...> and <net/...> include
 * lines removed; wifi.h includes this header instead.  The generic kernel
 * primitives (types, bit helpers, locks, completions, delays, polling
 * loops, sk_buffs, lists) are rtw88's (../../rtw88/rtw88/rtw_compat.h,
 * with its two backends: the kernel one and the host test's).  What
 * rtlwifi needs beyond that -- a larger slice of mac80211 and cfg80211,
 * tasklets and timers that never run, PCI and DMA hooks that resolve to
 * the glue (glue.c) -- is here.
 *
 * None of the mac80211 types below is a real mac80211: the structures
 * carry the fields rtlwifi reads or writes, laid out the way mac80211 lays
 * them out where rtlwifi depends on it (ieee80211_tx_info's control and
 * status rates overlay, the driver data behind them).
 */

#ifndef _RTL_COMPAT_H_
#define _RTL_COMPAT_H_

#define RTW_COMPAT_NO_MAC80211
#define RTW_COMPAT_LOG_PREFIX   "RTL8723BE: "
#include "../../rtw88/rtw88/rtw_compat.h"

#ifdef RTW88_HOST_TEST
#include <stdarg.h>
#else
/* <stdint.h> names a few declarations use */
typedef s8  int8_t;
typedef s16 int16_t;
typedef s32 int32_t;
typedef u8  uint8_t;
typedef u16 uint16_t;
typedef u32 uint32_t;
#ifndef _UINTPTR_T_DEFINED
#define _UINTPTR_T_DEFINED
typedef __UINTPTR_TYPE__ uintptr_t;
#endif
/* the PSDK's COM "interface" keyword; rtl_hal has a field of that name */
#undef interface
#endif

#define KBUILD_MODNAME          "rtl8723be"
/* rtl_dbg() is compiled in; mod_params->debug_level/debug_mask (from the
 * registry, see glue.c) decide what it prints. */
#define CONFIG_RTLWIFI_DEBUG    1

/* ---------------------------------------------------------------------
 * Kernel odds and ends
 * --------------------------------------------------------------------- */

void rtl_compat_vprint(const char *fmt, va_list args);
#define pr_info(fmt, ...)       RtwDbgPrint(RTW_COMPAT_LOG_PREFIX fmt, ##__VA_ARGS__)
#define pr_warn(fmt, ...)       RtwDbgPrint(RTW_COMPAT_LOG_PREFIX "warning: " fmt, ##__VA_ARGS__)
#define pr_debug(fmt, ...)      ((void)0)
#define DUMP_PREFIX_NONE        0
void print_hex_dump_bytes(const char *prefix, int type, const void *buf,
                          size_t len);

#define __user
#define __init
#define __exit
#define EXPORT_SYMBOL_GPL(x)
#define MODULE_DEVICE_TABLE(t, x)
#define THIS_MODULE             NULL
#define ullong                  unsigned long long
#define S32_MAX                 0x7fffffff
#define S16_MAX                 0x7fff
#define S16_MIN                 (-0x8000)
#define BIT_ULL_MASK(n)         (1ULL << (n))
#define jiffies_to_usecs(j)     ((unsigned int)(j) * 1000)
#define usecs_to_jiffies(u)     ((unsigned long)((u) + 999) / 1000)
#define time_after_eq(a, b)     ((long)((a) - (b)) >= 0)
#define typeof                  __typeof__
#define MSEC_PER_SEC            1000L
#define noinline_for_stack      __attribute__((__noinline__))
#define noinline                __attribute__((__noinline__))

/* debugfs/seq_file: only the btcoex "display" helpers print through these,
 * and nothing calls them. */
#define seq_puts(m, s)          ((void)(m))
#define seq_printf(m, ...)      ((void)(m))
#define unreachable()           __builtin_unreachable()

typedef s64 time64_t;
static inline time64_t ktime_get_real_seconds(void) { return 0; }

/* MMIO: pci.h's accessors read and write the BAR through these. */
#ifdef RTW88_HOST_TEST
u8 readb(const volatile void *addr);
u16 readw(const volatile void *addr);
u32 readl(const volatile void *addr);
void writeb(u8 v, volatile void *addr);
void writew(u16 v, volatile void *addr);
void writel(u32 v, volatile void *addr);
#else
/* (the DDK's prototypes take volatile pointers on amd64, plain ones on
 * i386: go through an integer) */
#define readb(a)        READ_REGISTER_UCHAR((PUCHAR)(ULONG_PTR)(a))
#define readw(a)        READ_REGISTER_USHORT((PUSHORT)(ULONG_PTR)(a))
#define readl(a)        READ_REGISTER_ULONG((PULONG)(ULONG_PTR)(a))
#define writeb(v, a)    WRITE_REGISTER_UCHAR((PUCHAR)(ULONG_PTR)(a), (v))
#define writew(v, a)    WRITE_REGISTER_USHORT((PUSHORT)(ULONG_PTR)(a), (v))
#define writel(v, a)    WRITE_REGISTER_ULONG((PULONG)(ULONG_PTR)(a), (v))
#endif

static inline size_t list_count_nodes(struct list_head *head)
{
    struct list_head *p;
    size_t n = 0;

    for (p = head->next; p != head; p = p->next)
        n++;
    return n;
}

static inline void list_del_init(struct list_head *e) { list_del(e); }
#define list_for_each_entry_rcu(pos, head, member) list_for_each_entry(pos, head, member)

#define rcu_read_lock()         ((void)0)
#define rcu_read_unlock()       ((void)0)
#define synchronize_rcu()       ((void)0)

#define skb_queue_walk(queue, skb) \
    for (skb = (queue)->next; skb != (struct sk_buff *)(queue); skb = skb->next)

/* rtlwifi allocates one structure per call this way (kmalloc_obj is newer
 * Linux's typed kmalloc). */
#define kmalloc_obj(o, ...)     kmalloc(sizeof(o), GFP_KERNEL)
#define kzalloc_obj(o, ...)     kzalloc(sizeof(o), GFP_KERNEL)
#define kzalloc_objs(t, n, ...) kcalloc(n, sizeof(t), GFP_KERNEL)

/* Deferred work.  The glue runs everything on the miniport's chip worker in
 * a fixed order (watchdog, C2H), so nothing is ever queued or armed. */
struct tasklet_struct { int unused; };
#define tasklet_setup(t, f)             ((void)(t))
#define tasklet_schedule(t)             ((void)(t))
#define tasklet_kill(t)                 ((void)(t))
#define from_tasklet(v, t, f)           NULL
#define timer_setup(t, f, fl)           ((void)(t))
#define mod_timer(t, e)                 ((void)(t))
#define timer_delete_sync(t)            ((void)(t))
#define timer_delete(t)                 ((void)(t))
#define timer_container_of(v, t, f)     NULL
#define queue_delayed_work(q, w, d)     ({ (void)(w); true; })
#define queue_work(q, w)                ({ (void)(w); true; })
#define schedule_work(w)                ({ (void)(w); true; })
#define flush_workqueue(q)              ((void)(q))
#define destroy_workqueue(q)            ((void)(q))
#define MSECS(t)                        msecs_to_jiffies(t)

/* struct device / pci_dev: rtlwifi only carries pointers to them; DMA
 * mapping goes through the glue, which knows which memory the device can
 * reach (glue.c). */
struct device { int unused; };
struct pci_dev {
    struct device dev;
    u16 vendor, device;
    u16 subsystem_vendor, subsystem_device;
    u8 revision;
    unsigned int irq;
};
struct usb_device;
struct urb;
struct regulatory_request;
struct pci_device_id;
struct usb_interface;
struct dentry;
struct inode;
struct file;
struct seq_file;
struct firmware;

#define DMA_BIT_MASK(n)         (((n) == 64) ? ~0ULL : ((1ULL << (n)) - 1))
#define DMA_TO_DEVICE           1
#define DMA_FROM_DEVICE         2
#define DMA_MAPPING_ERROR       (~(dma_addr_t)0)
dma_addr_t rtl_glue_dma_map(const void *ptr, size_t size);
#define dma_map_single(dev, ptr, size, dir)     rtl_glue_dma_map(ptr, size)
#define dma_unmap_single(dev, addr, size, dir)  ((void)(addr))
#define dma_mapping_error(dev, addr)            ((addr) == DMA_MAPPING_ERROR)

/* Firmware requests are answered from the images the miniport read from
 * System32\drivers (glue.c). */
int request_firmware_nowait(void *module, int uevent, const char *name,
                            struct device *device, gfp_t gfp, void *context,
                            void (*cont)(const struct firmware *fw, void *context));
int request_firmware(const struct firmware **fw, const char *name,
                     struct device *device);
void release_firmware(const struct firmware *fw);

/* IP headers rtl_is_special_data() looks into. */
#define ETH_P_IP                0x0800
#define ETH_P_ARP               0x0806
#define ETH_P_PAE               0x888E
#define ETH_P_IPV6              0x86DD
#define IPPROTO_UDP             17
struct iphdr {
    u8 ihl:4, version:4;
    u8 tos;
    __be16 tot_len;
    __be16 id;
    __be16 frag_off;
    u8 ttl;
    u8 protocol;
    u16 check;
    __be32 saddr;
    __be32 daddr;
};
struct udphdr {
    __be16 source;
    __be16 dest;
    __be16 len;
    u16 check;
};
#define be16_to_cpup(p)         be16_to_cpu(*(const u16 *)(p))
#define le32_to_cpu_array(p, n) ((void)(p))

#define __skb_queue_purge(l)    skb_queue_purge(l)
#define ether_addr_equal_64bits(a, b)   ether_addr_equal(a, b)
static inline bool ether_addr_equal_unaligned(const u8 *a, const u8 *b)
{ return !memcmp(a, b, ETH_ALEN); }

/* ---------------------------------------------------------------------
 * 802.11 frames (<linux/ieee80211.h>)
 * --------------------------------------------------------------------- */

#define FCS_LEN                         4
#define IEEE80211_FCTL_VERS             0x0003
#define IEEE80211_FCTL_FTYPE            0x000c
#define IEEE80211_FCTL_STYPE            0x00f0
#define IEEE80211_FCTL_TODS             0x0100
#define IEEE80211_FCTL_FROMDS           0x0200
#define IEEE80211_FCTL_MOREFRAGS        0x0400
#define IEEE80211_FCTL_RETRY            0x0800
#define IEEE80211_FCTL_PM               0x1000
#define IEEE80211_FCTL_MOREDATA         0x2000
#define IEEE80211_FCTL_PROTECTED        0x4000
#define IEEE80211_FCTL_ORDER            0x8000
#define IEEE80211_SCTL_FRAG             0x000F
#define IEEE80211_SCTL_SEQ              0xFFF0
#define IEEE80211_FTYPE_MGMT            0x0000
#define IEEE80211_FTYPE_CTL             0x0004
#define IEEE80211_FTYPE_DATA            0x0008
#define IEEE80211_STYPE_ASSOC_REQ       0x0000
#define IEEE80211_STYPE_ASSOC_RESP      0x0010
#define IEEE80211_STYPE_REASSOC_REQ     0x0020
#define IEEE80211_STYPE_PROBE_REQ       0x0040
#define IEEE80211_STYPE_PROBE_RESP      0x0050
#define IEEE80211_STYPE_BEACON          0x0080
#define IEEE80211_STYPE_ATIM            0x0090
#define IEEE80211_STYPE_DISASSOC        0x00A0
#define IEEE80211_STYPE_AUTH            0x00B0
#define IEEE80211_STYPE_DEAUTH          0x00C0
#define IEEE80211_STYPE_ACTION          0x00D0
#define IEEE80211_STYPE_PSPOLL          0x00A0
#define IEEE80211_STYPE_DATA            0x0000
#define IEEE80211_STYPE_NULLFUNC        0x0040
#define IEEE80211_STYPE_QOS_DATA        0x0080
#define IEEE80211_STYPE_QOS_NULLFUNC    0x00C0
#define IEEE80211_QOS_CTL_TID_MASK      0x000f
#define IEEE80211_MAX_SSID_LEN          32
#define IEEE80211_MAX_AMPDU_BUF_HT      0x40
#define IEEE80211_NUM_ACS               4
#define IEEE80211_NUM_TIDS              16
#define IEEE80211_AC_VO                 0
#define IEEE80211_AC_VI                 1
#define IEEE80211_AC_BE                 2
#define IEEE80211_AC_BK                 3
#define WLAN_EID_SSID                   0
#define WLAN_EID_TIM                    5
#define WLAN_EID_VENDOR_SPECIFIC        221
#define WLAN_CATEGORY_BACK              3
#define WLAN_ACTION_ADDBA_REQ           0
#define WLAN_ACTION_ADDBA_RESP          1
#define WLAN_ACTION_DELBA               2
#define WLAN_CATEGORY_HT                7
#define WLAN_HT_ACTION_SMPS             1
#define WLAN_CIPHER_SUITE_WEP40         0x000FAC01
#define WLAN_CIPHER_SUITE_TKIP          0x000FAC02
#define WLAN_CIPHER_SUITE_CCMP          0x000FAC04
#define WLAN_CIPHER_SUITE_WEP104        0x000FAC05
#define WLAN_CIPHER_SUITE_AES_CMAC      0x000FAC06

struct ieee80211_hdr {
    __le16 frame_control;
    __le16 duration_id;
    u8 addr1[ETH_ALEN];
    u8 addr2[ETH_ALEN];
    u8 addr3[ETH_ALEN];
    __le16 seq_ctrl;
    u8 addr4[ETH_ALEN];
} __packed;

struct ieee80211_hdr_3addr {
    __le16 frame_control;
    __le16 duration_id;
    u8 addr1[ETH_ALEN];
    u8 addr2[ETH_ALEN];
    u8 addr3[ETH_ALEN];
    __le16 seq_ctrl;
} __packed;

struct ieee80211_mgmt {
    __le16 frame_control;
    __le16 duration;
    u8 da[ETH_ALEN];
    u8 sa[ETH_ALEN];
    u8 bssid[ETH_ALEN];
    __le16 seq_ctrl;
    union {
        struct {
            __le64 timestamp;
            __le16 beacon_int;
            __le16 capab_info;
            u8 variable[];
        } __packed beacon;
        struct {
            __le64 timestamp;
            __le16 beacon_int;
            __le16 capab_info;
            u8 variable[];
        } __packed probe_resp;
        struct {
            u8 category;
            union {
                struct {
                    u8 action_code;
                    u8 variable[];
                } __packed ht_smps;
                struct {
                    u8 action_code;
                    u8 dialog_token;
                    __le16 capab;
                    __le16 timeout;
                    __le16 start_seq_num;
                    u8 variable[];
                } __packed addba_req;
                struct {
                    u8 action_code;
                    __le16 params;
                    __le16 reason_code;
                } __packed delba;
                u8 action_code;
            } u;
        } __packed action;
    } u;
} __packed;

struct ieee80211_tim_ie {
    u8 dtim_count;
    u8 dtim_period;
    u8 bitmap_ctrl;
    u8 virtual_map[1];
} __packed;

#define IEEE80211_MIN_ACTION_SIZE(type) offsetof(struct ieee80211_mgmt, u.action.u.type)

static inline bool ieee80211_has_tods(__le16 fc) { return !!(fc & IEEE80211_FCTL_TODS); }
static inline bool ieee80211_has_fromds(__le16 fc) { return !!(fc & IEEE80211_FCTL_FROMDS); }
static inline bool ieee80211_has_a4(__le16 fc)
{ return (fc & (IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS)) == (IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS); }
static inline bool ieee80211_has_protected(__le16 fc) { return !!(fc & IEEE80211_FCTL_PROTECTED); }
static inline bool ieee80211_has_pm(__le16 fc) { return !!(fc & IEEE80211_FCTL_PM); }
static inline bool ieee80211_has_morefrags(__le16 fc) { return !!(fc & IEEE80211_FCTL_MOREFRAGS); }
static inline bool ieee80211_is_mgmt(__le16 fc)
{ return (fc & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_MGMT; }
static inline bool ieee80211_is_ctl(__le16 fc)
{ return (fc & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_CTL; }
static inline bool ieee80211_is_data(__le16 fc)
{ return (fc & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_DATA; }
static inline bool ieee80211_is_data_qos(__le16 fc)
{ return (fc & (IEEE80211_FCTL_FTYPE | 0x0080)) == (IEEE80211_FTYPE_DATA | 0x0080); }
#define __RTL_IS_STYPE(name, ftype, stype)                                  \
    static inline bool ieee80211_is_##name(__le16 fc)                       \
    { return (fc & (IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) ==        \
             ((ftype) | (stype)); }
__RTL_IS_STYPE(beacon, IEEE80211_FTYPE_MGMT, IEEE80211_STYPE_BEACON)
__RTL_IS_STYPE(probe_resp, IEEE80211_FTYPE_MGMT, IEEE80211_STYPE_PROBE_RESP)
__RTL_IS_STYPE(probe_req, IEEE80211_FTYPE_MGMT, IEEE80211_STYPE_PROBE_REQ)
__RTL_IS_STYPE(auth, IEEE80211_FTYPE_MGMT, IEEE80211_STYPE_AUTH)
__RTL_IS_STYPE(action, IEEE80211_FTYPE_MGMT, IEEE80211_STYPE_ACTION)
__RTL_IS_STYPE(assoc_req, IEEE80211_FTYPE_MGMT, IEEE80211_STYPE_ASSOC_REQ)
__RTL_IS_STYPE(reassoc_req, IEEE80211_FTYPE_MGMT, IEEE80211_STYPE_REASSOC_REQ)
__RTL_IS_STYPE(assoc_resp, IEEE80211_FTYPE_MGMT, IEEE80211_STYPE_ASSOC_RESP)
__RTL_IS_STYPE(disassoc, IEEE80211_FTYPE_MGMT, IEEE80211_STYPE_DISASSOC)
__RTL_IS_STYPE(deauth, IEEE80211_FTYPE_MGMT, IEEE80211_STYPE_DEAUTH)
__RTL_IS_STYPE(pspoll, IEEE80211_FTYPE_CTL, IEEE80211_STYPE_PSPOLL)
__RTL_IS_STYPE(nullfunc, IEEE80211_FTYPE_DATA, IEEE80211_STYPE_NULLFUNC)
__RTL_IS_STYPE(qos_nullfunc, IEEE80211_FTYPE_DATA, IEEE80211_STYPE_QOS_NULLFUNC)
#undef __RTL_IS_STYPE

static inline bool _ieee80211_is_robust_mgmt_frame(struct ieee80211_hdr *hdr)
{
    __le16 fc = hdr->frame_control;

    if (ieee80211_is_disassoc(fc) || ieee80211_is_deauth(fc))
        return true;
    if (ieee80211_is_action(fc))
    {
        u8 *category = ((u8 *)hdr) + 24;
        /* public (4), HT (7), self-protected (15), protected dual of
         * public (9), vendor-specific (127) are not robust */
        return *category != 4 && *category != 7 && *category != 15 &&
               *category != 9 && *category != 127;
    }
    return false;
}

static inline u8 *ieee80211_get_qos_ctl(struct ieee80211_hdr *hdr)
{
    if (ieee80211_has_a4(hdr->frame_control))
        return (u8 *)hdr + 30;
    return (u8 *)hdr + 24;
}
static inline u8 ieee80211_get_tid(struct ieee80211_hdr *hdr)
{ return ieee80211_get_qos_ctl(hdr)[0] & IEEE80211_QOS_CTL_TID_MASK; }
static inline u8 *ieee80211_get_DA(struct ieee80211_hdr *hdr)
{
    if (ieee80211_has_tods(hdr->frame_control))
        return hdr->addr3;
    return hdr->addr1;
}
static inline u8 *ieee80211_get_SA(struct ieee80211_hdr *hdr)
{
    if (ieee80211_has_a4(hdr->frame_control))
        return hdr->addr4;
    if (ieee80211_has_fromds(hdr->frame_control))
        return hdr->addr3;
    return hdr->addr2;
}
static inline unsigned int ieee80211_hdrlen(__le16 fc)
{
    unsigned int hdrlen = 24;

    if (ieee80211_is_ctl(fc))
        return 10;
    if (ieee80211_is_data(fc))
    {
        if (ieee80211_has_a4(fc))
            hdrlen = 30;
        if (ieee80211_is_data_qos(fc))
        {
            hdrlen += 2;
            if (fc & IEEE80211_FCTL_ORDER)
                hdrlen += 4;
        }
    }
    return hdrlen;
}
static inline unsigned int ieee80211_get_hdrlen_from_skb(const struct sk_buff *skb)
{
    if (skb->len < 10)
        return 0;
    return ieee80211_hdrlen(((const struct ieee80211_hdr *)skb->data)->frame_control);
}

/* ---------------------------------------------------------------------
 * cfg80211
 * --------------------------------------------------------------------- */

enum nl80211_band {
    NL80211_BAND_2GHZ,
    NL80211_BAND_5GHZ,
    NL80211_BAND_60GHZ,
    NL80211_BAND_6GHZ,
    NUM_NL80211_BANDS,
};

enum nl80211_iftype {
    NL80211_IFTYPE_UNSPECIFIED,
    NL80211_IFTYPE_ADHOC,
    NL80211_IFTYPE_STATION,
    NL80211_IFTYPE_AP,
    NL80211_IFTYPE_AP_VLAN,
    NL80211_IFTYPE_WDS,
    NL80211_IFTYPE_MONITOR,
    NL80211_IFTYPE_MESH_POINT,
    NL80211_IFTYPE_P2P_CLIENT,
    NL80211_IFTYPE_P2P_GO,
    NL80211_IFTYPE_P2P_DEVICE,
};

enum nl80211_channel_type {
    NL80211_CHAN_NO_HT,
    NL80211_CHAN_HT20,
    NL80211_CHAN_HT40MINUS,
    NL80211_CHAN_HT40PLUS,
};

enum nl80211_chan_width {
    NL80211_CHAN_WIDTH_20_NOHT,
    NL80211_CHAN_WIDTH_20,
    NL80211_CHAN_WIDTH_40,
    NL80211_CHAN_WIDTH_80,
    NL80211_CHAN_WIDTH_80P80,
    NL80211_CHAN_WIDTH_160,
};

enum nl80211_dfs_regions {
    NL80211_DFS_UNSET,
    NL80211_DFS_FCC,
    NL80211_DFS_ETSI,
    NL80211_DFS_JP,
};

#define IEEE80211_CHAN_DISABLED         BIT(0)
#define IEEE80211_CHAN_NO_IR            BIT(1)
#define IEEE80211_CHAN_PASSIVE_SCAN     IEEE80211_CHAN_NO_IR
#define IEEE80211_CHAN_NO_IBSS          IEEE80211_CHAN_NO_IR
#define IEEE80211_CHAN_RADAR            BIT(3)

struct ieee80211_channel {
    enum nl80211_band band;
    u32 center_freq;
    u16 hw_value;
    u32 flags;
    int max_antenna_gain;
    int max_power;
    int max_reg_power;
    bool beacon_found;
    u32 orig_flags;
    int orig_mag, orig_mpwr;
};

#define IEEE80211_RATE_SHORT_PREAMBLE   BIT(0)
struct ieee80211_rate {
    u32 flags;
    u16 bitrate;
    u16 hw_value, hw_value_short;
};

#define IEEE80211_HT_CAP_LDPC_CODING            0x0001
#define IEEE80211_HT_CAP_SUP_WIDTH_20_40        0x0002
#define IEEE80211_HT_CAP_SM_PS                  0x000C
#define IEEE80211_HT_CAP_GRN_FLD                0x0010
#define IEEE80211_HT_CAP_SGI_20                 0x0020
#define IEEE80211_HT_CAP_SGI_40                 0x0040
#define IEEE80211_HT_CAP_TX_STBC                0x0080
#define IEEE80211_HT_CAP_RX_STBC                0x0300
#define IEEE80211_HT_CAP_DSSSCCK40              0x1000
#define IEEE80211_HT_CAP_MAX_AMSDU              0x0800
#define IEEE80211_HT_MCS_MASK_LEN               10
#define IEEE80211_HT_MCS_TX_DEFINED             0x01
#define IEEE80211_HT_MAX_AMPDU_64K              3
#define IEEE80211_HT_MPDU_DENSITY_16            7
#define IEEE80211_VHT_CAP_SHORT_GI_80           0x00000020
#define IEEE80211_VHT_MCS_SUPPORT_0_7           0
#define IEEE80211_VHT_MCS_SUPPORT_0_8           1
#define IEEE80211_VHT_MCS_SUPPORT_0_9           2
#define IEEE80211_VHT_MCS_NOT_SUPPORTED         3

struct ieee80211_mcs_info {
    u8 rx_mask[IEEE80211_HT_MCS_MASK_LEN];
    __le16 rx_highest;
    u8 tx_params;
    u8 reserved[3];
} __packed;

struct ieee80211_sta_ht_cap {
    u16 cap;
    bool ht_supported;
    u8 ampdu_factor;
    u8 ampdu_density;
    struct ieee80211_mcs_info mcs;
};

struct ieee80211_vht_mcs_info {
    __le16 rx_mcs_map;
    __le16 rx_highest;
    __le16 tx_mcs_map;
    __le16 tx_highest;
} __packed;

struct ieee80211_sta_vht_cap {
    bool vht_supported;
    u32 cap;
    struct ieee80211_vht_mcs_info vht_mcs;
};

struct ieee80211_supported_band {
    struct ieee80211_channel *channels;
    struct ieee80211_rate *bitrates;
    enum nl80211_band band;
    int n_channels;
    int n_bitrates;
    struct ieee80211_sta_ht_cap ht_cap;
    struct ieee80211_sta_vht_cap vht_cap;
};

struct wiphy {
    struct ieee80211_supported_band *bands[NUM_NL80211_BANDS];
};

struct cfg80211_chan_def {
    struct ieee80211_channel *chan;
    enum nl80211_chan_width width;
    u32 center_freq1;
    u32 center_freq2;
};

static inline enum nl80211_channel_type
cfg80211_get_chandef_type(const struct cfg80211_chan_def *chandef)
{
    switch (chandef->width)
    {
    case NL80211_CHAN_WIDTH_20_NOHT:
        return NL80211_CHAN_NO_HT;
    case NL80211_CHAN_WIDTH_20:
        return NL80211_CHAN_HT20;
    case NL80211_CHAN_WIDTH_40:
        if (chandef->center_freq1 > chandef->chan->center_freq)
            return NL80211_CHAN_HT40PLUS;
        return NL80211_CHAN_HT40MINUS;
    default:
        return NL80211_CHAN_NO_HT;
    }
}

static inline int ieee80211_channel_to_frequency(int chan, enum nl80211_band band)
{
    if (band == NL80211_BAND_2GHZ)
    {
        if (chan == 14)
            return 2484;
        if (chan < 14)
            return 2407 + chan * 5;
        return 0;
    }
    if (band == NL80211_BAND_5GHZ)
        return 5000 + chan * 5;
    return 0;
}

/* ---------------------------------------------------------------------
 * mac80211
 * --------------------------------------------------------------------- */

enum mac80211_rx_encoding {
    RX_ENC_LEGACY = 0,
    RX_ENC_HT,
    RX_ENC_VHT,
    RX_ENC_HE,
};

#define RX_FLAG_MACTIME_START       BIT(2)
#define RX_FLAG_DECRYPTED           BIT(4)
#define RX_FLAG_MMIC_ERROR          BIT(6)
#define RX_FLAG_FAILED_FCS_CRC      BIT(8)
#define RX_FLAG_NO_SIGNAL_VAL       BIT(12)
#define RX_ENC_FLAG_SHORTPRE        BIT(0)
#define RX_ENC_FLAG_SHORT_GI        BIT(2)
#define RATE_INFO_BW_20             0
#define RATE_INFO_BW_40             3
#define RATE_INFO_BW_80             4

struct ieee80211_rx_status {
    u64 mactime;
    u32 device_timestamp;
    u32 flag;
    u16 freq;
    u8 enc_flags;
    u8 encoding;
    u8 bw;
    u8 rate_idx;
    u8 nss;
    u8 band;
    u8 antenna;
    s8 signal;
    u8 chains;
    s8 chain_signal[4];
};

#define IEEE80211_TX_MAX_RATES          4
#define IEEE80211_TX_RC_USE_RTS_CTS     BIT(0)
#define IEEE80211_TX_RC_USE_CTS_PROTECT BIT(1)
#define IEEE80211_TX_RC_USE_SHORT_PREAMBLE BIT(2)
#define IEEE80211_TX_RC_MCS             BIT(3)
#define IEEE80211_TX_RC_GREEN_FIELD     BIT(4)
#define IEEE80211_TX_RC_40_MHZ_WIDTH    BIT(5)
#define IEEE80211_TX_RC_DUP_DATA        BIT(6)
#define IEEE80211_TX_RC_SHORT_GI        BIT(7)
#define IEEE80211_TX_RC_VHT_MCS         BIT(8)
#define IEEE80211_TX_RC_80_MHZ_WIDTH    BIT(9)
#define IEEE80211_TX_RC_160_MHZ_WIDTH   BIT(10)

struct ieee80211_tx_rate {
    s8 idx;
    u16 count:5,
        flags:11;
} __packed;

static inline u8 ieee80211_rate_get_vht_mcs(const struct ieee80211_tx_rate *rate)
{ return rate->idx & 0xF; }
static inline u8 ieee80211_rate_get_vht_nss(const struct ieee80211_tx_rate *rate)
{ return (rate->idx >> 4) + 1; }

#define IEEE80211_TX_CTL_REQ_TX_STATUS  BIT(0)
#define IEEE80211_TX_CTL_NO_ACK         BIT(2)
#define IEEE80211_TX_CTL_AMPDU          BIT(6)
#define IEEE80211_TX_STAT_ACK           BIT(9)
#define IEEE80211_TX_CTL_RATE_CTRL_PROBE BIT(12)
#define IEEE80211_TX_CTL_USE_MINRATE    BIT(25)

struct ieee80211_vif;
struct ieee80211_key_conf;

/* Same overlay as mac80211's: rtlwifi reads status.rates[] for what was
 * written to control.rates[], and keeps its own per-frame data (struct
 * rtlwifi_tx_info) in status.status_driver_data. */
struct ieee80211_tx_info {
    u32 flags;
    u32 band:3,
        status_data_idr:1,
        status_data:13,
        hw_queue:4,
        tx_time_est:10;
    union {
        struct {
            union {
                struct {
                    struct ieee80211_tx_rate rates[IEEE80211_TX_MAX_RATES];
                    s8 rts_cts_rate_idx;
                    u8 use_rts:1;
                    u8 use_cts_prot:1;
                    u8 short_preamble:1;
                    u8 skip_table:1;
                };
                unsigned long jiffies_;     /* jiffies is a macro here */
            };
            struct ieee80211_vif *vif;
            struct ieee80211_key_conf *hw_key;
            u32 flags;
        } control;
        struct {
            struct ieee80211_tx_rate rates[IEEE80211_TX_MAX_RATES];
            s32 ack_signal;
            u8 ampdu_ack_len;
            u8 ampdu_len;
            u8 antenna;
            u8 pad;
            u16 tx_time;
            u8 flags;
            u8 pad2;
            void *status_driver_data[16 / sizeof(void *)];
        } status;
        void *driver_data[40 / sizeof(void *)];
    };
};

#define IEEE80211_SKB_CB(skb)       ((struct ieee80211_tx_info *)(skb)->cb)
#define IEEE80211_SKB_RXCB(skb)     ((struct ieee80211_rx_status *)(skb)->cb)

static inline void ieee80211_tx_info_clear_status(struct ieee80211_tx_info *info)
{
    int i;

    for (i = 0; i < IEEE80211_TX_MAX_RATES; i++)
        info->status.rates[i].count = 0;
    memset(&info->status.ack_signal, 0,
           sizeof(struct ieee80211_tx_info) -
           offsetof(struct ieee80211_tx_info, status.ack_signal));
}

#define IEEE80211_KEY_FLAG_GENERATE_IV      BIT(1)
#define IEEE80211_KEY_FLAG_GENERATE_MMIC    BIT(2)
#define IEEE80211_KEY_FLAG_PAIRWISE         BIT(3)
#define IEEE80211_KEY_FLAG_SW_MGMT_TX       BIT(4)

struct ieee80211_key_conf {
    u32 cipher;
    u8 icv_len;
    u8 iv_len;
    u8 hw_key_idx;
    s8 keyidx;
    u16 flags;
    s8 link_id;
    u8 keylen;
    u8 key[32];
};

enum ieee80211_smps_mode {
    IEEE80211_SMPS_AUTOMATIC,
    IEEE80211_SMPS_OFF,
    IEEE80211_SMPS_STATIC,
    IEEE80211_SMPS_DYNAMIC,
    IEEE80211_SMPS_NUM_MODES,
};

struct ieee80211_link_sta {
    u32 supp_rates[NUM_NL80211_BANDS];
    struct ieee80211_sta_ht_cap ht_cap;
    struct ieee80211_sta_vht_cap vht_cap;
    enum ieee80211_smps_mode smps_mode;
    u8 rx_nss;
};

struct ieee80211_sta {
    u8 addr[ETH_ALEN];
    u16 aid;
    bool wme;
    struct ieee80211_link_sta deflink;
    u8 drv_priv[] __aligned(sizeof(void *));
};

struct ieee80211_tx_queue_params {
    u16 txop;
    u16 cw_min;
    u16 cw_max;
    u8 aifs;
    bool acm;
    bool uapsd;
    bool mu_edca;
};

struct ieee80211_bss_conf {
    const u8 *bssid;
    u16 beacon_int;
    u8 dtim_period;
    bool use_cts_prot;
    bool use_short_preamble;
    bool use_short_slot;
    bool enable_beacon;
    u32 basic_rates;
};

struct ieee80211_vif_cfg {
    bool assoc;
    u16 aid;
};

#define IEEE80211_VIF_BEACON_FILTER BIT(0)
struct ieee80211_vif {
    enum nl80211_iftype type;
    struct ieee80211_vif_cfg cfg;
    struct ieee80211_bss_conf bss_conf;
    u8 addr[ETH_ALEN];
    bool p2p;
    u32 driver_flags;
    u8 drv_priv[] __aligned(sizeof(void *));
};

static inline enum nl80211_iftype ieee80211_vif_type_p2p(struct ieee80211_vif *vif)
{ return vif->type; }

#define IEEE80211_CONF_MONITOR          BIT(0)
#define IEEE80211_CONF_PS               BIT(1)
#define IEEE80211_CONF_IDLE             BIT(2)
#define IEEE80211_CONF_CHANGE_LISTEN_INTERVAL BIT(2)
#define IEEE80211_CONF_CHANGE_PS        BIT(4)
#define IEEE80211_CONF_CHANGE_CHANNEL   BIT(6)
#define IEEE80211_CONF_CHANGE_IDLE      BIT(8)

struct ieee80211_conf {
    u32 flags;
    int power_level;
    int dynamic_ps_timeout;
    u16 listen_interval;
    u8 ps_dtim_period;
    u8 long_frame_max_tx_count, short_frame_max_tx_count;
    struct cfg80211_chan_def chandef;
};

struct ieee80211_hw {
    struct ieee80211_conf conf;
    struct wiphy *wiphy;
    void *priv;
    u16 queues;
    u16 max_rx_aggregation_subframes;
    u16 max_tx_aggregation_subframes;
    int extra_tx_headroom;
    /* The one interface and its one peer (the AP), for
     * ieee80211_find_sta(): see glue.c. */
    struct ieee80211_vif *vif;
    struct ieee80211_sta *sta;
};

struct ieee80211_ops { int unused; };
struct ieee80211_tx_control { struct ieee80211_sta *sta; };
struct ieee80211_ampdu_params;
struct cfg80211_wowlan;
struct cfg80211_bss;
struct wiphy_wowlan_support { u32 flags; int n_patterns; int pattern_max_len; int pattern_min_len; int max_pkt_offset; };

static inline struct ieee80211_rate *
ieee80211_get_tx_rate(const struct ieee80211_hw *hw,
                      const struct ieee80211_tx_info *c)
{
    if (c->control.rates[0].idx < 0)
        return NULL;
    return &hw->wiphy->bands[c->band]->bitrates[c->control.rates[0].idx];
}

static inline struct ieee80211_sta *
ieee80211_find_sta(struct ieee80211_vif *vif, const u8 *addr)
{
    extern struct ieee80211_sta *rtl_glue_find_sta(struct ieee80211_vif *vif,
                                                   const u8 *addr);
    return rtl_glue_find_sta(vif, addr);
}

/* What mac80211 would do with these is the miniport's business: the glue
 * hands transmit status to it directly and the link monitor lives there. */
#define ieee80211_tx_status_irqsafe(hw, skb)    kfree_skb(skb)
#define ieee80211_connection_loss(vif)          ((void)(vif))
#define ieee80211_wake_queue(hw, q)             ((void)(q))
#define ieee80211_stop_queue(hw, q)             ((void)(q))

/* LEDs */
enum led_brightness {
    LED_OFF = 0,
    LED_ON = 1,
    LED_HALF = 127,
    LED_FULL = 255,
};

#endif /* _RTL_COMPAT_H_ */
