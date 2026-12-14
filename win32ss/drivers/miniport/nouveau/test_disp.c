/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host tests for the GF114 display bring-up without a GOP framebuffer:
 * EDID parsing, DDC reads over the bit-banged I2C buses, connector discovery
 * from the DCB, and the two-head EVO modeset against a model of the core
 * channel, supervisor and SOR power sequencer.
 */
#include <math.h>
#include "test_vbios.h"

typedef uint32_t ULONG;
typedef uint16_t USHORT;
typedef uint8_t UCHAR;
typedef uint8_t BOOLEAN;
typedef uint64_t ULONGLONG;
#define VOID void
#define TRUE 1
#define FALSE 0
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#include "edid.h"

static u8 Image[0x20000];

/* The two Samsung S24D300 monitors on the GTX 560 Ti that reported no
 * picture under UEFI (bug 1774), as read back through Windows. */
static const char *const EdidHex[2] = {
	"00ffffffffffff004c2d430b58415a5a011a010380351e782a9ff5a555509e26"
	"105054bfef80714f81c0810081809500a9c0b3000101023a801871382d40582c"
	"4500132b2100001e011d007251d01e206e285500132b2100001e000000fd0032"
	"4b1e5111000a202020202020000000fc00533234443330300a20202020200122",
	"00ffffffffffff004c2d430b383533301618010380351e782a9ff5a555509e26"
	"105054bfef80714f81c0810081809500a9c0b3000101023a801871382d40582c"
	"4500132b2100001e011d007251d01e206e285500132b2100001e000000fd0032"
	"4b1e5111000a202020202020000000fc00533234443330300a2020202020018c",
};

static void
Hex(const char *H, u8 *Out)
{
	u32 i;
	for (i = 0; i < 128; i++) {
		unsigned v;
		sscanf(H + i * 2, "%2x", &v);
		Out[i] = (u8)v;
	}
}

static void
FixChecksum(u8 *E)
{
	u8 Sum = 0;
	u32 i;
	for (i = 0; i < 127; i++)
		Sum += E[i];
	E[127] = (u8)-Sum;
}

static void
TestEdid(void)
{
	u8 E[128], Bad[128];
	NV_EDID Info;
	u32 i;

	for (i = 0; i < 2; i++) {
		Hex(EdidHex[i], E);
		assert(EdidParse(E, sizeof(E), &Info));
		assert(!strcmp(Info.Vendor, "SAM") && Info.Product == 0x0b43);
		assert(Info.Version == 1 && Info.Revision == 3 && Info.Digital);
		assert(!strcmp(Info.Name, "S24D300"));
		assert(Info.MinVRate == 50 && Info.MaxVRate == 75);
		assert(Info.MaxClockKhz == 170000);
		/* CEA 1080p60: 148.5 MHz, 1920+88+44+148, 1080+4+5+36, +h +v */
		assert(Info.Preferred.Clock == 148500);
		assert(Info.Preferred.HActive == 1920 && Info.Preferred.HBlank == 280);
		assert(Info.Preferred.HFront == 88 && Info.Preferred.HSync == 44);
		assert(Info.Preferred.VActive == 1080 && Info.Preferred.VBlank == 45);
		assert(Info.Preferred.VFront == 4 && Info.Preferred.VSync == 5);
		assert(Info.Preferred.HSyncPositive && Info.Preferred.VSyncPositive);
		assert(!Info.Preferred.Interlaced);
		assert(NvModeRefresh(&Info.Preferred) == 60);
	}
	/* The two monitors differ only in their serial numbers. */
	Hex(EdidHex[0], E);
	Hex(EdidHex[1], Bad);
	assert(memcmp(E, Bad, 128) && !memcmp(E, Bad, 12));

	/* Checksum, header, version and a block with no timing descriptor. */
	Hex(EdidHex[0], Bad);
	Bad[60] ^= 1;
	assert(!EdidParse(Bad, 128, &Info));
	Hex(EdidHex[0], Bad);
	Bad[0] = 1;
	FixChecksum(Bad);
	assert(!EdidParse(Bad, 128, &Info));
	Hex(EdidHex[0], Bad);
	Bad[18] = 2;
	FixChecksum(Bad);
	assert(!EdidParse(Bad, 128, &Info));
	Hex(EdidHex[0], Bad);
	memset(&Bad[54], 0, 36); /* both detailed timings gone */
	FixChecksum(Bad);
	assert(!EdidParse(Bad, 128, &Info));
	assert(!EdidParse(E, 127, &Info));
	/* All-0xff from an empty bus. */
	memset(Bad, 0xff, sizeof(Bad));
	assert(!EdidParse(Bad, 128, &Info));
}

/******************************************************************************
 * Display engine model
 *****************************************************************************/

typedef struct {
	u32 Mthd[0x2000 / 4];
	int Stage;          /* 0 idle, 1..3 = supervisor 1, 2, 3 pending */
	int Acked;          /* the stage's 0x610024 bit was acknowledged */
	u32 Updates, Stages, Methods;
	u32 FlushedVram;    /* VramWrites at the last BAR flush */
	int UnflushedPut;
	int RaiseError;
	u32 OnInt2Order[2], OnInt3Order[2];
} DISP_MODEL;

static DISP_MODEL Dm;

static void
DmUpdate(SIM *S)
{
	u32 Super = 0;
	int h, s;

	for (h = 0; h < 2; h++) {
		u32 Clock = Dm.Mthd[(0x804 + h * 0x400) / 4] & 0x3fffff;
		if (!Clock)
			continue;
		REG(S, 0x610ad0 + h * 0x540) = Clock;
		REG(S, 0x610af8 + h * 0x540 + 4) = Dm.Mthd[(0x814 + h * 0x400) / 4];
		Super |= (0x80u | 0x200u) << h;
	}
	for (s = 0; s < 4; s++)
		REG(S, 0x610794 + s * 8) = Dm.Mthd[(0x600 + s * 0x40) / 4];
	REG(S, 0x610030) = Super;
	REG(S, 0x610024) |= 0x10;
	Dm.Stage = 1;
	Dm.Acked = 0;
	Dm.Updates++;
}

static void
DmPush(SIM *S, u32 Get, u32 Put)
{
	u64 Base = (u64)(REG(S, 0x610204) & ~0xfu) << 8;

	if (Get < Put) {
		assert((REG(S, 0x610204) & 0xf) == 1); /* VRAM */
		assert(REG(S, 0x610200) == 0x01000013);
	}
	while (Get < Put) {
		u32 H, Count, Mthd, k;
		memcpy(&H, &S->Vram[Base + Get], 4);
		Count = (H >> 18) & 0x7ff;
		Mthd = H & 0x1ffc;
		assert((H >> 29) == 0 && Count);
		Get += 4;
		for (k = 0; k < Count; k++, Get += 4) {
			u32 D;
			memcpy(&D, &S->Vram[Base + Get], 4);
			Dm.Mthd[(Mthd + k * 4) / 4] = D;
			Dm.Methods++;
			if (Mthd + k * 4 == 0x80)
				DmUpdate(S);
		}
	}
}

static int
DmWrite(SIM *S, u32 A, u32 D)
{
	if (A == 0x070000) {
		Dm.FlushedVram = S->VramWrites;
		REG(S, A) = 0;
		return 1;
	}
	if (A >= 0x61c004 && A < 0x61c004 + 4 * 0x800 && (A & 0x7ff) == 4) {
		REG(S, A) = D & ~0x80000000u; /* power sequencer done at once */
		return 1;
	}
	if (A == 0x100cbc) {
		REG(S, 0x100c80) |= 0x00008000;
		return 0;
	}
	if (A == 0x640000) {
		if (Dm.FlushedVram != S->VramWrites)
			Dm.UnflushedPut = 1;
		DmPush(S, REG(S, 0x640004), D);
		REG(S, 0x640004) = D;
		if (Dm.RaiseError)
			REG(S, 0x610020) |= 0x00010000;
		return 0;
	}
	if (A == 0x610020 || A == 0x610024) {
		if (A == 0x610024 && Dm.Stage && (D & (0x10u << (Dm.Stage - 1))))
			Dm.Acked = 1;
		REG(S, A) &= ~D;
		return 1;
	}
	if (A == 0x610030 && D == 0x80000000) {
		assert(Dm.Stage && Dm.Acked);
		Dm.Stages++;
		Dm.Acked = 0;
		if (Dm.Stage < 3) {
			Dm.Stage++;
			REG(S, 0x610024) |= 0x10u << (Dm.Stage - 1);
		} else {
			Dm.Stage = 0;
			REG(S, 0x610030) = 0;
		}
		return 1;
	}
	/* The IED scripts mark their run order in scratch registers. */
	if (A >= 0x61c0c4 && A < 0x61c0c4 + 4 * 0x800 && (A & 0x7ff) == 0x0c4)
		Dm.OnInt2Order[(A - 0x61c0c4) / 0x800 & 1] = Dm.Stage;
	if (A >= 0x61c0c8 && A < 0x61c0c8 + 2 * 0x800 && (A & 0x7ff) == 0x0c8)
		Dm.OnInt3Order[(A - 0x61c0c8) / 0x800] = Dm.Stage;
	return 0;
}

#define ZM_REG(r, v) 0x7a, (r) & 0xff, (r) >> 8 & 0xff, (r) >> 16 & 0xff, (r) >> 24, \
	(v) & 0xff, (v) >> 8 & 0xff, (v) >> 16 & 0xff, (u8)((v) >> 24)

static SIM *
Board(ROM *Rom, struct nvkm_device *Dev, struct nvkm_bios *Bios, int Edids)
{
	static u8 Shadow[0x20000];
	SIM *S = SimNew();
	u32 Scripts[1], OutpScripts[1][3] = { { 0, 0, 0 } }, Ied[1][2], Size, i;
	static const u32 Outp[1][2] = { { 0x0002, 0x0307 } };

	RomBuild(Rom, Image, 0);
	{
		const u8 Code[] = { 0x71 };
		Scripts[0] = RomScript(Rom, Code, sizeof(Code));
	}
	{
		/* OnInt2: per OR; OnInt3: per head. */
		const u8 On2[] = { ZM_REG(0x4061c0c4, 0x22), 0x71 };
		const u8 On3[] = { ZM_REG(0x8061c0c8, 0x33), 0x71 };
		Ied[0][0] = RomScript(Rom, On2, sizeof(On2));
		Ied[0][1] = RomScript(Rom, On3, sizeof(On3));
	}
	RomSetScripts(Rom, Scripts, 1, 0);
	RomSetDispIed(Rom, Outp, OutpScripts, 1, Ied, NULL);
	RomChecksum(Rom);
	memcpy(S->Rom, Rom->R, sizeof(S->Rom));

	for (i = 0; i < 2 && i < (u32)Edids; i++) {
		Hex(EdidHex[i], S->Ddc[i].Data);
		S->Ddc[i].Size = 128;
	}
	/* 2 x 32 MiB partitions, 4 SORs, 2 heads, free MMU flush slots. */
	REG(S, 0x022438) = 2;
	REG(S, 0x11020c) = 32;
	REG(S, 0x11120c) = 32;
	REG(S, 0x614004) = 0x0f000000;
	REG(S, 0x100c80) = 0x00010001; /* 64 KiB big pages as left by POST */
	REG(S, 0x02240c) = 2; /* POSTed */

	nvkm_device_setup(Dev, &SimHw, S, 0xce);
	Size = nvkm_bios_shadow_prom(Dev, Shadow, sizeof(Shadow));
	assert(nvkm_bios_parse(Dev, Bios, Shadow, Size) == 0);
	memset(&Dm, 0, sizeof(Dm));
	S->OnWrite = DmWrite;
	return S;
}

static void
TestDdcAndConnectors(void)
{
	ROM Rom;
	struct nvkm_device Dev;
	struct nvkm_bios Bios;
	struct nv_connector Conn[8];
	u8 E[128], Want[128];
	SIM *S = Board(&Rom, &Dev, &Bios, 2);
	int n;

	/* DVI-I with TMDS + DAC, two more TMDS: three connectors, in order. */
	n = nv_connectors(&Dev, Conn, 8);
	assert(n == 3);
	assert(Conn[0].index == 0 && Conn[0].has_tmds && Conn[0].has_dac);
	assert(Conn[0].tmds.or == 1 && Conn[0].i2c == 0);
	assert(Conn[1].index == 1 && Conn[1].has_tmds && !Conn[1].has_dac);
	assert(Conn[1].tmds.or == 2 && Conn[1].i2c == 1);
	assert(Conn[2].index == 2 && Conn[2].tmds.or == 4 && Conn[2].i2c == 2);

	/* Each monitor answers on its own bus; the third bus NAKs. */
	assert(nv_edid_read(&Dev, Conn[0].i2c, E, 128) == 0);
	Hex(EdidHex[0], Want);
	assert(!memcmp(E, Want, 128));
	assert(nv_edid_read(&Dev, Conn[1].i2c, E, 128) == 0);
	Hex(EdidHex[1], Want);
	assert(!memcmp(E, Want, 128));
	assert(S->Ddc[0].Reads == 128 && S->Ddc[1].Reads == 128);
	assert(nv_edid_read(&Dev, Conn[2].i2c, E, 128) == -ENXIO);
	assert(S->Ddc[2].Naks >= 1 && S->Ddc[2].Reads == 0);
	/* A CCB index past the table is not a bus. */
	assert(nv_edid_read(&Dev, 7, E, 128) == -ENODEV);
	SimFree(S);
}

static void
ModeFromEdid(const NV_MODE *M, struct nv_mode *O)
{
	O->clock = M->Clock;
	O->hactive = M->HActive; O->hfront = M->HFront; O->hsync = M->HSync;
	O->hblank = M->HBlank;
	O->vactive = M->VActive; O->vfront = M->VFront; O->vsync = M->VSync;
	O->vblank = M->VBlank;
	O->nhsync = !M->HSyncPositive;
	O->nvsync = !M->VSyncPositive;
}

static double
VpllKhz(SIM *S, u32 Reg)
{
	u32 Coef = REG(S, Reg + 4);
	u32 M = Coef & 0xff, N = Coef >> 8 & 0xff, P = Coef >> 16 & 0x3f;
	int fN = (int16_t)(REG(S, Reg + 0x10) >> 16);
	assert(M && N && P);
	return 27000.0 * (N + (fN + 4096) / 8192.0) / M / P;
}

static u32
Ramht(SIM *S, u64 Inst, u32 Handle)
{
	u32 Hash = 0, H = Handle, i;
	while (H) {
		Hash ^= H & 0x1ff;
		H >>= 9;
	}
	for (i = 0; i < 512; i++, Hash = (Hash + 1) & 0x1ff) {
		u32 E[2];
		memcpy(E, &S->Vram[Inst + Hash * 8], 8);
		if (E[0] == Handle)
			return E[1];
		assert(E[0]);
	}
	return 0;
}

static void
SetupHeads(struct nvkm_device *Dev, struct nv_head_cfg *Cfg)
{
	struct nv_connector Conn[8];
	u8 E[128];
	NV_EDID Info;
	int i;

	assert(nv_connectors(Dev, Conn, 8) == 3);
	memset(Cfg, 0, 2 * sizeof(*Cfg));
	for (i = 0; i < 2; i++) {
		assert(nv_edid_read(Dev, Conn[i].i2c, E, 128) == 0);
		assert(EdidParse(E, 128, &Info));
		Cfg[i].head = i;
		Cfg[i].outp = Conn[i].tmds;
		ModeFromEdid(&Info.Preferred, &Cfg[i].mode);
		Cfg[i].pitch = 1920 * 4;
		Cfg[i].offset = i ? 0x00800000 : 0;
	}
}

static void
TestTwoHeadModeset(void)
{
	ROM Rom;
	struct nvkm_device Dev;
	struct nvkm_bios Bios;
	struct nv_head_cfg Cfg[2];
	struct nv_disp Disp;
	SIM *S = Board(&Rom, &Dev, &Bios, 2);
	u32 Ctx, Obj, i;
	u64 Pt;

	SetupHeads(&Dev, Cfg);
	i = nv50_disp_bringup(&Disp, &Dev, Cfg, 2, 0x10000000);
	if (i)
		fprintf(stderr, "bringup %d err %u ied %u vpll %u upd %u st %u\n%s", (int)i, Disp.errors, Disp.ied_scripts, Disp.vpll_sets, Dm.Updates, Dm.Stages, S->Log);
	assert(i == 0);
	assert(Disp.vram_size == 64u << 20);
	assert(Disp.sor_mask == 0xf);

	/* Polled: no PCI interrupt enabled, supervisor in 0x610024. */
	assert(REG(S, 0x000140) == 0);
	assert(REG(S, 0x61002c) == 0x370 && REG(S, 0x610028) == 0);
	assert(REG(S, 0x610010) == ((u32)(Disp.layout.disp_inst >> 8) | 9));
	assert(REG(S, 0x610184) == 0x0f000000);

	/* One UPDATE, all three supervisor stages handled, no stale PUT. */
	assert(Dm.Updates == 1 && Dm.Stages == 3 && Dm.Stage == 0);
	assert(!Dm.UnflushedPut);
	assert(REG(S, 0x610024) == 0);

	/* SOR0 on head 0, SOR1 on head 1: single-link TMDS, 24 bpp, +h +v. */
	assert(Dm.Mthd[0x600 / 4] == (0x1 | 1 << 8 | 5 << 16));
	assert(Dm.Mthd[0x640 / 4] == (0x2 | 1 << 8 | 5 << 16));
	assert(Dm.Mthd[0x680 / 4] == 0 && Dm.Mthd[0x6c0 / 4] == 0);

	for (i = 0; i < 2; i++) {
		const u32 *H = &Dm.Mthd[i * 0x100];
		assert(H[0x804 / 4] == (148500 | 2 << 22));
		assert(H[0x814 / 4] == (1125u << 16 | 2200));
		assert(H[0x818 / 4] == (4u << 16 | 43));
		assert(H[0x81c / 4] == (40u << 16 | 191));
		assert(H[0x820 / 4] == (1120u << 16 | 2111));
		assert(H[0x824 / 4] == 1);
		assert(H[0x828 / 4] == 637);
		assert(H[0x868 / 4] == (1080u << 16 | 1920));
		assert(H[0x8c8 / 4] == (1080u << 16 | 1920));
		assert(H[0x8d8 / 4] == (1080u << 16 | 1920));
		assert(H[0x86c / 4] == (7680 >> 8 << 8 | 1 << 20));
		assert(H[0x870 / 4] == 0xcf << 8);
		assert(H[0x874 / 4] == 0xf0000001);
		assert(H[0x860 / 4] == (u32)(Cfg[i].offset + NV_SURFACE_VRAM) >> 8);
		/* The head's VPLL is set from the armed clock. */
		assert(fabs(VpllKhz(S, i ? 0x614900 : 0x614100) - 148500) < 50);
		/* OnInt2 for the SOR in stage 2, OnInt3 for the head in stage 3. */
		assert(REG(S, 0x61c0c4 + i * 0x800) == 0x22 && Dm.OnInt2Order[i] == 2);
		assert(REG(S, 0x61c0c8 + i * 0x800) == 0x33 && Dm.OnInt3Order[i] == 3);
		/* RG divider and SOR clock for single link; SOR powered. */
		assert((REG(S, 0x614200 + i * 0x800) & 0xf) == 0);
		assert((REG(S, 0x614300 + i * 0x800) & 0x707) == 0);
		assert((REG(S, 0x61c004 + i * 0x800) & 0x80000001) == 1);
	}
	assert(Disp.vpll_sets == 2 && Disp.ied_scripts == 4 && Disp.errors == 0);
	assert(Disp.cfg[1].offset == NV_SURFACE_VRAM + 0x800000);

	/* The VRAM context DMA reachable through RAMHT spans all of VRAM. */
	Ctx = Ramht(S, Disp.layout.disp_inst, 0xf0000001);
	assert(Ctx);
	Obj = Ctx >> 10;
	{
		u32 W[6];
		memcpy(W, &S->Vram[Disp.layout.disp_inst + Obj], sizeof(W));
		assert(W[0] == (0x00100000 | 0x3d | 0x00010000 | 0x00080000));
		assert(W[1] == (64u << 20) - 1 && W[2] == 0 && W[3] == 0);
		assert(W[5] == 0x00010000);
	}

	/* BAR1: instance -> PD -> PT -> VRAM from the surface base. */
	assert(REG(S, 0x001704) == (0x80000000 | (u32)(Disp.layout.bar1_inst >> 12)));
	{
		u32 Pd, Pde1;
		memcpy(&Pd, &S->Vram[Disp.layout.bar1_inst + 0x200], 4);
		assert(Pd == Disp.layout.bar1_inst + 0x1000);
		memcpy(&Pde1, &S->Vram[Pd + 4], 4);
		assert((Pde1 & 3) == 1);
		Pt = (u64)(Pde1 & ~3u) << 8;
		/* Both surfaces are mapped, nothing past them. */
		{
			static const u32 Idx[] = { 0, 0x7ff, 0x800, 0xfe8, 0xfef };
			u32 Pte, Limit, k;
			for (k = 0; k < 5; k++) {
				i = Idx[k];
				memcpy(&Pte, &S->Vram[Pt + i * 8], 4);
				assert(Pte == ((u32)((NV_SURFACE_VRAM + ((u64)i << 12)) >> 8) | 1));
			}
			memcpy(&Pte, &S->Vram[Pt + 0xff0 * 8], 4);
			assert(Pte == 0);
			memcpy(&Limit, &S->Vram[Disp.layout.bar1_inst + 0x208], 4);
			assert(Limit == 0x00ff0000 - 1);
		}
	}
	assert(REG(S, 0x100cbc) == 0x80000005);
	assert(!(REG(S, 0x100c80) & 1)); /* PDE layout assumes 128 KiB */
	SimFree(S);
}

/* A single monitor drives head 0 only; head 1 stays unarmed. */
static void
TestOneHead(void)
{
	ROM Rom;
	struct nvkm_device Dev;
	struct nvkm_bios Bios;
	struct nv_head_cfg Cfg[2];
	struct nv_disp Disp;
	SIM *S = Board(&Rom, &Dev, &Bios, 2);

	SetupHeads(&Dev, Cfg);
	Cfg[0].outp = Cfg[1].outp; /* the monitor on connector 1 */
	assert(nv50_disp_bringup(&Disp, &Dev, Cfg, 1, 0x10000000) == 0);
	assert(Dm.Mthd[0x600 / 4] == 0);
	assert(Dm.Mthd[0x640 / 4] == (0x1 | 1 << 8 | 5 << 16));
	assert(Dm.Mthd[(0x804 + 0x400) / 4] == 0);
	assert(Disp.vpll_sets == 1 && Disp.ied_scripts == 2);
	assert(REG(S, 0x61c8c4) == 0x22 && REG(S, 0x61c0c8) == 0x33);
	SimFree(S);
}

static void
TestModesetFailures(void)
{
	ROM Rom;
	struct nvkm_device Dev;
	struct nvkm_bios Bios;
	struct nv_head_cfg Cfg[2];
	struct nv_disp Disp;
	SIM *S;

	/* A channel exception is reported, not waited out. */
	S = Board(&Rom, &Dev, &Bios, 2);
	SetupHeads(&Dev, Cfg);
	Dm.RaiseError = 1;
	assert(nv50_disp_bringup(&Disp, &Dev, Cfg, 2, 0x10000000) == -EIO);
	SimFree(S);

	/* The core channel never fetches (GET stuck): -EBUSY, bounded. */
	S = Board(&Rom, &Dev, &Bios, 2);
	SetupHeads(&Dev, Cfg);
	S->OnWrite = NULL;
	assert(nv50_disp_bringup(&Disp, &Dev, Cfg, 2, 0x10000000) != 0);
	SimFree(S);

	/* A surface past the end of BAR1 or of VRAM is refused up front. */
	S = Board(&Rom, &Dev, &Bios, 2);
	SetupHeads(&Dev, Cfg);
	assert(nv50_disp_bringup(&Disp, &Dev, Cfg, 2, 0x00800000) == -ERANGE);
	Cfg[1].offset = 0x02000000;
	assert(nv50_disp_bringup(&Disp, &Dev, Cfg, 2, 0x10000000) == -ERANGE);
	Cfg[1].offset = 0x00800000;
	Cfg[1].pitch = 7681;
	assert(nv50_disp_bringup(&Disp, &Dev, Cfg, 2, 0x10000000) == -ERANGE);
	assert(Dm.Updates == 0);
	SimFree(S);
}

int
main(void)
{
	TestEdid();
	TestDdcAndConnectors();
	TestTwoHeadModeset();
	TestOneHead();
	TestModesetFailures();
	printf("test_disp: all tests passed\n");
	return 0;
}
