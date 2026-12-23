/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Linux kernel primitives for the vendored r8152 hardware code
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * r8152_hw.c is Linux's drivers/net/usb/r8152.c cut down to the RTL8153
 * hardware programming (see the comment at its top).  What that code still
 * expects from the kernel -- fixed-width types, bit helpers, delays, MII
 * constants, the handful of usb_device/net_device fields it reads -- is
 * here, so the vendored functions read as they do upstream.
 *
 * Two backends, like rtw88's rtw_compat.h: the kernel one (ntddk) for the
 * driver, and a libc one (R8152_HOST_TEST) that lets the file be compiled
 * and exercised on the build host.
 *
 * GNU C: statement expressions and __typeof__, as upstream uses them.
 */

#ifndef _R8152_COMPAT_H_
#define _R8152_COMPAT_H_

#ifdef R8152_HOST_TEST
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#else
#include <ntddk.h>
#endif

/* ---------------------------------------------------------------------
 * Types
 * --------------------------------------------------------------------- */

#ifdef R8152_HOST_TEST
typedef uint8_t     u8;
typedef uint16_t    u16;
typedef uint32_t    u32;
typedef uint64_t    u64;
typedef int32_t     s32;
#else
typedef UINT8       u8;
typedef UINT16      u16;
typedef UINT32      u32;
typedef UINT64      u64;
typedef INT32       s32;
#endif
typedef u16         __le16;
typedef u32         __le32;
typedef u64         __le64;
typedef unsigned int gfp_t;

#ifndef __cplusplus
#ifndef bool
#define bool        _Bool
#define true        1
#define false       0
#endif
#endif

#define __packed        __attribute__((packed))
#define fallthrough     __attribute__((fallthrough))
#define likely(x)       __builtin_expect(!!(x), 1)
#define unlikely(x)     __builtin_expect(!!(x), 0)

/* ---------------------------------------------------------------------
 * Errors
 * --------------------------------------------------------------------- */

#ifndef EPERM
#define EPERM       1
#endif
#ifndef ENOENT
#define ENOENT      2
#endif
#ifndef EIO
#define EIO         5
#endif
#ifndef ENOMEM
#define ENOMEM      12
#endif
#ifndef ENODEV
#define ENODEV      19
#endif
#ifndef EINVAL
#define EINVAL      22
#endif
#ifndef EOPNOTSUPP
#define EOPNOTSUPP  95
#endif
#ifndef EADDRNOTAVAIL
#define EADDRNOTAVAIL 99
#endif
#ifndef ETIME
#define ETIME       62
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT   110
#endif

/* ---------------------------------------------------------------------
 * Bits and arithmetic
 * --------------------------------------------------------------------- */

#define BIT(n)              (1UL << (n))
#define ARRAY_SIZE(a)       (sizeof(a) / sizeof((a)[0]))
#define ALIGN(x, a)         (((x) + ((a) - 1)) & ~((__typeof__(x))(a) - 1))
#ifndef min
#define min(a, b)           ((a) < (b) ? (a) : (b))
#endif
#ifndef max
#define max(a, b)           ((a) > (b) ? (a) : (b))
#endif
#define min_t(t, a, b)      (((t)(a) < (t)(b)) ? (t)(a) : (t)(b))
#define max_t(t, a, b)      (((t)(a) > (t)(b)) ? (t)(a) : (t)(b))

/* The flags word is only touched from the adapter's worker thread. */
static inline void set_bit(int nr, unsigned long *addr) { *addr |= 1UL << nr; }
static inline void clear_bit(int nr, unsigned long *addr) { *addr &= ~(1UL << nr); }
static inline int test_bit(int nr, const unsigned long *addr) { return (*addr >> nr) & 1; }
static inline int test_and_clear_bit(int nr, unsigned long *addr)
{
    int old = test_bit(nr, addr);
    clear_bit(nr, addr);
    return old;
}
#define smp_mb__after_atomic()  do { } while (0)

/* Little-endian host (x86, amd64, arm, arm64). */
#define cpu_to_le16(x)      ((u16)(x))
#define cpu_to_le32(x)      ((u32)(x))
#define le16_to_cpu(x)      ((u16)(x))
#define le32_to_cpu(x)      ((u32)(x))
#define __cpu_to_le32(x)    ((u32)(x))
#define __le32_to_cpu(x)    ((u32)(x))
#define le32_to_cpus(p)     do { } while (0)
#define cpu_to_le32s(p)     do { } while (0)
#define cpu_to_le16s(p)     do { } while (0)
static inline u32 swab32(u32 x)
{
    return (x >> 24) | ((x >> 8) & 0xff00) | ((x << 8) & 0xff0000) | (x << 24);
}

/* ---------------------------------------------------------------------
 * Memory, delays, logging: r8152_compat.c
 * --------------------------------------------------------------------- */

#define GFP_KERNEL  0
#define GFP_ATOMIC  1
void *r8152_compat_zalloc(size_t size);
void r8152_compat_free(void *p);
#define kzalloc(s, g)       r8152_compat_zalloc(s)
#define kfree(p)            r8152_compat_free(p)

void r8152_compat_udelay(unsigned long us);
void r8152_compat_msleep(unsigned int ms);
#define msleep(ms)                  r8152_compat_msleep(ms)
#define usleep_range(lo, hi)        r8152_compat_udelay(lo)
#define udelay(us)                  r8152_compat_udelay(us)

void r8152_compat_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define dev_err(dev, fmt, ...)      r8152_compat_log("usbnet: r8152: " fmt, ##__VA_ARGS__)
#define dev_warn(dev, fmt, ...)     r8152_compat_log("usbnet: r8152: " fmt, ##__VA_ARGS__)
#define dev_info(dev, fmt, ...)     r8152_compat_log("usbnet: r8152: " fmt, ##__VA_ARGS__)
#define dev_dbg(dev, fmt, ...)      do { } while (0)
#define netif_err(tp, t, d, fmt, ...)  r8152_compat_log("usbnet: r8152: " fmt, ##__VA_ARGS__)
#define netif_warn(tp, t, d, fmt, ...) r8152_compat_log("usbnet: r8152: " fmt, ##__VA_ARGS__)
#define netif_info(tp, t, d, fmt, ...) r8152_compat_log("usbnet: r8152: " fmt, ##__VA_ARGS__)
#define netif_dbg(tp, t, d, fmt, ...)  do { } while (0)
#define WARN_ON_ONCE(c)     ({ int _c = !!(c); if (_c) r8152_compat_log("usbnet: r8152: WARN_ON_ONCE(%s) at %s:%d\n", #c, __func__, __LINE__); _c; })
#define WARN_ON(c)          WARN_ON_ONCE(c)

u32 r8152_ether_crc(int length, const unsigned char *data);

/* ---------------------------------------------------------------------
 * The usb_device and net_device fields r8152 reads
 * --------------------------------------------------------------------- */

enum usb_device_speed
{
    USB_SPEED_UNKNOWN = 0,
    USB_SPEED_LOW,
    USB_SPEED_FULL,
    USB_SPEED_HIGH,
    USB_SPEED_WIRELESS,
    USB_SPEED_SUPER,
    USB_SPEED_SUPER_PLUS,
};

enum usb_device_state
{
    USB_STATE_NOTATTACHED = 0,
    USB_STATE_CONFIGURED = 7,
};

struct device { int unused; };

struct usb_device
{
    enum usb_device_speed speed;
    enum usb_device_state state;
    struct device dev;
};

struct usb_interface
{
    struct device dev;
};

#define NETIF_F_HW_VLAN_CTAG_RX     (1ULL << 0)
#define IFF_PROMISC                 0x100
#define IFF_ALLMULTI                0x200
#define IFF_MULTICAST               0x1000

struct net_device
{
    unsigned int mtu;
    u64 features;
    unsigned int flags;
    u8 dev_addr[6];
};

struct mii_if_info
{
    int supports_gmii;
    int full_duplex;
    int force_media;
    int advertising;
};

/* WoL: not armed by this driver; device_set_wakeup_enable has no use. */
#define device_set_wakeup_enable(dev, en)   do { } while (0)
#define WAKE_PHY            BIT(0)
#define WAKE_UCAST          BIT(1)
#define WAKE_MCAST          BIT(2)
#define WAKE_BCAST          BIT(3)
#define WAKE_ARP            BIT(4)
#define WAKE_MAGIC          BIT(5)
/* r8152.c's own */
#define WAKE_ANY (WAKE_PHY | WAKE_MAGIC | WAKE_UCAST | WAKE_BCAST | WAKE_MCAST)

/* ---------------------------------------------------------------------
 * Ethernet, MII, ethtool and MDIO constants
 * --------------------------------------------------------------------- */

#define ETH_ALEN            6
#define ETH_HLEN            14
#define ETH_ZLEN            60
#define ETH_DATA_LEN        1500
#define ETH_FRAME_LEN       1514
#define ETH_FCS_LEN         4
#define VLAN_HLEN           4
#define VLAN_ETH_HLEN       18
#define VLAN_ETH_FRAME_LEN  1518

#define MII_BMCR            0x00
#define MII_BMSR            0x01
#define MII_ADVERTISE       0x04
#define MII_LPA             0x05
#define MII_CTRL1000        0x09
#define MII_STAT1000        0x0a
#define MII_MMD_CTRL        0x0d
#define MII_MMD_DATA        0x0e
#define BMCR_RESET          0x8000
#define BMCR_LOOPBACK       0x4000
#define BMCR_SPEED100       0x2000
#define BMCR_ANENABLE       0x1000
#define BMCR_PDOWN          0x0800
#define BMCR_ISOLATE        0x0400
#define BMCR_ANRESTART      0x0200
#define BMCR_FULLDPLX       0x0100
#define BMCR_SPEED1000      0x0040
#define BMCR_SPEED10        0x0000
#define ADVERTISE_10HALF    0x0020
#define ADVERTISE_10FULL    0x0040
#define ADVERTISE_100HALF   0x0080
#define ADVERTISE_100FULL   0x0100
#define ADVERTISE_ALL       (ADVERTISE_10HALF | ADVERTISE_10FULL | \
                             ADVERTISE_100HALF | ADVERTISE_100FULL)
#define ADVERTISE_PAUSE_CAP  0x0400
#define ADVERTISE_PAUSE_ASYM 0x0800
#define ADVERTISE_1000FULL  0x0200
#define ADVERTISE_1000HALF  0x0100
#define MII_MMD_CTRL_DEVAD_MASK 0x1f
#define MII_MMD_CTRL_ADDR   0x0000
#define MII_MMD_CTRL_NOINCR 0x4000

#define AUTONEG_DISABLE     0x00
#define AUTONEG_ENABLE      0x01
#define SPEED_10            10
#define SPEED_100           100
#define SPEED_1000          1000
#define SPEED_2500          2500
#define DUPLEX_HALF         0x00
#define DUPLEX_FULL         0x01

#define MDIO_MMD_PCS        3
#define MDIO_MMD_AN         7
#define MDIO_AN_EEE_ADV     60
#define MDIO_AN_EEE_LPABLE  61
#define MDIO_PCS_EEE_ABLE   20
#define MDIO_EEE_100TX      0x0002
#define MDIO_EEE_1000T      0x0004
#define MDIO_EEE_2_5GT      0x0001
#define MDIO_AN_10GBT_CTRL_ADV2_5G 0x0080

#endif /* _R8152_COMPAT_H_ */
