/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host tests for the GF114 VBIOS shadow, POST detection and the init-script
 * interpreter ported from Linux nouveau, run against a synthetic VBIOS.
 */
#include "test_vbios.h"

static u8 Image[0x20000];

static u8 Shadow[0x20000];

static void
Load(SIM *S, ROM *Rom, struct nvkm_device *Dev, struct nvkm_bios *Bios)
{
	u32 Size;
	memcpy(S->Rom, Rom->R, sizeof(S->Rom));
	nvkm_device_setup(Dev, &SimHw, S, 0xce);
	assert(Dev->crystal == 25000);
	Size = nvkm_bios_shadow_prom(Dev, Shadow, sizeof(Shadow));
	assert(!S->PromReadWithShadow);
	assert(REG(S, 0x088050) & 1); /* shadow bit restored */
	assert(Size >= 0x10000);
	assert(nvkm_bios_parse(Dev, Bios, Shadow, Size) == 0);
}

static void
TestShadowAndImages(void)
{
	SIM *S = SimNew();
	ROM Rom;
	struct nvkm_device Dev;
	struct nvkm_bios Bios;
	u8 Types[4];

	/* A legacy-only ROM: one x86 image, no EFI GOP driver. */
	RomBuild(&Rom, Image, 0);
	RomChecksum(&Rom);
	Load(S, &Rom, &Dev, &Bios);
	assert(Bios.version.major == 0x70 && Bios.version.chip == 0x24 &&
	       Bios.version.minor == 0x11 && Bios.version.micro == 0x01);
	assert(nvkm_bios_images(&Bios, Types, 4) == 1 && Types[0] == 0x00);
	SimFree(S);

	/* The same ROM with an EFI image appended reports both code types. */
	S = SimNew();
	RomBuild(&Rom, Image, 1);
	RomChecksum(&Rom);
	Load(S, &Rom, &Dev, &Bios);
	assert(nvkm_bios_images(&Bios, Types, 4) == 2);
	assert(Types[0] == 0x00 && Types[1] == 0x03);
	SimFree(S);

	/* No ROM signature: the shadow reads 0xff and parsing fails. */
	S = SimNew();
	memset(S->Rom, 0xff, sizeof(S->Rom));
	nvkm_device_setup(&Dev, &SimHw, S, 0xce);
	assert(nvkm_bios_shadow_prom(&Dev, Shadow, sizeof(Shadow)) == 0);
	assert(nvkm_bios_parse(&Dev, &Bios, Shadow, 0x10000) == -EINVAL);
	SimFree(S);
}

static void
TestPostDetect(void)
{
	SIM *S = SimNew();
	struct nvkm_device Dev;
	nvkm_device_setup(&Dev, &SimHw, S, 0xce);
	/* Power-on state: devinit never ran. */
	assert(nvkm_devinit_needs_post(&Dev));
	REG(S, 0x02240c) = 0x2;
	assert(!nvkm_devinit_needs_post(&Dev));
	SimFree(S);
}

#define ZM_REG(r, v) 0x7a, (r) & 0xff, (r) >> 8 & 0xff, (r) >> 16 & 0xff, (r) >> 24, \
	(v) & 0xff, (v) >> 8 & 0xff, (v) >> 16 & 0xff, (u8)((v) >> 24)
#define U32(v) (v) & 0xff, (v) >> 8 & 0xff, (v) >> 16 & 0xff, (u8)((v) >> 24)

static void
TestInitScripts(void)
{
	SIM *S = SimNew();
	ROM Rom;
	struct nvkm_device Dev;
	struct nvkm_bios Bios;
	u32 Scripts[2], Sub, i;
	static const u32 Cond[2][3] = {
		{ 0x101000, 0x00000040, 0x00000040 }, /* true: 25 MHz strap */
		{ 0x101000, 0x00000040, 0x00000000 }, /* false */
	};

	RomBuild(&Rom, Image, 0);
	{
		/* Subroutine reached through INIT_SUB_DIRECT. */
		const u8 Code[] = { ZM_REG(0x00a000, 0x5a5a5a5a), 0x71 };
		Sub = RomScript(&Rom, Code, sizeof(Code));
	}
	{
		const u8 Code[] = {
			ZM_REG(0x001234, 0xdeadbeef),
			/* INIT_NV_REG: R = (R & mask) | data */
			0x6e, U32(0x001240), U32(0xffff0000), U32(0x00000055),
			/* condition 1 false: skip until RESUME */
			0x75, 0x01, ZM_REG(0x001300, 0xbad), 0x72,
			/* condition 0 true */
			0x75, 0x00, ZM_REG(0x001304, 0x600d), 0x72,
			/* INIT_ZM_REG_SEQUENCE 0x1400, 3 values */
			0x58, U32(0x001400), 3, U32(1), U32(2), U32(3),
			/* INIT_TIME 100 us */
			0x74, 100, 0,
			/* INIT_SUB_DIRECT */
			0x5b, (u8)Sub, (u8)(Sub >> 8),
			/* INIT_REPEAT 3 { ZM_MASK_ADD 0x1500 += 1 } */
			0x33, 3, 0x97, U32(0x001500), U32(0x00000000), U32(1), 0x36,
			/* INIT_STRAP_CONDITION false: execution off until RESUME */
			0x73, U32(0x00000040), U32(0x00000000),
			ZM_REG(0x001308, 0xbad), 0x72,
			/* INIT_PLL VPLL0 = 148500 kHz (14850 x 10 kHz) */
			0x79, U32(0x614100), 0x02, 0x3a,
			0x71,
		};
		Scripts[0] = RomScript(&Rom, Code, sizeof(Code));
	}
	{
		/* Second table sets the devinit-complete bit as a VBIOS does. */
		const u8 Code[] = {
			0x6e, U32(0x02240c), U32(0xfffffffd), U32(0x00000002),
			0x8e, /* INIT_GPIO: apply DCB GPIO defaults */
			0x71,
		};
		Scripts[1] = RomScript(&Rom, Code, sizeof(Code));
	}
	RomSetScripts(&Rom, Scripts, 2, 0);
	RomSetConditions(&Rom, Cond, 2);
	RomChecksum(&Rom);

	REG(S, 0x001240) = 0x12345678;
	Load(S, &Rom, &Dev, &Bios);
	assert(nvkm_devinit_needs_post(&Dev));
	assert(nvkm_devinit_run(&Dev) == 0);
	assert(!nvkm_devinit_needs_post(&Dev));

	assert(REG(S, 0x001234) == 0xdeadbeef);
	assert(REG(S, 0x001240) == 0x12340055);
	assert(REG(S, 0x001300) == 0);
	assert(REG(S, 0x001304) == 0x600d);
	assert(REG(S, 0x001308) == 0);
	for (i = 0; i < 3; i++)
		assert(REG(S, 0x001400 + i * 4) == i + 1);
	assert(REG(S, 0x00a000) == 0x5a5a5a5a);
	assert(REG(S, 0x001500) == 3);
	assert(S->Ns >= 100000);

	/* gf100_devinit_pll_set(): (P << 16) | (N << 8) | M, fN << 16. */
	{
		u32 Coef = REG(S, 0x614104);
		u32 M = Coef & 0xff, N = Coef >> 8 & 0xff, P = Coef >> 16 & 0x3f;
		int fN = (int16_t)(REG(S, 0x614110) >> 16);
		/* gt215_pll_calc stores (frac * 8192) - 4096 for N + frac. */
		double Khz = 27000.0 * (N + (fN + 4096) / 8192.0) / M / P;
		assert(M && N && P);
		assert(Khz > 148500 - 50 && Khz < 148500 + 50);
		assert(REG(S, 0x61410c) & 0x100);
	}

	/* GPIO line 9 driven to its default: log[1] = 0x01 is output high,
	 * nv50_gpio_drive() encodes that as ((dir ^ 1) << 1) | out = 3. */
	assert((REG(S, 0x00e108) >> 4 & 3) == 3);
	SimFree(S);
}

static void
TestUnknownOpcode(void)
{
	SIM *S = SimNew();
	ROM Rom;
	struct nvkm_device Dev;
	struct nvkm_bios Bios;
	u32 Scripts[1];
	const u8 Code[] = { ZM_REG(0x001234, 1), 0x01, ZM_REG(0x001238, 1), 0x71 };

	RomBuild(&Rom, Image, 0);
	Scripts[0] = RomScript(&Rom, Code, sizeof(Code));
	RomSetScripts(&Rom, Scripts, 1, 0);
	RomChecksum(&Rom);
	Load(S, &Rom, &Dev, &Bios);
	assert(nvkm_devinit_run(&Dev) == -EINVAL);
	assert(REG(S, 0x001234) == 1 && REG(S, 0x001238) == 0);
	assert(nvkm_devinit_needs_post(&Dev));
	SimFree(S);
}

/* The DCB output scripts run with the output's OR and link selected. */
static void
TestOutputScripts(void)
{
	SIM *S = SimNew();
	ROM Rom;
	struct nvkm_device Dev;
	struct nvkm_bios Bios;
	u32 Scripts[1], Tmds;
	static const u32 Outp[1][2] = { { 0x0002, 0x0307 } }; /* TMDS on SOR0-2 */
	u32 OutpScripts[1][3];

	RomBuild(&Rom, Image, 0);
	{
		const u8 Code[] = { 0x71 };
		Scripts[0] = RomScript(&Rom, Code, sizeof(Code));
	}
	{
		/* 0x4000_0000: add OR * 0x800; 0x2000_0000: add link * 0x80. */
		const u8 Code[] = { ZM_REG(0x6061c0c0, 0x77), 0x71 };
		Tmds = RomScript(&Rom, Code, sizeof(Code));
	}
	OutpScripts[0][0] = Tmds;
	OutpScripts[0][1] = OutpScripts[0][2] = 0;
	RomSetScripts(&Rom, Scripts, 1, 0);
	RomSetDisp(&Rom, Outp, OutpScripts, 1);
	RomChecksum(&Rom);
	Load(S, &Rom, &Dev, &Bios);
	assert(nvkm_devinit_run(&Dev) == 0);
	/* SOR0 link A (outp 0), SOR1 link A and SOR2 link A (outps 2, 3). */
	assert(REG(S, 0x0061c0c0) == 0x77);
	assert(REG(S, 0x0061c8c0) == 0x77);
	assert(REG(S, 0x0061d0c0) == 0x77);
	SimFree(S);
}

int
main(void)
{
	TestShadowAndImages();
	TestPostDetect();
	TestInitScripts();
	TestUnknownOpcode();
	TestOutputScripts();
	printf("test_devinit: all tests passed\n");
	return 0;
}
