/* SPDX-License-Identifier: GPL-3.0-or-later
 * Fixed-width equivalent types for the standalone codec and wire tests.
 * This directory is never on a driver include path.
 */
#pragma once
#include <stdint.h>
#include <string.h>

typedef void VOID;
typedef int8_t CHAR;
typedef uint8_t UCHAR, BOOLEAN, *PUCHAR;
typedef uint16_t USHORT, WCHAR;
typedef int16_t SHORT;
typedef int32_t LONG, *PLONG;
typedef uint32_t ULONG;
typedef int64_t LONGLONG, *PLONGLONG;
typedef uint64_t ULONGLONG;
typedef struct { uint8_t data[16]; } GUID;
#define FALSE 0
#define TRUE 1
#define min(a,b) ((a) < (b) ? (a) : (b))
#define _In_
#define _Inout_
#define _Out_
#define _In_reads_(size)
#define _In_reads_bytes_(size)
#define _Out_writes_(size)
#define _Out_writes_bytes_(size)
