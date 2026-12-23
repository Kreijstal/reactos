/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Linux kernel primitives for the vendored r8152 hardware code
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 */

#include "r8152_compat.h"

#ifdef R8152_HOST_TEST
#include <stdarg.h>
#include <unistd.h>

void *r8152_compat_zalloc(size_t size) { return calloc(1, size); }
void r8152_compat_free(void *p) { free(p); }
void r8152_compat_udelay(unsigned long us) { (void)us; }
void r8152_compat_msleep(unsigned int ms) { (void)ms; }

void r8152_compat_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
#else
#include <stdarg.h>

#define R8152_TAG 'tNsU'

void *r8152_compat_zalloc(size_t size)
{
    void *p = ExAllocatePoolWithTag(NonPagedPool, size, R8152_TAG);
    if (p)
        RtlZeroMemory(p, size);
    return p;
}

void r8152_compat_free(void *p)
{
    if (p)
        ExFreePoolWithTag(p, R8152_TAG);
}

/* Every caller runs at PASSIVE_LEVEL (r8152_hw.h).  Short waits spin,
 * like udelay; the rest sleep. */
void r8152_compat_udelay(unsigned long us)
{
    LARGE_INTEGER Interval;

    if (us < 50)
    {
        KeStallExecutionProcessor(us);
        return;
    }
    Interval.QuadPart = -10LL * (LONGLONG)us;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

void r8152_compat_msleep(unsigned int ms)
{
    r8152_compat_udelay((unsigned long)ms * 1000);
}

void r8152_compat_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vDbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_ERROR_LEVEL, fmt, ap);
    va_end(ap);
}
#endif

/* ether_crc(): CRC-32 of the address, most significant bit first. */
u32 r8152_ether_crc(int length, const unsigned char *data)
{
    u32 crc = 0xffffffff;

    while (--length >= 0)
    {
        unsigned char current_octet = *data++;
        int bit;

        for (bit = 0; bit < 8; bit++, current_octet >>= 1)
            crc = (crc << 1) ^ (((crc >> 31) ^ (current_octet & 1)) ? 0x04c11db7 : 0);
    }
    return crc;
}
