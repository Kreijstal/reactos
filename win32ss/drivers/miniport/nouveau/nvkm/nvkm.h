/* SPDX-License-Identifier: MIT
 *
 * Minimal environment for the files in this directory that were ported from
 * Linux nouveau (drivers/gpu/drm/nouveau/nvkm, Copyright Red Hat Inc. and
 * others, MIT licence; see the header of each file). It replaces the nvkm
 * object model with one flat device structure so the same sources build in
 * the ReactOS miniport and in the host unit tests.
 */
#pragma once

#ifdef NV_HOST_TEST
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;
#else
#include <ntdef.h>
typedef UCHAR u8;
typedef USHORT u16;
/* int, not LONG: the same types as the host build and Linux, so one set
 * of printf formats is right for both (LLP64 long is also 32 bits). */
typedef unsigned int u32;
typedef ULONGLONG u64;
typedef CHAR s8;
typedef SHORT s16;
typedef int s32;
typedef LONGLONG s64;
typedef UCHAR uint8_t;
typedef USHORT uint16_t;
typedef unsigned int uint32_t;
void *__cdecl memset(void *, int, size_t);
void *__cdecl memcpy(void *, const void *, size_t);
int __cdecl memcmp(const void *, const void *, size_t);
#endif
#include <stdbool.h>

#ifndef likely
#define likely(x) (x)
#define unlikely(x) (x)
#endif
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif
#define BIT(n) (1u << (n))
#define nv_min(a, b) ((a) < (b) ? (a) : (b))
#define nv_max(a, b) ((a) > (b) ? (a) : (b))
#define min_t(t, a, b) ((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define max_t(t, a, b) ((t)(a) > (t)(b) ? (t)(a) : (t)(b))
#if defined(__GNUC__) && __GNUC__ >= 7
#define fallthrough __attribute__((fallthrough))
#else
#define fallthrough do {} while (0)
#endif
#ifndef INT_MAX
#define INT_MAX 0x7fffffff
#endif
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) ((a) > (b) ? (a) : (b))
#endif
static inline int
nv_ffs(u32 v)
{
	int i;
	for (i = 0; i < 32; i++)
		if (v & (1u << i))
			return i + 1;
	return 0;
}
#define abs(x) ((int)(x) < 0 ? -(int)(x) : (int)(x))

#ifndef EPERM
#define EPERM 1
#endif
#ifndef ENOENT
#define ENOENT 2
#endif
#ifndef EIO
#define EIO 5
#endif
#ifndef ENXIO
#define ENXIO 6
#endif
#ifndef EAGAIN
#define EAGAIN 11
#endif
#ifndef ENOMEM
#define ENOMEM 12
#endif
#ifndef EBUSY
#define EBUSY 16
#endif
#ifndef ENODEV
#define ENODEV 19
#endif
#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef ENOSPC
#define ENOSPC 28
#endif
#ifndef ERANGE
#define ERANGE 34
#endif
#ifndef ENOSYS
#define ENOSYS 38
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif

enum nv_card_type {
	NV_04 = 0x04, NV_10 = 0x10, NV_11 = 0x11, NV_20 = 0x20, NV_30 = 0x30,
	NV_40 = 0x40, NV_50 = 0x50, NV_C0 = 0xc0, NV_E0 = 0xe0, GM100 = 0x110,
	GP100 = 0x130, GV100 = 0x140, TU100 = 0x160, GA100 = 0x170,
};

struct nvkm_device;

struct nvkm_subdev {
	struct nvkm_device *device;
	int debug;
};

struct nvkm_bios {
	struct nvkm_subdev subdev;
	u32 size;
	u8 *data;
	u32 image0_size;
	u32 imaged_addr;
	u32 bmp_offset;
	u32 bit_offset;
	struct {
		u8 major;
		u8 chip;
		u8 minor;
		u8 micro;
		u8 patch;
	} version;
};

/* Register access and timing come from the miniport or the host test. */
struct nvkm_hw {
	u32 (*rd32)(void *ctx, u32 addr);
	void (*wr32)(void *ctx, u32 addr, u32 data);
	u8 (*rd08)(void *ctx, u32 addr);
	void (*wr08)(void *ctx, u32 addr, u8 data);
	void (*udelay)(void *ctx, u32 usec);
	/* Monotonic nanoseconds, used for bounded register polls. */
	u64 (*nsec)(void *ctx);
	void (*log)(void *ctx, int level, const char *fmt, ...)
#if defined(__GNUC__)
		__attribute__((format(printf, 3, 4)))
#endif
		;
	/* CPU access through BAR1 (byte offset into the aperture), used for
	 * the USERD pages PFIFO watches. NULL where BAR1 is not mapped. */
	u32 (*bar1_rd32)(void *ctx, u32 offset);
	void (*bar1_wr32)(void *ctx, u32 offset, u32 data);
};

struct nvkm_i2c_bus {
	struct nvkm_device *device;
	int id;
	u32 addr;
	u32 data;
	u8 share;
};

struct nvkm_device {
	const struct nvkm_hw *hw;
	void *ctx;
	enum nv_card_type card_type;
	u32 chipset;
	u32 crystal;
	struct nvkm_subdev subdev; /* devinit, i2c, gpio and disp share one */
	struct nvkm_bios *bios;
	void *devinit; /* non-NULL marker, nvkm_devinit_pll_set is a function */
	void *i2c;
	void *gpio;
	/* DCB I2C ports, created on demand by nvkm_i2c_bus_find. */
	struct nvkm_i2c_bus *bus[16];
	struct nvkm_i2c_bus i2c_bus[16];
	/* Script-visible state: number of init opcodes executed, errors. */
	u32 init_ops;
	u32 init_errors;
};

enum { NV_DBG_FATAL, NV_DBG_ERROR, NV_DBG_WARN, NV_DBG_INFO, NV_DBG_DEBUG,
       NV_DBG_TRACE, NV_DBG_PARANOIA, NV_DBG_SPAM };

#define nvkm_printk(s, l, p, f, ...) \
	((s)->device->hw->log((s)->device->ctx, NV_DBG_##l, f, ##__VA_ARGS__))
#define nvkm_error(s, f, ...) nvkm_printk((s), ERROR, error, f, ##__VA_ARGS__)
#define nvkm_warn(s, f, ...) nvkm_printk((s), WARN, warn, f, ##__VA_ARGS__)
#define nvkm_info(s, f, ...) nvkm_printk((s), INFO, info, f, ##__VA_ARGS__)
#define nvkm_debug(s, f, ...) nvkm_printk((s), DEBUG, debug, f, ##__VA_ARGS__)
#define nvkm_trace(s, f, ...) nvkm_printk((s), TRACE, trace, f, ##__VA_ARGS__)

static inline u32 nvkm_rd32(struct nvkm_device *d, u32 a) { return d->hw->rd32(d->ctx, a); }
static inline void nvkm_wr32(struct nvkm_device *d, u32 a, u32 v) { d->hw->wr32(d->ctx, a, v); }
static inline u8 nvkm_rd08(struct nvkm_device *d, u32 a) { return d->hw->rd08(d->ctx, a); }
static inline void nvkm_wr08(struct nvkm_device *d, u32 a, u8 v) { d->hw->wr08(d->ctx, a, v); }
static inline u32
nvkm_mask(struct nvkm_device *d, u32 a, u32 m, u32 v)
{
	u32 t = nvkm_rd32(d, a);
	nvkm_wr32(d, a, (t & ~m) | v);
	return t;
}
#define udelay_dev(d, us) ((d)->hw->udelay((d)->ctx, (us)))
#define mdelay_dev(d, ms) ((d)->hw->udelay((d)->ctx, (ms) * 1000))

/* Bounded poll: true once (rd32(addr) & mask) == data, false after usec. */
bool nvkm_wait(struct nvkm_device *, u32 addr, u32 mask, u32 data, u32 usec);

/* bios image access (nvkm/subdev/bios/base.c) */
u8 nvbios_checksum(const u8 *data, int size);
u16 nvbios_findstr(const u8 *data, int size, const char *str, int len);
int nvbios_memcmp(struct nvkm_bios *, u32 addr, const char *, u32 len);
u8 nvbios_rd08(struct nvkm_bios *, u32 addr);
u16 nvbios_rd16(struct nvkm_bios *, u32 addr);
u32 nvbios_rd32(struct nvkm_bios *, u32 addr);

/* legacy VGA ports through MMIO (nvkm/engine/disp/vga.c, NV50+ only) */
u8 nvkm_rdport(struct nvkm_device *, int head, u16 port);
void nvkm_wrport(struct nvkm_device *, int head, u16 port, u8 value);
u8 nvkm_rdvgac(struct nvkm_device *, int head, u8 index);
void nvkm_wrvgac(struct nvkm_device *, int head, u8 index, u8 value);
u8 nvkm_rdvgai(struct nvkm_device *, int head, u16 port, u8 index);
void nvkm_wrvgai(struct nvkm_device *, int head, u16 port, u8 index, u8 value);
bool nvkm_lockvgac(struct nvkm_device *, bool lock);

/* devinit (nvkm/subdev/devinit) */
int nvkm_devinit_pll_set(void *devinit, u32 type, u32 khz);
#define nvkm_devinit_mmio(devinit, addr) ((void)(devinit), (addr))
#define nvkm_devinit_meminit(devinit) ((void)(devinit))

/* gpio (nvkm/subdev/gpio) */
void nvkm_gpio_reset(void *gpio, u8 func);

/* i2c (nvkm/subdev/i2c) */
struct i2c_msg {
	u16 addr;
	u16 flags;
#define I2C_M_RD 0x0001
	u16 len;
	u8 *buf;
};
#define i2c_adapter nvkm_i2c_bus
#define NVKM_I2C_BUS_PRI 0x100
#define NVKM_I2C_BUS_SEC 0x101
struct nvkm_i2c_bus *nvkm_i2c_bus_find(void *i2c, int index);
int nvkm_i2c_xfer(struct nvkm_i2c_bus *, struct i2c_msg *, int num);
int nvkm_rdi2cr(struct nvkm_i2c_bus *, u8 addr, u8 reg);
int nvkm_wri2cr(struct nvkm_i2c_bus *, u8 addr, u8 reg, u8 val);
/* DisplayPort AUX is not used by the GF114 outputs this driver drives. */
struct nvkm_i2c_aux;
#define nvkm_i2c_aux_find(i2c, index) ((void)(i2c), (struct nvkm_i2c_aux *)NULL)
#define nvkm_rdaux(aux, addr, data, size) (-ENODEV)
#define nvkm_wraux(aux, addr, data, size) (-ENODEV)
