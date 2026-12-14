/* SPDX-License-Identifier: MIT
 *
 * Glue for the ported nvkm sources: VBIOS access and shadowing, legacy VGA
 * ports, GPIO reset, DDC buses and GF100 devinit.
 *
 * Ported from Linux nouveau, nvkm/subdev/bios/{base,shadow,shadowrom}.c,
 * nvkm/engine/disp/vga.c, nvkm/subdev/gpio/{base,nv50}.c,
 * nvkm/subdev/i2c/{base,busnv50,padg94}.c and
 * nvkm/subdev/devinit/{gf100,nv50}.c.
 *
 * Copyright 2012 Red Hat Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 *
 * Authors: Ben Skeggs
 */
#include "nvkm.h"
#include "nvkm_glue.h"
#include "include/bit.h"
#include "include/bmp.h"
#include "include/dcb.h"
#include "include/disp.h"
#include "include/gpio.h"
#include "include/i2c.h"
#include "include/image.h"
#include "include/init.h"
#include "include/pcir.h"
#include "include/pll.h"
#include "include/clk_pll.h"
#include "include/dp.h"

bool
nvkm_wait(struct nvkm_device *device, u32 addr, u32 mask, u32 data, u32 usec)
{
	u64 start = device->hw->nsec(device->ctx);
	do {
		if ((nvkm_rd32(device, addr) & mask) == data)
			return true;
		udelay_dev(device, 1);
	} while (device->hw->nsec(device->ctx) - start < (u64)usec * 1000);
	return (nvkm_rd32(device, addr) & mask) == data;
}

/******************************************************************************
 * nvkm/subdev/bios/base.c
 *****************************************************************************/

static bool
nvbios_addr(struct nvkm_bios *bios, u32 *addr, u8 size)
{
	u32 p = *addr;

	if (*addr >= bios->image0_size && bios->imaged_addr) {
		*addr -= bios->image0_size;
		*addr += bios->imaged_addr;
	}

	if (unlikely(*addr + size > bios->size)) {
		nvkm_error(&bios->subdev, "OOB %d %08x %08x\n", size, p, *addr);
		return false;
	}

	return true;
}

u8
nvbios_rd08(struct nvkm_bios *bios, u32 addr)
{
	if (likely(nvbios_addr(bios, &addr, 1)))
		return bios->data[addr];
	return 0x00;
}

u16
nvbios_rd16(struct nvkm_bios *bios, u32 addr)
{
	if (likely(nvbios_addr(bios, &addr, 2)))
		return bios->data[addr] | (u16)bios->data[addr + 1] << 8;
	return 0x0000;
}

u32
nvbios_rd32(struct nvkm_bios *bios, u32 addr)
{
	if (likely(nvbios_addr(bios, &addr, 4)))
		return bios->data[addr] | (u32)bios->data[addr + 1] << 8 |
		       (u32)bios->data[addr + 2] << 16 |
		       (u32)bios->data[addr + 3] << 24;
	return 0x00000000;
}

u8
nvbios_checksum(const u8 *data, int size)
{
	u8 sum = 0;
	while (size--)
		sum += *data++;
	return sum;
}

u16
nvbios_findstr(const u8 *data, int size, const char *str, int len)
{
	int i, j;

	for (i = 0; i <= (size - len); i++) {
		for (j = 0; j < len; j++)
			if ((char)data[i + j] != str[j])
				break;
		if (j == len)
			return i;
	}

	return 0;
}

int
nvbios_memcmp(struct nvkm_bios *bios, u32 addr, const char *str, u32 len)
{
	unsigned char c1, c2;

	while (len--) {
		c1 = nvbios_rd08(bios, addr++);
		c2 = *(str++);
		if (c1 != c2)
			return c1 - c2;
	}
	return 0;
}

/* nvkm_bios_new() after the image has been shadowed. */
int
nvkm_bios_parse(struct nvkm_device *device, struct nvkm_bios *bios,
		u8 *data, u32 size)
{
	struct nvbios_image image;
	struct bit_entry bit_i;
	int idx = 0;

	memset(bios, 0, sizeof(*bios));
	bios->subdev.device = device;
	bios->data = data;
	bios->size = size;
	device->bios = bios;

	if (size < 0x200 || nvbios_rd16(bios, 0) != 0xaa55) {
		nvkm_error(&bios->subdev, "no ROM signature\n");
		return -EINVAL;
	}

	if (nvbios_image(bios, idx++, &image)) {
		bios->image0_size = image.size;
		while (nvbios_image(bios, idx++, &image)) {
			if (image.type == 0xe0) {
				bios->imaged_addr = image.base;
				break;
			}
		}
	}

	bios->bmp_offset = nvbios_findstr(bios->data, bios->size,
					  "\xff\x7f""NV\0", 5);
	bios->bit_offset = nvbios_findstr(bios->data, bios->size,
					  "\xff\xb8""BIT", 5);
	if (!bios->bit_offset) {
		nvkm_error(&bios->subdev, "no BIT table\n");
		return -EINVAL;
	}

	if (!bit_entry(bios, 'i', &bit_i) && bit_i.length >= 4) {
		bios->version.major = nvbios_rd08(bios, bit_i.offset + 3);
		bios->version.chip  = nvbios_rd08(bios, bit_i.offset + 2);
		bios->version.minor = nvbios_rd08(bios, bit_i.offset + 1);
		bios->version.micro = nvbios_rd08(bios, bit_i.offset + 0);
		bios->version.patch = nvbios_rd08(bios, bit_i.offset + 4);
	}

	nvkm_info(&bios->subdev, "version %02x.%02x.%02x.%02x.%02x\n",
		  bios->version.major, bios->version.chip,
		  bios->version.minor, bios->version.micro, bios->version.patch);
	return 0;
}

u32
nvkm_bios_images(struct nvkm_bios *bios, u8 *types, u32 max)
{
	struct nvbios_image image;
	u32 count = 0;

	while (count < max && nvbios_image(bios, count, &image))
		types[count++] = image.type;
	return count;
}

/*
 * nvkm/subdev/bios/shadowrom.c: the PROM window at BAR0 + 0x300000 decodes
 * the board ROM once the PCI ROM shadow bit (config mirror 0x088050 bit 0)
 * is clear. Only ROM-sized reads are done; nothing is written to the ROM.
 * Returns the number of bytes copied, rounded up to the image chain.
 */
u32
nvkm_bios_shadow_prom(struct nvkm_device *device, u8 *data, u32 max)
{
	u32 shadow = nvkm_rd32(device, 0x088050);
	u32 i, size = 0, base = 0;
	u16 pcir;

	nvkm_wr32(device, 0x088050, shadow & ~0x00000001);
	for (i = 0; i < max; i += 4) {
		u32 v = nvkm_rd32(device, 0x300000 + i);
		data[i + 0] = v;
		data[i + 1] = v >> 8;
		data[i + 2] = v >> 16;
		data[i + 3] = v >> 24;
	}
	nvkm_wr32(device, 0x088050, shadow | 0x00000001);

	/* Walk the PCIR chain to report the meaningful size. */
	while (base + 0x1a < max && data[base] == 0x55 && data[base + 1] == 0xaa) {
		u32 len;
		pcir = data[base + 0x18] | data[base + 0x19] << 8;
		if (base + pcir + 0x18 > max ||
		    memcmp(&data[base + pcir], "PCIR", 4))
			break;
		len = (data[base + pcir + 0x10] | data[base + pcir + 0x11] << 8) * 512;
		if (!len)
			break;
		size = base + len;
		if (data[base + pcir + 0x15] & 0x80)
			break;
		base += len;
	}
	return size > max ? max : size;
}

/******************************************************************************
 * nvkm/engine/disp/vga.c, NV50 and later
 *****************************************************************************/

u8
nvkm_rdport(struct nvkm_device *device, int head, u16 port)
{
	return nvkm_rd08(device, 0x601000 + port);
}

void
nvkm_wrport(struct nvkm_device *device, int head, u16 port, u8 data)
{
	nvkm_wr08(device, 0x601000 + port, data);
}

static u8
nvkm_rdvgas(struct nvkm_device *device, int head, u8 index)
{
	nvkm_wrport(device, head, 0x03c4, index);
	return nvkm_rdport(device, head, 0x03c5);
}

static void
nvkm_wrvgas(struct nvkm_device *device, int head, u8 index, u8 value)
{
	nvkm_wrport(device, head, 0x03c4, index);
	nvkm_wrport(device, head, 0x03c5, value);
}

static u8
nvkm_rdvgag(struct nvkm_device *device, int head, u8 index)
{
	nvkm_wrport(device, head, 0x03ce, index);
	return nvkm_rdport(device, head, 0x03cf);
}

static void
nvkm_wrvgag(struct nvkm_device *device, int head, u8 index, u8 value)
{
	nvkm_wrport(device, head, 0x03ce, index);
	nvkm_wrport(device, head, 0x03cf, value);
}

u8
nvkm_rdvgac(struct nvkm_device *device, int head, u8 index)
{
	nvkm_wrport(device, head, 0x03d4, index);
	return nvkm_rdport(device, head, 0x03d5);
}

void
nvkm_wrvgac(struct nvkm_device *device, int head, u8 index, u8 value)
{
	nvkm_wrport(device, head, 0x03d4, index);
	nvkm_wrport(device, head, 0x03d5, value);
}

u8
nvkm_rdvgai(struct nvkm_device *device, int head, u16 port, u8 index)
{
	if (port == 0x03c4) return nvkm_rdvgas(device, head, index);
	if (port == 0x03ce) return nvkm_rdvgag(device, head, index);
	if (port == 0x03d4) return nvkm_rdvgac(device, head, index);
	return 0x00;
}

void
nvkm_wrvgai(struct nvkm_device *device, int head, u16 port, u8 index, u8 value)
{
	if      (port == 0x03c4) nvkm_wrvgas(device, head, index, value);
	else if (port == 0x03ce) nvkm_wrvgag(device, head, index, value);
	else if (port == 0x03d4) nvkm_wrvgac(device, head, index, value);
}

bool
nvkm_lockvgac(struct nvkm_device *device, bool lock)
{
	bool locked = !nvkm_rdvgac(device, 0, 0x1f);
	nvkm_wrvgac(device, 0, 0x3f, lock ? 0x99 : 0x57);
	return locked;
}

/******************************************************************************
 * nvkm/subdev/gpio/{base,nv50}.c, g94 has 32 lines
 *****************************************************************************/

static int
nv50_gpio_location(int line, u32 *reg, u32 *shift)
{
	const u32 nv50_gpio_reg[4] = { 0xe104, 0xe108, 0xe280, 0xe284 };

	if (line >= 32)
		return -EINVAL;

	*reg = nv50_gpio_reg[line >> 3];
	*shift = (line & 7) << 2;
	return 0;
}

static int
nv50_gpio_drive(struct nvkm_device *device, int line, int dir, int out)
{
	u32 reg, shift;

	if (nv50_gpio_location(line, &reg, &shift))
		return -EINVAL;

	nvkm_mask(device, reg, 3 << shift, (((dir ^ 1) << 1) | out) << shift);
	return 0;
}

static int
nvkm_gpio_set(struct nvkm_device *device, int idx, u8 tag, u8 line, int state)
{
	struct dcb_gpio_func func;
	u8 ver, len;

	if (!dcb_gpio_match(device->bios, idx, tag, line, &ver, &len, &func))
		return -ENOENT;
	return nv50_gpio_drive(device, func.line, !!(func.log[state] & 0x02),
			       !!(func.log[state] & 0x01));
}

void
nvkm_gpio_reset(void *gpio, u8 match)
{
	struct nvkm_device *device = gpio;
	struct nvkm_bios *bios = device->bios;
	u8 ver, len;
	u16 entry;
	int ent = -1;

	while ((entry = dcb_gpio_entry(bios, 0, ++ent, &ver, &len))) {
		static const u32 regs[] = { 0xe100, 0xe28c };
		u32 data = nvbios_rd32(bios, entry);
		u8  line =   (data & 0x0000001f);
		u8  func =   (data & 0x0000ff00) >> 8;
		u8  defs = !!(data & 0x01000000);
		u8  unk0 = !!(data & 0x02000000);
		u8  unk1 = !!(data & 0x04000000);
		u32 val = (unk1 << 16) | unk0;
		u32 reg = regs[line >> 4];
		u32 lsh = line & 0x0f;

		if ( func  == DCB_GPIO_UNUSED ||
		    (match != DCB_GPIO_UNUSED && match != func))
			continue;

		nvkm_gpio_set(device, 0, func, line, defs);

		nvkm_mask(device, reg, 0x00010001u << lsh, val << lsh);
	}
}

/******************************************************************************
 * nvkm/subdev/i2c/{base,busnv50,padg94}.c
 *****************************************************************************/

static struct nvkm_i2c_bus *
nvkm_i2c_bus_ccb(struct nvkm_device *device, int index)
{
	static const u32 addr[] = {
		0x00e138, 0x00e150, 0x00e168, 0x00e180,
		0x00e254, 0x00e274, 0x00e764, 0x00e780,
		0x00e79c, 0x00e7b8
	};
	struct nvkm_i2c_bus *bus;
	struct dcb_i2c_entry ccbE;

	if (index < 0 || index >= (int)ARRAY_SIZE(device->bus))
		return NULL;
	if (device->bus[index])
		return device->bus[index];
	if (dcb_i2c_parse(device->bios, index, &ccbE))
		return NULL;
	if (!(ccbE.type == DCB_I2C_NVIO_BIT ||
	      (ccbE.type == DCB_I2C_PMGR && ccbE.drive != DCB_I2C_UNUSED)) ||
	    ccbE.drive >= ARRAY_SIZE(addr))
		return NULL;

	bus = &device->i2c_bus[index];
	bus->device = device;
	bus->id = index;
	bus->addr = addr[ccbE.drive];
	bus->share = ccbE.share;
	/* g94_i2c_pad_mode(NVKM_I2C_PAD_I2C) for a pad shared with AUX. */
	if (ccbE.share != DCB_I2C_UNUSED) {
		const u32 base = ccbE.share * 0x50;
		nvkm_mask(device, 0x00e500 + base, 0x0000c003, 0x0000c001);
		nvkm_mask(device, 0x00e50c + base, 0x00000001, 0x00000000);
	}
	nvkm_wr32(device, bus->addr, (bus->data = 0x00000007));
	device->bus[index] = bus;
	return bus;
}

struct nvkm_i2c_bus *
nvkm_i2c_bus_find(void *i2c, int id)
{
	struct nvkm_device *device = i2c;
	struct nvkm_bios *bios = device->bios;

	if (id == NVKM_I2C_BUS_PRI || id == NVKM_I2C_BUS_SEC) {
		u8  ver, hdr, cnt, len;
		u16 table = dcb_i2c_table(bios, &ver, &hdr, &cnt, &len);
		if (table && ver >= 0x30) {
			u8 auxidx = nvbios_rd08(bios, table + 4);
			if (id == NVKM_I2C_BUS_PRI)
				id = (auxidx & 0x0f) >> 0;
			else
				id = (auxidx & 0xf0) >> 4;
		} else {
			id = 2;
		}
	}

	return nvkm_i2c_bus_ccb(device, id);
}

int nvkm_i2c_bit_xfer(struct nvkm_i2c_bus *bus, struct i2c_msg *msgs, int num);

int
nvkm_i2c_xfer(struct nvkm_i2c_bus *bus, struct i2c_msg *msgs, int num)
{
	return nvkm_i2c_bit_xfer(bus, msgs, num);
}

int
nvkm_rdi2cr(struct nvkm_i2c_bus *adap, u8 addr, u8 reg)
{
	u8 val;
	struct i2c_msg msgs[] = {
		{ .addr = addr, .flags = 0, .len = 1, .buf = &reg },
		{ .addr = addr, .flags = I2C_M_RD, .len = 1, .buf = &val },
	};

	if (nvkm_i2c_xfer(adap, msgs, ARRAY_SIZE(msgs)) != 2)
		return -EIO;
	return val;
}

int
nvkm_wri2cr(struct nvkm_i2c_bus *adap, u8 addr, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };
	struct i2c_msg msgs[] = {
		{ .addr = addr, .flags = 0, .len = 2, .buf = buf },
	};

	if (nvkm_i2c_xfer(adap, msgs, ARRAY_SIZE(msgs)) != 1)
		return -EIO;
	return 0;
}

/******************************************************************************
 * nvkm/subdev/devinit/{gf100,nv50}.c
 *****************************************************************************/

int
nvkm_devinit_pll_set(void *devinit, u32 type, u32 freq)
{
	struct nvkm_device *device = devinit;
	struct nvkm_subdev *subdev = &device->subdev;
	struct nvbios_pll info;
	int N, fN, M, P;
	int ret;

	ret = nvbios_pll_parse(device->bios, type, &info);
	if (ret)
		return ret;

	ret = gt215_pll_calc(subdev, &info, freq, &N, &fN, &M, &P);
	if (ret < 0)
		return ret;

	switch (info.type) {
	case PLL_VPLL0:
	case PLL_VPLL1:
	case PLL_VPLL2:
	case PLL_VPLL3:
		nvkm_mask(device, info.reg + 0x0c, 0x00000000, 0x00000100);
		nvkm_wr32(device, info.reg + 0x04, (P << 16) | (N << 8) | M);
		nvkm_wr32(device, info.reg + 0x10, fN << 16);
		break;
	default:
		nvkm_warn(subdev, "%08x/%dKhz unimplemented\n", type, freq);
		ret = -EINVAL;
		break;
	}

	/* gt215_pll_calc() returns the achieved frequency; callers want 0. */
	return ret < 0 ? ret : 0;
}

void
nvkm_device_setup(struct nvkm_device *device, const struct nvkm_hw *hw,
		  void *ctx, u32 chipset)
{
	u32 strap;

	memset(device, 0, sizeof(*device));
	device->hw = hw;
	device->ctx = ctx;
	device->chipset = chipset;
	device->card_type = chipset >= 0xc0 ? NV_C0 : NV_50;
	device->subdev.device = device;
	device->devinit = device;
	device->i2c = device;
	device->gpio = device;

	/* nvkm/engine/device/base.c */
	strap = nvkm_rd32(device, 0x101000) & 0x00400040;
	switch (strap) {
	case 0x00000000: device->crystal = 13500; break;
	case 0x00000040: device->crystal = 14318; break;
	case 0x00400000: device->crystal = 27000; break;
	case 0x00400040: device->crystal = 25000; break;
	}
}

/* gf100_devinit_preinit(): devinit sets 0x02240c bit 1, reset clears it. */
bool
nvkm_devinit_needs_post(struct nvkm_device *device)
{
	return !(nvkm_rd32(device, 0x02240c) & BIT(1));
}

/*
 * nvkm_devinit_post() and nv50_devinit_init(): run the init tables, then
 * script 0 of each DCB output's display encoder table.
 */
int
nvkm_devinit_run(struct nvkm_device *device)
{
	struct nvkm_bios *bios = device->bios;
	struct nvbios_outp info;
	struct dcb_output outp;
	u8 ver = 0xff, hdr, cnt, len;
	int i = 0, ret;

	nvkm_lockvgac(device, false);
	ret = nvbios_post(&device->subdev, true);
	if (ret)
		return ret;

	while (dcb_outp_parse(bios, i, &ver, &hdr, &outp)) {
		if (nvbios_outp_match(bios, outp.hasht, outp.hashm,
				      &ver, &hdr, &cnt, &len, &info)) {
			struct nvbios_init init;
			nvbios_init_ctor(&init, &device->subdev, info.script[0]);
			init.outp = &outp;
			init.or   = nv_ffs(outp.or) - 1;
			init.link = outp.sorconf.link == 2;
			ret = nvbios_exec(&init);
			if (ret)
				return ret;
		}
		i++;
	}
	return 0;
}

/* The DisplayPort table is not parsed: this driver drives TMDS and analog. */
u16
nvbios_dpout_match(struct nvkm_bios *bios, u16 type, u16 mask,
		   u8 *ver, u8 *hdr, u8 *cnt, u8 *len, struct nvbios_dpout *info)
{
	memset(info, 0, sizeof(*info));
	return 0x0000;
}
