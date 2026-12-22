/* SPDX-License-Identifier: GPL-2.0-or-later
 * Trinity/Richland DMA0. See Linux radeon ni_dma.c (cayman_dma_resume),
 * nid.h, evergreen.c and the ATOM VRAM_UsageByFirmware table.
 * Firmware owns memory-controller setup. Use only its linear VMID 0 VRAM
 * window, with direct inline commands, no IBs, IRQs, GART or host DMA.
 */
#ifndef RADEON_HOST_TEST
#include "radeon.h"
#define DmaRead(P) READ_REGISTER_ULONG((PULONG)(P))
#define DmaWrite(P,V) WRITE_REGISTER_ULONG((PULONG)(P), (V))
#define DmaDelay() VideoPortStallExecution(1)
#endif
#include "aruba.h"
#include "radeon_regs.h"

#define SRBM_STATUS2                    0x0ec4
#define DMA_BUSY                        (1u << 5)
#define DMA1_BUSY                       (1u << 6)
#define VM_CONTEXT0_CNTL                0x1410
#define HDP_NONSURFACE_BASE             0x2c04
#define HDP_MEM_COHERENCY_FLUSH_CNTL    0x5480
#define DMA_RB_CNTL                     0xd000
#define DMA_RB_BASE                     0xd004
#define DMA_RB_RPTR                     0xd008
#define DMA_RB_WPTR                     0xd00c
#define DMA_IB_CNTL                     0xd024
#define DMA_CNTL                        0xd02c
#define DMA_STATUS_REG                  0xd034
#define DMA_SEM_INCOMPLETE_TIMER_CNTL   0xd044
#define DMA_SEM_WAIT_FAIL_TIMER_CNTL    0xd048
#define DMA1_RB_CNTL                    0xd800
#define DMA_IDLE                        1u
#define DMA_RB_ENABLE                   1u
#define DMA_RB_SIZE                     (RADEON_RING_LOG2 << 1)
#define CMD_VMID_FORCE                  (1u << 31)
#define DMA_INT_AND_SWAP                ((1u << 28) | 0x1fu)

#define REG(A, Off) ((A)->Regs + (Off) / 4)
#define RD(A, Off) DmaRead(REG(A, Off))
#define WR(A, Off, Value) DmaWrite(REG(A, Off), (Value))

static int
ArubaReject(ARUBA_DMA *A, const char *Reason)
{
    if (A)
        A->Failure = Reason;
#ifndef RADEON_HOST_TEST
    DbgPrint("radeonfb: Aruba DMA0 disabled (%s)\n", Reason);
#endif
    return 0;
}

int
RadeonArubaBoard(ULONG Family, ULONG Vendor, ULONG Device, ULONG SubVendor, ULONG SubDevice)
{
    return Family == CHIP_ARUBA && Vendor == 0x1002 && Device == 0x990d &&
           SubVendor == 0x1043 && SubDevice == 0x21ad;
}

static ULONG
ReadLE16(const unsigned char *P)
{
    return P[0] | ((ULONG)P[1] << 8);
}

/* ATOM 1.4 changed start offsets from bytes to KiB. 1.5 also reserves
 * driver scratch immediately below the firmware block. With an unset
 * start, reserve both at the top. Returns where they begin, the end of
 * the VRAM a driver may use; 0 for malformed or unknown tables. */
static ULONGLONG
ArubaFirmwareEnd(const unsigned char *Rom, ULONG Length, ULONG Master, ULONG Index,
                 ULONGLONG Vram)
{
    ULONG Size, Table, Revision, Start;
    ULONGLONG Firmware, Scratch, Limit;

    if (!Rom || Master > Length || Length - Master < 6)
        return 0;
    Size = ReadLE16(Rom + Master);
    if (Size < 6 || Size > Length - Master || Index >= (Size - 4) / 2)
        return 0;
    Table = ReadLE16(Rom + Master + 4 + Index * 2);
    if (!Table || Table > Length || Length - Table < 12)
        return 0;
    Size = ReadLE16(Rom + Table);
    Revision = Rom[Table + 3];
    if (Size < 12 || Size > Length - Table || Rom[Table + 2] != 1 ||
        !Revision || Revision > 5)
        return 0;
    Start = ReadLE16(Rom + Table + 4) | (ReadLE16(Rom + Table + 6) << 16);
    Firmware = ReadLE16(Rom + Table + 8) * 1024u;
    Scratch = Revision == 5 ? ReadLE16(Rom + Table + 10) * 1024u : 0;
    Limit = Revision >= 4 ? (ULONGLONG)(Start & 0x3fffffffu) << 10 : Start;
    if (Firmware > Vram || Limit > Vram - Firmware)
        return 0;
    if (!Limit)
        Limit = Vram - Firmware;
    return Scratch < Limit ? Limit - Scratch : 0;
}

static int
ArubaLayout(ARUBA_DMA *A)
{
    return RD(A, MC_VM_FB_LOCATION) == A->Location &&
           RD(A, CONFIG_MEMSIZE) == A->MemSize &&
           RD(A, HDP_NONSURFACE_BASE) == (ULONG)(A->VramBase >> 8) &&
           (RD(A, VM_CONTEXT0_CNTL) & 1) == (ULONG)!!A->Gart;
}

static int
ArubaIdle(ARUBA_DMA *A)
{
    ULONG Status = RD(A, DMA_STATUS_REG);
    return Status != ~0u && (Status & DMA_IDLE) && !(RD(A, SRBM_STATUS2) & DMA_BUSY);
}

static int
ArubaVacant(ARUBA_DMA *A)
{
    return !(RD(A, DMA_RB_CNTL) & DMA_RB_ENABLE) &&
           !(RD(A, DMA1_RB_CNTL) & DMA_RB_ENABLE) &&
           !(RD(A, SRBM_STATUS2) & DMA1_BUSY) &&
           RD(A, DMA_RB_RPTR) == RD(A, DMA_RB_WPTR) && ArubaIdle(A);
}

int
RadeonArubaPlan(ARUBA_DMA *A, volatile ULONG *Regs, ULONG RegBytes,
                ULONG Aperture, ULONG Mapped, ULONG Required,
                const unsigned char *Bios, ULONG Length, ULONG Master, ULONG Index)
{
    ULONGLONG End, Size;
    ULONG Offset;

    if (!A || A->Offset || !Regs ||
        RegBytes < EVERGREEN_CRTC_CONTROL + EVERGREEN_CRTC3_REGISTER_OFFSET + 4 ||
        Mapped > Aperture || Mapped <= ARUBA_DMA_BYTES || !Required)
        return ArubaReject(A, "invalid resource ranges");
    Offset = (Mapped - ARUBA_DMA_BYTES) & ~4095u;
    if (Offset < Required)
        return ArubaReject(A, "insufficient space above scanout and cursor");
    A->Regs = Regs;
    A->Location = RD(A, MC_VM_FB_LOCATION);
    A->VramBase = (ULONGLONG)(A->Location & 0xffff) << 24;
    End = (ULONGLONG)((A->Location >> 16) + 1) << 24;
    A->MemSize = RD(A, CONFIG_MEMSIZE);
    Size = (ULONGLONG)A->MemSize << 20;
    if (A->Location == ~0u || End <= A->VramBase || Size > End - A->VramBase || Mapped > Size)
        return ArubaReject(A, "VRAM size and MC window disagree");
    if (!ArubaLayout(A))
        return ArubaReject(A, "HDP base mismatch or VM context 0 in use");
    if (!ArubaVacant(A))
        return ArubaReject(A, "DMA engine already enabled or busy");
    A->Usable = ArubaFirmwareEnd(Bios, Length, Master, Index, Size);
    if (Mapped > A->Usable)
    {
        A->Usable = 0;
        return ArubaReject(A, "invalid or overlapping ATOM VRAM reservation");
    }
    A->Offset = Offset;
    A->Failure = NULL;
    return 1;
}

static int
ArubaScanout(ARUBA_DMA *A, ULONG Width, ULONG Height, ULONG Pitch)
{
    const ULONG Running = EVERGREEN_CRTC_MASTER_EN | DCE6_CRTC_CURRENT_MASTER_EN;
    const ULONG Format = EVERGREEN_GRPH_DEPTH(EVERGREEN_GRPH_DEPTH_32BPP) |
                         EVERGREEN_GRPH_FORMAT(EVERGREEN_GRPH_FORMAT_ARGB8888) |
                         EVERGREEN_GRPH_ARRAY_MODE(EVERGREEN_GRPH_ARRAY_LINEAR_ALIGNED);
    ULONG Control = RD(A, EVERGREEN_CRTC_CONTROL);
    return Control != ~0u && (Control & Running) &&
           !(RD(A, EVERGREEN_CRTC_CONTROL + EVERGREEN_CRTC1_REGISTER_OFFSET) & Running) &&
           !(RD(A, EVERGREEN_CRTC_CONTROL + EVERGREEN_CRTC2_REGISTER_OFFSET) & Running) &&
           !(RD(A, EVERGREEN_CRTC_CONTROL + EVERGREEN_CRTC3_REGISTER_OFFSET) & Running) &&
           RD(A, EVERGREEN_GRPH_ENABLE) == 1 && RD(A, EVERGREEN_GRPH_CONTROL) == Format &&
           RD(A, EVERGREEN_GRPH_PRIMARY_SURFACE_ADDRESS) == (ULONG)A->VramBase &&
           RD(A, EVERGREEN_GRPH_PRIMARY_SURFACE_ADDRESS_HIGH) == (ULONG)(A->VramBase >> 32) &&
           RD(A, EVERGREEN_GRPH_SECONDARY_SURFACE_ADDRESS) == (ULONG)A->VramBase &&
           RD(A, EVERGREEN_GRPH_SECONDARY_SURFACE_ADDRESS_HIGH) == (ULONG)(A->VramBase >> 32) &&
           RD(A, EVERGREEN_GRPH_PITCH) == Pitch / 4 &&
           !RD(A, EVERGREEN_GRPH_SURFACE_OFFSET_X) && !RD(A, EVERGREEN_GRPH_SURFACE_OFFSET_Y) &&
           !RD(A, EVERGREEN_GRPH_X_START) && !RD(A, EVERGREEN_GRPH_Y_START) &&
           RD(A, EVERGREEN_GRPH_X_END) == Width && RD(A, EVERGREEN_GRPH_Y_END) == Height;
}

static ULONG
ArubaRingBase(ARUBA_DMA *A)
{
    return (ULONG)((A->VramBase + A->Offset) >> 8);
}

/* Hand back the firmware's DMA0 registers, but leave its interrupt enables
 * off, as Linux cayman_dma_stop does after cayman_dma_resume cleared them:
 * nothing services DMA0 interrupts, and CTXEMPTY_INT_ENABLE on an engine
 * that has run a ring latches an interrupt that keeps DMA_IDLE clear until
 * a soft reset. Each later start then refused the engine as busy, so DMA0
 * died at the first mode change (bug 1817, the X550DP). */
static int
ArubaRestore(ARUBA_DMA *A)
{
    ULONG Dma = A->SavedDma & ~DMA_INT_AND_SWAP;
    WR(A, DMA_RB_BASE, A->SavedBase);
    WR(A, DMA_RB_RPTR, A->SavedPointer);
    WR(A, DMA_RB_WPTR, A->SavedPointer);
    WR(A, DMA_IB_CNTL, A->SavedIb);
    WR(A, DMA_CNTL, Dma);
    WR(A, DMA_SEM_INCOMPLETE_TIMER_CNTL, A->SavedIncomplete);
    WR(A, DMA_SEM_WAIT_FAIL_TIMER_CNTL, A->SavedWait);
    WR(A, DMA_RB_CNTL, A->SavedControl);
    return RD(A, DMA_RB_CNTL) == A->SavedControl &&
           RD(A, DMA_RB_BASE) == A->SavedBase &&
           RD(A, DMA_RB_RPTR) == A->SavedPointer && RD(A, DMA_RB_WPTR) == A->SavedPointer &&
           RD(A, DMA_IB_CNTL) == A->SavedIb && RD(A, DMA_CNTL) == Dma &&
           RD(A, DMA_SEM_INCOMPLETE_TIMER_CNTL) == A->SavedIncomplete &&
           RD(A, DMA_SEM_WAIT_FAIL_TIMER_CNTL) == A->SavedWait;
}

static int
ArubaOwnsRing(ARUBA_DMA *A)
{
    return RD(A, DMA_RB_BASE) == ArubaRingBase(A) &&
           RD(A, DMA_RB_CNTL) == (DMA_RB_SIZE | DMA_RB_ENABLE);
}

/* Never modify a replacement owner's registers. If the engine cannot
 * drain, disable fetching but quarantine its pages until a hardware reset. */
static int
ArubaRelease(ARUBA_DMA *A, int ProbeOnly)
{
    const char *Reason;
    ULONG I, Settle;
    if (!A->Owned)
        return !A->Uncertain;

    A->Queue.Memory = NULL;
    if (A->Queue.Fault)
        A->Blocked = 1;
    Reason = "ring taken over";
    if (!ArubaOwnsRing(A))
        goto Uncertain;
    for (I = 0; I < 2000; ++I)
    {
        if (RD(A, DMA_RB_RPTR) == RD(A, DMA_RB_WPTR) && ArubaIdle(A))
            break;
        DmaDelay();
    }
    Reason = "ring taken over while draining";
    if (!ArubaOwnsRing(A))
        goto Uncertain;
    WR(A, DMA_RB_CNTL, DMA_RB_SIZE);
    Reason = "ring disable refused";
    if (RD(A, DMA_RB_CNTL) != DMA_RB_SIZE)
        goto Uncertain;
    /* With fetching off, the engine going idle is what makes the pages and
     * registers safe to hand back, so wait for that. One read here failed
     * every mode change on the X550DP (bug 1817): RPTR == WPTR and idle
     * again by the time the failure was printed. */
    for (Settle = 0; Settle < 2000 && !ArubaIdle(A); ++Settle)
        DmaDelay();
#ifndef RADEON_HOST_TEST
    DbgPrint("radeonfb: Aruba DMA0 release: drain %lu polls, settle %lu polls\n", I, Settle);
#endif
    if (Settle == 2000)
    {
        /* During activation the only possible outstanding writes target
         * private pages. GDI can continue using the disjoint framebuffer. */
        Reason = "engine not idle after the ring was disabled";
        if (!ProbeOnly)
            goto Uncertain;
        A->Blocked = 1;
        A->Owned = 0;
        return 1;
    }

    Reason = "register restore failed";
    if (!ArubaRestore(A))
        goto Uncertain;
    A->Owned = 0;
    return 1;

Uncertain:
    A->Failure = Reason;
#ifndef RADEON_HOST_TEST
    DbgPrint("radeonfb: Aruba DMA0 release failed (%s): RB_CNTL %08lx BASE %08lx RPTR %08lx WPTR %08lx "
             "STATUS %08lx SRBM_STATUS2 %08lx IB_CNTL %08lx DMA_CNTL %08lx SEM %08lx %08lx; saved %08lx %08lx "
             "%08lx %08lx %08lx %08lx %08lx\n", Reason,
             RD(A, DMA_RB_CNTL), RD(A, DMA_RB_BASE), RD(A, DMA_RB_RPTR), RD(A, DMA_RB_WPTR),
             RD(A, DMA_STATUS_REG), RD(A, SRBM_STATUS2), RD(A, DMA_IB_CNTL), RD(A, DMA_CNTL),
             RD(A, DMA_SEM_INCOMPLETE_TIMER_CNTL), RD(A, DMA_SEM_WAIT_FAIL_TIMER_CNTL),
             A->SavedControl, A->SavedBase, A->SavedPointer, A->SavedIb, A->SavedDma,
             A->SavedIncomplete, A->SavedWait);
#endif
    A->Blocked = A->Uncertain = 1;
    A->Owned = 0;
    return 0;
}

int
RadeonArubaStop(ARUBA_DMA *A)
{
    return ArubaRelease(A, 0);
}

int
RadeonArubaReady(ARUBA_DMA *A)
{
    if (!A->Owned || !A->Queue.Memory)
        return 0;
    if (!A->Queue.Fault && ArubaLayout(A) && ArubaOwnsRing(A) &&
        RD(A, DMA_IB_CNTL) == CMD_VMID_FORCE &&
        RD(A, DMA_CNTL) == (A->SavedDma & ~DMA_INT_AND_SWAP))
        return 1;
    A->Blocked = 1;
    RadeonArubaStop(A);
    return 0;
}

int
RadeonArubaStart(ARUBA_DMA *A, ULONG Width, ULONG Height, ULONG Pitch, ULONG Bytes)
{
    if (!A->Offset || !A->Memory || A->Blocked || A->Owned ||
        !Width || !Height || (Pitch & 255) || Width > Pitch / 4 ||
        (ULONGLONG)Pitch * Height > Bytes || Bytes > A->Offset)
        return 0;
    if (!ArubaLayout(A) || !ArubaVacant(A))
        return ArubaReject(A, "VRAM layout or DMA ownership changed");
    if (!ArubaScanout(A, Width, Height, Pitch))
        return ArubaReject(A, "CRTC0 scanout validation failed");

    A->SavedControl = RD(A, DMA_RB_CNTL);
    A->SavedBase = RD(A, DMA_RB_BASE);
    A->SavedPointer = RD(A, DMA_RB_RPTR);
    A->SavedIb = RD(A, DMA_IB_CNTL);
    A->SavedDma = RD(A, DMA_CNTL);
    A->SavedIncomplete = RD(A, DMA_SEM_INCOMPLETE_TIMER_CNTL);
    A->SavedWait = RD(A, DMA_SEM_WAIT_FAIL_TIMER_CNTL);
    if ((A->SavedControl & DMA_RB_ENABLE) || (A->SavedPointer & ~0x3fffcu) ||
        !ArubaVacant(A))
        return ArubaReject(A, "invalid or changing ring state");

    WR(A, DMA_SEM_INCOMPLETE_TIMER_CNTL, 0);
    WR(A, DMA_SEM_WAIT_FAIL_TIMER_CNTL, 0);
    WR(A, DMA_RB_CNTL, DMA_RB_SIZE);
    WR(A, DMA_RB_RPTR, 0);
    WR(A, DMA_RB_WPTR, 0);
    WR(A, DMA_RB_BASE, ArubaRingBase(A));
    WR(A, DMA_IB_CNTL, CMD_VMID_FORCE);
    WR(A, DMA_CNTL, A->SavedDma & ~DMA_INT_AND_SWAP);

    /* Verify the disabled ring and both empty pointers before enabling fetch. */
    if (RD(A, DMA_RB_CNTL) != DMA_RB_SIZE ||
        RD(A, DMA_RB_BASE) != ArubaRingBase(A) ||
        RD(A, DMA_IB_CNTL) != CMD_VMID_FORCE ||
        RD(A, DMA_CNTL) != (A->SavedDma & ~DMA_INT_AND_SWAP) ||
        !RadeonDmaBind(&A->Queue, CHIP_ARUBA, A->Memory, A->VramBase + A->Offset,
                       REG(A, DMA_RB_RPTR), REG(A, DMA_RB_WPTR),
                       A->VramBase, Width, Height, Pitch, Bytes))
        goto Failed;

    A->Queue.HdpFlush = REG(A, HDP_MEM_COHERENCY_FLUSH_CNTL);
    WR(A, DMA_RB_CNTL, DMA_RB_SIZE | DMA_RB_ENABLE);
    if (!(RD(A, DMA_RB_CNTL) & DMA_RB_ENABLE))
        goto Failed;
    A->Owned = 1;
    if (!RadeonArubaReady(A))
        return ArubaReject(A, "DMA0 ring ownership changed");
    if (!RadeonDmaProbe(&A->Queue))
    {
        ArubaRelease(A, 1);
        return ArubaReject(A, "private WRITE or FENCE failed");
    }
    A->Failure = NULL;
    return 1;

Failed:
    A->Queue.Memory = NULL;
    A->Blocked = 1;
    if ((RD(A, DMA_RB_CNTL) & DMA_RB_ENABLE) || !ArubaRestore(A))
        A->Uncertain = 1;
    return ArubaReject(A, "ring setup readback failed");
}
