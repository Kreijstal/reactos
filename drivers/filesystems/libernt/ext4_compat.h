/* Private WDK declarations needed by the external ext4 driver. */
#pragma once
/* On NT 5.2 use the static UTF-8 conversion in ntoskrnl_vista.
 * Do not declare it as an import from the kernel. */
#ifdef EXT4_LOCAL_UTF8
#define RtlUTF8ToUnicodeN Ext4UnusedUtf8Import
#define RtlUnicodeToUTF8N Ext4UnusedUnicodeImport
#endif
#include <ntifs.h>
#ifdef EXT4_LOCAL_UTF8
#undef RtlUTF8ToUnicodeN
#undef RtlUnicodeToUTF8N
NTSTATUS NTAPI RtlUnicodeToUTF8N(PCHAR, ULONG, PULONG, PCWCH, ULONG);
NTSTATUS NTAPI RtlUTF8ToUnicodeN(PWSTR, ULONG, PULONG, PCCH, ULONG);
#endif

/* Microsoft [MS-FSCC] 2.1.2.1, Reparse Tags */
#ifndef IO_REPARSE_TAG_LX_SYMLINK
#define IO_REPARSE_TAG_LX_SYMLINK 0xA000001DL
#define IO_REPARSE_TAG_LX_FIFO    0x80000024L
#define IO_REPARSE_TAG_LX_CHR     0x80000025L
#define IO_REPARSE_TAG_LX_BLK     0x80000026L
#endif
#ifndef IO_REPARSE_TAG_AF_UNIX
#define IO_REPARSE_TAG_AF_UNIX    0x80000023L
#endif

/* FILE_ID_INFORMATION (ntifs.h), with its 128-bit identifier. */
typedef struct _EXT4_FILE_ID_INFORMATION
{
    ULONGLONG VolumeSerialNumber;
    struct { UCHAR Identifier[16]; } FileId;
} EXT4_FILE_ID_INFORMATION, *PEXT4_FILE_ID_INFORMATION;
C_ASSERT(sizeof(EXT4_FILE_ID_INFORMATION) == 24);
#define FILE_ID_INFORMATION EXT4_FILE_ID_INFORMATION
#define PFILE_ID_INFORMATION PEXT4_FILE_ID_INFORMATION
