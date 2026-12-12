/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "layout.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct
{
    uint64_t BootHart;
    uint64_t HartMask;
    unsigned HartCount;
    uint64_t RamStart;
    uint64_t RamBytes;
    uint32_t Timebase;
    uint64_t InitrdStart;
    uint64_t InitrdEnd;
} RV_BOOT_INFO;

extern RV_BOOT_INFO RvBootInfo;
bool RvReadFdt(const void *Tree, RV_BOOT_INFO *Info);
void RvDropIdentityMapping(void);
void RvEnterPe(void);
void HalpPrint(const char *Text);
void HalpPrintNumber(uint64_t Value);
_Noreturn void HalpStop(const char *Failure);
long HalpSetTimer(uint64_t Deadline);
uint64_t HalpReadTime(void);
void HalpInitializeClock(void);
uint64_t HalpClockTicks(void);
long HalpStartHart(uint64_t Hart, uintptr_t Entry, uint64_t Opaque);
long HalpSendIpi(uint64_t HartMask);
void KiRiscvInitializeHarts(void);

typedef struct
{
    uint64_t Frequency;
    uint64_t HartCount;
} RV_USER_INFO;
