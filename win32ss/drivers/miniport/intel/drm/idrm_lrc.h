/* SPDX-License-Identifier: MIT
 * What the engines read: the image of a context and the commands of a request.
 * For Broadwell (generation 8) and Tiger Lake to Raptor Lake (12).
 */
#pragma once
#include "idrm_core.h"

#define IDRM_RENDER_BASE 0x2000u
#define IDRM_COPY_BASE 0x22000u

#define IDRM_LRC_PAGE 1024u             /* dwords */
#define IDRM_LRC_MAX_PAGES 21u
#define IDRM_LRC_REQUEST 64u            /* dwords that a request takes at most */
#define IDRM_LRC_CONTEXT_WA 32u
#define IDRM_LRC_INDIRECT 48u

/* Indices of values in the second page */
#define IDRM_LRC_HEAD 5u
#define IDRM_LRC_TAIL 7u

typedef struct
{
    IDRM_U32 Generation;                /* 8 or 12 */
    int Copy;                           /* or render */
    int Gt3;                            /* of generation 8 */
    IDRM_U32 Fence;                     /* where sequence numbers go; global GTT, 64-byte aligned */
    IDRM_U32 Scratch;                   /* a qword for generation 8; global GTT */
} IDRM_LRC_ENGINE;

/* The size of a context's state */
IDRM_U32 IdrmLrcPages(const IDRM_LRC_ENGINE *E);
/* Fills in the state, which is zeroed or, unless First, a copy of what an engine
 * saved. First: the engine loads only the registers written here. Indirect:
 * global GTT address of the batch of IdrmLrcIndirect8, for generation 8 render. */
void IdrmLrcBuild(const IDRM_LRC_ENGINE *E, IDRM_U32 *State, IDRM_U32 StateGgtt, IDRM_U32 RingGgtt,
                  IDRM_U32 RingBytes, IDRM_U64 Root, int First, IDRM_U32 Indirect, IDRM_U32 IndirectBytes);
/* The batch that generation 8 runs while it loads a render context. Returns bytes. */
IDRM_U32 IdrmLrcIndirect8(const IDRM_LRC_ENGINE *E, IDRM_U32 *Batch);
/* The registers to set once in a context. Returns dwords. */
IDRM_U32 IdrmLrcContextWa(const IDRM_LRC_ENGINE *E, IDRM_U32 *Out);
/* Flushes, runs the batch unless it is 0, and writes Sequence. Returns dwords, an
 * even number. *Tail: where the tail goes; behind it are commands that only make
 * a later tail differ from the head. */
IDRM_U32 IdrmLrcRequest(const IDRM_LRC_ENGINE *E, IDRM_U32 *Out, IDRM_U64 Batch, IDRM_U32 Sequence, IDRM_U32 *Tail);
/* The lower half of a context descriptor */
IDRM_U32 IdrmLrcDescriptor(const IDRM_LRC_ENGINE *E, IDRM_U32 StateGgtt);
