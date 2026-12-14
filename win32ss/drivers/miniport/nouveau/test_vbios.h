/* SPDX-License-Identifier: GPL-2.0-or-later
 * Synthetic Fermi VBIOS for the host tests. The layout follows what Linux
 * nouveau parses (BIT 'I', 'i', 'C', 'U'; DCB 4.0 with CCB, GPIO and
 * connector tables). No NVIDIA image content is used.
 */
#pragma once
#include "test_nvsim.h"

typedef struct {
	u8 *R;
	u32 Top;
	/* Offsets of interesting structures, filled by RomBuild. */
	u32 Bit, InitTables, ScriptTable, Condition, Dcb, Ccb, Gpio, Conn;
	u32 Pll, Disp, Outp[4];
	u32 Script[4];
	u32 OutpScript[4][2];
} ROM;

static u32
RomAlloc(ROM *Rom, u32 Size)
{
	u32 At = Rom->Top;
	Rom->Top += (Size + 15) & ~15u;
	assert(Rom->Top < 0x10000);
	return At;
}

static void P8(ROM *Rom, u32 At, u8 V) { Rom->R[At] = V; }
static void P16(ROM *Rom, u32 At, u16 V) { P8(Rom, At, V); P8(Rom, At + 1, V >> 8); }
static void P32(ROM *Rom, u32 At, u32 V) { P16(Rom, At, V); P16(Rom, At + 2, V >> 16); }

/* Copy a script into the image. */
static u32
RomScript(ROM *Rom, const u8 *Code, u32 Size)
{
	u32 At = RomAlloc(Rom, Size);
	memcpy(&Rom->R[At], Code, Size);
	return At;
}

/* A DCB output: TMDS (2) or ANALOG (0) on output resource bit Or. */
static u32
DcbConn(u8 Type, u8 I2c, u8 Heads, u8 Conn, u8 Or)
{
	return Type | I2c << 4 | Heads << 8 | Conn << 12 | (u32)Conn << 16 | (u32)Or << 24;
}

/*
 * Image layout: one x86 (type 0) image of 64 KiB, optionally followed by an
 * EFI (type 3) image header so tests can model a GOP-capable ROM.
 */
static void
RomBuild(ROM *Rom, u8 *Image, int WithEfi)
{
	u32 i, Entries;

	memset(Rom, 0, sizeof(*Rom));
	memset(Image, 0, 0x20000);
	Rom->R = Image;
	Rom->Top = 0x100;

	/* PCI expansion ROM header and PCIR. */
	P16(Rom, 0, 0xaa55);
	P8(Rom, 2, 0x80);
	P16(Rom, 0x18, 0x40);
	memcpy(&Image[0x40], "PCIR", 4);
	P16(Rom, 0x44, 0x10de);
	P16(Rom, 0x46, 0x1200);
	P16(Rom, 0x4a, 0x18);
	P8(Rom, 0x4c, 0x00);
	P8(Rom, 0x4f, 0x03);
	P16(Rom, 0x50, 0x10000 / 512);
	P8(Rom, 0x54, 0x00);
	P8(Rom, 0x55, WithEfi ? 0x00 : 0x80);
	if (WithEfi) {
		P16(Rom, 0x10000, 0xaa55);
		P16(Rom, 0x10018, 0x40);
		memcpy(&Image[0x10040], "PCIR", 4);
		P16(Rom, 0x10044, 0x10de);
		P16(Rom, 0x10046, 0x1200);
		P16(Rom, 0x1004a, 0x18);
		P16(Rom, 0x10050, 0x8000 / 512);
		P8(Rom, 0x10054, 0x03);
		P8(Rom, 0x10055, 0x80);
	}

	/* BIT header and entries: 'I' init, 'i' version, 'C' clocks, 'U' disp. */
	Entries = 4;
	Rom->Bit = RomAlloc(Rom, 12 + Entries * 6);
	P16(Rom, Rom->Bit, 0xb8ff);
	memcpy(&Image[Rom->Bit + 2], "BIT", 4);
	P16(Rom, Rom->Bit + 6, 0x0100);
	P8(Rom, Rom->Bit + 8, 12);
	P8(Rom, Rom->Bit + 9, 6);
	P8(Rom, Rom->Bit + 10, Entries);

	Rom->InitTables = RomAlloc(Rom, 16);
	P8(Rom, Rom->Bit + 12, 'I');
	P8(Rom, Rom->Bit + 13, 1);
	P16(Rom, Rom->Bit + 14, 16);
	P16(Rom, Rom->Bit + 16, Rom->InitTables);

	i = RomAlloc(Rom, 5);
	P8(Rom, i + 0, 0x01);
	P8(Rom, i + 1, 0x11);
	P8(Rom, i + 2, 0x24);
	P8(Rom, i + 3, 0x70);
	P8(Rom, i + 4, 0x01);
	P8(Rom, Rom->Bit + 18, 'i');
	P8(Rom, Rom->Bit + 19, 1);
	P16(Rom, Rom->Bit + 20, 5);
	P16(Rom, Rom->Bit + 22, i);

	/* PLL limits 0x40: VPLL0/1 at 0x614100/0x614900, 27 MHz reference. */
	Rom->Pll = RomAlloc(Rom, 4 + 2 * 11);
	P8(Rom, Rom->Pll + 0, 0x40);
	P8(Rom, Rom->Pll + 1, 4);
	P8(Rom, Rom->Pll + 2, 11);
	P8(Rom, Rom->Pll + 3, 2);
	{
		u32 Lim = RomAlloc(Rom, 14);
		P16(Rom, Lim + 0, 1000);  /* vco min MHz */
		P16(Rom, Lim + 2, 2000);  /* vco max */
		P16(Rom, Lim + 4, 13);    /* input min */
		P16(Rom, Lim + 6, 27);    /* input max */
		P8(Rom, Lim + 8, 1);      /* M */
		P8(Rom, Lim + 9, 2);
		P8(Rom, Lim + 10, 8);     /* N */
		P8(Rom, Lim + 11, 255);
		P8(Rom, Lim + 12, 1);     /* P */
		P8(Rom, Lim + 13, 63);
		for (i = 0; i < 2; i++) {
			u32 E = Rom->Pll + 4 + i * 11;
			P8(Rom, E + 0, 0x80 + i);
			P16(Rom, E + 1, Lim);
			P32(Rom, E + 3, 0x614100 + i * 0x800);
			P16(Rom, E + 9, 27);
		}
	}
	i = RomAlloc(Rom, 10);
	P16(Rom, i + 8, Rom->Pll);
	P8(Rom, Rom->Bit + 24, 'C');
	P8(Rom, Rom->Bit + 25, 1);
	P16(Rom, Rom->Bit + 26, 10);
	P16(Rom, Rom->Bit + 28, i);

	/* DCB 4.0: two TMDS outputs (DVI and HDMI style) plus a DAC. */
	Rom->Dcb = RomAlloc(Rom, 0x17 + 4 * 8);
	P16(Rom, 0x36, Rom->Dcb);
	P8(Rom, Rom->Dcb + 0, 0x40);
	P8(Rom, Rom->Dcb + 1, 0x17);
	P8(Rom, Rom->Dcb + 2, 4);
	P8(Rom, Rom->Dcb + 3, 8);
	P32(Rom, Rom->Dcb + 6, 0x4edcbdcb);
	P32(Rom, Rom->Dcb + 0x17 + 0, DcbConn(2, 0, 3, 0, 1));
	P32(Rom, Rom->Dcb + 0x17 + 4, 0x00000010);
	P32(Rom, Rom->Dcb + 0x17 + 8, DcbConn(0, 0, 3, 0, 1));
	P32(Rom, Rom->Dcb + 0x17 + 12, 0);
	P32(Rom, Rom->Dcb + 0x17 + 16, DcbConn(2, 1, 3, 1, 2));
	P32(Rom, Rom->Dcb + 0x17 + 20, 0x00000010);
	P32(Rom, Rom->Dcb + 0x17 + 24, DcbConn(2, 2, 3, 2, 4));
	P32(Rom, Rom->Dcb + 0x17 + 28, 0x00000010);

	/* CCB 4.0: three bit-banged DDC ports on drive 0, 1 and 2. */
	Rom->Ccb = RomAlloc(Rom, 5 + 3 * 4);
	P16(Rom, Rom->Dcb + 4, Rom->Ccb);
	P8(Rom, Rom->Ccb + 0, 0x40);
	P8(Rom, Rom->Ccb + 1, 5);
	P8(Rom, Rom->Ccb + 2, 3);
	P8(Rom, Rom->Ccb + 3, 4);
	P8(Rom, Rom->Ccb + 4, 0x10);
	for (i = 0; i < 3; i++) {
		P8(Rom, Rom->Ccb + 5 + i * 4 + 0, i);
		P8(Rom, Rom->Ccb + 5 + i * 4 + 1, 0);
		P8(Rom, Rom->Ccb + 5 + i * 4 + 3, DCB_I2C_NVIO_BIT);
	}

	/* GPIO 4.1: line 9 is a power-switch style output, default state 1. */
	Rom->Gpio = RomAlloc(Rom, 4 + 2 * 5);
	P16(Rom, Rom->Dcb + 0x0a, Rom->Gpio);
	P8(Rom, Rom->Gpio + 0, 0x41);
	P8(Rom, Rom->Gpio + 1, 4);
	P8(Rom, Rom->Gpio + 2, 2);
	P8(Rom, Rom->Gpio + 3, 5);
	/* line 9, func 0x01, default 1; log[0] = 0 (low), log[1] = 1 (high) */
	P32(Rom, Rom->Gpio + 4, 0x09 | 0x01 << 8 | 0x01000000);
	P8(Rom, Rom->Gpio + 8, 0x01 << 6);
	P32(Rom, Rom->Gpio + 9, 0x0000ff00);

	/* Connector table 4.0: DVI-I, DVI-I, HDMI. */
	Rom->Conn = RomAlloc(Rom, 5 + 3 * 4);
	P16(Rom, Rom->Dcb + 0x14, Rom->Conn);
	P8(Rom, Rom->Conn + 0, 0x40);
	P8(Rom, Rom->Conn + 1, 5);
	P8(Rom, Rom->Conn + 2, 3);
	P8(Rom, Rom->Conn + 3, 4);
	P8(Rom, Rom->Conn + 5, 0x30);
	P8(Rom, Rom->Conn + 9, 0x30);
	P8(Rom, Rom->Conn + 13, 0x61);
}

/* Point the BIT 'I' tables at a script list (0-terminated) and condition table. */
static void
RomSetScripts(ROM *Rom, const u32 *Scripts, u32 Count, u32 Unknown)
{
	u32 i;
	Rom->ScriptTable = RomAlloc(Rom, (Count + 1) * 2);
	for (i = 0; i < Count; i++)
		P16(Rom, Rom->ScriptTable + i * 2, Scripts[i]);
	P16(Rom, Rom->InitTables + 0, Rom->ScriptTable);
	P16(Rom, Rom->InitTables + 14, Unknown);
}

static void
RomSetConditions(ROM *Rom, const u32 (*Cond)[3], u32 Count)
{
	u32 i;
	Rom->Condition = RomAlloc(Rom, Count * 12);
	for (i = 0; i < Count; i++) {
		P32(Rom, Rom->Condition + i * 12 + 0, Cond[i][0]);
		P32(Rom, Rom->Condition + i * 12 + 4, Cond[i][1]);
		P32(Rom, Rom->Condition + i * 12 + 8, Cond[i][2]);
	}
	P16(Rom, Rom->InitTables + 6, Rom->Condition);
}

/* BIT 'U' display table 0x20 with one output entry per DCB output type. */
/* Ied[i] = { OnInt2, OnInt3 } scripts: one IEDT RS entry for any protocol
 * (flags Flags[i]) whose clock comparison tables match every frequency. */
static void
RomSetDispIed(ROM *Rom, const u32 (*Outp)[2], const u32 (*Scripts)[3], u32 Count,
	      const u32 (*Ied)[2], const u8 *Flags)
{
	u32 i, U = RomAlloc(Rom, 2);

	Rom->Disp = RomAlloc(Rom, 5 + Count * 2);
	P8(Rom, Rom->Disp + 0, 0x20);
	P8(Rom, Rom->Disp + 1, 5);
	P8(Rom, Rom->Disp + 2, 2);
	P8(Rom, Rom->Disp + 3, Count);
	P8(Rom, Rom->Disp + 4, 0x0c);
	for (i = 0; i < Count; i++) {
		u32 E = RomAlloc(Rom, 0x0c + (Ied ? 6 : 0));
		Rom->Outp[i] = E;
		P16(Rom, E + 0x00, Outp[i][0]);
		P16(Rom, E + 0x02, Outp[i][1]);
		P8(Rom, E + 0x04, 0);
		P8(Rom, E + 0x05, Ied ? 1 : 0);
		P16(Rom, E + 0x06, Scripts[i][0]);
		P16(Rom, E + 0x08, Scripts[i][1]);
		P16(Rom, E + 0x0a, Scripts[i][2]);
		if (Ied) {
			u32 j, Cmp[2];
			for (j = 0; j < 2; j++) {
				/* {min 10 kHz, script}, then a zero terminator */
				Cmp[j] = RomAlloc(Rom, 8);
				P16(Rom, Cmp[j] + 0, 0);
				P16(Rom, Cmp[j] + 2, Ied[i][j]);
			}
			P8(Rom, E + 0x0c, 0xff);
			P8(Rom, E + 0x0d, Flags ? Flags[i] : 0);
			P8(Rom, E + 0x0e, 0);
			P16(Rom, E + 0x0e, Cmp[0]);
			P16(Rom, E + 0x10, Cmp[1]);
		}
		P16(Rom, Rom->Disp + 5 + i * 2, E);
	}
	P16(Rom, U, Rom->Disp);
	P8(Rom, Rom->Bit + 30, 'U');
	P8(Rom, Rom->Bit + 31, 1);
	P16(Rom, Rom->Bit + 32, 2);
	P16(Rom, Rom->Bit + 34, U);
}

static void
RomSetDisp(ROM *Rom, const u32 (*Outp)[2], const u32 (*Scripts)[3], u32 Count)
{
	RomSetDispIed(Rom, Outp, Scripts, Count, NULL, NULL);
}

/* Fix the image checksum so byte sum of the 64 KiB image is zero. */
static void
RomChecksum(ROM *Rom)
{
	u8 Sum = 0;
	u32 i;
	Rom->R[0xffff] = 0;
	for (i = 0; i < 0x10000; i++)
		Sum += Rom->R[i];
	Rom->R[0xffff] = (u8)-Sum;
}
