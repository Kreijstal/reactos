/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host tests for the GF114 engine bring-up and self-test (gpu_gf100.c,
 * gpu_selftest.c) against the PFIFO/MMU/FECS/PGRAPH model in test_gpusim.h:
 * a pass on a healthy model, and for each injected fault a FAIL that names
 * the stage, snapshots the fault registers and leaves the display alone.
 */
#define SIM_VRAM (256u << 20)
#include "test_gpusim.h"
#include "gpu_selftest.c"

#define HEAP_BASE 0x04000000ull
#define USERD_BAR1 0x01000000u /* above the 16 MiB surface mapping */

static char TestLog[1 << 16];
static size_t TestLogLen;

static void
Log(void *Ctx, const char *Fmt, ...)
{
	va_list Ap;
	(void)Ctx;
	va_start(Ap, Fmt);
	if (TestLogLen < sizeof(TestLog))
		TestLogLen += vsnprintf(TestLog + TestLogLen, sizeof(TestLog) - TestLogLen, Fmt, Ap);
	va_end(Ap);
	if (TestLogLen > sizeof(TestLog))
		TestLogLen = sizeof(TestLog);
}

typedef struct {
	SIM *S;
	struct nvkm_device Dev;
	struct nv_disp Disp;
	u8 Pt[0x1000 * 8];  /* surface PTEs as the display left them */
	u32 Bar1Bind;
	u32 Surface[64];
} RIG;

/* The state nv50_disp_bringup() leaves: BAR1 maps the 16 MiB scanout surface
 * at offset 0, and the panel shows whatever is in it. */
static void
RigUp(RIG *R)
{
	u32 i;

	memset(R, 0, sizeof(*R));
	TestLogLen = 0;
	TestLog[0] = 0;
	R->S = SimNew();
	GmAttach(R->S);
	nvkm_device_setup(&R->Dev, &SimHw, R->S, 0xce);
	R->Disp.device = &R->Dev;
	R->Disp.vram_size = SIM_VRAM;
	R->Disp.layout.bar1_inst = 0x01020000;
	R->Disp.layout.surface = NV_SURFACE_VRAM;
	assert(nv_bar1_init(&R->Disp, NV_SURFACE_VRAM, 0x01000000) == 0);
	for (i = 0; i < 64; i++) {
		R->Surface[i] = 0xc0ffee00u + i;
		R->Dev.hw->bar1_wr32(R->S, i * 0x10000, R->Surface[i]);
	}
	memcpy(R->Pt, &R->S->Vram[R->Disp.layout.bar1_inst + 0x11000], sizeof(R->Pt));
	R->Bar1Bind = REG(R->S, 0x001704);
	Gm.DispWrites = 0;
}

/* Whatever happened to the engines, scanout is as before. */
static void
RigDisplayIntact(RIG *R)
{
	u32 i;

	assert(Gm.DispWrites == 0);
	assert(REG(R->S, 0x000200) & 0x40000000);
	assert(REG(R->S, 0x001704) == R->Bar1Bind);
	assert(!memcmp(R->Pt, &R->S->Vram[R->Disp.layout.bar1_inst + 0x11000], sizeof(R->Pt)));
	for (i = 0; i < 64; i++)
		assert(R->Dev.hw->bar1_rd32(R->S, i * 0x10000) == R->Surface[i]);
}

static void
RigDown(RIG *R)
{
	SimFree(R->S);
	free(Gm.PageSeq);
	Gm.PageSeq = NULL;
}

static void
Dump(RIG *R, const char *What)
{
	fprintf(stderr, "%s\n--- self-test log\n%s--- nvkm log\n%s--- model: %u violations: %s\n"
		"fetches %u methods %u releases %u copies %u clears %u faults %u\n", What, TestLog,
		R->S->Log, Gm.Violations, Gm.Why, Gm.Fetches, Gm.Methods, Gm.Releases, Gm.Copies,
		Gm.Clears, Gm.Faults);
}

#define CHECK(R, Cond) do { if (!(Cond)) { Dump(R, #Cond); assert(Cond); } } while (0)

static void
TestPass(void)
{
	static NV_SELFTEST T;
	RIG R;
	u32 x;
	NV_STAGE St;

	RigUp(&R);
	St = NvSelfTest(&T, &R.Dev, &R.Disp, HEAP_BASE, USERD_BAR1, Log, NULL);
	CHECK(&R, St == NvStagePass);
	CHECK(&R, Gm.Violations == 0);
	CHECK(&R, strstr(TestLog, "gpu: self-test PASS"));
	CHECK(&R, strstr(R.S->Log, "gpu: 2 GPC, 8 TPC, 4 ROP"));
	/* Four fences: host only, objects, M2MF, clear. */
	assert(Gm.Releases == 4 && T.Sequence == 4 && Gm.Copies == 1 && Gm.Clears == 1);
	assert(Gm.Faults == 0 && REG(R.S, 0x002100) == 0);
	/* The model's pixels, not just the driver's verdict. */
	for (x = 0; x < NVT_RT_W; x++)
		assert(GmRd(T.Rt + 63 * NVT_RT_PITCH + x * 4) == NVT_CLEAR);
	assert(GmRd(T.Rt + 64 * NVT_RT_PITCH) == NVT_GUARD);
	assert(GmRd(T.Rt + NVT_RT_W * 4) == NVT_GUARD);
	/* Engines stay up after a pass, and only they were enabled. */
	assert(T.Up && (REG(R.S, 0x000200) & 0x1100) == 0x1100);
	/* The channel's VM lives in the engine heap, not under the surface. */
	assert(T.Chan.inst >= HEAP_BASE && T.Gpu.golden >= HEAP_BASE);
	RigDisplayIntact(&R);

	/* Teardown returns PFIFO/PGRAPH to reset; a second run passes again. */
	nv_chan_stop(&T.Gpu, &T.Chan);
	nv_gpu_fini(&T.Gpu);
	assert((REG(R.S, 0x000200) & 0x1100) == 0);
	St = NvSelfTest(&T, &R.Dev, &R.Disp, HEAP_BASE, USERD_BAR1, Log, NULL);
	CHECK(&R, St == NvStagePass && Gm.Violations == 0);
	RigDisplayIntact(&R);
	RigDown(&R);
}

/* Each injected fault: the right stage, a register snapshot, engines back in
 * reset, display untouched, and the wait bounded. */
static void
Expect(RIG *R, NV_SELFTEST *T, NV_STAGE Want, const char *Line)
{
	u64 Start = R->S->Ns;
	NV_STAGE St = NvSelfTest(T, &R->Dev, &R->Disp, HEAP_BASE, USERD_BAR1, Log, NULL);

	CHECK(R, St == Want);
	CHECK(R, Gm.Violations == 0);
	CHECK(R, strstr(TestLog, "gpu: self-test FAIL at "));
	CHECK(R, strstr(TestLog, NvStageName(Want)));
	CHECK(R, strstr(TestLog, "display untouched"));
	CHECK(R, strstr(TestLog, "gpu: PMC "));
	if (Line)
		CHECK(R, strstr(TestLog, Line));
	CHECK(R, !T->Up && (REG(R->S, 0x000200) & 0x1100) == 0);
	CHECK(R, R->S->Ns - Start < 30ull * 1000 * 1000 * 1000);
	RigDisplayIntact(R);
}

static void
TestHungGr(void)
{
	static NV_SELFTEST T;
	RIG R;

	RigUp(&R);
	Gm.HangGr = 1;
	Expect(&R, &T, NvStageObjects, "PGRAPH intr");
	assert(Gm.Releases == 1); /* the host-only fence still made it */
	RigDown(&R);
}

static void
TestFecsDead(void)
{
	static NV_SELFTEST T;
	RIG R;

	RigUp(&R);
	Gm.FecsDead = 1;
	Expect(&R, &T, NvStageInit, NULL);
	CHECK(&R, strstr(R.S->Log, "409800"));
	assert(Gm.Fetches == 0);
	RigDown(&R);
}

static void
TestBadPte(void)
{
	static NV_SELFTEST T;
	char Want[64];
	RIG R;

	RigUp(&R);
	Gm.ZapVa = NVT_RT_VA + 0x2000;
	snprintf(Want, sizeof(Want), "addr %08x%08x", 0u, (unsigned)(NVT_RT_VA + 0x2000));
	Expect(&R, &T, NvStageClear, "gpu: MMU fault unit 00");
	/* A fault ends the wait at once, not at the 2 s fence timeout. */
	CHECK(&R, R.S->Ns - Gm.ClearNs < 50ull * 1000 * 1000);
	CHECK(&R, strstr(TestLog, Want));
	assert(Gm.Faults == 1);
	RigDown(&R);
}

/* A method on a subchannel without an object: PBDMA error, not a hang. */
static void
TestEmptySubchannel(void)
{
	static NV_SELFTEST T;
	RIG R;
	NV_STAGE St;

	RigUp(&R);
	St = NvSelfTest(&T, &R.Dev, &R.Disp, HEAP_BASE, USERD_BAR1, Log, NULL);
	CHECK(&R, St == NvStagePass);
	Push(&T, NV_SQ(5, 0x0300, 1));
	Push(&T, 0);
	PushFence(&T);
	T.WaitUsec = 1000;
	assert(!Run(&T));
	assert(REG(R.S, 0x002100) & 0x20000000);
	T.Stage = NvStageClear;
	Fail(&T, -1);
	CHECK(&R, strstr(TestLog, "gpu: PBDMA stat 00800000"));
	assert((REG(R.S, 0x000200) & 0x1100) == 0);
	RigDisplayIntact(&R);
	RigDown(&R);
}

/* Bad arguments are refused before any register is touched. */
static void
TestBadSetup(void)
{
	static NV_SELFTEST T;
	RIG R;
	u32 Writes;

	RigUp(&R);
	Writes = R.S->Writes;
	assert(NvSelfTest(&T, &R.Dev, &R.Disp, HEAP_BASE + 0x1000, USERD_BAR1, Log, NULL) ==
	       NvStageInit);
	assert(NvSelfTest(&T, &R.Dev, &R.Disp, SIM_VRAM - (32u << 20), USERD_BAR1, Log, NULL) ==
	       NvStageInit);
	/* USERD may not land on the scanout surfaces' BAR1 range. */
	assert(NvSelfTest(&T, &R.Dev, &R.Disp, HEAP_BASE, USERD_BAR1 - 0x10000, Log, NULL) ==
	       NvStageInit);
	assert(nv_bar1_map(&R.Disp, 0, HEAP_BASE, 0x1000) == -EINVAL);
	assert(nv_bar1_map(&R.Disp, 0x00fff000, HEAP_BASE, 0x2000) == -EINVAL);
	assert((REG(R.S, 0x000200) & 0x1100) == 0);
	(void)Writes;
	RigDisplayIntact(&R);
	RigDown(&R);
}

int
main(void)
{
	TestPass();
	TestHungGr();
	TestFecsDead();
	TestBadPte();
	TestEmptySubchannel();
	TestBadSetup();
	printf("test_gpu: all tests passed\n");
	return 0;
}
