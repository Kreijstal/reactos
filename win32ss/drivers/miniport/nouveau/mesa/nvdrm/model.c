/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host model of nouveau.sys's kernel ABI subset, as a Windows DLL for
 * running Mesa's nvc0 driver under Wine: nvdrm.c loads it when NVDRM_MODEL
 * names it. The requests go to the same drm/ndrm.c as in nouveau.sys, on
 * the GF114 model of test_gpusim.h after the same engine self-test.
 *
 * The model executes M2MF copies and pushes, 3D colour clears and
 * QUERY_GET fences, and keeps every other method without running it:
 * draws change no pixels. VRAM is process memory; a CPU mapping is a
 * pointer into it. A mapped page whose bytes changed since the last
 * request counts as written by the CPU, so the model holds the kernel to
 * flushing before it kicks a channel. (The GPU runs only inside requests:
 * what changed in between is the process's doing.)
 *
 * NVDRM_MODEL_VERBOSE=1 prints the model's log at exit.
 */
#define SIM_VRAM (512u << 20)
#include "../../test_gpusim.h"
#include "../../gpu_selftest.c"
#include "../../drm/ndrm.c"

#define WINAPI __stdcall
__declspec(dllimport) void WINAPI AcquireSRWLockExclusive(void **Lock);
__declspec(dllimport) void WINAPI ReleaseSRWLockExclusive(void **Lock);
__declspec(dllimport) unsigned long WINAPI GetCurrentProcessId(void);

#define MODEL_HEAP 0x04000000ull
#define MODEL_USERD 0x01000000u

static void *Lock;
static SIM *S;
static struct nvkm_device Dev;
static struct nv_disp Disp;
static NV_SELFTEST T;
static NDRM_DEVICE D;
static int Up;
static unsigned char *Shadow;       /* mapped pages as of the last request */

/* Each mapped page: Copy 0 marks changed ones written, 1 records them. */
static void
ModelPages(int Copy)
{
	NDRM_BO *Bo;
	u64 Page;

	for (Bo = D.Bos; Bo; Bo = Bo->Next) {
		if (!Bo->Address)
			continue;
		for (Page = Bo->Vram; Page < Bo->Vram + Bo->Size; Page += 0x1000) {
			if (Copy)
				memcpy(Shadow + Page, S->Vram + Page, 0x1000);
			else if (memcmp(Shadow + Page, S->Vram + Page, 0x1000))
				GmVramWrite(S, Page);
		}
	}
}

static void
ModelLog(void *Ctx, const char *Fmt, ...)
{
	(void)Ctx;
	(void)Fmt;
}

static int
OpMap(void *Ctx, u64 Vram, u64 Size, u64 *Address)
{
	(void)Ctx;
	(void)Size;
	*Address = (u64)(uintptr_t)(S->Vram + Vram);
	return 0;
}

static void
OpUnmap(void *Ctx, u64 Address, u64 Vram, u64 Size)
{
	(void)Ctx;
	(void)Address;
	(void)Vram;
	(void)Size;
}

static void *
OpAlloc(void *Ctx, u32 Bytes)
{
	(void)Ctx;
	return calloc(1, Bytes);
}

static void
OpFree(void *Ctx, void *P)
{
	(void)Ctx;
	free(P);
}

static const NDRM_OPS Ops = { OpMap, OpUnmap, NULL, OpAlloc, OpFree };

/* As nouveau.sys after the takeover: scanout in BAR1, self-test passed. */
static int
ModelStart(void)
{
	S = SimNew();
	GmAttach(S);
	nvkm_device_setup(&Dev, &SimHw, S, 0xce);
	Disp.device = &Dev;
	Disp.vram_size = SIM_VRAM;
	Disp.layout.bar1_inst = 0x01020000;
	Disp.layout.surface = NV_SURFACE_VRAM;
	if (nv_bar1_init(&Disp, NV_SURFACE_VRAM, 0x01000000) ||
	    NvSelfTest(&T, &Dev, &Disp, MODEL_HEAP, MODEL_USERD, ModelLog, NULL) != NvStagePass) {
		fprintf(stderr, "nvdrm model: self-test failed\n%s", S->Log);
		return 0;
	}
	NdrmInit(&D, &Ops, NULL, &T.Gpu, 0x1200, MODEL_HEAP + NV_HEAP_PAGES * 0x1000ull,
		 SIM_VRAM - (1u << 20));
	Shadow = calloc(1, SIM_VRAM);
	Up = D.Ready && Shadow;
	return Up;
}

__declspec(dllexport) unsigned int
NvdrmModelRequest(void *Buffer, unsigned int InBytes, unsigned int Capacity)
{
	unsigned int Reply = 0;

	AcquireSRWLockExclusive(&Lock);
	if (Up) {
		ModelPages(0);
		Reply = NdrmRequest(&D, GetCurrentProcessId(), Buffer, InBytes, Capacity);
		ModelPages(1);
	}
	ReleaseSRWLockExclusive(&Lock);
	return Reply;
}

int WINAPI DllMain(void *Instance, unsigned long Reason, void *Reserved);

int WINAPI
DllMain(void *Instance, unsigned long Reason, void *Reserved)
{
	(void)Instance;
	(void)Reserved;
	if (Reason == 1) /* DLL_PROCESS_ATTACH */
		return ModelStart();
	if (Reason == 0 && Up) { /* DLL_PROCESS_DETACH */
		fprintf(stderr, "nvdrm model: submitted %u rejected %u lost %u faults %u sw %u; "
			"fetches %u methods %u clears %u copies %u queries %u macros %u draws %u "
			"unmodeled %u releases %u; last error %u (cmd %x); violations %u%s%s\n",
			D.Stats.Submitted, D.Stats.Rejected, D.Stats.Lost, D.Stats.Faults,
			D.Stats.SwMethods, Gm.Fetches, Gm.Methods, Gm.Clears, Gm.Copies, Gm.Queries,
			Gm.Macros, Gm.Draws, Gm.Unmodeled, Gm.Releases, D.Stats.LastError,
			D.Stats.LastCommand, Gm.Violations,
			Gm.Violations ? ": " : "", Gm.Violations ? Gm.Why : "");
		if (getenv("NVDRM_MODEL_VERBOSE"))
			fprintf(stderr, "%s", S->Log);
	}
	return 1;
}
