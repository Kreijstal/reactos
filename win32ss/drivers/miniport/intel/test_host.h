/* Just enough of the Windows types to build the driver's portable parts on the host.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t UCHAR, *PUCHAR, BOOLEAN;
typedef uint16_t USHORT;
typedef int32_t LONG;
typedef uint32_t ULONG, *PULONG;
typedef uint64_t ULONGLONG;
typedef void VOID;
#define TRUE 1
#define FALSE 0
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlZeroMemory(p, n) memset(p, 0, n)
#define VP_PRINT(...) ((void)0)
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
static inline size_t RtlCompareMemory(const void *a, const void *b, size_t n)
{
    size_t i;
    for (i = 0; i < n && ((const char *)a)[i] == ((const char *)b)[i]; ++i);
    return i;
}
