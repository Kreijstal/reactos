/* SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause */
/*
 * PROJECT:     ReactOS Realtek rtw88 USB Wi-Fi Driver
 * PURPOSE:     What the chip code reads of rtw88's usb.h
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Upstream's usb.h is the private state of rtw88's USB HCI (usb.c), which
 * glue.c and the miniport's usb.c replace here.  The chip code still asks
 * it one thing: the speed the device enumerated at (rtw8814a.c picks 2T2R
 * on USB 2 and turns off U1/U2 on USB 3).  glue.c fills that in from the
 * speed the miniport reports, in the struct rtw_usb that follows struct
 * rtw_dev, where upstream keeps it.
 */

#ifndef __RTW_USB_H_
#define __RTW_USB_H_

/* <linux/usb/ch9.h> */
enum usb_device_speed {
	USB_SPEED_UNKNOWN = 0,
	USB_SPEED_LOW,
	USB_SPEED_FULL,
	USB_SPEED_HIGH,
	USB_SPEED_WIRELESS,
	USB_SPEED_SUPER,
	USB_SPEED_SUPER_PLUS,
};

struct usb_device {
	enum usb_device_speed speed;
};

struct rtw_usb {
	struct rtw_dev *rtwdev;
	struct usb_device *udev;
	struct usb_device dev;		/* ReactOS: what udev points at */
};

static inline struct rtw_usb *rtw_get_usb_priv(struct rtw_dev *rtwdev)
{
	return (struct rtw_usb *)rtwdev->priv;
}

#endif
