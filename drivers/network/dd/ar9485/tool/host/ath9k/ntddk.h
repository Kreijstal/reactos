/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Host stand-in for <ntddk.h>, so the ath9k hardware layer
 *              (drivers/network/dd/ar9485/ath9k) builds and runs as an
 *              ordinary program against a simulated register file.  Only
 *              what that layer and linux-compat.h use is provided.  Register
 *              accesses land in HostRegRead()/HostRegWrite(), which the test
 *              defines.
 */

#ifndef _AR9485_HOST_NTDDK_H_
#define _AR9485_HOST_NTDDK_H_

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* linux-compat.h defines its own. */
#undef __always_inline

typedef uint8_t  UINT8,  UCHAR,  *PUCHAR, BOOLEAN;
typedef int8_t   INT8,   CHAR,   CCHAR;
typedef uint16_t UINT16, USHORT, *PUSHORT;
typedef int16_t  INT16,  SHORT;
typedef uint32_t UINT32, ULONG,  *PULONG;
typedef int32_t  INT32,  LONG;
typedef uint64_t UINT64, ULONG64, ULONGLONG;
typedef int64_t  INT64,  LONGLONG, LONG64;
typedef size_t   SIZE_T;
typedef void     VOID, *PVOID;
typedef UCHAR    KIRQL, *PKIRQL;
typedef uintptr_t KSPIN_LOCK, *PKSPIN_LOCK;
typedef union { struct { ULONG LowPart; LONG HighPart; } u; LONGLONG QuadPart; } LARGE_INTEGER;

#ifndef TRUE
#define TRUE  1
#define FALSE 0
#endif

#define NTAPI
#define FORCEINLINE static inline
#define NonPagedPool 0
#define KernelMode   0

#define _In_
#define _In_opt_
#define _Out_
#define _Inout_
#define _Out_writes_bytes_(n)
#define _In_reads_bytes_(n)

#define C_ASSERT(e)              _Static_assert(e, #e)
#define FIELD_OFFSET(t, f)       ((LONG)offsetof(t, f))
#define UNREFERENCED_PARAMETER(p) ((void)(p))
#define NT_ASSERT(e)             do { if (!(e)) { fprintf(stderr, "NT_ASSERT %s\n", #e); abort(); } } while (0)

#define RtlZeroMemory(d, n)      memset((d), 0, (n))
#define RtlCopyMemory(d, s, n)   memcpy((d), (s), (n))
#define RtlCompareMemory(a, b, n) ((SIZE_T)(memcmp((a), (b), (n)) == 0 ? (n) : 0))

#define ExAllocatePoolWithTag(t, n, tag) malloc(n)
#define ExFreePoolWithTag(p, tag)        free(p)

extern unsigned long long HostStalledMicroseconds;
#define KeStallExecutionProcessor(us)    (HostStalledMicroseconds += (us))
#define KeDelayExecutionThread(m, a, i)  ((void)0)
#define KeAcquireSpinLock(l, irql)       (*(irql) = 0, (void)(l))
#define KeReleaseSpinLock(l, irql)       ((void)(l), (void)(irql))
#define KeGetCurrentIrql()               ((KIRQL)0)
#define KeRaiseIrql(irql, old)           (*(old) = 0, (void)(irql))
#define KeLowerIrql(irql)                ((void)(irql))
#define KeAcquireSpinLockAtDpcLevel(l)   ((void)(l))
#define KeReleaseSpinLockFromDpcLevel(l) ((void)(l))

ULONG HostRegRead(volatile ULONG *Address);
void HostRegWrite(volatile ULONG *Address, ULONG Value);
#define READ_REGISTER_ULONG(a)      HostRegRead(a)
#define WRITE_REGISTER_ULONG(a, v)  HostRegWrite((a), (v))

int HostDbgPrint(const char *Format, ...);
#define DbgPrint HostDbgPrint

#endif /* _AR9485_HOST_NTDDK_H_ */
