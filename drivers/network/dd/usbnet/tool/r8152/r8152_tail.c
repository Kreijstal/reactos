/* ------------------------------------------------------------------ */
/*  ReactOS                                                            */
/* ------------------------------------------------------------------ */

/* r8152_control_msg() on RTL8152_REQ_GET_REGS: on failure the buffer is
 * filled with 0xff, as upstream does. */
int get_registers(struct r8152 *tp, u16 value, u16 index, u16 size, void *data)
{
	int ret;

	if (test_bit(RTL8152_INACCESSIBLE, &tp->flags))
		return -ENODEV;

	ret = tp->bus.Read(tp->bus.Context, value, index, size, data);
	if (ret < 0)
		memset(data, 0xff, size);
	return ret;
}

int set_registers(struct r8152 *tp, u16 value, u16 index, u16 size, void *data)
{
	if (test_bit(RTL8152_INACCESSIBLE, &tp->flags))
		return -ENODEV;

	return tp->bus.Write(tp->bus.Context, value, index, size, data);
}

static int rtl_start_rx(struct r8152 *tp)
{
	tp->bus.StartRx(tp->bus.Context);
	return 0;
}

static int rtl_stop_rx(struct r8152 *tp)
{
	tp->bus.StopRx(tp->bus.Context);
	return 0;
}

static void rtl_drop_queued_tx(struct r8152 *tp)
{
	tp->bus.StopTx(tp->bus.Context);
}

/* No firmware file is loaded (tp has no rtl_fw), and upstream's
 * rtl8152_apply_firmware() starts with
 *	if (IS_ERR_OR_NULL(rtl_fw->fw))
 *		return;
 * which is all of it that runs then. */
static void rtl8152_apply_firmware(struct r8152 *tp, bool power_cut)
{
}

static bool r8152_valid_ether_addr(const u8 *addr)
{
	return !(addr[0] & 1) &&
	       (addr[0] | addr[1] | addr[2] | addr[3] | addr[4] | addr[5]) != 0;
}

/* determine_ethernet_addr() and set_ethernet_addr(): the address the chip
 * keeps in PLA_BACKUP (PLA_IDR on RTL_VER_01), written back to PLA_IDR as
 * __rtl8152_set_mac_address() does.  Upstream's fallbacks to a device-tree
 * address, MAC pass-through and a random address are not taken. */
static int set_ethernet_addr(struct r8152 *tp, u8 *mac)
{
	u8 buf[8];
	int ret;

	if (tp->version == RTL_VER_01)
		ret = pla_ocp_read(tp, PLA_IDR, 8, buf);
	else
		ret = pla_ocp_read(tp, PLA_BACKUP, 8, buf);

	if (ret < 0) {
		netif_err(tp, probe, tp->netdev, "Get ether addr fail\n");
		return ret;
	}
	if (!r8152_valid_ether_addr(buf)) {
		netif_err(tp, probe, tp->netdev,
			  "Invalid ether addr %02x:%02x:%02x:%02x:%02x:%02x\n",
			  buf[0], buf[1], buf[2], buf[3], buf[4], buf[5]);
		return -EADDRNOTAVAIL;
	}

	memcpy(tp->netdev->dev_addr, buf, ETH_ALEN);
	memcpy(mac, buf, ETH_ALEN);

	if (tp->version != RTL_VER_01) {
		ocp_write_byte(tp, MCU_TYPE_PLA, PLA_CRWECR, CRWECR_CONFIG);
		pla_ocp_write(tp, PLA_IDR, BYTE_EN_SIX_BYTES, 8, buf);
		ocp_write_byte(tp, MCU_TYPE_PLA, PLA_CRWECR, CRWECR_NORAML);
	}
	return 0;
}

/* rtl_ops_init(), for the RTL8153 family only. */
static int rtl_ops_init(struct r8152 *tp)
{
	struct rtl_ops *ops = &tp->rtl_ops;

	switch (tp->version) {
	case RTL_VER_03:
	case RTL_VER_04:
	case RTL_VER_05:
	case RTL_VER_06:
		ops->init		= r8153_init;
		ops->enable		= rtl8153_enable;
		ops->disable		= rtl8153_disable;
		ops->up			= rtl8153_up;
		ops->down		= rtl8153_down;
		ops->unload		= rtl8153_unload;
		ops->hw_phy_cfg		= r8153_hw_phy_cfg;
		ops->change_mtu		= rtl8153_change_mtu;
		if (tp->udev->speed < USB_SPEED_SUPER)
			tp->rx_buf_sz	= 16 * 1024;
		else
			tp->rx_buf_sz	= 32 * 1024;
		tp->eee_en		= true;
		tp->eee_adv		= MDIO_EEE_1000T | MDIO_EEE_100TX;
		break;

	case RTL_VER_08:
	case RTL_VER_09:
		ops->init		= r8153b_init;
		ops->enable		= rtl8153_enable;
		ops->disable		= rtl8153_disable;
		ops->up			= rtl8153b_up;
		ops->down		= rtl8153b_down;
		ops->unload		= rtl8153b_unload;
		ops->hw_phy_cfg		= r8153b_hw_phy_cfg;
		ops->change_mtu		= rtl8153_change_mtu;
		tp->rx_buf_sz		= 32 * 1024;
		tp->eee_en		= true;
		tp->eee_adv		= MDIO_EEE_1000T | MDIO_EEE_100TX;
		break;

	case RTL_VER_14:
		ops->init		= r8153c_init;
		ops->enable		= rtl8153_enable;
		ops->disable		= rtl8153_disable;
		ops->up			= rtl8153c_up;
		ops->down		= rtl8153b_down;
		ops->unload		= rtl8153_unload;
		ops->hw_phy_cfg		= r8153c_hw_phy_cfg;
		ops->change_mtu		= rtl8153c_change_mtu;
		tp->rx_buf_sz		= 32 * 1024;
		tp->eee_en		= true;
		tp->eee_adv		= MDIO_EEE_1000T | MDIO_EEE_100TX;
		break;

	default:
		return -ENODEV;
	}

	return 0;
}

/* __rtl_get_hw_ver(), through the bus. */
static u8 r8152_get_hw_ver(struct r8152 *tp, u16 *raw)
{
	__le32 tmp = 0;
	u32 ocp_data = 0;
	int i, ret = -EIO;

	for (i = 0; i < 3; i++) {
		ret = tp->bus.Read(tp->bus.Context, PLA_TCR0, MCU_TYPE_PLA,
				   sizeof(tmp), &tmp);
		if (ret > 0) {
			ocp_data = (__le32_to_cpu(tmp) >> 16) & VERSION_MASK;
			break;
		}
	}
	*raw = (u16)ocp_data;

	switch (ocp_data) {
	case 0x4c00: return RTL_VER_01;
	case 0x4c10: return RTL_VER_02;
	case 0x5c00: return RTL_VER_03;
	case 0x5c10: return RTL_VER_04;
	case 0x5c20: return RTL_VER_05;
	case 0x5c30: return RTL_VER_06;
	case 0x4800: return RTL_VER_07;
	case 0x6000: return RTL_VER_08;
	case 0x6010: return RTL_VER_09;
	case 0x7010: return RTL_TEST_01;
	case 0x7020: return RTL_VER_10;
	case 0x7030: return RTL_VER_11;
	case 0x7400: return RTL_VER_12;
	case 0x7410: return RTL_VER_13;
	case 0x6400: return RTL_VER_14;
	case 0x7420: return RTL_VER_15;
	default:     return RTL_VER_UNKNOWN;
	}
}

static const char *r8152_chip_name(u8 version)
{
	switch (version) {
	case RTL_VER_01: case RTL_VER_02: case RTL_VER_07:
		return "RTL8152";
	case RTL_VER_03: case RTL_VER_04: case RTL_VER_05: case RTL_VER_06:
		return "RTL8153";
	case RTL_VER_08: case RTL_VER_09:
		return "RTL8153B";
	case RTL_VER_14:
		return "RTL8153C";
	case RTL_TEST_01: case RTL_VER_10: case RTL_VER_11:
		return "RTL8156";
	case RTL_VER_12: case RTL_VER_13: case RTL_VER_15:
		return "RTL8156B";
	default:
		return "unknown";
	}
}

/* rtl8152_probe_once(), less the net_device and URB setup. */
struct r8152 *R8152HwProbe(const R8152_BUS *Bus, int UsbSpeed, R8152_INFO *Info)
{
	struct r8152 *tp;
	u16 raw;

	memset(Info, 0, sizeof(*Info));

	tp = kzalloc(sizeof(*tp), GFP_KERNEL);
	if (!tp)
		return NULL;

	tp->bus = *Bus;
	tp->udev = &tp->udev_storage;
	tp->intf = &tp->intf_storage;
	tp->netdev = &tp->netdev_storage;
	tp->udev->speed = (enum usb_device_speed)UsbSpeed;
	tp->udev->state = USB_STATE_CONFIGURED;
	tp->netdev->mtu = ETH_DATA_LEN;
	/* No VLAN tag stripping: NDIS here does not take the tag out of
	 * band, so it stays in the frame. */
	tp->netdev->features = 0;

	tp->version = r8152_get_hw_ver(tp, &raw);
	Info->Version = tp->version;
	Info->HwVersion = raw;
	Info->Name = r8152_chip_name(tp->version);

	if (rtl_ops_init(tp)) {
		dev_err(&tp->intf->dev, "%s (version 0x%04x) is not supported\n",
			Info->Name, raw);
		kfree(tp);
		return NULL;
	}
	Info->RxBufSize = tp->rx_buf_sz;

	tp->mii.supports_gmii = 1;
	tp->autoneg = AUTONEG_ENABLE;
	tp->speed = SPEED_1000;
	tp->advertising = RTL_ADVERTISED_10_HALF | RTL_ADVERTISED_10_FULL |
			  RTL_ADVERTISED_100_HALF | RTL_ADVERTISED_100_FULL |
			  RTL_ADVERTISED_1000_FULL;
	tp->duplex = DUPLEX_FULL;

	/* rtl_can_wakeup() is false: this driver never arms wake-up. */
	__rtl_set_wol(tp, 0);

	tp->rtl_ops.init(tp);

	/* rtl_hw_phy_work_func_t(), without the firmware. */
	tp->rtl_ops.hw_phy_cfg(tp);
	rtl8152_set_speed(tp, tp->autoneg, tp->speed, tp->duplex,
			  tp->advertising);

	Info->MacValid = set_ethernet_addr(tp, Info->MacAddress) == 0;
	return tp;
}

void R8152HwDestroy(struct r8152 *tp)
{
	kfree(tp);
}

void R8152HwUp(struct r8152 *tp)
{
	tp->rtl_ops.up(tp);
	tp->carrier = 0;
}

void R8152HwDown(struct r8152 *tp)
{
	tp->rtl_ops.down(tp);
	tp->carrier = 0;
}

void R8152HwSetUnplugged(struct r8152 *tp)
{
	tp->udev->state = USB_STATE_NOTATTACHED;
	rtl_set_unplug(tp);
}

void R8152HwUnload(struct r8152 *tp)
{
	if (tp->rtl_ops.unload)
		tp->rtl_ops.unload(tp);
}

/* set_carrier() */
int R8152HwSetCarrier(struct r8152 *tp, unsigned int *SpeedMbps, int *FullDuplex)
{
	u16 speed = rtl8152_get_speed(tp);

	if (speed & LINK_STATUS) {
		if (!tp->carrier) {
			tp->rtl_ops.enable(tp);
			tp->carrier = 1;
			rtl_start_rx(tp);
		}
	} else {
		if (tp->carrier) {
			tp->carrier = 0;
			tp->rtl_ops.disable(tp);
		}
	}

	*SpeedMbps = (speed & _1000bps) ? 1000 : (speed & _100bps) ? 100 :
		     (speed & _10bps) ? 10 : 0;
	*FullDuplex = (speed & FULL_DUP) != 0;
	return tp->carrier;
}

/* _rtl8152_set_rx_mode() */
void R8152HwSetRxMode(struct r8152 *tp, unsigned int Flags,
		      const unsigned char (*List)[6], unsigned int Count)
{
	u32 mc_filter[2];	/* Multicast hash filter */
	__le32 tmp[2];
	u32 ocp_data;
	unsigned int i;

	ocp_data = ocp_read_dword(tp, MCU_TYPE_PLA, PLA_RCR);
	ocp_data &= ~RCR_ACPT_ALL;
	ocp_data |= RCR_AB | RCR_APM;

	if (Flags & R8152_RX_PROMISC) {
		ocp_data |= RCR_AM | RCR_AAP;
		mc_filter[1] = 0xffffffff;
		mc_filter[0] = 0xffffffff;
	} else if ((Flags & R8152_RX_MULTICAST &&
		    Count > (unsigned int)multicast_filter_limit) ||
		   (Flags & R8152_RX_ALLMULTI)) {
		/* Too many to filter perfectly -- accept all multicasts. */
		ocp_data |= RCR_AM;
		mc_filter[1] = 0xffffffff;
		mc_filter[0] = 0xffffffff;
	} else {
		mc_filter[1] = 0;
		mc_filter[0] = 0;

		if (Flags & R8152_RX_MULTICAST) {
			for (i = 0; i < Count; i++) {
				int bit_nr = r8152_ether_crc(ETH_ALEN, List[i]) >> 26;

				mc_filter[bit_nr >> 5] |= 1 << (bit_nr & 31);
				ocp_data |= RCR_AM;
			}
		}
	}

	tmp[0] = __cpu_to_le32(swab32(mc_filter[1]));
	tmp[1] = __cpu_to_le32(swab32(mc_filter[0]));

	pla_ocp_write(tp, PLA_MAR, BYTE_EN_DWORD, sizeof(tmp), tmp);
	ocp_write_dword(tp, MCU_TYPE_PLA, PLA_RCR, ocp_data);
}
