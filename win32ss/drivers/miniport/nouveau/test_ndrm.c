/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host tests for the nouveau kernel ABI subset (drm/ndrm.c) on the GF114
 * model of test_gpusim.h, after the engine self-test brought it up:
 *
 * - the request sequence Mesa 25.0.7's nvc0 winsys makes (version, NVIF
 *   device and info, getparams, channel, classes, objects, buffers, mmap,
 *   a push with a software object, M2MF, a 3D clear of a block-linear
 *   target, a tiled-to-linear copy and a QUERY_GET fence), checked by the
 *   pixels the model wrote;
 * - every refusal of a malformed or foreign request;
 * - isolation: a client cannot reach another's buffers, through handles
 *   or through GPU addresses, and recycled VRAM comes back zeroed;
 * - busy buffers, closing while busy, a hung channel and process exit.
 */
#define SIM_VRAM (256u << 20)
#include "test_gpusim.h"
#include "gpu_selftest.c"
#include "drm/ndrm.c"

#define HEAP_BASE 0x04000000ull
#define USERD_BAR1 0x01000000u
#define USER_HEAP (HEAP_BASE + NV_HEAP_PAGES * 0x1000ull)

static SIM *S;
static struct nvkm_device Dev;
static struct nv_disp Disp;
static NV_SELFTEST T;
static NDRM_DEVICE D;
static u32 Maps, Unmaps;

static void
Log(void *Ctx, const char *Fmt, ...)
{
	(void)Ctx;
	(void)Fmt;
}

static int
SimMap(void *Ctx, u64 Vram, u64 Size, u64 *Address)
{
	assert(Vram >= USER_HEAP && Vram + Size <= SIM_VRAM);
	*Address = (u64)(uintptr_t)(S->Vram + Vram);
	Maps++;
	return 0;
}

static void
SimUnmap(void *Ctx, u64 Address, u64 Vram, u64 Size)
{
	assert(Address == (u64)(uintptr_t)(S->Vram + Vram));
	Unmaps++;
}

static void *
SimAlloc(void *Ctx, u32 Bytes)
{
	return calloc(1, Bytes);
}

static void
SimFreeMem(void *Ctx, void *P)
{
	free(P);
}

static const NDRM_OPS Ops = { SimMap, SimUnmap, NULL, SimAlloc, SimFreeMem };

static void
Up(void)
{
	S = SimNew();
	GmAttach(S);
	memset(&Dev, 0, sizeof(Dev));
	memset(&Disp, 0, sizeof(Disp));
	nvkm_device_setup(&Dev, &SimHw, S, 0xce);
	Disp.device = &Dev;
	Disp.vram_size = SIM_VRAM;
	Disp.layout.bar1_inst = 0x01020000;
	Disp.layout.surface = NV_SURFACE_VRAM;
	assert(nv_bar1_init(&Disp, NV_SURFACE_VRAM, 0x01000000) == 0);
	assert(NvSelfTest(&T, &Dev, &Disp, HEAP_BASE, USERD_BAR1, Log, NULL) == NvStagePass);
	NdrmInit(&D, &Ops, NULL, &T.Gpu, 0x1200, USER_HEAP, SIM_VRAM);
	assert(D.Ready);
	Maps = Unmaps = 0;
}

static void
Down(void)
{
	struct nv_gpu_fault F;
	NDRM_CLIENT *C;
	while ((C = D.Clients))
		NdrmRelease(&D, C->Owner);
	assert(!D.Bos && !D.Used && D.Stats.Buffers == 0 && D.Stats.Channels == 0 &&
	       D.Stats.Clients == 0 && D.Stats.Mapped == 0);
	assert(Maps == Unmaps);
	(void)F;
	SimFree(S);
	free(Gm.PageSeq);
	Gm.PageSeq = NULL;
}

/* One request; the reply goes back into P (at most Room bytes). */
static int
Req(u64 Owner, u32 Cmd, void *P, u32 Size, u32 Room)
{
	static u8 Buf[NDRM_MAX_REQUEST + 0x1000];
	NDRM_HEADER H = { NDRM_PROTOCOL, Cmd, Size, 0 };
	u32 N;

	memcpy(Buf, &H, sizeof(H));
	memcpy(Buf + sizeof(H), P, Size);
	N = NdrmRequest(&D, Owner, Buf, sizeof(H) + Size, sizeof(Buf));
	assert(N >= sizeof(H));
	memcpy(&H, Buf, sizeof(H));
	assert(N == sizeof(H) + H.Size && H.Size <= Room);
	memcpy(P, Buf + sizeof(H), H.Size);
	return H.Result;
}

#define REQ(O, C, X) Req(O, C, &(X), sizeof(X), sizeof(X))

/* Mesa's NVIF blocks: nvif_ioctl_v0, then the call. */
typedef struct {
	u8 version, type, pad[4], owner, route;
	u64 token, object;
} NVIF_HDR_T;
typedef struct {
	NVIF_HDR_T h;
	u8 version, pad[6], route;
	u64 token, object;
	u32 handle;
	s32 oclass;
	u8 data[16];
} NVIF_NEW_T;

static int
NvifNew(u64 Owner, int Chan, u64 Cookie, u32 Handle, s32 Class)
{
	NVIF_NEW_T A = { 0 };
	A.h.type = NVIF_NEW;
	A.h.route = 0xff;
	A.h.token = (u64)Chan;
	A.route = 0xff;
	A.token = A.object = Cookie;
	A.handle = Handle;
	A.oclass = Class;
	return Req(Owner, NDRM_CMD_NVIF, &A, sizeof(A) - 16, sizeof(A));
}

static int
NvifDevice(u64 Owner, u64 Cookie)
{
	NVIF_NEW_T A = { 0 };
	u64 All = ~0ull;
	A.h.type = NVIF_NEW;
	A.route = 0xff;
	A.token = A.object = Cookie;
	A.oclass = 0x80;
	memcpy(A.data + 8, &All, 8);
	return Req(Owner, NDRM_CMD_NVIF, &A, sizeof(A), sizeof(A));
}

static u64
GetParam(u64 Owner, u64 Param, int *Ret)
{
	NDRM_GETPARAM G = { Param, 0 };
	*Ret = REQ(Owner, NDRM_CMD_GETPARAM, G);
	return G.value;
}

typedef struct {
	NDRM_GEM_INFO I;
	u8 *Cpu;
} BO;

static int
New(u64 Owner, BO *B, u64 Size, u32 Domain, u32 Kind, u32 TileMode)
{
	NDRM_GEM_NEW N;
	memset(&N, 0, sizeof(N));
	NDRM_MMAP M = { 0 };
	int r;
	N.info.size = Size;
	N.info.domain = Domain;
	N.info.tile_flags = Kind << 8;
	N.info.tile_mode = TileMode;
	r = REQ(Owner, NDRM_CMD_GEM_NEW, N);
	if (r)
		return r;
	B->I = N.info;
	M.MapHandle = N.info.map_handle;
	assert(REQ(Owner, NDRM_CMD_MMAP, M) == 0);
	B->Cpu = (u8 *)(uintptr_t)M.Address;
	return 0;
}

/* A CPU store through the mapping (the model tracks it for the flush). */
static void
Wr(BO *B, u32 Off, u32 V)
{
	memcpy(B->Cpu + Off, &V, 4);
	GmVramWrite(S, (u64)(B->Cpu + Off - S->Vram));
}

static u32
Rd(BO *B, u32 Off)
{
	u32 V;
	memcpy(&V, B->Cpu + Off, 4);
	return V;
}

typedef struct {
	u64 Owner;
	int Chan;
	BO Push;
	u32 Pos, Start;
} CL;

static void
P(CL *C, u32 W)
{
	Wr(&C->Push, C->Pos * 4, W);
	C->Pos++;
}

#define SQ(Subc, Mthd, N) (0x20000000u | (N) << 16 | (Subc) << 13 | (Mthd) >> 2)
#define NI(Subc, Mthd, N) (0x60000000u | (N) << 16 | (Subc) << 13 | (Mthd) >> 2)
#define IL(Subc, Mthd, V) (0x80000000u | (V) << 16 | (Subc) << 13 | (Mthd) >> 2)

static void
P3d(CL *C, u32 Mthd, u32 V)
{
	P(C, SQ(0, Mthd, 1));
	P(C, V);
}

/* GEM_PUSHBUF of what was pushed since the last one, naming Bufs. */
static int
UserSubmit(CL *C, const u32 *Handles, u32 N, NDRM_PUSHBUF_BO *Out)
{
	struct {
		NDRM_PUSHBUF H;
		NDRM_PUSHBUF_BO B[8];
		NDRM_PUSHBUF_PUSH P[1];
	} R;
	u32 i;
	int r;

	memset(&R, 0, sizeof(R));
	assert(N < 8);
	R.H.Channel = (u32)C->Chan;
	R.H.Buffers = N + 1;
	R.H.Pushes = 1;
	R.B[0].handle = C->Push.I.handle;
	R.B[0].read_domains = R.B[0].valid_domains = NDRM_DOMAIN_GART;
	for (i = 0; i < N; i++) {
		R.B[i + 1].handle = Handles[i];
		R.B[i + 1].read_domains = R.B[i + 1].write_domains = NDRM_DOMAIN_VRAM;
		R.B[i + 1].valid_domains = NDRM_DOMAIN_VRAM | NDRM_DOMAIN_GART;
	}
	/* The push entry follows the buffers directly. */
	{
		NDRM_PUSHBUF_PUSH Pe = { 0, 0, C->Start * 4ull, (C->Pos - C->Start) * 4ull };
		memcpy(&R.B[N + 1], &Pe, sizeof(Pe));
	}
	r = Req(C->Owner, NDRM_CMD_GEM_PUSHBUF, &R,
		sizeof(R.H) + (N + 1) * sizeof(R.B[0]) + sizeof(R.P[0]), sizeof(R));
	if (Out)
		memcpy(Out, R.B, (N + 1) * sizeof(R.B[0]));
	if (!r)
		C->Start = C->Pos;
	else
		C->Pos = C->Start;
	return r;
}

static int
Prep(u64 Owner, u32 Handle, u32 Flags)
{
	NDRM_GEM_CPU_PREP Cp = { Handle, Flags };
	return REQ(Owner, NDRM_CMD_GEM_CPU_PREP, Cp);
}

static NDRM_STATS
Stats(void)
{
	NDRM_STATS St;
	assert(Req(1, NDRM_CMD_STATS, &St, 0, sizeof(St)) == 0);
	return St;
}

/* Mesa's screen bring-up for one client: device, channel, objects, push. */
static void
Open(CL *C, u64 Owner, int Sw)
{
	NDRM_CHANNEL_ALLOC A = { 0 };
	memset(C, 0, sizeof(*C));
	C->Owner = Owner;
	assert(NvifDevice(Owner, 0x1000 + Owner) == 0);
	assert(REQ(Owner, NDRM_CMD_CHANNEL_ALLOC, A) == 0);
	assert(A.notifier_handle && A.pushbuf_domains == (NDRM_DOMAIN_VRAM | NDRM_DOMAIN_GART));
	C->Chan = A.channel;
	assert(NvifNew(Owner, C->Chan, 0x2000 + Owner, 0x9097, 0x9097) == 0);
	assert(NvifNew(Owner, C->Chan, 0x3000 + Owner, 0x9039, 0x9039) == 0);
	if (Sw)
		assert(NvifNew(Owner, C->Chan, 0x4000 + Owner, 99, -7) == 0);
	assert(New(Owner, &C->Push, 0x10000, NDRM_DOMAIN_GART, 0, 0) == 0);
	P(C, SQ(0, 0, 1));
	P(C, 0x9097);
	P(C, SQ(2, 0, 1));
	P(C, 0x9039);
	if (Sw) {
		P(C, SQ(7, 0, 1));
		P(C, 99);
	}
}

/* A QUERY_GET fence into Fence + Off, as nvc0_screen_fence_emit(). */
static void
Fence(CL *C, BO *F, u32 Off, u32 Seq)
{
	P(C, SQ(0, 0x1b00, 4));
	P(C, (u32)((F->I.offset + Off) >> 32));
	P(C, (u32)(F->I.offset + Off));
	P(C, Seq);
	P(C, 0x10000000u | 0xf000 | 0x10); /* SHORT | unit 0xf | FENCE */
}

/* M2MF copy of Lines x Len bytes; Tiled side described by Tm/Pitch/H. */
static void
M2mf(CL *C, u64 Dst, int DstTiled, u64 Src, int SrcTiled, u32 Tm, u32 Pitch, u32 H,
     u32 Len, u32 Lines)
{
	u32 Exec = 1u << 20;
	if (SrcTiled) {
		P(C, SQ(2, 0x204, 5)); P(C, Tm); P(C, Pitch); P(C, H); P(C, 1); P(C, 0);
		P(C, SQ(2, 0x344, 2)); P(C, 0); P(C, 0);
	} else {
		P(C, SQ(2, 0x314, 1)); P(C, Pitch);
		Exec |= 0x10;
	}
	if (DstTiled) {
		P(C, SQ(2, 0x220, 5)); P(C, Tm); P(C, Pitch); P(C, H); P(C, 1); P(C, 0);
		P(C, SQ(2, 0x34c, 2)); P(C, 0); P(C, 0);
	} else {
		P(C, SQ(2, 0x318, 1)); P(C, Pitch);
		Exec |= 0x100;
	}
	P(C, SQ(2, 0x30c, 2)); P(C, (u32)(Src >> 32)); P(C, (u32)Src);
	P(C, SQ(2, 0x238, 2)); P(C, (u32)(Dst >> 32)); P(C, (u32)Dst);
	P(C, SQ(2, 0x31c, 2)); P(C, Len); P(C, Lines);
	P(C, SQ(2, 0x300, 1)); P(C, Exec);
}

#define RT_W 64u
#define RT_H 64u
#define RT_TM 0x10u /* 16-row blocks */

static void
Clear(CL *C, BO *Rt, u32 R, u32 G, u32 B, u32 A)
{
	P3d(C, 0x121c, 1);               /* RT_CONTROL: 1 target */
	P3d(C, 0x1558, 1);               /* COND_MODE: ALWAYS */
	P3d(C, 0x0f90, 1);               /* COLOR_MASK_COMMON */
	P3d(C, 0x1a00, 0x1111);
	P(C, SQ(0, 0x0ff4, 2)); P(C, RT_W << 16); P(C, RT_H << 16);
	P(C, SQ(0, 0x0800, 9));
	P(C, (u32)(Rt->I.offset >> 32)); P(C, (u32)Rt->I.offset);
	P(C, RT_W); P(C, RT_H); P(C, 0xcf); P(C, RT_TM); P(C, 1); P(C, 0); P(C, 0);
	P(C, SQ(0, 0x0d80, 4)); P(C, R); P(C, G); P(C, B); P(C, A);
	P(C, IL(0, 0x1538, 0));
	P(C, NI(0, 0x19d0, 1)); P(C, 0x3c);
}

static void
TestMesaFlow(void)
{
	CL C;
	BO F, Dst, Rt;
	NDRM_VERSION V;
	NDRM_PUSHBUF_BO Out[4];
	NDRM_STATS St;
	struct {
		NVIF_HDR_T h;
		u8 version, method, pad[6];
		u8 info[104];
	} I;
	struct {
		NVIF_HDR_T h;
		u8 version, count, pad[6];
		struct { s32 oclass; s16 minver, maxver; } list[16];
	} Sc;
	u32 x, y, H[3];
	int r;

	Up();
	assert(Req(7, NDRM_CMD_VERSION, &V, 0, sizeof(V)) == 0);
	assert(V.Major == 1 && V.Minor == 4 && V.Patch == 0 && !strcmp(V.Name, "nouveau"));
	assert(NvifDevice(7, 0x77) == 0);
	assert(NvifDevice(7, 0x78) == -NDRM_EINVAL); /* one device per client */
	memset(&I, 0, sizeof(I));
	I.h.type = NVIF_MTHD;
	I.h.object = 0x77;
	assert(REQ(7, NDRM_CMD_NVIF, I) == 0);
	assert(I.info[1] == 3 && (I.info[2] | I.info[3] << 8) == 0xce && I.info[5] == 7);
	assert(!strcmp((char *)I.info + 24, "GF114"));
	I.h.object = 0x99;
	assert(REQ(7, NDRM_CMD_NVIF, I) == -NDRM_ENOENT);

	assert(GetParam(7, 11, &r) == 0xce && !r);
	assert(GetParam(7, 4, &r) == 0x1200 && !r);
	assert(GetParam(7, 13, &r) == (2 | 8 << 8 | 4ull << 32) && !r);
	assert(GetParam(7, 9, &r) && !r);
	assert(GetParam(7, 14, &r) && !r);
	GetParam(7, 99, &r);
	assert(r == -NDRM_EINVAL);

	{
		NDRM_CHANNEL_ALLOC A = { 0 };
		assert(REQ(7, NDRM_CMD_CHANNEL_ALLOC, A) == 0);
		C.Chan = A.channel;
	}
	memset(&Sc, 0, sizeof(Sc));
	Sc.h.type = NVIF_SCLASS;
	Sc.h.route = 0xff;
	Sc.h.token = (u64)C.Chan;
	Sc.count = 16;
	assert(REQ(7, NDRM_CMD_NVIF, Sc) == 0);
	assert(Sc.count == 4 && Sc.list[0].oclass == 0x9097 && Sc.list[1].oclass == 0x9039 &&
	       Sc.list[2].oclass == 0x902d && Sc.list[3].oclass == 0x90c0);
	assert(NvifNew(7, C.Chan, 0x2001, 0x9097, 0x9097) == 0);
	assert(NvifNew(7, C.Chan, 0x2001, 0x9097, 0x9097) == -NDRM_EINVAL);
	assert(NvifNew(7, C.Chan, 0x2002, 0x9039, 0x9039) == 0);
	assert(NvifNew(7, C.Chan, 0x2003, 0x902d, 0x902d) == 0);
	assert(NvifNew(7, C.Chan, 0x2004, 0x90c0, 0x90c0) == 0);
	assert(NvifNew(7, C.Chan, 0x2005, 0xa097, 0xa097) == -NDRM_ENODEV); /* Kepler 3D */
	assert(NvifNew(7, C.Chan, 0x2006, 99, -7) == 0);
	assert(NvifNew(7, C.Chan + 1, 0x2007, 0x9039, 0x9039) == -NDRM_ENOENT);
	{
		NVIF_HDR_T Del = { 0 };
		Del.type = NVIF_DEL;
		Del.object = 0x2003;
		assert(REQ(7, NDRM_CMD_NVIF, Del) == 0);
		assert(REQ(7, NDRM_CMD_NVIF, Del) == -NDRM_ENOENT);
	}

	C.Owner = 7;
	C.Pos = C.Start = 0;
	assert(New(7, &C.Push, 0x10000, NDRM_DOMAIN_GART, 0, 0) == 0);
	assert(C.Push.I.domain == NDRM_DOMAIN_GART && C.Push.I.offset >= NDRM_USER_VA);
	assert(New(7, &F, 0x1000, NDRM_DOMAIN_GART, 0, 0) == 0);
	assert(New(7, &Dst, 0x10000, NDRM_DOMAIN_GART, 0, 0) == 0);
	assert(New(7, &Rt, RT_W * RT_H * 4, NDRM_DOMAIN_VRAM, 0xfe, RT_TM) == 0);
	assert(Rt.I.tile_flags == 0xfe << 8 && Rt.I.tile_mode == RT_TM);
	{
		NDRM_GEM_INFO Gi = { 0 };
		Gi.handle = Rt.I.handle;
		assert(REQ(7, NDRM_CMD_GEM_INFO, Gi) == 0 && Gi.offset == Rt.I.offset &&
		       Gi.size == Rt.I.size && Gi.map_handle == Rt.I.map_handle);
	}
	/* Compressed kinds map uncompressed (no tags on 4 KiB pages). */
	{
		BO Z;
		assert(New(7, &Z, 0x1000, NDRM_DOMAIN_VRAM, 0xdb, 0) == 0 && Z.I.tile_flags == 0xfe << 8);
	}

	/* Objects, a software object on subchannel 7, M2MF push, clear, copy. */
	P(&C, SQ(0, 0, 1)); P(&C, 0x9097);
	P(&C, SQ(2, 0, 1)); P(&C, 0x9039);
	P(&C, SQ(7, 0, 1)); P(&C, 99);
	P(&C, SQ(7, 0x400, 1)); P(&C, 0x1234); /* a software method on the object */
	P(&C, SQ(2, 0x238, 2)); P(&C, (u32)(Dst.I.offset >> 32)); P(&C, (u32)Dst.I.offset);
	P(&C, SQ(2, 0x31c, 2)); P(&C, 16); P(&C, 1);
	P(&C, SQ(2, 0x300, 1)); P(&C, 0x00100111);
	P(&C, NI(2, 0x304, 4)); P(&C, 0xa); P(&C, 0xb); P(&C, 0xc); P(&C, 0xd);
	Clear(&C, &Rt, 0x3f800000, 0, 0x3f800000, 0x3f800000);
	M2mf(&C, Dst.I.offset + 0x1000, 0, Rt.I.offset, 1, RT_TM, RT_W * 4, RT_H, RT_W * 4, RT_H);
	Fence(&C, &F, 0, 0x1234);
	H[0] = F.I.handle;
	H[1] = Dst.I.handle;
	H[2] = Rt.I.handle;
	assert(UserSubmit(&C, H, 3, Out) == 0);
	assert(Out[1].presumed.offset == F.I.offset && !Out[1].presumed.valid);
	assert(Prep(7, F.I.handle, 0) == 0);
	if (Gm.Violations)
		fprintf(stderr, "%s\n%s", Gm.Why, S->Log);
	assert(Gm.Violations == 0);
	assert(Rd(&F, 0) == 0x1234);
	assert(Rd(&Dst, 0) == 0xa && Rd(&Dst, 12) == 0xd && Rd(&Dst, 16) == 0);
	for (y = 0; y < RT_H; y++)
		for (x = 0; x < RT_W; x++)
			assert(Rd(&Dst, 0x1000 + y * RT_W * 4 + x * 4) == NVT_CLEAR);
	/* The target itself is tiled: the clear did not write it linearly. */
	assert(Gm.Clears == 2 && Gm.Copies >= 2 && Gm.Queries == 1 && Gm.SwMethods == 2);
	St = Stats();
	assert(St.Ready && !St.Lost && St.SwMethods == 2 && St.Submitted == 1 && St.Clients == 1 &&
	       St.Channels == 1);

	/* A second frame through the same buffers, presumed offsets now valid. */
	Clear(&C, &Rt, 0, 0x3f800000, 0, 0x3f800000);
	M2mf(&C, Dst.I.offset + 0x1000, 0, Rt.I.offset, 1, RT_TM, RT_W * 4, RT_H, RT_W * 4, RT_H);
	Fence(&C, &F, 0, 0x1235);
	assert(UserSubmit(&C, H, 3, Out) == 0);
	assert(Out[1].presumed.valid == 0); /* the test does not feed presumed back */
	assert(Prep(7, Dst.I.handle, NDRM_CPU_PREP_NOWAIT) == 0);
	assert(Rd(&F, 0) == 0x1235 && Rd(&Dst, 0x1000 + 63 * 256 + 252) == 0xff00ff00u);
	assert(Gm.Violations == 0);

	/* The channel frees; buffers stay with the client. */
	{
		NDRM_CHANNEL_FREE Cf = { C.Chan };
		assert(REQ(7, NDRM_CMD_CHANNEL_FREE, Cf) == 0);
		assert(REQ(7, NDRM_CMD_CHANNEL_FREE, Cf) == -NDRM_ENOENT);
	}
	assert(!T.Gpu.chans[C.Chan] && Stats().Channels == 0);
	Down();
	printf("mesa flow: ok\n");
}

static void
TestRefusals(void)
{
	CL C, O;
	BO B, Ob;
	u32 Hd[2];
	u8 Raw[64];
	u32 Fetches;

	Up();
	Open(&C, 11, 1);
	Open(&O, 12, 0);
	assert(New(11, &B, 0x2000, NDRM_DOMAIN_VRAM, 0, 0) == 0);
	assert(New(12, &Ob, 0x2000, NDRM_DOMAIN_VRAM, 0, 0) == 0);
	Fetches = Gm.Fetches;

	/* Not ours, or malformed: no reply at all. */
	{
		NDRM_HEADER H = { 0x52445231, NDRM_CMD_STATS, 0, 0 };
		memcpy(Raw, &H, sizeof(H));
		assert(NdrmRequest(&D, 11, Raw, sizeof(H), sizeof(Raw)) == 0);
		H.Protocol = NDRM_PROTOCOL;
		H.Size = 4;
		memcpy(Raw, &H, sizeof(H));
		assert(NdrmRequest(&D, 11, Raw, sizeof(H), sizeof(Raw)) == 0);
		assert(NdrmRequest(&D, 11, Raw, 8, sizeof(Raw)) == 0);
	}
	{
		NDRM_GETPARAM G = { 11, 0 };
		assert(Req(11, NDRM_CMD_GETPARAM, &G, 8, sizeof(G)) == -NDRM_EINVAL);
		assert(Req(11, 0x55, &G, sizeof(G), sizeof(G)) == -NDRM_EINVAL);
		assert(Req(11, 0x104, &G, sizeof(G), sizeof(G)) == -NDRM_EINVAL);
	}
	/* Buffers: bad kinds, sizes, alignments, domains. */
	assert(New(11, &B, 0x1000, NDRM_DOMAIN_VRAM, 0x30, 0) == -NDRM_EINVAL);
	assert(New(11, &B, 0, NDRM_DOMAIN_VRAM, 0, 0) == -NDRM_EINVAL);
	assert(New(11, &B, SIM_VRAM, NDRM_DOMAIN_VRAM, 0, 0) == -NDRM_EINVAL);
	assert(New(11, &B, 0x1000, NDRM_DOMAIN_CPU, 0, 0) == -NDRM_EINVAL);
	{
		NDRM_GEM_NEW N;
	memset(&N, 0, sizeof(N));
		N.info.size = 0x1000;
		N.info.domain = NDRM_DOMAIN_VRAM;
		N.align = 0x3000;
		assert(REQ(11, NDRM_CMD_GEM_NEW, N) == -NDRM_EINVAL);
		N.align = 0x10000;
		assert(REQ(11, NDRM_CMD_GEM_NEW, N) == 0 && !((N.info.offset - NDRM_USER_VA) & 0xffff));
	}
	/* Another client's handles do not exist for this one. */
	{
		NDRM_GEM_INFO Gi = { 0 };
		NDRM_MMAP M = { Ob.I.map_handle, 0 };
		NDRM_GEM_CLOSE Gc = { Ob.I.handle, 0 };
		Gi.handle = Ob.I.handle;
		assert(REQ(11, NDRM_CMD_GEM_INFO, Gi) == -NDRM_ENOENT);
		assert(REQ(11, NDRM_CMD_MMAP, M) == -NDRM_ENOENT);
		assert(REQ(11, NDRM_CMD_GEM_CLOSE, Gc) == -NDRM_ENOENT);
		assert(Prep(11, Ob.I.handle, 0) == -NDRM_ENOENT);
		M.MapHandle = Ob.I.map_handle + 4;
		assert(REQ(12, NDRM_CMD_MMAP, M) == -NDRM_EINVAL);
	}
	{
		NDRM_MUNMAP Mu = { (u64)(uintptr_t)Ob.Cpu };
		assert(REQ(11, NDRM_CMD_MUNMAP, Mu) == -NDRM_EINVAL);
	}
	{
		NDRM_CHANNEL_FREE Cf = { O.Chan };
		assert(REQ(11, NDRM_CMD_CHANNEL_FREE, Cf) == -NDRM_ENOENT);
	}
	assert(NvifNew(11, O.Chan, 0x5555, 0x9039, 0x9039) == -NDRM_ENOENT);

	/* GEM_PUSHBUF validation: nothing reaches the GPU. */
	P(&C, SQ(0, 0x1b00, 1)); P(&C, 0);
	Hd[0] = Ob.I.handle;
	assert(UserSubmit(&C, Hd, 1, NULL) == -NDRM_ENOENT);
	Hd[0] = B.I.handle;
	Hd[1] = B.I.handle;
	assert(UserSubmit(&C, Hd, 2, NULL) == -NDRM_EINVAL);
	{
		struct {
			NDRM_PUSHBUF H;
			NDRM_PUSHBUF_BO B[1];
			NDRM_PUSHBUF_PUSH P[1];
		} R;
		u32 Put = C.Pos;
		memset(&R, 0, sizeof(R));
		R.H.Channel = (u32)C.Chan;
		R.H.Buffers = R.H.Pushes = 1;
		R.B[0].handle = C.Push.I.handle;
		R.B[0].valid_domains = NDRM_DOMAIN_GART;
		R.P[0].length = 8;
		R.P[0].offset = C.Push.I.size - 4;              /* runs past the end */
		assert(REQ(11, NDRM_CMD_GEM_PUSHBUF, R) == -NDRM_EINVAL);
		R.P[0].offset = ~0ull - 3;                      /* wraps */
		assert(REQ(11, NDRM_CMD_GEM_PUSHBUF, R) == -NDRM_EINVAL);
		R.P[0].offset = 2;                              /* unaligned */
		assert(REQ(11, NDRM_CMD_GEM_PUSHBUF, R) == -NDRM_EINVAL);
		R.P[0].offset = 0;
		R.P[0].length = 0;
		assert(REQ(11, NDRM_CMD_GEM_PUSHBUF, R) == -NDRM_EINVAL);
		R.P[0].length = 8;
		R.P[0].bo_index = 1;
		assert(REQ(11, NDRM_CMD_GEM_PUSHBUF, R) == -NDRM_EINVAL);
		R.P[0].bo_index = 0;
		R.H.Relocs = 1;
		assert(REQ(11, NDRM_CMD_GEM_PUSHBUF, R) == -NDRM_EINVAL);
		R.H.Relocs = 0;
		R.B[0].valid_domains = 0;
		assert(REQ(11, NDRM_CMD_GEM_PUSHBUF, R) == -NDRM_ENOENT);
		R.B[0].valid_domains = NDRM_DOMAIN_GART;
		R.H.Channel = (u32)O.Chan;
		assert(REQ(11, NDRM_CMD_GEM_PUSHBUF, R) == -NDRM_ENOENT);
		R.H.Channel = (u32)C.Chan;
		R.H.Buffers = NDRM_MAX_BUFFERS + 1;
		assert(Req(11, NDRM_CMD_GEM_PUSHBUF, &R, sizeof(R), sizeof(R)) == -NDRM_EINVAL);
		R.H.Buffers = 1;
		assert(Req(11, NDRM_CMD_GEM_PUSHBUF, &R, sizeof(R) - 4, sizeof(R)) == -NDRM_EINVAL);
		/* No pushes: the nop Mesa sends at creation. */
		R.H.Pushes = 0;
		assert(Req(11, NDRM_CMD_GEM_PUSHBUF, &R, sizeof(R.H) + sizeof(R.B), sizeof(R)) == 0);
		assert(R.H.VramAvailable && R.H.GartAvailable);
		C.Pos = Put;
	}
	assert(Stats().Submitted == 0 && Stats().Rejected == 12 && Gm.Fetches == Fetches);
	Down();
	printf("refusals: ok\n");
}

/* A client reaching for another's buffer by GPU address faults its own
 * channel; the data never moves and no further work runs anywhere. */
static void
TestIsolation(void)
{
	CL A, B;
	BO Secret, Mine, F;
	u32 Hd[2], i;

	Up();
	Open(&A, 21, 0);
	Open(&B, 22, 0);
	assert(New(21, &Secret, 0x1000, NDRM_DOMAIN_VRAM, 0, 0) == 0);
	for (i = 0; i < 0x1000; i += 4)
		Wr(&Secret, i, 0x5ec7e700 + i);
	assert(New(22, &Mine, 0x1000, NDRM_DOMAIN_VRAM, 0, 0) == 0);
	assert(New(22, &F, 0x1000, NDRM_DOMAIN_VRAM, 0, 0) == 0);
	/* B's buffers sit at other addresses than A's. */
	assert(Mine.I.offset != Secret.I.offset);
	M2mf(&B, Mine.I.offset, 0, Secret.I.offset, 0, 0, 0x1000, 1, 0x1000, 1);
	Fence(&B, &F, 0, 1);
	Hd[0] = Mine.I.handle;
	Hd[1] = F.I.handle;
	assert(UserSubmit(&B, Hd, 2, NULL) == 0);
	assert(Prep(22, F.I.handle, 0) == -NDRM_ENODEV);
	assert(Gm.Faults >= 1 && Stats().Lost && Stats().Faults == 1);
	for (i = 0; i < 0x1000; i += 4)
		assert(Rd(&Mine, i) == 0);
	assert(Rd(&F, 0) == 0);
	/* Fail-safe: nobody submits after a fault. */
	P(&A, SQ(0, 0x1b00, 1)); P(&A, 0);
	assert(UserSubmit(&A, NULL, 0, NULL) == -NDRM_ENODEV);
	{
		NDRM_CHANNEL_ALLOC Ca = { 0 };
		assert(REQ(23, NDRM_CMD_CHANNEL_ALLOC, Ca) == -NDRM_ENODEV);
	}
	Down();

	/* Recycled VRAM is zeroed for its next owner. */
	Up();
	Open(&A, 31, 0);
	assert(New(31, &Secret, 0x4000, NDRM_DOMAIN_VRAM, 0, 0) == 0);
	for (i = 0; i < 0x4000; i += 4)
		Wr(&Secret, i, 0xdeadbeef);
	{
		u64 Vram = (u64)(Secret.Cpu - S->Vram);
		NdrmRelease(&D, 31);
		assert(!D.Bos && D.Stats.Clients == 0);
		Open(&B, 32, 0);
		assert(New(32, &Mine, 0x4000, NDRM_DOMAIN_VRAM, 0, 0) == 0);
		/* Same order of allocations: B's buffer gets A's old pages. */
		assert((u64)(Mine.Cpu - S->Vram) == Vram);
		for (i = 0; i < 0x4000; i += 4)
			assert(Rd(&Mine, i) == 0);
	}
	Down();
	printf("isolation: ok\n");
}

/* Busy buffers, closing while busy, a hung channel, process exit. */
static void
TestBusy(void)
{
	CL C;
	BO F, X, Y;
	u32 Hd[3], Buffers;
	u64 T0;

	Up();
	Open(&C, 41, 1);
	assert(New(41, &F, 0x1000, NDRM_DOMAIN_GART, 0, 0) == 0);
	assert(New(41, &X, 0x1000, NDRM_DOMAIN_VRAM, 0, 0) == 0);
	assert(New(41, &Y, 0x1000, NDRM_DOMAIN_VRAM, 0, 0) == 0);
	Gm.Paused = 1;
	Fence(&C, &F, 0, 5);
	Hd[0] = F.I.handle;
	Hd[1] = X.I.handle;
	assert(UserSubmit(&C, Hd, 2, NULL) == 0);
	assert(Prep(41, X.I.handle, NDRM_CPU_PREP_NOWAIT) == -NDRM_EBUSY);
	T0 = S->Ns;
	assert(Prep(41, X.I.handle, 0) == -NDRM_EBUSY);
	assert(S->Ns - T0 >= NDRM_WAIT_US * 1000ull && S->Ns - T0 < NDRM_WAIT_US * 2000ull);
	assert(Prep(41, Y.I.handle, NDRM_CPU_PREP_NOWAIT) == 0); /* not in the submission */
	/* Closed while the GPU uses it: freed once the fence passes. */
	Buffers = Stats().Buffers;
	{
		NDRM_GEM_CLOSE Gc = { X.I.handle, 0 };
		assert(REQ(41, NDRM_CMD_GEM_CLOSE, Gc) == 0);
		assert(REQ(41, NDRM_CMD_GEM_CLOSE, Gc) == -NDRM_ENOENT);
	}
	assert(Stats().Buffers == Buffers && Stats().Mapped == 4);
	{
		NDRM_MMAP M = { X.I.map_handle, 0 };
		assert(REQ(41, NDRM_CMD_MMAP, M) == -NDRM_ENOENT);
	}
	Gm.Paused = 0;
	GmRunChannel((u32)C.Chan);
	assert(Prep(41, F.I.handle, 0) == 0 && Rd(&F, 0) == 5);
	/* Idle, but still mapped (Mesa unmaps after closing): kept. */
	assert(Stats().Buffers == Buffers);
	{
		NDRM_MUNMAP Mu = { (u64)(uintptr_t)X.Cpu };
		assert(REQ(41, NDRM_CMD_MUNMAP, Mu) == 0);
		assert(REQ(41, NDRM_CMD_MUNMAP, Mu) == -NDRM_EINVAL);
	}
	assert(Stats().Buffers == Buffers - 1 && Stats().Mapped == 3);

	/* A channel that stops making progress is declared hung. */
	Gm.Paused = 1;
	Fence(&C, &F, 0, 6);
	assert(UserSubmit(&C, Hd, 1, NULL) == 0);
	S->Ns += (NDRM_HANG_US + 1000) * 1000ull;
	assert(Prep(41, F.I.handle, 0) == -NDRM_ENODEV && Stats().Lost);
	Gm.Paused = 0;
	Down();

	/* A software method nobody owns stops everything (Linux: ch killed). */
	Up();
	Open(&C, 51, 0);
	assert(New(51, &F, 0x1000, NDRM_DOMAIN_GART, 0, 0) == 0);
	P(&C, SQ(6, 0x400, 1)); P(&C, 1);
	Fence(&C, &F, 0, 1);
	Hd[0] = F.I.handle;
	assert(UserSubmit(&C, Hd, 1, NULL) == 0);
	/* The PBDMA skips the method and finishes the work; no more after. */
	assert(Prep(51, F.I.handle, 0) == 0 && Stats().Lost && Rd(&F, 0) == 1);
	assert(UserSubmit(&C, Hd, 1, NULL) == -NDRM_ENODEV);
	assert(strstr(S->Log, "PBDMA0: 00800000 ch"));
	Down();

	/* Process exit with work queued: channels stop, everything goes. */
	Up();
	Open(&C, 61, 1);
	assert(New(61, &F, 0x1000, NDRM_DOMAIN_GART, 0, 0) == 0);
	Gm.Paused = 1;
	Fence(&C, &F, 0, 9);
	Hd[0] = F.I.handle;
	assert(UserSubmit(&C, Hd, 1, NULL) == 0);
	NdrmRelease(&D, 61);
	assert(!D.Bos && !D.Clients && Maps == Unmaps && !T.Gpu.chans[C.Chan]);
	Gm.Paused = 0;
	/* The kernel channel of the self-test still runs. */
	assert(T.Gpu.chans[T.Chan.id] == &T.Chan);
	Down();
	printf("busy, hang, exit: ok\n");
}

/* Fault injection on the kernel side: VRAM exhausted, channels exhausted. */
static void
TestExhaustion(void)
{
	CL C;
	BO B;
	u32 n = 0;
	NDRM_CHANNEL_ALLOC A = { 0 };

	Up();
	Open(&C, 71, 0);
	while (New(71, &B, 16u << 20, NDRM_DOMAIN_VRAM, 0, 0) == 0)
		n++;
	assert(n >= 6 && New(71, &B, 16u << 20, NDRM_DOMAIN_VRAM, 0, 0) == -NDRM_ENOMEM);
	assert(REQ(71, NDRM_CMD_CHANNEL_ALLOC, A) == 0);
	assert(REQ(71, NDRM_CMD_CHANNEL_ALLOC, A) == 0);
	assert(REQ(71, NDRM_CMD_CHANNEL_ALLOC, A) == 0);
	/* The fourth per client fails cleanly (C has one). */
	assert(REQ(71, NDRM_CMD_CHANNEL_ALLOC, A) == -NDRM_ENOSPC);
	assert(Stats().Channels == 4);
	Down();
	printf("exhaustion: ok\n");
}

/* The BAR1 pages a CPU mapping borrows go back; the surfaces never move. */
static void
TestBar1(void)
{
	u64 V;
	u32 Off = 0x02000000;

	Up();
	assert(nv_bar1_map(&Disp, Off, USER_HEAP + 0x5000, 0x2000) == 0);
	assert(SimBar1Translate(S, Off + 0x1004, &V) && V == USER_HEAP + 0x6004);
	assert(nv_bar1_unmap(&Disp, Off, 0x2000) == 0);
	assert(!SimBar1Translate(S, Off, &V) && !SimBar1Translate(S, Off + 0x1000, &V));
	assert(nv_bar1_unmap(&Disp, 0, 0x1000) == -EINVAL);          /* scanout */
	assert(nv_bar1_unmap(&Disp, Off, 0x800) == -EINVAL);
	assert(nv_bar1_unmap(&Disp, Disp.bar1_size, 0x1000) == -EINVAL); /* past the limit */
	assert(SimBar1Translate(S, 0, &V) && V == NV_SURFACE_VRAM);
	Down();
	printf("bar1: ok\n");
}

int
main(void)
{
	TestBar1();
	TestMesaFlow();
	TestRefusals();
	TestIsolation();
	TestBusy();
	TestExhaustion();
	printf("test_ndrm: all tests passed\n");
	return 0;
}
