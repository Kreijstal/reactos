/* SPDX-License-Identifier: MIT */
#ifndef __NVBIOS_INIT_H__
#define __NVBIOS_INIT_H__

struct nvbios_init {
	struct nvkm_subdev *subdev;
	u32 offset;

	struct dcb_output *outp;
	int or;
	int link;
	int head;

	/* internal state used during parsing */
	u8 execute;
	u32 nested;
	u32 repeat;
	u32 repend;
	u32 ramcfg;
};

static inline void
nvbios_init_ctor(struct nvbios_init *init, struct nvkm_subdev *subdev, u32 offset)
{
	memset(init, 0, sizeof(*init));
	init->subdev = subdev;
	init->offset = offset;
	init->or = -1;
	init->link = 0;
	init->head = -1;
	init->execute = 1;
}
int nvbios_exec(struct nvbios_init *);

int nvbios_post(struct nvkm_subdev *, bool execute);
#endif
