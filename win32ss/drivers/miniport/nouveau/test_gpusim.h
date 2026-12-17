/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host model of the GF114 engines the self-test drives, on top of the
 * register/VRAM model in test_nvsim.h:
 *
 * - PMC enables: engine registers written while the unit is disabled are
 *   violations; disabling a unit resets it.
 * - The GPU MMU: page directory and 4 KiB page tables in VRAM, the
 *   0x100cb8/0x100cbc invalidate and the 0x070000 host flush. Using a VM
 *   whose tables changed since its last invalidate, or VRAM the CPU wrote
 *   after the last flush, is a violation (it would read stale data).
 * - FECS/GPCCS: IMEM/DMEM upload ports, the register lists the driver
 *   appends to DMEM (decoded and compared with nouveau's tables), boot, the
 *   0x409500/0x409504 command queue, and the context unload the golden
 *   image generation triggers. The image is a signature of the PGRAPH
 *   register state at unload; a channel's context must carry it.
 * - PFIFO: channel bind/enable, runlist, USERD PUT through BAR1, GPFIFO and
 *   push buffer fetch through the channel's VM, host methods (SET_OBJECT,
 *   semaphore release), and per class M2MF copies/pushes and the 3D
 *   CLEAR_BUFFERS of a linear colour target.
 * - Faults: MMU faults (unit, address, reason in 0x2800+), PBDMA empty
 *   subchannel, a context load the driver did not set up, and injected
 *   ones: a hung PGRAPH, a dead FECS, a zapped PTE.
 *
 * It models the documented behaviour as Linux nouveau and envytools
 * describe it; it shares no code with gpu_gf100.c.
 */
#pragma once
#include "test_nvsim.h"

#define GM_GR_CLASSES { 0x9039, 0x902d, 0x9097, 0x90c0 }

typedef struct {
	SIM *S;
	/* configuration */
	u32 Gpcs, Tpcs, Rops, Pbdmas, CtxSize;
	/* injected faults */
	int HangGr;      /* PGRAPH stops at its first method and never idles */
	int FecsDead;    /* the HUB fuc never reports ready */
	u64 ZapVa;       /* PTE of this VA cleared before the first clear */
	/* VRAM write tracking: sequence of the last CPU store per page */
	u32 Seq;
	u32 *PageSeq;
	u32 FlushSeq;
	struct { u64 Pd; u32 Seq; } Tlb[32];
	/* falcons: 0 FECS, 1 GPCCS (broadcast) */
	u32 Imem[2][0x4000], Dmem[2][0x800];
	u32 ImemPtr[2], DmemPtr[2], ImemCtl[2], DmemCtl[2], ImemHigh[2];
	int Booted;
	/* PGRAPH state signature */
	u32 GrHash, GrWrites, Icmds, Mthds;
	u32 GoldenHash;
	int GoldenSaved;
	u64 GoldenVram;
	/* PFIFO */
	u32 Run[128], RunCount;
	struct {
		u32 Subc[8];
		int CtxChecked, CtxOk, Stalled;
		u32 SemA, SemB, SemC;
	} Ch[128];
	u32 M2mf[0x400 / 4 * 4];
	u32 Thr[0x4000 / 4];
	u32 PushWords, PushOut;
	u64 PushDst;
	int Hung;
	/* results */
	u32 Fetches, Methods, Releases, Copies, Clears, Faults, Flushes, Invalidates;
	u32 Violations;
	char Why[512];
	u32 DispWrites; /* writes to display registers */
	u64 ClearNs;    /* model time of the last CLEAR_BUFFERS */
} GPU_MODEL;

static GPU_MODEL Gm;

static void
GmViolation(const char *Fmt, ...)
{
	va_list Ap;
	if (!Gm.Violations++) {
		va_start(Ap, Fmt);
		vsnprintf(Gm.Why, sizeof(Gm.Why), Fmt, Ap);
		va_end(Ap);
	}
}

static u32
GmRd(u64 A)
{
	u32 V;
	assert(A + 4 <= SIM_VRAM);
	memcpy(&V, &Gm.S->Vram[A], 4);
	return V;
}

static void
GmWr(u64 A, u32 V)
{
	assert(A + 4 <= SIM_VRAM);
	memcpy(&Gm.S->Vram[A], &V, 4);
}

/* Data the GPU reads must have been flushed (0x070000) after the CPU wrote it. */
static void
GmCheckFlushed(u64 A, const char *What)
{
	if (Gm.PageSeq[A >> 12] > Gm.FlushSeq)
		GmViolation("GPU read %s at %llx written after the last host flush", What,
			    (unsigned long long)A);
}

/******************************************************************************
 * MMU
 *****************************************************************************/

enum { GM_OK, GM_PDE, GM_PTE, GM_LIMIT };

/* Walk a channel VM. The page tables must not have changed since the last
 * invalidate of this page directory. */
static int
GmTranslate(u64 Inst, u64 Va, u64 *Out, int *Priv)
{
	u64 Pd = ((u64)GmRd(Inst + 0x204) << 32 | GmRd(Inst + 0x200));
	u64 Limit = (u64)GmRd(Inst + 0x20c) << 32 | GmRd(Inst + 0x208);
	u64 Pt, Pte;
	u32 Hi, i, Seen = 0;

	if (Pd & 0xff)
		GmViolation("page directory %llx not in VRAM / misaligned", (unsigned long long)Pd);
	if (Va > Limit)
		return GM_LIMIT;
	for (i = 0; i < 32; i++) {
		if (Gm.Tlb[i].Pd == Pd || Gm.Tlb[i].Pd == ~0ull) {
			Seen = Gm.Tlb[i].Seq;
			break;
		}
	}
	if (i == 32)
		GmViolation("VM %llx used without any invalidate", (unsigned long long)Pd);
	if (Gm.PageSeq[(Pd + (Va >> 27) * 8) >> 12] > Seen)
		GmViolation("PDE for %llx changed after the last invalidate", (unsigned long long)Va);
	Hi = GmRd(Pd + (Va >> 27) * 8 + 4);
	if ((Hi & 3) != 1)
		return GM_PDE;
	Pt = (u64)(Hi & ~0xfu) << 8;
	Pte = Pt + ((Va >> 12) & 0x7fff) * 8;
	if (Gm.PageSeq[Pte >> 12] > Seen)
		GmViolation("PTE for %llx changed after the last invalidate", (unsigned long long)Va);
	if (!(GmRd(Pte) & 1) || (GmRd(Pte + 4) & 0x0e))
		return GM_PTE;
	*Out = ((u64)(GmRd(Pte) >> 4) << 12) + (Va & 0xfff);
	if (Priv)
		*Priv = (GmRd(Pte) >> 1) & 1;
	return GM_OK;
}

/* gf100_fifo_intr_mmu_fault_unit() reads exactly these. */
static void
GmMmuFault(u32 Unit, u64 Inst, u64 Va, int Reason, int Write, int Hub, u32 Client)
{
	Gm.Faults++;
	REG(Gm.S, 0x002800 + Unit * 0x10) = (u32)(Inst >> 12);
	REG(Gm.S, 0x002804 + Unit * 0x10) = (u32)Va;
	REG(Gm.S, 0x002808 + Unit * 0x10) = (u32)(Va >> 32);
	REG(Gm.S, 0x00280c + Unit * 0x10) = (u32)Reason | Write << 7 | Hub << 6 | Client << 8;
	REG(Gm.S, 0x00259c) |= 1u << Unit;
	REG(Gm.S, 0x002100) |= 0x10000000;
}

static int
GmXlat(u32 Chid, u64 Inst, u64 Va, u64 *Out, u32 Unit, int Write, u32 Client)
{
	static const int Reason[] = { 0, 0x00 /* PT_NOT_PRESENT */, 0x02 /* PAGE_NOT_PRESENT */,
				      0x03 /* VM_LIMIT_EXCEEDED */ };
	int R = GmTranslate(Inst, Va, Out, NULL);
	if (R == GM_OK)
		return 1;
	GmMmuFault(Unit, Inst, Va, Reason[R], Write, Unit != 0, Client);
	Gm.Ch[Chid].Stalled = 1;
	return 0;
}

/******************************************************************************
 * Falcons and PGRAPH context switching
 *****************************************************************************/

static void
GmGrHash(u32 A, u32 D)
{
	Gm.GrHash = (Gm.GrHash ^ A) * 0x01000193u;
	Gm.GrHash = (Gm.GrHash ^ D) * 0x01000193u;
	Gm.GrWrites++;
}

typedef struct { u32 N; u32 A[4096]; } GM_SET;

static void
GmSetAdd(GM_SET *S, u32 A)
{
	u32 i;
	for (i = 0; i < S->N; i++)
		if (S->A[i] == A)
			return;
	assert(S->N < 4096);
	S->A[S->N++] = A;
}

static int
GmSetEq(const GM_SET *X, const GM_SET *Y)
{
	u32 i, j;
	if (X->N != Y->N)
		return 0;
	for (i = 0; i < X->N; i++) {
		for (j = 0; j < Y->N && Y->A[j] != X->A[i]; j++)
			;
		if (j == Y->N)
			return 0;
	}
	return 1;
}

/* Registers a fuc mmio list in DMEM names: entries (count - 1) << 26 | addr. */
static void
GmListRegs(int F, u32 Head, u32 Tail, GM_SET *Out)
{
	u32 p;
	if (Head > Tail || Tail > sizeof(Gm.Dmem[F])) {
		GmViolation("falcon %d mmio list %x..%x out of DMEM", F, Head, Tail);
		return;
	}
	for (p = Head; p < Tail; p += 4) {
		u32 E = Gm.Dmem[F][p / 4], n;
		for (n = 0; n <= E >> 26; n++)
			GmSetAdd(Out, (E & 0x03ffffff) + n * 4);
	}
}

static void
GmTableRegs(const struct gf100_gr_pack *P, u32 Base, GM_SET *Out)
{
	const struct gf100_gr_pack *pack;
	const struct gf100_gr_init *init;
	for (pack = P; pack && pack->init; pack++)
		for (init = pack->init; init->count; init++) {
			u32 k;
			for (k = 0; k < init->count; k++)
				GmSetAdd(Out, init->addr + k * init->pitch - Base);
		}
}

static void
GmFecsBoot(void)
{
	static GM_SET Want, Got;
	u32 i, n;

	/* The code images, word for word, padded with zero to 64 words. */
	n = sizeof(gf100_grhub_code) / 4;
	for (i = 0; i < n; i++)
		if (Gm.Imem[0][i] != gf100_grhub_code[i])
			return GmViolation("FECS IMEM word %u %08x", i, Gm.Imem[0][i]);
	if (Gm.ImemHigh[0] != ((n + 63) & ~63u) * 4)
		return GmViolation("FECS IMEM upload ends at %x", Gm.ImemHigh[0]);
	n = sizeof(gf100_grgpc_code) / 4;
	for (i = 0; i < n; i++)
		if (Gm.Imem[1][i] != gf100_grgpc_code[i])
			return GmViolation("GPCCS IMEM word %u %08x", i, Gm.Imem[1][i]);
	/* Data images, apart from the list tails the driver moves. */
	for (i = 2; i < sizeof(gf100_grhub_data) / 4; i++)
		if (Gm.Dmem[0][i] != gf100_grhub_data[i] && i < Gm.Dmem[0][0] / 4)
			return GmViolation("FECS DMEM word %u %08x", i, Gm.Dmem[0][i]);
	for (i = 4; i < sizeof(gf100_grgpc_data) / 4; i++)
		if (Gm.Dmem[1][i] != gf100_grgpc_data[i])
			return GmViolation("GPCCS DMEM word %u %08x", i, Gm.Dmem[1][i]);

	/* The context register lists, against nouveau's tables. */
	memset(&Want, 0, sizeof(Want));
	memset(&Got, 0, sizeof(Got));
	GmSetAdd(&Want, 0x17e91c);
	GmSetAdd(&Want, 0x17e920);
	GmTableRegs(gf100_grctx_pack_hub, 0, &Want);
	GmListRegs(0, Gm.Dmem[0][0], Gm.Dmem[0][1], &Got);
	if (!GmSetEq(&Want, &Got))
		return GmViolation("FECS list: %u registers, tables have %u", Got.N, Want.N);
	memset(&Want, 0, sizeof(Want));
	memset(&Got, 0, sizeof(Got));
	GmTableRegs(gf100_grctx_pack_gpc_0, 0x418000, &Want);
	GmTableRegs(gf100_grctx_pack_gpc_1, 0x418000, &Want);
	GmListRegs(1, Gm.Dmem[1][0], Gm.Dmem[1][1], &Got);
	if (!GmSetEq(&Want, &Got))
		return GmViolation("GPCCS GPC list: %u registers, tables have %u", Got.N, Want.N);
	memset(&Want, 0, sizeof(Want));
	memset(&Got, 0, sizeof(Got));
	GmTableRegs(gf104_grctx_pack_tpc, 0x419800, &Want);
	GmListRegs(1, Gm.Dmem[1][1], Gm.Dmem[1][2], &Got);
	if (!GmSetEq(&Want, &Got))
		return GmViolation("GPCCS TPC list: %u registers, tables have %u", Got.N, Want.N);

	if (Gm.FecsDead)
		return;
	Gm.Booted = 1;
	REG(Gm.S, 0x409804) = Gm.CtxSize;
	REG(Gm.S, 0x409800) |= 0x80000000;
}

/* The fuc's chsw_prev_no_next: save the current context, CHAN_ADDR = NEXT. */
static void
GmCtxUnload(void)
{
	u32 Cur = REG(Gm.S, 0x409b00);
	u64 Inst = (u64)(Cur & 0x0fffffff) << 12, Va, Ctx;
	u32 i;

	if (!(Cur & 0x80000000) || (REG(Gm.S, 0x409b04) & 0x80000000))
		return GmViolation("context unload with CHAN_ADDR %08x NEXT %08x", Cur,
				   REG(Gm.S, 0x409b04));
	Va = (u64)GmRd(Inst + 0x214) << 32 | GmRd(Inst + 0x210);
	if (!(Va & 4))
		return GmViolation("unload: no context pointer at inst+0x210");
	if (GmTranslate(Inst, Va & ~0xfffull, &Ctx, NULL) != GM_OK ||
	    GmTranslate(Inst, (Va & ~0xfffull) + Gm.CtxSize - 4, &Ctx, NULL) != GM_OK)
		return GmViolation("unload: context %llx not mapped", (unsigned long long)Va);
	if (!Gm.Icmds || !Gm.Mthds)
		return GmViolation("golden context without icmd (%u) / method (%u) init",
				   Gm.Icmds, Gm.Mthds);
	GmTranslate(Inst, Va & ~0xfffull, &Ctx, NULL);
	Gm.GoldenHash = Gm.GrHash;
	Gm.GoldenSaved = 1;
	Gm.GoldenVram = Ctx;
	/* Header words 0/1 are the fuc's mmio list count/address. */
	GmWr(Ctx + 0, 0);
	GmWr(Ctx + 4, 0);
	for (i = 8; i < Gm.CtxSize; i += 4) {
		u64 A;
		assert(GmTranslate(Inst, (Va & ~0xfffull) + i, &A, NULL) == GM_OK);
		GmWr(A, Gm.GoldenHash ^ (i * 0x9e3779b9u));
	}
	REG(Gm.S, 0x409b00) = REG(Gm.S, 0x409b04);
}

/* First PGRAPH use of a channel: what the fuc would load. */
static int
GmCtxLoad(u32 Chid, u64 Inst)
{
	u64 Va = (u64)GmRd(Inst + 0x214) << 32 | GmRd(Inst + 0x210), Ctx, Mmio, A;
	u32 i, Pairs, Need = 0;
	int Priv;

	if (Gm.Ch[Chid].CtxChecked)
		return Gm.Ch[Chid].CtxOk;
	Gm.Ch[Chid].CtxChecked = 1;
	if (!Gm.Booted || !Gm.GoldenSaved)
		return GmViolation("channel %u uses PGRAPH without fuc/golden context", Chid), 0;
	if (!(Va & 4) || GmTranslate(Inst, Va & ~0xfffull, &Ctx, NULL) != GM_OK)
		return GmViolation("channel %u: no context at inst+0x210 (%llx)", Chid,
				   (unsigned long long)Va), 0;
	Va &= ~0xfffull;
	for (i = 8; i < Gm.CtxSize; i += 4) {
		GmTranslate(Inst, Va + i, &A, NULL);
		GmCheckFlushed(A, "context image");
		if (GmRd(A) != (Gm.GoldenHash ^ (i * 0x9e3779b9u)))
			return GmViolation("channel %u context word %x is not the golden image", Chid, i), 0;
	}
	if (Ctx == Gm.GoldenVram)
		return GmViolation("channel %u runs on the golden image itself", Chid), 0;
	/* The mmio list: what the fuc writes into PGRAPH on first load. */
	Pairs = GmRd(Ctx + 0);
	if (!Pairs || GmTranslate(Inst, (u64)GmRd(Ctx + 4) << 8, &Mmio, &Priv) != GM_OK || !Priv)
		return GmViolation("channel %u: mmio list %u pairs at %x (priv %d)", Chid, Pairs,
				   GmRd(Ctx + 4), Priv), 0;
	for (i = 0; i < Pairs; i++) {
		u32 Reg = GmRd(Mmio + i * 8), Val = GmRd(Mmio + i * 8 + 4);
		u64 Buf;
		GmCheckFlushed(Mmio + i * 8, "mmio list");
		/* Buffer pointers must name GPU VAs mapped in this channel. */
		if (Reg == 0x408004 || Reg == 0x40800c || Reg == 0x418808 || Reg == 0x419004) {
			if (GmTranslate(Inst, (u64)Val << 8, &Buf, &Priv) != GM_OK || !Priv)
				return GmViolation("channel %u: %06x -> %x unmapped or not priv", Chid,
						   Reg, Val), 0;
			Need |= Reg == 0x408004 ? 1 : Reg == 0x40800c ? 2 : 0;
		}
		if (Reg == 0x418810) {
			if (GmTranslate(Inst, (u64)(Val & 0x0fffffff) << 12, &Buf, NULL) != GM_OK)
				return GmViolation("channel %u: attrib cb %x unmapped", Chid, Val), 0;
			Need |= 4;
		}
	}
	if (Need != 7)
		return GmViolation("channel %u: mmio list lacks bundle/pagepool/attrib (%x)", Chid,
				   Need), 0;
	Gm.Ch[Chid].CtxOk = 1;
	return 1;
}

/******************************************************************************
 * PFIFO
 *****************************************************************************/

static u64
GmUserd(u32 Chid)
{
	u32 B = REG(Gm.S, 0x002254);
	u64 V;
	if (!(B & 0x10000000) || !SimBar1Translate(Gm.S, ((B & 0x0fffffff) << 12) + Chid * 0x1000, &V))
		return 0;
	return V;
}

static float
GmF(u32 V)
{
	float F;
	memcpy(&F, &V, 4);
	return F;
}

static u32
GmUnorm8(u32 V)
{
	float F = GmF(V);
	if (!(F > 0.0f))
		return 0;
	if (F >= 1.0f)
		return 255;
	return (u32)(F * 255.0f + 0.5f);
}

static void
GmClear(u32 Chid, u64 Inst, u32 Data)
{
	const u32 *T = Gm.Thr;
	u64 Rt = (u64)T[0x800 / 4] << 32 | T[0x804 / 4], A;
	u32 Pitch = T[0x808 / 4], H = T[0x80c / 4], Fmt = T[0x810 / 4], Tile = T[0x814 / 4];
	u32 Sx = T[0xff4 / 4] & 0xffff, Sw = T[0xff4 / 4] >> 16;
	u32 Sy = T[0xff8 / 4] & 0xffff, Sh = T[0xff8 / 4] >> 16;
	u32 Mask = T[0xf90 / 4] ? T[0x1a00 / 4] : 0, Px, x, y, Old, New;

	Gm.Clears++;
	Gm.ClearNs = Gm.S->Ns;
	if ((Data & 0x3c) != 0x3c || (Data >> 6 & 0xf) || T[0x121c / 4] != 1 || T[0x1538 / 4] ||
	    T[0x15d0 / 4] || !(Tile & 0x1000) || Fmt != 0xcf || T[0x1558 / 4] != 1) {
		GmViolation("clear %x with RT_CONTROL %x ZETA %x MS %x tile %x fmt %x cond %x", Data,
			    T[0x121c / 4], T[0x1538 / 4], T[0x15d0 / 4], Tile, Fmt, T[0x1558 / 4]);
		return;
	}
	Px = GmUnorm8(T[0xd8c / 4]) << 24 | GmUnorm8(T[0xd80 / 4]) << 16 |
	     GmUnorm8(T[0xd84 / 4]) << 8 | GmUnorm8(T[0xd88 / 4]);
	for (y = Sy; y < Sy + Sh && y < H; y++) {
		for (x = Sx; x < Sx + Sw && x * 4 < Pitch; x++) {
			if (T[0xe00 / 4] & 1) {
				u32 Ex = T[0xe04 / 4], Ey = T[0xe08 / 4];
				if (x < (Ex & 0xffff) || x >= Ex >> 16 || y < (Ey & 0xffff) || y >= Ey >> 16)
					continue;
			}
			if (!GmXlat(Chid, Inst, Rt + (u64)y * Pitch + x * 4, &A, 0, 1, 0x0f))
				return;
			Old = GmRd(A);
			New = Old;
			if (Mask & 0x0001) New = (New & ~0x00ff0000u) | (Px & 0x00ff0000u);
			if (Mask & 0x0010) New = (New & ~0x0000ff00u) | (Px & 0x0000ff00u);
			if (Mask & 0x0100) New = (New & ~0x000000ffu) | (Px & 0x000000ffu);
			if (Mask & 0x1000) New = (New & ~0xff000000u) | (Px & 0xff000000u);
			GmWr(A, New);
		}
	}
}

static int
GmM2mf(u32 Chid, u64 Inst, u32 Mthd, u32 Data)
{
	u32 *M = Gm.M2mf, Len, i;
	u64 In, Out, A, B;

	M[Mthd / 4] = Data;
	if (Mthd == 0x304) {
		if (!Gm.PushWords)
			return GmViolation("M2MF DATA without a push EXEC"), 0;
		if (!GmXlat(Chid, Inst, Gm.PushDst + Gm.PushOut * 4, &A, 0, 1, 0x0f))
			return 0;
		GmWr(A, Data);
		Gm.PushOut++;
		Gm.PushWords--;
		return 1;
	}
	if (Mthd != 0x300)
		return 1;
	Out = (u64)M[0x238 / 4] << 32 | M[0x23c / 4];
	In = (u64)M[0x30c / 4] << 32 | M[0x310 / 4];
	Len = M[0x31c / 4];
	if ((Data & 0x110) != 0x110 || M[0x320 / 4] != 1 || (Len & 3))
		return GmViolation("M2MF EXEC %x lines %u length %u", Data, M[0x320 / 4], Len), 0;
	if (Data & 1) {
		Gm.PushDst = Out;
		Gm.PushWords = Len / 4;
		Gm.PushOut = 0;
		return 1;
	}
	Gm.Copies++;
	for (i = 0; i < Len; i += 4) {
		if (!GmXlat(Chid, Inst, In + i, &A, 0, 0, 0x0f) ||
		    !GmXlat(Chid, Inst, Out + i, &B, 0, 1, 0x0f))
			return 0;
		GmWr(B, GmRd(A));
	}
	return 1;
}

static void
GmPbdmaError(u32 Chid, u32 Stat, u32 Subc, u32 Mthd, u32 Data)
{
	REG(Gm.S, 0x040108) |= Stat;
	REG(Gm.S, 0x0400c0) = Subc << 16 | Mthd;
	REG(Gm.S, 0x0400c4) = Data;
	REG(Gm.S, 0x040120) = Chid;
	REG(Gm.S, 0x0025a0) |= 1;
	REG(Gm.S, 0x002100) |= 0x20000000;
	Gm.Ch[Chid].Stalled = 1;
}

/* One method; 0 stalls the channel. */
static int
GmMethod(u32 Chid, u64 Inst, u32 Subc, u32 Mthd, u32 Data)
{
	static const u32 Classes[] = GM_GR_CLASSES;
	u32 Cls, i;
	u64 A;

	Gm.Methods++;
	if (Mthd == 0x0000) {
		for (i = 0; i < 4 && Classes[i] != Data; i++)
			;
		if (i == 4)
			return GmViolation("SET_OBJECT %x", Data), 0;
		if (!GmCtxLoad(Chid, Inst))
			return 0;
		if (Gm.HangGr) {
			Gm.Hung = 1;
			REG(Gm.S, 0x40060c) = 1;
			REG(Gm.S, 0x400700) = 1;
			REG(Gm.S, 0x002640) = 0x10000000 | Chid;
			return 0;
		}
		Gm.Ch[Chid].Subc[Subc] = Data;
		return 1;
	}
	if (Mthd < 0x100) {
		switch (Mthd) {
		case 0x10: Gm.Ch[Chid].SemA = Data; return 1;
		case 0x14: Gm.Ch[Chid].SemB = Data; return 1;
		case 0x18: Gm.Ch[Chid].SemC = Data; return 1;
		case 0x1c:
			if ((Data & 7) != 2 || (Data & 0x01100000))
				return GmViolation("SEMAPHORED %x: only 16-byte release with WFI", Data), 0;
			/* WFI: waits for every engine of the channel to idle. */
			if (Gm.Hung)
				return 0;
			A = (u64)(Gm.Ch[Chid].SemA & 0xff) << 32 | Gm.Ch[Chid].SemB;
			if ((A & 0xf) || !GmXlat(Chid, Inst, A, &A, 7, 1, 0x06))
				return 0;
			GmWr(A + 4, 0);
			GmWr(A + 8, (u32)Gm.S->Ns);
			GmWr(A + 12, (u32)(Gm.S->Ns >> 32));
			GmWr(A, Gm.Ch[Chid].SemC);
			Gm.Releases++;
			return 1;
		}
		return GmViolation("host method %x", Mthd), 0;
	}
	Cls = Gm.Ch[Chid].Subc[Subc];
	if (!Cls) {
		GmPbdmaError(Chid, 0x00800000, Subc, Mthd, Data); /* EMPTY_SUBC */
		return 0;
	}
	if (Gm.Hung)
		return 0;
	if (Cls == 0x9039)
		return GmM2mf(Chid, Inst, Mthd, Data);
	if (Cls == 0x9097) {
		if (Mthd >= sizeof(Gm.Thr))
			return GmViolation("3D method %x", Mthd), 0;
		Gm.Thr[Mthd / 4] = Data;
		if (Mthd == 0x19d0) {
			if (Gm.ZapVa) {
				u64 Pd = (u64)GmRd(Inst + 0x204) << 32 | GmRd(Inst + 0x200);
				u64 Pt = (u64)(GmRd(Pd + (Gm.ZapVa >> 27) * 8 + 4) & ~0xfu) << 8;
				GmWr(Pt + ((Gm.ZapVa >> 12) & 0x7fff) * 8, 0);
			}
			GmClear(Chid, Inst, Data);
			return !Gm.Ch[Chid].Stalled;
		}
		return 1;
	}
	return 1;
}

static void
GmRunChannel(u32 Chid)
{
	u32 Bind = REG(Gm.S, 0x003000 + Chid * 8), En = REG(Gm.S, 0x003004 + Chid * 8);
	u64 Inst = (u64)(Bind & 0x0fffffff) << 12, Userd, Gp, Push, A;
	u32 Get, Put, Nr, i, Listed = 0;

	if (!(REG(Gm.S, 0x000200) & 0x100) || !(REG(Gm.S, 0x002200) & 1) || !(Bind & 0x80000000) ||
	    !(En & 1) || Gm.Ch[Chid].Stalled)
		return;
	for (i = 0; i < Gm.RunCount; i++)
		Listed |= Gm.Run[i] == Chid;
	if (!Listed)
		return;
	GmCheckFlushed(Inst, "RAMFC");
	Userd = (u64)GmRd(Inst + 0x0c) << 32 | GmRd(Inst + 0x08);
	if (!Userd || Userd != GmUserd(Chid) || GmRd(Inst + 0x10) != 0xface)
		return GmViolation("RAMFC of channel %u: USERD %llx (BAR1 says %llx)", Chid,
				   (unsigned long long)Userd, (unsigned long long)GmUserd(Chid));
	Gp = (u64)(GmRd(Inst + 0x4c) & 0xff) << 32 | GmRd(Inst + 0x48);
	Nr = 1u << ((GmRd(Inst + 0x4c) >> 16) & 0x1f);
	Put = GmRd(Userd + 0x8c);
	Get = GmRd(Userd + 0x88);
	if (Put >= Nr || Get >= Nr)
		return GmViolation("GPFIFO GET %u PUT %u of %u", Get, Put, Nr);
	while (Get != Put && !Gm.Ch[Chid].Stalled) {
		u32 E0, E1, Words, w, Hdr = 0, Left = 0, Op = 0, Subc = 0, Mthd = 0;
		if (!GmXlat(Chid, Inst, Gp + Get * 8, &A, 7, 0, 0x06))
			return;
		GmCheckFlushed(A, "GPFIFO entry");
		E0 = GmRd(A);
		E1 = GmRd(A + 4);
		Push = (u64)(E1 & 0xff) << 32 | (E0 & ~3u);
		Words = E1 >> 10 & 0x1fffff;
		Gm.Fetches++;
		for (w = 0; w < Words; w++) {
			u32 D;
			if (!GmXlat(Chid, Inst, Push + w * 4, &A, 7, 0, 0x06))
				return;
			GmCheckFlushed(A, "push buffer");
			D = GmRd(A);
			if (!Left) {
				Hdr = D;
				Op = Hdr >> 29;
				Subc = Hdr >> 13 & 7;
				Mthd = (Hdr & 0xfff) << 2;
				Left = Hdr >> 16 & 0x1fff;
				if (Op == 4) { /* immediate */
					Left = 0;
					if (!GmMethod(Chid, Inst, Subc, Mthd, Hdr >> 16 & 0x1fff))
						return;
					continue;
				}
				if ((Op != 1 && Op != 3 && Op != 5) || !Left)
					return GmViolation("push header %08x", Hdr);
				continue;
			}
			if (!GmMethod(Chid, Inst, Subc, Mthd, D))
				return;
			if (Op == 1 || (Op == 5 && Mthd == ((Hdr & 0xfff) << 2)))
				Mthd += 4;
			Left--;
		}
		if (Left)
			return GmViolation("push packet runs past its GPFIFO entry");
		Get = (Get + 1) % Nr;
		GmWr(Userd + 0x88, Get);
	}
}

/******************************************************************************
 * Register hooks
 *****************************************************************************/

static int
GmFalcon(u32 A, u32 D)
{
	int F = A >= 0x41a000 ? 1 : 0;
	u32 R = A - (F ? 0x41a000 : 0x409000);

	switch (R) {
	case 0x180: Gm.ImemCtl[F] = D; Gm.ImemPtr[F] = D & 0xfffc; return 1;
	case 0x184:
		Gm.Imem[F][(Gm.ImemPtr[F] / 4) % 0x4000] = D;
		if (Gm.ImemCtl[F] & (1 << 24))
			Gm.ImemPtr[F] += 4;
		if (Gm.ImemPtr[F] > Gm.ImemHigh[F])
			Gm.ImemHigh[F] = Gm.ImemPtr[F];
		return 1;
	case 0x188: return 1;
	case 0x1c0: Gm.DmemCtl[F] = D; Gm.DmemPtr[F] = D & 0xfffc; return 1;
	case 0x1c4:
		Gm.Dmem[F][(Gm.DmemPtr[F] / 4) % 0x800] = D;
		if (Gm.DmemCtl[F] & (1 << 24))
			Gm.DmemPtr[F] += 4;
		return 1;
	}
	return 0;
}

static void
GmResetGr(void)
{
	Gm.Booted = 0;
	Gm.Hung = 0;
	memset(Gm.Imem, 0, sizeof(Gm.Imem));
	memset(Gm.Dmem, 0, sizeof(Gm.Dmem));
	memset(Gm.ImemHigh, 0, sizeof(Gm.ImemHigh));
	memset(Gm.Thr, 0, sizeof(Gm.Thr));
	memset(Gm.M2mf, 0, sizeof(Gm.M2mf));
	REG(Gm.S, 0x409800) = REG(Gm.S, 0x409804) = REG(Gm.S, 0x409b00) = 0;
	REG(Gm.S, 0x40060c) = REG(Gm.S, 0x400700) = REG(Gm.S, 0x400100) = 0;
}

static void
GmResetFifo(void)
{
	u32 i;
	for (i = 0x002000; i < 0x004000; i += 4)
		REG(Gm.S, i) = 0;
	for (i = 0x040000; i < 0x046000; i += 4)
		REG(Gm.S, i) = 0;
	memset(Gm.Ch, 0, sizeof(Gm.Ch));
	Gm.RunCount = 0;
	Gm.Hung = 0;
}

static int
GmWrite(SIM *S, u32 A, u32 D)
{
	u32 Pmc = REG(S, 0x000200);

	if (A >= 0x610000 && A < 0x700000)
		Gm.DispWrites++;
	if (((A >= 0x002000 && A < 0x004000) || (A >= 0x040000 && A < 0x060000)) && !(Pmc & 0x100))
		GmViolation("PFIFO write %06x = %08x while disabled", A, D);
	if (A >= 0x400000 && A < 0x600000) {
		if (!(Pmc & 0x1000))
			GmViolation("PGRAPH write %06x = %08x while disabled", A, D);
		GmGrHash(A, D);
	}
	switch (A) {
	/* Interrupt status: write 1 to clear. */
	case 0x002100: case 0x00259c: case 0x0025a0: case 0x040108: case 0x400100:
		REG(S, A) &= ~D;
		return 1;
	case 0x000200:
		if (Pmc & ~D & 0x100)
			GmResetFifo();
		if (Pmc & ~D & 0x1000)
			GmResetGr();
		if (D & 0x40000000 ? 0 : (Pmc & 0x40000000))
			GmViolation("PMC disabled the display");
		return 0;
	case 0x000204:
		REG(S, A) = D & ((1u << Gm.Pbdmas) - 1);
		return 1;
	case 0x070000:
		Gm.FlushSeq = Gm.Seq;
		Gm.Flushes++;
		REG(S, A) = 0;
		return 1;
	case 0x100cbc: {
		u64 Pd = (u64)(REG(S, 0x100cb8) >> 4) << 12;
		int i;
		Gm.Invalidates++;
		if (!(REG(S, 0x100c80) & 0x00ff0000))
			GmViolation("invalidate without a free slot");
		/* The MMU refetches from VRAM: page tables still in the host
		 * write path are not seen (nvkm_vmm_flush follows a flush). */
		if (Gm.Seq != Gm.FlushSeq)
			GmViolation("invalidate of %llx before the host flush", (unsigned long long)Pd);
		for (i = 0; i < 32 && Gm.Tlb[i].Pd && Gm.Tlb[i].Pd != Pd; i++)
			;
		assert(i < 32);
		Gm.Tlb[i].Pd = Pd;
		Gm.Tlb[i].Seq = Gm.FlushSeq;
		REG(S, 0x100c80) |= 0x00008000;
		return 0;
	}
	case 0x002274: {
		u32 Rl = REG(S, 0x002270), i;
		u64 Mem = (u64)(Rl & 0x0fffffff) << 12;
		if (Rl >> 28)
			GmViolation("runlist target %x", Rl >> 28);
		Gm.RunCount = D & 0xfff;
		for (i = 0; i < Gm.RunCount; i++) {
			GmCheckFlushed(Mem + i * 8, "runlist");
			Gm.Run[i] = GmRd(Mem + i * 8);
			if (GmRd(Mem + i * 8 + 4) != 4 || Gm.Run[i] >= 128)
				GmViolation("runlist entry %u: %08x %08x", i, Gm.Run[i], GmRd(Mem + i * 8 + 4));
		}
		REG(S, 0x00227c) &= ~0x00100000;
		REG(S, A) = D;
		return 1;
	}
	case 0x002634:
		/* Preempt completes unless PGRAPH is stuck on the channel. */
		REG(S, A) = D | (Gm.Hung && (REG(S, 0x002640) & 0x7f) == D ? 0x00100000 : 0);
		return 1;
	case 0x404170:
		REG(S, A) = D & ~0x10u;
		return 1;
	case 0x400200:
		Gm.Icmds++;
		return 0;
	case 0x404488:
		Gm.Mthds++;
		return 0;
	case 0x409100:
		if (D & 2)
			GmFecsBoot();
		return 1;
	case 0x409820: REG(S, 0x409800) |= D; return 1;
	case 0x409840: REG(S, 0x409800) &= ~D; return 1;
	case 0x409504:
		if (!Gm.Booted)
			return 1;
		if (D == 1) {
			REG(S, 0x409b00) = REG(S, 0x409500);
			REG(S, 0x409800) |= 0x80000000;
		} else if (D != 0x21) {
			GmViolation("FECS command %x", D);
		}
		return 1;
	case 0x409000:
		if (D & 0x100 && Gm.Booted)
			GmCtxUnload();
		return 1;
	}
	if ((A >= 0x409180 && A < 0x4091d0) || (A >= 0x41a180 && A < 0x41a1d0))
		return GmFalcon(A, D);
	return 0;
}

static u32
GmRead(SIM *S, u32 A, u32 V)
{
	if ((A == 0x4091c4 || A == 0x41a1c4)) {
		int F = A == 0x41a1c4;
		u32 R = Gm.Dmem[F][(Gm.DmemPtr[F] / 4) % 0x800];
		if (Gm.DmemCtl[F] & (1 << 25))
			Gm.DmemPtr[F] += 4;
		return R;
	}
	return V;
}

static void
GmBar1Write(SIM *S, u32 Off, u64 Vram, u32 D)
{
	u32 B = REG(S, 0x002254), Base = (B & 0x0fffffff) << 12;
	if (!(B & 0x10000000) || Off < Base || Off >= Base + 128 * 0x1000)
		return;
	if ((Off & 0xfff) == 0x8c)
		GmRunChannel((Off - Base) / 0x1000);
}

static void
GmVramWrite(SIM *S, u64 Vram)
{
	Gm.PageSeq[Vram >> 12] = ++Gm.Seq;
}

/* A GF114 as on the GTX 560 Ti: 2 GPCs x 4 TPCs, 4 ROPs, 3 PBDMAs. */
static void
GmAttach(SIM *S)
{
	u32 g;

	free(Gm.PageSeq);
	memset(&Gm, 0, sizeof(Gm));
	Gm.S = S;
	Gm.Gpcs = 2;
	Gm.Tpcs = 4;
	Gm.Rops = 4;
	Gm.Pbdmas = 3;
	Gm.CtxSize = 0x1c400;
	Gm.PageSeq = calloc(SIM_VRAM >> 12, sizeof(u32));
	assert(Gm.PageSeq);
	REG(S, 0x000200) = 0x40000000; /* display only, as devinit leaves it */
	REG(S, 0x100c80) = 0x00ff0000; /* 128 KiB big pages, free flush slots */
	REG(S, 0x409604) = Gm.Rops << 16 | Gm.Gpcs;
	for (g = 0; g < Gm.Gpcs; g++)
		REG(S, 0x500000 + g * 0x8000 + 0x2608) = Gm.Tpcs;
	REG(S, 0x022438) = 2; /* two FB partitions, one LTC each */
	REG(S, 0x17e8dc) = 2u << 28;
	REG(S, 0x100800) = 2;
	REG(S, 0x121c74) = 2;
	S->OnWrite = GmWrite;
	S->OnRead = GmRead;
	S->OnBar1Write = GmBar1Write;
	S->OnVramWrite = GmVramWrite;
}
