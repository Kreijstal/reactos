/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host-side GF114 model for the nouveau unit tests: a flat BAR0 register
 * file, the PROM window, the VGA CRTC ports, VRAM behind the PRAMIN window
 * and an EDID EEPROM on each DDC bus, simulated at the SCL/SDA level.
 */
#pragma once
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvkm/nvkm_host.c"

#define SIM_BAR0 0x01000000u
#ifndef SIM_VRAM
#define SIM_VRAM (64u << 20)
#endif
#define SIM_DDC_PORTS 10

static const u32 SimDdcReg[SIM_DDC_PORTS] = {
	0x00e138, 0x00e150, 0x00e168, 0x00e180, 0x00e254,
	0x00e274, 0x00e764, 0x00e780, 0x00e79c, 0x00e7b8,
};

typedef struct {
	/* EEPROM contents; Size 0 means nothing answers on this bus. */
	u8 Data[256];
	u32 Size;
	/* Master and slave drive levels, line = wired AND. */
	int MScl, MSda, SSda;
	int State, Bits, Rw;
	u8 Shift, Offset;
	u32 Reads, Naks;
} SIM_DDC;

enum { DDC_IDLE, DDC_ADDR, DDC_ACK_ADDR, DDC_WRITE, DDC_ACK_W, DDC_READ, DDC_ACK_R };

typedef struct SIM {
	u32 *Reg;
	u8 *Vram;
	u8 Rom[0x20000];
	u32 RomSize;
	u8 Cr[256];
	u8 CrIndex;
	u64 Ns;
	u32 Writes;
	u32 VramWrites;
	int Verbose;
	int PromReadWithShadow; /* PROM read while 0x088050 bit 0 was set */
	SIM_DDC Ddc[SIM_DDC_PORTS];
	/* Optional hooks for tests that model more hardware. */
	/* Returns nonzero when it consumed the write (no plain store). */
	int (*OnWrite)(struct SIM *, u32 addr, u32 data);
	u32 (*OnRead)(struct SIM *, u32 addr, u32 value);
	/* CPU stores through BAR1, after they reached VRAM. */
	void (*OnBar1Write)(struct SIM *, u32 offset, u64 vram, u32 data);
	/* CPU stores into VRAM through PRAMIN. */
	void (*OnVramWrite)(struct SIM *, u64 vram);
	u32 Bar1Faults;
	char Log[1 << 16];
	size_t LogLen;
} SIM;

static int
SimDdcIndex(u32 Addr)
{
	int i;
	for (i = 0; i < SIM_DDC_PORTS; i++)
		if (SimDdcReg[i] == Addr)
			return i;
	return -1;
}

static void
SimDdcLoad(SIM_DDC *D)
{
	D->Shift = D->Size ? D->Data[D->Offset % D->Size] : 0xff;
	D->SSda = (D->Shift >> 7) & 1;
}

static void
SimDdcWrite(SIM_DDC *D, u32 Value)
{
	int OldScl = D->MScl, OldSda = D->MSda && D->SSda;
	int Scl, Sda;

	D->MScl = Value & 1;
	D->MSda = (Value >> 1) & 1;
	Scl = D->MScl;
	Sda = D->MSda && D->SSda;

	if (OldScl && Scl) {
		if (OldSda && !Sda) {
			D->State = DDC_ADDR;
			D->Bits = 0;
			D->Shift = 0;
			D->SSda = 1;
		} else if (!OldSda && Sda) {
			D->State = DDC_IDLE;
			D->SSda = 1;
		}
		return;
	}
	if (!OldScl && Scl) {
		switch (D->State) {
		case DDC_ADDR:
		case DDC_WRITE:
			D->Shift = (u8)(D->Shift << 1 | Sda);
			D->Bits++;
			break;
		case DDC_READ:
			D->Bits++;
			break;
		case DDC_ACK_R:
			D->Rw = Sda; /* 1 = master NAK */
			break;
		}
		return;
	}
	if (OldScl && !Scl) {
		switch (D->State) {
		case DDC_ADDR:
			if (D->Bits == 8) {
				if ((D->Shift >> 1) == 0x50 && D->Size) {
					D->Rw = D->Shift & 1;
					D->SSda = 0;
					D->State = DDC_ACK_ADDR;
				} else {
					D->Naks++;
					D->State = DDC_IDLE;
				}
			}
			break;
		case DDC_ACK_ADDR:
			if (D->Rw) {
				SimDdcLoad(D);
				D->Bits = 0;
				D->State = DDC_READ;
			} else {
				D->SSda = 1;
				D->Bits = 0;
				D->State = DDC_WRITE;
			}
			break;
		case DDC_WRITE:
			if (D->Bits == 8) {
				D->Offset = D->Shift;
				D->SSda = 0;
				D->State = DDC_ACK_W;
			}
			break;
		case DDC_ACK_W:
			D->SSda = 1;
			D->Bits = 0;
			D->Shift = 0;
			D->State = DDC_WRITE;
			break;
		case DDC_READ:
			if (D->Bits < 8) {
				D->SSda = (D->Shift >> (7 - D->Bits)) & 1;
			} else {
				D->SSda = 1;
				D->Reads++;
				D->State = DDC_ACK_R;
			}
			break;
		case DDC_ACK_R:
			if (!D->Rw) {
				D->Offset++;
				SimDdcLoad(D);
				D->Bits = 0;
				D->State = DDC_READ;
			} else {
				D->SSda = 1;
				D->State = DDC_IDLE;
			}
			break;
		}
	}
}

static u32
SimRd32(void *Ctx, u32 Addr)
{
	SIM *S = Ctx;
	u32 V;
	int d;

	assert(Addr % 4 == 0 && Addr < SIM_BAR0);
	if (Addr >= 0x300000 && Addr < 0x300000 + sizeof(S->Rom)) {
		if (S->Reg[0x088050 / 4] & 1) {
			S->PromReadWithShadow = 1;
			return 0xffffffff;
		}
		memcpy(&V, &S->Rom[Addr - 0x300000], 4);
		return V;
	}
	if (Addr >= 0x700000 && Addr < 0x800000) {
		u64 Vaddr = ((u64)S->Reg[0x001700 / 4] << 16) + (Addr - 0x700000);
		assert(Vaddr + 4 <= SIM_VRAM);
		memcpy(&V, &S->Vram[Vaddr], 4);
		return V;
	}
	if ((d = SimDdcIndex(Addr)) >= 0) {
		SIM_DDC *D = &S->Ddc[d];
		return (S->Reg[Addr / 4] & ~3u) | D->MScl | (D->MSda && D->SSda) << 1;
	}
	V = S->Reg[Addr / 4];
	return S->OnRead ? S->OnRead(S, Addr, V) : V;
}

static void
SimWr32(void *Ctx, u32 Addr, u32 Data)
{
	SIM *S = Ctx;
	int d;

	assert(Addr % 4 == 0 && Addr < SIM_BAR0);
	assert(!(Addr >= 0x300000 && Addr < 0x400000));
	S->Writes++;
	if (S->Verbose)
		printf("W %06x = %08x\n", Addr, Data);
	if (Addr >= 0x700000 && Addr < 0x800000) {
		u64 Vaddr = ((u64)S->Reg[0x001700 / 4] << 16) + (Addr - 0x700000);
		assert(Vaddr + 4 <= SIM_VRAM);
		memcpy(&S->Vram[Vaddr], &Data, 4);
		S->VramWrites++;
		if (S->OnVramWrite)
			S->OnVramWrite(S, Vaddr);
		return;
	}
	if ((d = SimDdcIndex(Addr)) >= 0)
		SimDdcWrite(&S->Ddc[d], Data);
	if (S->OnWrite && S->OnWrite(S, Addr, Data))
		return;
	S->Reg[Addr / 4] = Data;
}

static u8
SimRd08(void *Ctx, u32 Addr)
{
	SIM *S = Ctx;
	if (Addr == 0x6013d5)
		return S->Cr[S->CrIndex];
	if (Addr == 0x6013d4)
		return S->CrIndex;
	return 0;
}

static void
SimWr08(void *Ctx, u32 Addr, u8 Data)
{
	SIM *S = Ctx;
	if (Addr == 0x6013d4)
		S->CrIndex = Data;
	else if (Addr == 0x6013d5)
		S->Cr[S->CrIndex] = Data;
}

static void
SimDelay(void *Ctx, u32 Usec)
{
	((SIM *)Ctx)->Ns += (u64)Usec * 1000 + 1;
}

static u64
SimNsec(void *Ctx)
{
	return ((SIM *)Ctx)->Ns += 10;
}

static void
SimLog(void *Ctx, int Level, const char *Fmt, ...)
{
	SIM *S = Ctx;
	va_list Ap;
	int n;

	if (Level > NV_DBG_INFO && !S->Verbose)
		return;
	va_start(Ap, Fmt);
	n = vsnprintf(S->Log + S->LogLen, sizeof(S->Log) - S->LogLen, Fmt, Ap);
	va_end(Ap);
	if (n > 0 && S->LogLen + n < sizeof(S->Log))
		S->LogLen += n;
	if (S->Verbose) {
		va_start(Ap, Fmt);
		vprintf(Fmt, Ap);
		va_end(Ap);
	}
}

/* BAR1 as the GPU translates it: 0x001704 names the instance block, whose
 * page directory (0x200) and limit (0x208) cover the aperture. 128 KiB big
 * pages, so each PDE spans 128 MiB; only small-page tables in VRAM. */
static int
SimBar1Translate(SIM *S, u32 Off, u64 *Vram)
{
	u32 Bind = S->Reg[0x001704 / 4], Lo, Hi;
	u64 Inst, Pd, Pt;

	if (!(Bind & 0x80000000) || (S->Reg[0x100c80 / 4] & 1))
		return 0;
	Inst = (u64)(Bind & 0x0fffffff) << 12;
	if (Inst + 0x1000 > SIM_VRAM)
		return 0;
	memcpy(&Lo, &S->Vram[Inst + 0x208], 4);
	if (Off > Lo)
		return 0;
	memcpy(&Lo, &S->Vram[Inst + 0x200], 4);
	memcpy(&Hi, &S->Vram[Inst + 0x204], 4);
	Pd = ((u64)Hi << 32 | Lo) & ~0xfffull;
	if (Pd + 0x10000 > SIM_VRAM)
		return 0;
	memcpy(&Hi, &S->Vram[Pd + (Off >> 27) * 8 + 4], 4);
	if ((Hi & 3) != 1)
		return 0;
	Pt = (u64)(Hi & ~0xfu) << 8;
	if (Pt + 0x40000 > SIM_VRAM)
		return 0;
	memcpy(&Lo, &S->Vram[Pt + ((Off >> 12) & 0x7fff) * 8], 4);
	memcpy(&Hi, &S->Vram[Pt + ((Off >> 12) & 0x7fff) * 8 + 4], 4);
	if (!(Lo & 1) || (Hi & 0x0e))
		return 0;
	*Vram = ((u64)(Lo >> 4) << 12 | (u64)(Hi & 0xff) << 40) + (Off & 0xfff);
	return *Vram + 4 <= SIM_VRAM;
}

static u32
SimBar1Rd32(void *Ctx, u32 Off)
{
	SIM *S = Ctx;
	u64 V;
	u32 D;
	assert(Off % 4 == 0);
	if (!SimBar1Translate(S, Off, &V)) {
		S->Bar1Faults++;
		return 0xffffffff;
	}
	memcpy(&D, &S->Vram[V], 4);
	return D;
}

static void
SimBar1Wr32(void *Ctx, u32 Off, u32 D)
{
	SIM *S = Ctx;
	u64 V;
	assert(Off % 4 == 0);
	if (!SimBar1Translate(S, Off, &V)) {
		S->Bar1Faults++;
		return;
	}
	memcpy(&S->Vram[V], &D, 4);
	if (S->OnVramWrite)
		S->OnVramWrite(S, V);
	if (S->OnBar1Write)
		S->OnBar1Write(S, Off, V, D);
}

static const struct nvkm_hw SimHw = {
	SimRd32, SimWr32, SimRd08, SimWr08, SimDelay, SimNsec, SimLog,
	SimBar1Rd32, SimBar1Wr32,
};

static SIM *
SimNew(void)
{
	SIM *S = calloc(1, sizeof(*S));
	assert(S);
	S->Reg = calloc(SIM_BAR0 / 4, 4);
	S->Vram = calloc(1, SIM_VRAM);
	assert(S->Reg && S->Vram);
	S->Reg[0] = 0x0ce000a1;           /* PMC_BOOT_0: GF114 */
	S->Reg[0x101000 / 4] = 0x00400040; /* strap: 25 MHz crystal */
	S->Reg[0x088050 / 4] = 1;          /* ROM shadow enabled, as at reset */
	for (int i = 0; i < SIM_DDC_PORTS; i++)
		S->Ddc[i].SSda = 1;            /* slaves release SDA when idle */
	return S;
}

static void
SimFree(SIM *S)
{
	free(S->Reg);
	free(S->Vram);
	free(S);
}

#define REG(S, A) ((S)->Reg[(A) / 4])
