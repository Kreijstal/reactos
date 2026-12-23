#!/usr/bin/env python3
# The kept functions are listed, with their line ranges in that r8152.c,
# in r8152.list; r8152_tail.c is the ReactOS section appended to them.
# Regenerate: python3 gen_r8152.py <linux>/drivers/net/usb/r8152.c r8152.list <commit> ../../r8152/r8152_hw.c r8152_tail.c
# Build drivers/network/dd/usbnet/r8152/r8152_hw.c from Linux r8152.c.
# usage: gen_r8152.py <linux r8152.c> <r8152.list> <commit> <out>
import sys

src_path, list_path, commit, out_path = sys.argv[1:5]
src = open(src_path).read().split('\n')

def lines(a, b):
    """1-based inclusive range"""
    return '\n'.join(src[a - 1:b])

def find(text, start=1):
    for i in range(start - 1, len(src)):
        if src[i].startswith(text):
            return i + 1
    raise SystemExit('not found: ' + text)

REPLACED = {
    'get_registers', 'set_registers', '__rtl8152_set_mac_address',
    'determine_ethernet_addr', 'set_ethernet_addr', '_rtl8152_set_rx_mode',
    'rtl_start_rx', 'rtl_stop_rx',
}

funcs = []
for l in open(list_path):
    rng, name = l.split()
    a, b = map(int, rng.split('-'))
    funcs.append((a, b, name))

out = []
out.append('''// SPDX-License-Identifier: GPL-2.0-only
/*
 *  Copyright (c) 2014 Realtek Semiconductor Corp. All rights reserved.
 *
 * PROJECT:     ReactOS USB Ethernet Driver
 * PURPOSE:     RTL8153 hardware programming, from Linux r8152
 *
 * This file is generated from Linux drivers/net/usb/r8152.c at commit
 * %s by tool/r8152/gen_r8152.py and then
 * left alone: every function above the "ReactOS" section is upstream's,
 * byte for byte, so a later upstream fix applies as a diff.  What was
 * kept is the closure of what the RTL8153 family (RTL_VER_03 to _06,
 * _08, _09 and _14: RTL8153, RTL8153B, RTL8153C) needs for
 * rtl_ops.init/up/down/enable/disable/hw_phy_cfg/unload, rtl8152_set_speed,
 * the MAC address and the receive filter.  Not kept:
 *
 *   - RTL8152 and RTL8156 support (other rtl_ops);
 *   - the firmware patches (rtl8152_apply_firmware): like Linux without
 *     the rtl_nic/rtl8153*.fw files, the chip runs on its ROM code;
 *   - MAC pass-through (Lenovo/Dell docks; it needs ACPI);
 *   - runtime suspend, WoL, ethtool, the URB, NAPI and tasklet code: the
 *     miniport's USB core owns the transfers (r8152.c, usb.c).
 *
 * struct r8152 is reduced to the fields the kept code uses.  The functions
 * in the ReactOS section replace the upstream ones that touched URBs,
 * net_device or the platform, and implement r8152_hw.h.
 */

#include "r8152_compat.h"
#include "r8152_hw.h"

/* The RTL8152_REQ_* and MCU_TYPE_* values from include/linux/usb/r8152.h */
#define RTL8152_REQT_READ		0xc0
#define RTL8152_REQT_WRITE		0x40
#define RTL8152_REQ_GET_REGS		0x05
#define RTL8152_REQ_SET_REGS		0x05

#define BYTE_EN_DWORD			0xff
#define BYTE_EN_WORD			0x33
#define BYTE_EN_BYTE			0x11
#define BYTE_EN_SIX_BYTES		0x3f
#define BYTE_EN_START_MASK		0x0f
#define BYTE_EN_END_MASK		0xf0

#define MCU_TYPE_PLA			0x0100
#define MCU_TYPE_USB			0x0000
''' % commit)

# Register definitions through the Lenovo device IDs
a = find('#define R8152_PHY_ID')
b = find('struct tally_counter {') - 1
out.append(lines(a, b))

# rx_desc / tx_desc and their bits
a = find('struct rx_desc {')
b = find('struct r8152;') - 1
out.append(lines(a, b))

out.append('''struct r8152;

/* rtl_disable() kills the TX URBs; the miniport's core owns them
 * (R8152_BUS.StopTx), so here they are only names. */
struct tx_agg {
	void *urb;
};
#define usb_kill_urb(urb)	do { } while (0)
#define usb_enable_lpm(udev)	do { } while (0)
#define netdev_priv(netdev)	(container_of_r8152(netdev))

#define RTL_VER_SIZE		32

struct r8152 {
	unsigned long flags;
	struct usb_device *udev;
	struct usb_interface *intf;
	struct net_device *netdev;
	struct tx_agg tx_info[RTL8152_MAX_TX];
	struct mii_if_info mii;
	struct rtl_ops {
		void (*init)(struct r8152 *tp);
		int (*enable)(struct r8152 *tp);
		void (*disable)(struct r8152 *tp);
		void (*up)(struct r8152 *tp);
		void (*down)(struct r8152 *tp);
		void (*unload)(struct r8152 *tp);
		void (*hw_phy_cfg)(struct r8152 *tp);
		void (*change_mtu)(struct r8152 *tp);
	} rtl_ops;
	struct ups_info {
		u32 r_tune:1;
		u32 _10m_ckdiv:1;
		u32 _250m_ckdiv:1;
		u32 aldps:1;
		u32 lite_mode:2;
		u32 speed_duplex:4;
		u32 eee:1;
		u32 eee_lite:1;
		u32 eee_ckdiv:1;
		u32 eee_plloff_100:1;
		u32 eee_plloff_giga:1;
		u32 eee_cmod_lv:1;
		u32 green:1;
		u32 flow_control:1;
		u32 ctap_short_off:1;
	} ups_info;
	bool eee_en;
	u32 saved_wolopts;
	u32 tx_qlen;
	u32 coalesce;
	u32 advertising;
	u32 rx_buf_sz;
	u32 support_2500full:1;
	u32 lenovo_macpassthru:1;
	u32 dell_tb_rx_agg_bug:1;
	u16 ocp_base;
	u16 speed;
	u16 eee_adv;
	u8 version;
	u8 duplex;
	u8 autoneg;
	unsigned int reg_access_reset_count;

	/* ReactOS */
	R8152_BUS bus;
	struct usb_device udev_storage;
	struct usb_interface intf_storage;
	struct net_device netdev_storage;
	int carrier;
};

static inline struct r8152 *container_of_r8152(struct net_device *netdev)
{
	return (struct r8152 *)((char *)netdev - __builtin_offsetof(struct r8152, netdev_storage));
}
''')

a = find('enum rtl_version {')
b = find('static unsigned int agg_buf_sz')
out.append(lines(a, b))
a = find('#define REGISTER_ACCESS_MAX_RESETS')
out.append(lines(a - 4, a) + '\n')

out.append('''/* The ReactOS replacements, defined at the end. */
int get_registers(struct r8152 *tp, u16 value, u16 index, u16 size, void *data);
int set_registers(struct r8152 *tp, u16 value, u16 index, u16 size, void *data);
static int rtl_start_rx(struct r8152 *tp);
static int rtl_stop_rx(struct r8152 *tp);
static void rtl_drop_queued_tx(struct r8152 *tp);
static void rtl8152_apply_firmware(struct r8152 *tp, bool power_cut);
static int rtl8152_set_speed(struct r8152 *tp, u8 autoneg, u32 speed, u8 duplex,
			     u32 advertising);
''')

for a, b, name in funcs:
    if name in REPLACED:
        continue
    out.append(lines(a, b) + '\n')

out.append(open(sys.argv[5]).read() if len(sys.argv) > 5 else '')
open(out_path, 'w').write('\n'.join(out))
