/*
 * Copyright (C) 1998-2005 ReactOS Team (and the authors from the programmers section)
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 *
 *
 * PROJECT:         ReactOS kernel
 * PURPOSE:         Implements section objects
 *
 * PROGRAMMERS:     Rex Jolliff
 *                  David Welch
 *                  Eric Kohl
 *                  Emanuele Aliberti
 *                  Eugene Ingerman
 *                  Casper Hornstrup
 *                  KJK::Hyperion
 *                  Guido de Jong
 *                  Ge van Geldorp
 *                  Royce Mitchell III
 *                  Filip Navara
 *                  Aleksey Bragin
 *                  Jason Filby
 *                  Thomas Weidenmueller
 *                  Gunnar Andre' Dalsnes
 *                  Mike Nordell
 *                  Alex Ionescu
 *                  Gregor Anich
 *                  Steven Edwards
 *                  Herve Poussineau
 */

/* INCLUDES *****************************************************************/

#include <ntoskrnl.h>
#include <cache/newcc.h>
#include <cache/section/newmm.h>
#define NDEBUG
#include <debug.h>
#include <reactos/exeformat.h>

#include "ARM3/miarm.h"

#undef MmSetPageEntrySectionSegment
#define MmSetPageEntrySectionSegment(S,O,E) \
        _MmSetPageEntrySectionSegment((S),(O),(E),__FILE__,__LINE__)

extern MMSESSION MmSession;

static LARGE_INTEGER TinyTime = {{-1L, -1L}};

#ifndef NEWCC
KEVENT MmWaitPageEvent;

VOID
NTAPI
_MmLockSectionSegment(PMM_SECTION_SEGMENT Segment, const char *file, int line)
{
    //DPRINT("MmLockSectionSegment(%p,%s:%d)\n", Segment, file, line);
    ExAcquireFastMutex(&Segment->Lock);
    Segment->Locked = TRUE;
}

VOID
NTAPI
_MmUnlockSectionSegment(PMM_SECTION_SEGMENT Segment, const char *file, int line)
{
    ASSERT(Segment->Locked);
    Segment->Locked = FALSE;
    ExReleaseFastMutex(&Segment->Lock);
    //DPRINT("MmUnlockSectionSegment(%p,%s:%d)\n", Segment, file, line);
}
#endif

static
BOOLEAN
MiIsArm3DataSectionObject(
    _In_ PVOID DataSectionObject)
{
    PCONTROL_AREA ControlArea = DataSectionObject;
    PSEGMENT Segment;

    if ((ULONG_PTR)ControlArea < (ULONG_PTR)MmSystemRangeStart)
        return FALSE;

    if (!MmIsAddressValid(ControlArea))
        return FALSE;

    /*
     * ARM3 stores a CONTROL_AREA in DataSectionObject.  The legacy section
     * code stores an MM_SECTION_SEGMENT there, whose first field is a small
     * reference count rather than a kernel pointer.
     */
    Segment = ControlArea->Segment;
    if ((ULONG_PTR)Segment < (ULONG_PTR)MmSystemRangeStart)
        return FALSE;

    if (!MmIsAddressValid(Segment))
        return FALSE;

    return Segment->ControlArea == ControlArea;
}

static
PMM_SECTION_SEGMENT
MiGrabDataSection(PSECTION_OBJECT_POINTERS SectionObjectPointer)
{
    KIRQL OldIrql = MiAcquirePfnLock();
    PMM_SECTION_SEGMENT Segment = NULL;

    while (TRUE)
    {
        Segment = SectionObjectPointer->DataSectionObject;
        if (!Segment)
            break;

        if (MiIsArm3DataSectionObject(Segment))
        {
            Segment = NULL;
            break;
        }

        if (Segment->SegFlags & (MM_SEGMENT_INCREATE | MM_SEGMENT_INDELETE))
        {
            MiReleasePfnLock(OldIrql);
            KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);
            OldIrql = MiAcquirePfnLock();
            continue;
        }

        ASSERT(Segment->SegFlags & MM_DATAFILE_SEGMENT);
        InterlockedIncrement64(&Segment->RefCount);
        break;
    }

    MiReleasePfnLock(OldIrql);

    return Segment;
}

static
BOOLEAN
MiIsDataSegmentUnused(
    _In_ PMM_SECTION_SEGMENT Segment)
{
    MI_ASSERT_PFN_LOCK_HELD();
    return Segment->SectionCount == 0 && Segment->UserMapCount == 0 && Segment->SystemMapCount == 0;
}

static WORKER_THREAD_ROUTINE MiDiscardSegmentWorker;

static
VOID
NTAPI
MiDiscardSegmentWorker(
    _In_ PVOID Context)
{
    PMM_SECTION_SEGMENT Segment = Context;
    PSECTION_OBJECT_POINTERS SectionObjectPointer = Segment->FileObject->SectionObjectPointer;
    IO_STATUS_BLOCK IoStatus;
    BOOLEAN Unused;
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    Segment->SegFlags &= ~MM_DATAFILE_SEGMENT_DISCARD_QUEUED;
    Unused = MiIsDataSegmentUnused(Segment);
    MiReleasePfnLock(OldIrql);

    /* What was written through the views is not lost: a deleted file has no
     * place for it and its file system ignores the write, any other gets it.
     * Whoever maps the file from now on keeps the pages, MmPurgeSegment stops
     * at the first that is in use. */
    if (Unused)
    {
        MmFlushSegment(SectionObjectPointer, NULL, 0, &IoStatus);
        if (NT_SUCCESS(IoStatus.Status))
            MmPurgeSegment(SectionObjectPointer, NULL, 0);
    }

    MmDereferenceSegment(Segment);
}

/*
 * Every page in memory holds a reference to its segment, so the pages of a
 * file outlive its last section and view until the pager wants them. After
 * MmForceSectionClosed(DelayClose) they are not to: let them go. A worker does
 * it, the caller may hold the address space, and the write needs the file
 * system. The caller holds the PFN lock and a reference.
 */
static
VOID
MiQueueSegmentDiscard(
    _In_ PMM_SECTION_SEGMENT Segment)
{
    MI_ASSERT_PFN_LOCK_HELD();

    if (!(*Segment->Flags & MM_DATAFILE_SEGMENT) ||
        !(Segment->SegFlags & MM_DATAFILE_SEGMENT_DELETE_ON_CLOSE) ||
        (Segment->SegFlags & (MM_SEGMENT_INDELETE | MM_DATAFILE_SEGMENT_DISCARD_QUEUED)) ||
        !MiIsDataSegmentUnused(Segment))
    {
        return;
    }

    Segment->SegFlags |= MM_DATAFILE_SEGMENT_DISCARD_QUEUED;
    InterlockedIncrement64(Segment->ReferenceCount);
    ExInitializeWorkItem(&Segment->DiscardItem, MiDiscardSegmentWorker, Segment);
    ExQueueWorkItem(&Segment->DiscardItem, DelayedWorkQueue);
}

#ifdef _WIN64
static VOID MiReleaseImageRange(_Inout_ PMM_IMAGE_SECTION_OBJECT ImageSectionObject);
static VOID MiRelocateImagePage(_In_ PMM_IMAGE_SECTION_OBJECT ImageSectionObject, _In_ ULONG Rva, _In_ PFN_NUMBER Page);
#endif

/* Somewhat grotesque, but eh... */
PMM_IMAGE_SECTION_OBJECT ImageSectionObjectFromSegment(PMM_SECTION_SEGMENT Segment)
{
    ASSERT((Segment->SegFlags & MM_DATAFILE_SEGMENT) == 0);

    return CONTAINING_RECORD(Segment->ReferenceCount, MM_IMAGE_SECTION_OBJECT, RefCount);
}

NTSTATUS
MiMapViewInSystemSpace(IN PVOID Section,
                       IN PVOID Session,
                       OUT PVOID *MappedBase,
                       IN OUT PSIZE_T ViewSize,
                       IN PLARGE_INTEGER SectionOffset);

NTSTATUS
NTAPI
MmCreateArm3Section(OUT PVOID *SectionObject,
                    IN ACCESS_MASK DesiredAccess,
                    IN POBJECT_ATTRIBUTES ObjectAttributes OPTIONAL,
                    IN PLARGE_INTEGER InputMaximumSize,
                    IN ULONG SectionPageProtection,
                    IN ULONG AllocationAttributes,
                    IN HANDLE FileHandle OPTIONAL,
                    IN PFILE_OBJECT FileObject OPTIONAL);

NTSTATUS
NTAPI
MmMapViewOfArm3Section(
    _In_ PVOID SectionObject,
    _In_ PEPROCESS Process,
    _Outptr_result_bytebuffer_(*ViewSize)
      _When_(*ViewSize != 0, _Pre_opt_valid_)
      _When_(*ViewSize == 0, _Pre_valid_)
        PVOID *BaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _In_ SIZE_T CommitSize,
    _Inout_ PLARGE_INTEGER SectionOffset,
    _Inout_ PSIZE_T ViewSize,
    _In_range_(ViewShare, ViewUnmap) SECTION_INHERIT InheritDisposition,
    _In_ ULONG AllocationType,
    _In_ ULONG Protect);

//
// PeFmtCreateSection depends on the following:
//
C_ASSERT(EXEFMT_LOAD_HEADER_SIZE >= sizeof(IMAGE_DOS_HEADER));
C_ASSERT(sizeof(IMAGE_NT_HEADERS32) <= sizeof(IMAGE_NT_HEADERS64));

C_ASSERT(TYPE_ALIGNMENT(IMAGE_NT_HEADERS32) == TYPE_ALIGNMENT(IMAGE_NT_HEADERS64));
C_ASSERT(RTL_SIZEOF_THROUGH_FIELD(IMAGE_NT_HEADERS32, FileHeader) == RTL_SIZEOF_THROUGH_FIELD(IMAGE_NT_HEADERS64, FileHeader));
C_ASSERT(FIELD_OFFSET(IMAGE_NT_HEADERS32, OptionalHeader) == FIELD_OFFSET(IMAGE_NT_HEADERS64, OptionalHeader));

C_ASSERT(PEFMT_FIELDS_EQUAL(IMAGE_OPTIONAL_HEADER32, IMAGE_OPTIONAL_HEADER64, Magic));
C_ASSERT(PEFMT_FIELDS_EQUAL(IMAGE_OPTIONAL_HEADER32, IMAGE_OPTIONAL_HEADER64, SectionAlignment));
C_ASSERT(PEFMT_FIELDS_EQUAL(IMAGE_OPTIONAL_HEADER32, IMAGE_OPTIONAL_HEADER64, FileAlignment));
C_ASSERT(PEFMT_FIELDS_EQUAL(IMAGE_OPTIONAL_HEADER32, IMAGE_OPTIONAL_HEADER64, Subsystem));
C_ASSERT(PEFMT_FIELDS_EQUAL(IMAGE_OPTIONAL_HEADER32, IMAGE_OPTIONAL_HEADER64, MinorSubsystemVersion));
C_ASSERT(PEFMT_FIELDS_EQUAL(IMAGE_OPTIONAL_HEADER32, IMAGE_OPTIONAL_HEADER64, MajorSubsystemVersion));
C_ASSERT(PEFMT_FIELDS_EQUAL(IMAGE_OPTIONAL_HEADER32, IMAGE_OPTIONAL_HEADER64, AddressOfEntryPoint));
C_ASSERT(PEFMT_FIELDS_EQUAL(IMAGE_OPTIONAL_HEADER32, IMAGE_OPTIONAL_HEADER64, SizeOfCode));
C_ASSERT(PEFMT_FIELDS_EQUAL(IMAGE_OPTIONAL_HEADER32, IMAGE_OPTIONAL_HEADER64, SizeOfHeaders));

/* TYPES *********************************************************************/

typedef struct
{
    PMEMORY_AREA MemoryArea;
    PMM_SECTION_SEGMENT Segment;
    LARGE_INTEGER Offset;
    BOOLEAN WasDirty;
    BOOLEAN Private;
    PEPROCESS CallingProcess;
    ULONG_PTR SectionEntry;
}
MM_SECTION_PAGEOUT_CONTEXT;

/* GLOBALS *******************************************************************/

POBJECT_TYPE MmSectionObjectType = NULL;

ULONG_PTR MmSubsectionBase;

static ULONG SectionCharacteristicsToProtect[16] =
{
    PAGE_NOACCESS,          /* 0 = NONE */
    PAGE_NOACCESS,          /* 1 = SHARED */
    PAGE_EXECUTE,           /* 2 = EXECUTABLE */
    PAGE_EXECUTE,           /* 3 = EXECUTABLE, SHARED */
    PAGE_READONLY,          /* 4 = READABLE */
    PAGE_READONLY,          /* 5 = READABLE, SHARED */
    PAGE_EXECUTE_READ,      /* 6 = READABLE, EXECUTABLE */
    PAGE_EXECUTE_READ,      /* 7 = READABLE, EXECUTABLE, SHARED */
    /*
     * A writable, non-shared image section is mapped copy-on-write, exactly
     * like Windows: the per-page protection is reported as PAGE_WRITECOPY /
     * PAGE_EXECUTE_WRITECOPY until the page is actually written, at which point
     * the COW fault realizes a private PAGE_READWRITE / PAGE_EXECUTE_READWRITE
     * copy. A writable *shared* image section (SHARED bit set, i.e. the odd
     * indices below) is not copy-on-write and stays PAGE_READWRITE /
     * PAGE_EXECUTE_READWRITE. This matches Segment->WriteCopy, which is set to
     * !(IMAGE_SCN_MEM_SHARED) below.
     */
    PAGE_WRITECOPY,         /* 8 = WRITABLE */
    PAGE_READWRITE,         /* 9 = WRITABLE, SHARED */
    PAGE_EXECUTE_WRITECOPY, /* 10 = WRITABLE, EXECUTABLE */
    PAGE_EXECUTE_READWRITE, /* 11 = WRITABLE, EXECUTABLE, SHARED */
    PAGE_WRITECOPY,         /* 12 = WRITABLE, READABLE */
    PAGE_READWRITE,         /* 13 = WRITABLE, READABLE, SHARED */
    PAGE_EXECUTE_WRITECOPY, /* 14 = WRITABLE, READABLE, EXECUTABLE */
    PAGE_EXECUTE_READWRITE, /* 15 = WRITABLE, READABLE, EXECUTABLE, SHARED */
};

extern ACCESS_MASK MmMakeFileAccess[8];
static GENERIC_MAPPING MmpSectionMapping =
{
    STANDARD_RIGHTS_READ | SECTION_MAP_READ | SECTION_QUERY,
    STANDARD_RIGHTS_WRITE | SECTION_MAP_WRITE,
    STANDARD_RIGHTS_EXECUTE | SECTION_MAP_EXECUTE,
    SECTION_ALL_ACCESS
};


/* FUNCTIONS *****************************************************************/



NTSTATUS
NTAPI
MiWritePage(PMM_SECTION_SEGMENT Segment,
            LONGLONG SegOffset,
            PFN_NUMBER Page)
/*
 * FUNCTION: write a page for a section backed memory area.
 * PARAMETERS:
 *       MemoryArea - Memory area to write the page for.
 *       Offset - Offset of the page to write.
 *       Page - Page which contains the data to write.
 */
{
    NTSTATUS Status;
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    UCHAR MdlBase[sizeof(MDL) + sizeof(PFN_NUMBER)];
    PMDL Mdl = (PMDL)MdlBase;
    PFILE_OBJECT FileObject = Segment->FileObject;
    LARGE_INTEGER FileOffset;

    FileOffset.QuadPart = Segment->Image.FileOffset + SegOffset;

    RtlZeroMemory(MdlBase, sizeof(MdlBase));
    MmInitializeMdl(Mdl, NULL, PAGE_SIZE);
    MmBuildMdlFromPages(Mdl, &Page);
    Mdl->MdlFlags |= MDL_PAGES_LOCKED;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Status = IoSynchronousPageWrite(FileObject, Mdl, &FileOffset, &Event, &IoStatus);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }
    if (Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA)
    {
        MmUnmapLockedPages (Mdl->MappedSystemVa, Mdl);
    }

    return Status;
}


/* Image sections begin at a multiple of this in the file */
#define IMAGE_SECTOR_SIZE 0x200

/*
 * Tells which kind of program has another signature than PE: Win16, OS/2, or
 * something that only MS-DOS can run.
 */
static
NTSTATUS
ExeFmtpGetOldFormatStatus(
    _In_reads_bytes_(Size) const VOID *Header,
    _In_ SIZE_T Size)
{
    /* The target system in the NE header (ne_exetyp of IMAGE_OS2_HEADER) */
    const ULONG TypeOffset = 0x36;

    if (Size <= TypeOffset || *(const USHORT *)Header != IMAGE_OS2_SIGNATURE)
    {
        return STATUS_INVALID_IMAGE_PROTECT;
    }

    switch (((const UCHAR *)Header)[TypeOffset])
    {
        case 2: /* Windows */
            return STATUS_INVALID_IMAGE_WIN_16;
        case 5: /* MS-DOS with an extender */
            return STATUS_INVALID_IMAGE_PROTECT;
        default:
            return STATUS_INVALID_IMAGE_NE_FORMAT;
    }
}

/*
 References:
  [1] Microsoft Corporation, "Microsoft Portable Executable and Common Object
      File Format Specification", revision 6.0 (February 1999)
*/
NTSTATUS NTAPI PeFmtCreateSection(IN CONST VOID * FileHeader,
                                  IN SIZE_T FileHeaderSize,
                                  IN PVOID File,
                                  OUT PMM_IMAGE_SECTION_OBJECT ImageSectionObject,
                                  OUT PULONG Flags,
                                  IN PEXEFMT_CB_READ_FILE ReadFileCb,
                                  IN PEXEFMT_CB_ALLOCATE_SEGMENTS AllocateSegmentsCb)
{
    NTSTATUS nStatus;
    ULONG cbFileHeaderOffsetSize = 0;
    ULONG cbSectionHeadersOffset = 0;
    ULONG cbSectionHeadersSize;
    ULONG cbSectionHeadersOffsetSize = 0;
    ULONG cbOptHeaderSize;
    ULONG cbOptFieldsSize;
    ULONG cbNtHeaderAvailable;
    ULONG cbHeadersSize = 0;
    ULONG nSectionAlignment;
    ULONG nFileAlignment;
    ULONG_PTR ImageBase = 0;
    const IMAGE_DOS_HEADER * pidhDosHeader;
    const IMAGE_NT_HEADERS32 * pinhNtHeader;
    const IMAGE_OPTIONAL_HEADER32 * piohOptHeader;
    const IMAGE_SECTION_HEADER * pishSectionHeaders;
    PMM_SECTION_SEGMENT pssSegments;
    LARGE_INTEGER lnOffset;
    PVOID pBuffer;
    SIZE_T nPrevVirtualEndOfSegment = 0;
    ULONG i;
    ULONG AlignedLength;

    ASSERT(FileHeader);
    ASSERT(FileHeaderSize > 0);
    ASSERT(File);
    ASSERT(ImageSectionObject);
    ASSERT(ReadFileCb);
    ASSERT(AllocateSegmentsCb);

    ASSERT(Intsafe_CanOffsetPointer(FileHeader, FileHeaderSize));

    ASSERT(((UINT_PTR)FileHeader % TYPE_ALIGNMENT(IMAGE_DOS_HEADER)) == 0);

#define DIE(ARGS_) { DPRINT ARGS_; goto l_Return; }

    pBuffer = NULL;
    pidhDosHeader = FileHeader;

    /* DOS HEADER */
    nStatus = STATUS_ROS_EXEFMT_UNKNOWN_FORMAT;

    /* image too small to be an MZ executable */
    if(FileHeaderSize < sizeof(IMAGE_DOS_HEADER))
        DIE(("Too small to be an MZ executable, size is %lu\n", FileHeaderSize));

    /* no MZ signature */
    if(pidhDosHeader->e_magic != IMAGE_DOS_SIGNATURE)
        DIE(("No MZ signature found, e_magic is %hX\n", pidhDosHeader->e_magic));

    /* NT HEADER */
    nStatus = STATUS_INVALID_IMAGE_PROTECT;

    /* not a Windows executable */
    if(pidhDosHeader->e_lfanew <= 0)
        DIE(("Not a Windows executable, e_lfanew is %d\n", pidhDosHeader->e_lfanew));

    if(!Intsafe_AddULong32(&cbFileHeaderOffsetSize, pidhDosHeader->e_lfanew, RTL_SIZEOF_THROUGH_FIELD(IMAGE_NT_HEADERS32, FileHeader)))
        DIE(("The DOS stub is too large, e_lfanew is %X\n", pidhDosHeader->e_lfanew));

    if(FileHeaderSize < cbFileHeaderOffsetSize)
        pinhNtHeader = NULL;
    else
    {
        /*
         * we already know that Intsafe_CanOffsetPointer(FileHeader, FileHeaderSize),
         * and FileHeaderSize >= cbFileHeaderOffsetSize, so this holds true too
         */
        ASSERT(Intsafe_CanOffsetPointer(FileHeader, pidhDosHeader->e_lfanew));
        pinhNtHeader = (PVOID)((UINT_PTR)FileHeader + pidhDosHeader->e_lfanew);
    }

    /*
     * the buffer doesn't contain the NT file header, or the alignment is wrong: we
     * need to read the header from the file
     */
    if(FileHeaderSize < cbFileHeaderOffsetSize ||
            (UINT_PTR)pinhNtHeader % TYPE_ALIGNMENT(IMAGE_NT_HEADERS32) != 0)
    {
        ULONG cbNtHeaderSize;
        ULONG cbReadSize;
        PVOID pData;

l_ReadHeaderFromFile:
        cbNtHeaderSize = 0;
        lnOffset.QuadPart = pidhDosHeader->e_lfanew;

        /* read the header from the file */
        nStatus = ReadFileCb(File, &lnOffset, sizeof(IMAGE_NT_HEADERS64), &pData, &pBuffer, &cbReadSize);

        if(!NT_SUCCESS(nStatus))
        {
            NTSTATUS ReturnedStatus = nStatus;

            /* If it attempted to read past the end of the file, it means e_lfanew is invalid */
            if (ReturnedStatus == STATUS_END_OF_FILE) nStatus = STATUS_INVALID_IMAGE_PROTECT;

            DIE(("ReadFile failed, status %08X\n", ReturnedStatus));
        }

        ASSERT(pData);
        ASSERT(pBuffer);
        ASSERT(cbReadSize > 0);

        nStatus = STATUS_INVALID_IMAGE_FORMAT;

        /* the buffer doesn't contain the file header */
        if(cbReadSize < RTL_SIZEOF_THROUGH_FIELD(IMAGE_NT_HEADERS32, FileHeader))
            DIE(("The file doesn't contain the PE file header\n"));

        pinhNtHeader = pData;

        /* object still not aligned: copy it to the beginning of the buffer */
        if((UINT_PTR)pinhNtHeader % TYPE_ALIGNMENT(IMAGE_NT_HEADERS32) != 0)
        {
            ASSERT((UINT_PTR)pBuffer % TYPE_ALIGNMENT(IMAGE_NT_HEADERS32) == 0);
            RtlMoveMemory(pBuffer, pData, cbReadSize);
            pinhNtHeader = pBuffer;
        }

        /* invalid NT header */
        nStatus = ExeFmtpGetOldFormatStatus(pinhNtHeader, cbReadSize);

        if(pinhNtHeader->Signature != IMAGE_NT_SIGNATURE)
            DIE(("The file isn't a PE executable, Signature is %X\n", pinhNtHeader->Signature));

        nStatus = STATUS_INVALID_IMAGE_FORMAT;

        if(!Intsafe_AddULong32(&cbNtHeaderSize, pinhNtHeader->FileHeader.SizeOfOptionalHeader, FIELD_OFFSET(IMAGE_NT_HEADERS32, OptionalHeader)))
            DIE(("The full NT header is too large\n"));

        /* the buffer doesn't contain the whole NT header */
        if(cbReadSize < cbNtHeaderSize)
            DIE(("The file doesn't contain the full NT header\n"));

        cbNtHeaderAvailable = cbReadSize;
    }
    else
    {
        ULONG cbOptHeaderOffsetSize = 0;

        nStatus = ExeFmtpGetOldFormatStatus(pinhNtHeader, FileHeaderSize - pidhDosHeader->e_lfanew);

        /* don't trust an invalid NT header */
        if(pinhNtHeader->Signature != IMAGE_NT_SIGNATURE)
            DIE(("The file isn't a PE executable, Signature is %X\n", pinhNtHeader->Signature));

        if(!Intsafe_AddULong32(&cbOptHeaderOffsetSize, pidhDosHeader->e_lfanew, FIELD_OFFSET(IMAGE_NT_HEADERS32, OptionalHeader)))
            DIE(("The DOS stub is too large, e_lfanew is %X\n", pidhDosHeader->e_lfanew));

        nStatus = STATUS_INVALID_IMAGE_FORMAT;

        if(!Intsafe_AddULong32(&cbOptHeaderOffsetSize, cbOptHeaderOffsetSize, pinhNtHeader->FileHeader.SizeOfOptionalHeader))
            DIE(("The NT header is too large, SizeOfOptionalHeader is %X\n", pinhNtHeader->FileHeader.SizeOfOptionalHeader));

        /* the buffer doesn't contain the whole NT header: read it from the file */
        if(cbOptHeaderOffsetSize > FileHeaderSize)
            goto l_ReadHeaderFromFile;

        cbNtHeaderAvailable = (ULONG)(FileHeaderSize - pidhDosHeader->e_lfanew);
    }

    /* read information from the NT header */
    piohOptHeader = &pinhNtHeader->OptionalHeader;
    cbOptHeaderSize = pinhNtHeader->FileHeader.SizeOfOptionalHeader;

    nStatus = STATUS_INVALID_IMAGE_FORMAT;

    if(!RTL_CONTAINS_FIELD(piohOptHeader, cbOptHeaderSize, Magic))
        DIE(("The optional header doesn't contain the Magic field, SizeOfOptionalHeader is %X\n", cbOptHeaderSize));

#if defined(_M_ARM64) && defined(ENABLE_FEX_ARM64EC)
    /* Process creation selects the guest ABI from Machine, whereas the
     * section parser selects the layout from Magic. They must agree. */
    if ((pinhNtHeader->FileHeader.Machine == IMAGE_FILE_MACHINE_I386 &&
         piohOptHeader->Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) ||
        ((pinhNtHeader->FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 ||
          pinhNtHeader->FileHeader.Machine == IMAGE_FILE_MACHINE_ARM64) &&
         piohOptHeader->Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC))
    {
        DIE(("Image machine %X disagrees with optional header magic %X\n",
             pinhNtHeader->FileHeader.Machine, piohOptHeader->Magic));
    }
#endif

    /* ASSUME: RtlZeroMemory(ImageSectionObject, sizeof(*ImageSectionObject)); */

    switch(piohOptHeader->Magic)
    {
        case IMAGE_NT_OPTIONAL_HDR64_MAGIC:
#ifndef _WIN64
            nStatus = STATUS_INVALID_IMAGE_WIN_64;
            DIE(("Win64 optional header, unsupported\n"));
#else
            // Fall through.
#endif
        case IMAGE_NT_OPTIONAL_HDR32_MAGIC:
            break;
        default:
            DIE(("Unrecognized optional header, Magic is %X\n", piohOptHeader->Magic));
    }

#if defined(_M_IX86) || defined(_M_AMD64)
    /* The code must be for this processor, and the header has to fit it */
    if (pinhNtHeader->FileHeader.Machine !=
        ((piohOptHeader->Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386))
    {
        DIE(("Image machine %X is not supported with optional header magic %X\n",
             pinhNtHeader->FileHeader.Machine, piohOptHeader->Magic));
    }
#endif

    /*
     * Like Windows, read the fixed optional header fields wherever the
     * header data has them, whatever SizeOfOptionalHeader says (it only
     * locates the section table): tiny images (8k demos) declare a few bytes
     * of optional header and still set SizeOfImage. The data directories
     * stay bounded by SizeOfOptionalHeader.
     */
    ASSERT(cbNtHeaderAvailable >= FIELD_OFFSET(IMAGE_NT_HEADERS32, OptionalHeader) + cbOptHeaderSize);
    cbOptFieldsSize = min(cbNtHeaderAvailable - FIELD_OFFSET(IMAGE_NT_HEADERS32, OptionalHeader),
                          (piohOptHeader->Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) ?
                              FIELD_OFFSET(IMAGE_OPTIONAL_HEADER64, DataDirectory) :
                              FIELD_OFFSET(IMAGE_OPTIONAL_HEADER32, DataDirectory));
    cbOptFieldsSize = max(cbOptFieldsSize, cbOptHeaderSize);

    if (RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, SectionAlignment) &&
            RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, FileAlignment))
    {
        /* See [1], section 3.4.2 */
        if(piohOptHeader->SectionAlignment < PAGE_SIZE)
        {
            if(piohOptHeader->FileAlignment != piohOptHeader->SectionAlignment)
                DIE(("Sections aren't page-aligned and the file alignment isn't the same\n"));
        }
        else if(piohOptHeader->SectionAlignment < piohOptHeader->FileAlignment)
            DIE(("The section alignment is smaller than the file alignment\n"));

        nSectionAlignment = piohOptHeader->SectionAlignment;
        nFileAlignment = piohOptHeader->FileAlignment;

        if(!IsPowerOf2(nSectionAlignment) || !IsPowerOf2(nFileAlignment))
            DIE(("The section alignment (%u) and file alignment (%u) aren't both powers of 2\n", nSectionAlignment, nFileAlignment));
    }
    else
    {
        nSectionAlignment = PAGE_SIZE;
        nFileAlignment = PAGE_SIZE;
    }

    ASSERT(IsPowerOf2(nSectionAlignment));
    ASSERT(IsPowerOf2(nFileAlignment));

    switch(piohOptHeader->Magic)
    {
    /* PE32 */
    case IMAGE_NT_OPTIONAL_HDR32_MAGIC:
    {
        if (RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, ImageBase))
            ImageBase = piohOptHeader->ImageBase;

        if(RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, SizeOfImage))
            ImageSectionObject->ImageSize = piohOptHeader->SizeOfImage;

        if(RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, SizeOfStackReserve))
            ImageSectionObject->ImageInformation.MaximumStackSize = piohOptHeader->SizeOfStackReserve;

        if(RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, SizeOfStackCommit))
            ImageSectionObject->ImageInformation.CommittedStackSize = piohOptHeader->SizeOfStackCommit;

        if (RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, Subsystem))
        {
            ImageSectionObject->ImageInformation.SubSystemType = piohOptHeader->Subsystem;

            if (RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, MinorSubsystemVersion) &&
                    RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, MajorSubsystemVersion))
            {
                ImageSectionObject->ImageInformation.SubSystemMinorVersion = piohOptHeader->MinorSubsystemVersion;
                ImageSectionObject->ImageInformation.SubSystemMajorVersion = piohOptHeader->MajorSubsystemVersion;
            }
        }

        if (RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, AddressOfEntryPoint))
        {
            ImageSectionObject->ImageInformation.TransferAddress = (PVOID) (ImageBase +
                    piohOptHeader->AddressOfEntryPoint);
        }

        /* An image contains code if it has a non-empty code section or an
         * entry point. (Windows additionally flags a handful of no-code images
         * via section alignment or a lone executable section; that case is
         * broken()-tolerated by the loader test, so we keep the simpler rule.) */
        ImageSectionObject->ImageInformation.ImageContainsCode = TRUE;
        if (RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, SizeOfCode))
            ImageSectionObject->ImageInformation.ImageContainsCode = (piohOptHeader->SizeOfCode != 0);
        if (RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, AddressOfEntryPoint) &&
            piohOptHeader->AddressOfEntryPoint != 0)
            ImageSectionObject->ImageInformation.ImageContainsCode = TRUE;

        /* The loader repurposes LoaderFlags as the COM+ (.NET) indicator: set
         * IMAGE_LOADER_FLAGS_COMPLUS when the image carries a COM descriptor
         * directory, clear otherwise (the raw PE LoaderFlags field is obsolete). */
        ImageSectionObject->ImageInformation.LoaderFlags = 0;
        if (RTL_CONTAINS_FIELD(piohOptHeader, cbOptHeaderSize, DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR]) &&
            piohOptHeader->NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR &&
            piohOptHeader->DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR].VirtualAddress != 0)
            ImageSectionObject->ImageInformation.LoaderFlags = IMAGE_LOADER_FLAGS_COMPLUS;

        if (RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, DllCharacteristics))
            ImageSectionObject->ImageInformation.DllCharacteristics = piohOptHeader->DllCharacteristics;

#if (NTDDI_VERSION >= NTDDI_LONGHORN)
        if (RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, CheckSum))
            ImageSectionObject->ImageInformation.CheckSum = piohOptHeader->CheckSum;
#endif

        break;
    }
#ifdef _WIN64
    /* PE64 */
    case IMAGE_NT_OPTIONAL_HDR64_MAGIC:
    {
        const IMAGE_OPTIONAL_HEADER64 * pioh64OptHeader;

        pioh64OptHeader = (const IMAGE_OPTIONAL_HEADER64 *)piohOptHeader;

        if(RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, ImageBase))
        {
            ImageBase = pioh64OptHeader->ImageBase;
            if(pioh64OptHeader->ImageBase > MAXULONG_PTR)
                DIE(("ImageBase exceeds the address space\n"));
        }

        if(RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, SizeOfImage))
        {
            if(pioh64OptHeader->SizeOfImage > MAXULONG_PTR)
                DIE(("SizeOfImage exceeds the address space\n"));

            ImageSectionObject->ImageSize = pioh64OptHeader->SizeOfImage;
        }

        if(RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, SizeOfStackReserve))
        {
            if(pioh64OptHeader->SizeOfStackReserve > MAXULONG_PTR)
                DIE(("SizeOfStackReserve exceeds the address space\n"));

            ImageSectionObject->ImageInformation.MaximumStackSize = (ULONG_PTR) pioh64OptHeader->SizeOfStackReserve;
        }

        if(RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, SizeOfStackCommit))
        {
            if(pioh64OptHeader->SizeOfStackCommit > MAXULONG_PTR)
                DIE(("SizeOfStackCommit exceeds the address space\n"));

            ImageSectionObject->ImageInformation.CommittedStackSize = (ULONG_PTR) pioh64OptHeader->SizeOfStackCommit;
        }

        if (RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, Subsystem))
        {
            ImageSectionObject->ImageInformation.SubSystemType = pioh64OptHeader->Subsystem;

            if (RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, MinorSubsystemVersion) &&
                    RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, MajorSubsystemVersion))
            {
                ImageSectionObject->ImageInformation.SubSystemMinorVersion = pioh64OptHeader->MinorSubsystemVersion;
                ImageSectionObject->ImageInformation.SubSystemMajorVersion = pioh64OptHeader->MajorSubsystemVersion;
            }
        }

        if (RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, AddressOfEntryPoint))
        {
            ImageSectionObject->ImageInformation.TransferAddress = (PVOID) (ImageBase +
                    pioh64OptHeader->AddressOfEntryPoint);
        }

        /* See the PE32 branch above for the rationale of these two rules. */
        ImageSectionObject->ImageInformation.ImageContainsCode = TRUE;
        if (RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, SizeOfCode))
            ImageSectionObject->ImageInformation.ImageContainsCode = (pioh64OptHeader->SizeOfCode != 0);
        if (RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, AddressOfEntryPoint) &&
            pioh64OptHeader->AddressOfEntryPoint != 0)
            ImageSectionObject->ImageInformation.ImageContainsCode = TRUE;

        ImageSectionObject->ImageInformation.LoaderFlags = 0;
        if (RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptHeaderSize, DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR]) &&
            pioh64OptHeader->NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR &&
            pioh64OptHeader->DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR].VirtualAddress != 0)
            ImageSectionObject->ImageInformation.LoaderFlags = IMAGE_LOADER_FLAGS_COMPLUS;

        if (RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, DllCharacteristics))
            ImageSectionObject->ImageInformation.DllCharacteristics = pioh64OptHeader->DllCharacteristics;

#if (NTDDI_VERSION >= NTDDI_LONGHORN)
        if (RTL_CONTAINS_FIELD(pioh64OptHeader, cbOptFieldsSize, CheckSum))
            ImageSectionObject->ImageInformation.CheckSum = pioh64OptHeader->CheckSum;
#endif

        break;
    }
#endif // _WIN64
    }

    /* [1], section 3.4.2 */
    if((ULONG_PTR)ImageBase % 0x10000)
        DIE(("ImageBase is not aligned on a 64KB boundary"));

    ImageSectionObject->ImageInformation.ImageCharacteristics = pinhNtHeader->FileHeader.Characteristics;
    ImageSectionObject->ImageInformation.Machine = pinhNtHeader->FileHeader.Machine;
    ImageSectionObject->ImageInformation.GpValue = 0;
    ImageSectionObject->ImageInformation.ZeroBits = 0;
    ImageSectionObject->BasedAddress = (PVOID)ImageBase;

    /* SECTION HEADERS */
    nStatus = STATUS_INVALID_IMAGE_FORMAT;

    /* see [1], section 3.3 */
    if(pinhNtHeader->FileHeader.NumberOfSections > 96)
        DIE(("Too many sections, NumberOfSections is %u\n", pinhNtHeader->FileHeader.NumberOfSections));

    /*
     * the additional segment is for the file's headers. They need to be present for
     * the benefit of the dynamic loader (to locate exports, defaults for thread
     * parameters, resources, etc.)
     */
    ImageSectionObject->NrSegments = pinhNtHeader->FileHeader.NumberOfSections + 1;

    /* file offset for the section headers */
    if(!Intsafe_AddULong32(&cbSectionHeadersOffset, pidhDosHeader->e_lfanew, FIELD_OFFSET(IMAGE_NT_HEADERS32, OptionalHeader)))
        DIE(("Offset overflow\n"));

    if(!Intsafe_AddULong32(&cbSectionHeadersOffset, cbSectionHeadersOffset, pinhNtHeader->FileHeader.SizeOfOptionalHeader))
        DIE(("Offset overflow\n"));

    /* size of the section headers */
    ASSERT(Intsafe_CanMulULong32(pinhNtHeader->FileHeader.NumberOfSections, sizeof(IMAGE_SECTION_HEADER)));
    cbSectionHeadersSize = pinhNtHeader->FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER);

    if(!Intsafe_AddULong32(&cbSectionHeadersOffsetSize, cbSectionHeadersOffset, cbSectionHeadersSize))
        DIE(("Section headers too large\n"));

    /* size of the executable's headers */
    if(RTL_CONTAINS_FIELD(piohOptHeader, cbOptFieldsSize, SizeOfHeaders))
    {
//        if(!IsAligned(piohOptHeader->SizeOfHeaders, nFileAlignment))
//            DIE(("SizeOfHeaders is not aligned\n"));

        if(cbSectionHeadersSize > piohOptHeader->SizeOfHeaders)
            DIE(("The section headers overflow SizeOfHeaders\n"));

        cbHeadersSize = piohOptHeader->SizeOfHeaders;
    }
    else if(!AlignUp(&cbHeadersSize, cbSectionHeadersOffsetSize, nFileAlignment))
        DIE(("Overflow aligning the size of headers\n"));

    if(pBuffer)
    {
        ExFreePool(pBuffer);
        pBuffer = NULL;
    }
    /* WARNING: pinhNtHeader IS NO LONGER USABLE */
    /* WARNING: piohOptHeader IS NO LONGER USABLE */
    /* WARNING: pioh64OptHeader IS NO LONGER USABLE */

    if(FileHeaderSize < cbSectionHeadersOffsetSize)
        pishSectionHeaders = NULL;
    else
    {
        /*
         * we already know that Intsafe_CanOffsetPointer(FileHeader, FileHeaderSize),
         * and FileHeaderSize >= cbSectionHeadersOffsetSize, so this holds true too
         */
        ASSERT(Intsafe_CanOffsetPointer(FileHeader, cbSectionHeadersOffset));
        pishSectionHeaders = (PVOID)((UINT_PTR)FileHeader + cbSectionHeadersOffset);
    }

    /*
     * the buffer doesn't contain the section headers, or the alignment is wrong:
     * read the headers from the file
     */
    if(FileHeaderSize < cbSectionHeadersOffsetSize ||
            (UINT_PTR)pishSectionHeaders % TYPE_ALIGNMENT(IMAGE_SECTION_HEADER) != 0)
    {
        PVOID pData;
        ULONG cbReadSize;

        lnOffset.QuadPart = cbSectionHeadersOffset;

        /* read the header from the file */
        nStatus = ReadFileCb(File, &lnOffset, cbSectionHeadersSize, &pData, &pBuffer, &cbReadSize);

        if(!NT_SUCCESS(nStatus))
            DIE(("ReadFile failed with status %08X\n", nStatus));

        ASSERT(pData);
        ASSERT(pBuffer);
        ASSERT(cbReadSize > 0);

        nStatus = STATUS_INVALID_IMAGE_FORMAT;

        /* the buffer doesn't contain all the section headers */
        if(cbReadSize < cbSectionHeadersSize)
            DIE(("The file doesn't contain all of the section headers\n"));

        pishSectionHeaders = pData;

        /* object still not aligned: copy it to the beginning of the buffer */
        if((UINT_PTR)pishSectionHeaders % TYPE_ALIGNMENT(IMAGE_SECTION_HEADER) != 0)
        {
            ASSERT((UINT_PTR)pBuffer % TYPE_ALIGNMENT(IMAGE_SECTION_HEADER) == 0);
            RtlMoveMemory(pBuffer, pData, cbReadSize);
            pishSectionHeaders = pBuffer;
        }
    }

    /* SEGMENTS */
    /* allocate the segments */
    nStatus = STATUS_INSUFFICIENT_RESOURCES;
    ImageSectionObject->Segments = AllocateSegmentsCb(ImageSectionObject->NrSegments);

    if(ImageSectionObject->Segments == NULL)
        DIE(("AllocateSegments failed\n"));

    /* initialize the headers segment */
    pssSegments = ImageSectionObject->Segments;

//  ASSERT(IsAligned(cbHeadersSize, nFileAlignment));

    nPrevVirtualEndOfSegment = ALIGN_UP_BY(cbHeadersSize, nSectionAlignment);
    if (nPrevVirtualEndOfSegment < cbHeadersSize)
        DIE(("Cannot align the size of the section headers\n"));

    pssSegments[0].Image.FileOffset = 0;
    pssSegments[0].Protection = PAGE_READONLY;
    pssSegments[0].Length.QuadPart = nPrevVirtualEndOfSegment;
    /* What follows SizeOfHeaders in the file is not visible in memory */
    pssSegments[0].RawLength.QuadPart = cbHeadersSize;
    pssSegments[0].Image.VirtualAddress = 0;
    pssSegments[0].Image.Characteristics = 0;
    pssSegments[0].WriteCopy = TRUE;

    /* skip the headers segment */
    ++ pssSegments;

    nStatus = STATUS_INVALID_IMAGE_FORMAT;

    ASSERT(ImageSectionObject->RefCount > 0);

    /* convert the executable sections into segments. See also [1], section 4 */
    for(i = 0; i < ImageSectionObject->NrSegments - 1; ++ i)
    {
        ULONG nCharacteristics;

        /* validate the alignment */
        if(!IsAligned(pishSectionHeaders[i].VirtualAddress, nSectionAlignment))
            DIE(("Image.VirtualAddress[%u] is not aligned\n", i));

        /* sections must be contiguous, ordered by base address and non-overlapping */
        if(pishSectionHeaders[i].VirtualAddress != nPrevVirtualEndOfSegment)
            DIE(("Memory gap between section %u and the previous\n", i));

        /* ignore explicit BSS sections */
        if(pishSectionHeaders[i].PointerToRawData != 0 && pishSectionHeaders[i].SizeOfRawData != 0)
        {
            /* validate the alignment */
#if 0
            /* Yes, this should be a multiple of FileAlignment, but there's
             * stuff out there that isn't. We can cope with that
             */
            if(!IsAligned(pishSectionHeaders[i].SizeOfRawData, nFileAlignment))
                DIE(("SizeOfRawData[%u] is not aligned\n", i));
#endif

//            if(!IsAligned(pishSectionHeaders[i].PointerToRawData, nFileAlignment))
//                DIE(("PointerToRawData[%u] is not aligned\n", i));

            if(!Intsafe_CanAddULong32(pishSectionHeaders[i].PointerToRawData, pishSectionHeaders[i].SizeOfRawData))
                DIE(("SizeOfRawData[%u] too large\n", i));

            /* conversion */
            pssSegments[i].Image.FileOffset = pishSectionHeaders[i].PointerToRawData;
            pssSegments[i].RawLength.QuadPart = pishSectionHeaders[i].SizeOfRawData;

            /* Like Windows, read a section from the start of the disk sector
             * it begins in; packed programs depend on it */
            pssSegments[i].RawLength.QuadPart += pssSegments[i].Image.FileOffset % IMAGE_SECTOR_SIZE;
            pssSegments[i].Image.FileOffset -= pssSegments[i].Image.FileOffset % IMAGE_SECTOR_SIZE;
        }
        else
        {
            /* FIXME: Should reset PointerToRawData to 0 in the image mapping */
            ASSERT(pssSegments[i].Image.FileOffset == 0);
            ASSERT(pssSegments[i].RawLength.QuadPart == 0);
        }

        ASSERT(Intsafe_CanAddLong64(pssSegments[i].Image.FileOffset, pssSegments[i].RawLength.QuadPart));

        /* Like Windows, the protection comes from the IMAGE_SCN_MEM_* flags
           only: a section without any is not accessible, whatever it contains */
        nCharacteristics = pishSectionHeaders[i].Characteristics;

        /* see table above */
        pssSegments[i].Protection = SectionCharacteristicsToProtect[nCharacteristics >> 28];
        pssSegments[i].WriteCopy = !(nCharacteristics & IMAGE_SCN_MEM_SHARED);

        if(pishSectionHeaders[i].Misc.VirtualSize == 0)
            pssSegments[i].Length.QuadPart = pishSectionHeaders[i].SizeOfRawData;
        else
            pssSegments[i].Length.QuadPart = pishSectionHeaders[i].Misc.VirtualSize;

        AlignedLength = ALIGN_UP_BY(pssSegments[i].Length.LowPart, nSectionAlignment);
        if(AlignedLength < pssSegments[i].Length.LowPart)
            DIE(("Cannot align the virtual size of section %u\n", i));

        pssSegments[i].Length.LowPart = AlignedLength;

        if(pssSegments[i].Length.QuadPart == 0)
            DIE(("Virtual size of section %u is null\n", i));

        pssSegments[i].Image.VirtualAddress = pishSectionHeaders[i].VirtualAddress;
        pssSegments[i].Image.Characteristics = pishSectionHeaders[i].Characteristics;

        /* ensure the memory image is no larger than 4GB */
        nPrevVirtualEndOfSegment = (ULONG_PTR)(pssSegments[i].Image.VirtualAddress + pssSegments[i].Length.QuadPart);
        if (nPrevVirtualEndOfSegment < pssSegments[i].Image.VirtualAddress)
            DIE(("The image is too large\n"));
    }

    /* The sections have to fit into the size the image claims to have */
    if (nSectionAlignment >= PAGE_SIZE &&
        ImageSectionObject->ImageSize != 0 &&
        nPrevVirtualEndOfSegment > PAGE_ROUND_UP((SIZE_T)ImageSectionObject->ImageSize))
    {
        DIE(("The sections end at %Ix, after SizeOfImage %x\n",
             nPrevVirtualEndOfSegment, ImageSectionObject->ImageSize));
    }

    if (nSectionAlignment < PAGE_SIZE)
    {
        /*
         * Like Windows (MiCreateImageFileMap), an image whose sections are
         * not page aligned is mapped flat: a single execute-writecopy
         * subsection covering SizeOfImage, read 1:1 from the file. This only
         * works if every section's raw data sits at its virtual address.
         */
        for (i = 0; i < ImageSectionObject->NrSegments - 1; ++i)
        {
            if (pishSectionHeaders[i].SizeOfRawData != 0 &&
                pishSectionHeaders[i].PointerToRawData != pishSectionHeaders[i].VirtualAddress)
            {
                DIE(("Section %u of a flat image is not at its file offset\n", i));
            }
        }

        pssSegments = ImageSectionObject->Segments;
        pssSegments[0].Image.FileOffset = 0;
        pssSegments[0].Image.VirtualAddress = 0;
        pssSegments[0].Image.Characteristics = 0;
        pssSegments[0].Length.QuadPart = PAGE_ROUND_UP(max((SIZE_T)ImageSectionObject->ImageSize,
                                                           nPrevVirtualEndOfSegment));
        /* Clipped to the end of the file by ExeFmtpCreateImageSection */
        pssSegments[0].RawLength.QuadPart = pssSegments[0].Length.QuadPart;
        pssSegments[0].Protection = PAGE_EXECUTE_WRITECOPY;
        pssSegments[0].WriteCopy = TRUE;
        ImageSectionObject->NrSegments = 1;
        ImageSectionObject->MappedFlat = TRUE;
#if (NTDDI_VERSION >= NTDDI_LONGHORN)
        ImageSectionObject->ImageInformation.ImageMappedFlat = TRUE;
#endif
    }

    /* Flat images are a single page-aligned segment, see above */
    *Flags |= EXEFMT_LOAD_ASSUME_SEGMENTS_PAGE_ALIGNED;

    /* Success */
    nStatus = STATUS_SUCCESS;// STATUS_ROS_EXEFMT_LOADED_FORMAT | EXEFMT_LOADED_PE32;

l_Return:
    if(pBuffer)
        ExFreePool(pBuffer);

    return nStatus;
}

/*
 * FUNCTION:  Waits in kernel mode indefinitely for a file object lock.
 * ARGUMENTS: PFILE_OBJECT to wait for.
 * RETURNS:   Status of the wait.
 */
NTSTATUS
MmspWaitForFileLock(PFILE_OBJECT File)
{
    return STATUS_SUCCESS;
    //return KeWaitForSingleObject(&File->Lock, 0, KernelMode, FALSE, NULL);
}



VOID
NTAPI
MmpFreePageFileSegment(PMM_SECTION_SEGMENT Segment)
{
    ULONG Length;
    LARGE_INTEGER Offset;
    ULONG_PTR Entry;
    SWAPENTRY SavedSwapEntry;
    PFN_NUMBER Page;

    Page = 0;

    MmLockSectionSegment(Segment);

    Length = PAGE_ROUND_UP(Segment->Length.QuadPart);
    for (Offset.QuadPart = 0; Offset.QuadPart < Length; Offset.QuadPart += PAGE_SIZE)
    {
        Entry = MmGetPageEntrySectionSegment(Segment, &Offset);
        if (Entry)
        {
            MmSetPageEntrySectionSegment(Segment, &Offset, 0);
            if (IS_SWAP_FROM_SSE(Entry))
            {
                MmFreeSwapPage(SWAPENTRY_FROM_SSE(Entry));
            }
            else
            {
                Page = PFN_FROM_SSE(Entry);
                SavedSwapEntry = MmGetSavedSwapEntryPage(Page);
                if (SavedSwapEntry != 0)
                {
                    MmSetSavedSwapEntryPage(Page, 0);
                    MmFreeSwapPage(SavedSwapEntry);
                }
                MmReleasePageMemoryConsumer(MC_USER, Page);
            }
        }
    }

    MmUnlockSectionSegment(Segment);
}

static
VOID
NTAPI
FreeSegmentPage(PMM_SECTION_SEGMENT Segment, PLARGE_INTEGER Offset)
{
    ULONG_PTR Entry;
    PFN_NUMBER Page;

    MmLockSectionSegment(Segment);

    Entry = MmGetPageEntrySectionSegment(Segment, Offset);

    MmUnlockSectionSegment(Segment);

    /* This must be either a valid entry or nothing */
    ASSERT(!IS_SWAP_FROM_SSE(Entry));

    /* There should be no reference anymore */
    ASSERT(SHARE_COUNT_FROM_SSE(Entry) == 0);

    Page = PFN_FROM_SSE(Entry);
    /* If there is a page, this must be because it's still dirty */
    ASSERT(Page != 0);

    /* Write the page */
    if (IS_DIRTY_SSE(Entry))
        MiWritePage(Segment, Offset->QuadPart, Page);

    /* Remove the section association (rmap entry) BEFORE releasing the page.
     * MmFreePageTablesSectionSegment will free the CACHE_SECTION_PAGE_TABLE
     * that the rmap points to.  If we don't remove the rmap first, a concurrent
     * MmGetSectionAssociation call from the balancer thread can follow the rmap
     * to a freed page table, read a stale Segment pointer, and dereference
     * Segment->FileObject->SectionObjectPointer through freed memory — causing
     * a NULL/garbage pointer dereference at DISPATCH_LEVEL (PFN lock held). */
    MmDeleteSectionAssociation(Page);

    MmReleasePageMemoryConsumer(MC_USER, Page);
}

_When_(OldIrql == MM_NOIRQL, _IRQL_requires_max_(DISPATCH_LEVEL))
_When_(OldIrql == MM_NOIRQL, _Requires_lock_not_held_(MmPfnLock))
_When_(OldIrql != MM_NOIRQL, _Requires_lock_held_(MmPfnLock))
_When_(OldIrql != MM_NOIRQL, _Releases_lock_(MmPfnLock))
_When_(OldIrql != MM_NOIRQL, _IRQL_requires_(DISPATCH_LEVEL))
VOID
NTAPI
MmDereferenceSegmentWithLock(
    _Inout_ PMM_SECTION_SEGMENT Segment,
    _In_ _When_(OldIrql != MM_NOIRQL, _IRQL_restores_) KIRQL OldIrql)
{
    /* Lock the PFN lock because we mess around with SectionObjectPointers */
    if (OldIrql == MM_NOIRQL)
    {
        OldIrql = MiAcquirePfnLock();
    }

    if (InterlockedDecrement64(Segment->ReferenceCount) > 0)
    {
        /* Nothing to do yet */
        MiReleasePfnLock(OldIrql);
        return;
    }

    *Segment->Flags |= MM_SEGMENT_INDELETE;

    /* Flush the segment */
    if (*Segment->Flags & MM_DATAFILE_SEGMENT)
    {
        /* Cache FileObject and SectionObjectPointer BEFORE dropping the PFN lock.
         * Segment->FileObject won't change (we own the segment), but the
         * FileObject itself or its SectionObjectPointer could be freed by
         * another thread after we release the lock. */
        PFILE_OBJECT FileObject = Segment->FileObject;
        PSECTION_OBJECT_POINTERS SectionObjectPointer = FileObject ? FileObject->SectionObjectPointer : NULL;

        MiReleasePfnLock(OldIrql);
        /* Free the page table. This will flush any remaining dirty data */
        MmFreePageTablesSectionSegment(Segment, FreeSegmentPage);

        OldIrql = MiAcquirePfnLock();
        /* Delete the pointer on the file.
         * Only clear DataSectionObject if it still points to us — another
         * thread might have replaced it with a new segment. */
        if (SectionObjectPointer && SectionObjectPointer->DataSectionObject == Segment)
            SectionObjectPointer->DataSectionObject = NULL;
        MiReleasePfnLock(OldIrql);
        {
            /* Validate the FileObject before dereferencing. Under heavy memory
             * pressure, the NTFS driver's close path may race with segment
             * cleanup, causing FileObject to be freed before we get here.
             * Check that the OBJECT_HEADER still has a valid Type pointer. */
            POBJECT_HEADER ObjHdr = OBJECT_TO_OBJECT_HEADER(FileObject);
            if (ObjHdr->Type != NULL && ObjHdr->PointerCount > 0)
            {
                ObDereferenceObject(FileObject);
            }
            else
            {
                DPRINT1("MmDereferenceSegmentWithLock: FileObject %p already freed "
                        "(Type=%p PointerCount=%lld), skipping deref\n",
                        FileObject, ObjHdr->Type, (long long)ObjHdr->PointerCount);
            }
        }

        ExFreePoolWithTag(Segment, TAG_MM_SECTION_SEGMENT);
    }
    else
    {
        /* Most grotesque thing ever */
        PMM_IMAGE_SECTION_OBJECT ImageSectionObject = CONTAINING_RECORD(Segment->ReferenceCount, MM_IMAGE_SECTION_OBJECT, RefCount);
        PMM_SECTION_SEGMENT SectionSegments;
        ULONG NrSegments;
        ULONG i;

        /* Delete the pointer on the file */
        ASSERT(ImageSectionObject->FileObject->SectionObjectPointer->ImageSectionObject == ImageSectionObject);
        ImageSectionObject->FileObject->SectionObjectPointer->ImageSectionObject = NULL;
        MiReleasePfnLock(OldIrql);

        ObDereferenceObject(ImageSectionObject->FileObject);

        NrSegments = ImageSectionObject->NrSegments;
        SectionSegments = ImageSectionObject->Segments;
        for (i = 0; i < NrSegments; i++)
        {
            if (SectionSegments[i].Image.Characteristics & IMAGE_SCN_MEM_SHARED)
            {
                MmpFreePageFileSegment(&SectionSegments[i]);
            }

            MmFreePageTablesSectionSegment(&SectionSegments[i], NULL);
        }

#ifdef _WIN64
        MiReleaseImageRange(ImageSectionObject);
#endif
        ExFreePoolWithTag(ImageSectionObject->Segments, TAG_MM_SECTION_SEGMENT);
        ExFreePoolWithTag(ImageSectionObject, TAG_MM_SECTION_SEGMENT);
    }
}

VOID
NTAPI
MmSharePageEntrySectionSegment(PMM_SECTION_SEGMENT Segment,
                               PLARGE_INTEGER Offset)
{
    ULONG_PTR Entry;

    Entry = MmGetPageEntrySectionSegment(Segment, Offset);
    if (Entry == 0)
    {
        DPRINT1("Entry == 0 for MmSharePageEntrySectionSegment\n");
        KeBugCheck(MEMORY_MANAGEMENT);
    }
    if (SHARE_COUNT_FROM_SSE(Entry) == MAX_SHARE_COUNT)
    {
        DPRINT1("Maximum share count reached\n");
        KeBugCheck(MEMORY_MANAGEMENT);
    }
    if (IS_SWAP_FROM_SSE(Entry))
    {
        KeBugCheck(MEMORY_MANAGEMENT);
    }
    MmSetPageEntrySectionSegment(Segment, Offset, BUMPREF_SSE(Entry));
}

BOOLEAN
NTAPI
MmUnsharePageEntrySectionSegment(PMEMORY_AREA MemoryArea,
                                 PMM_SECTION_SEGMENT Segment,
                                 PLARGE_INTEGER Offset,
                                 BOOLEAN Dirty,
                                 BOOLEAN PageOut,
                                 ULONG_PTR *InEntry)
{
    ULONG_PTR Entry = InEntry ? *InEntry : MmGetPageEntrySectionSegment(Segment, Offset);
    PFN_NUMBER Page = PFN_FROM_SSE(Entry);
    BOOLEAN IsDataMap = BooleanFlagOn(*Segment->Flags, MM_DATAFILE_SEGMENT);
    SWAPENTRY SwapEntry;

    if (Entry == 0)
    {
        DPRINT1("Entry == 0 for MmUnsharePageEntrySectionSegment\n");
        KeBugCheck(MEMORY_MANAGEMENT);
    }
    if (SHARE_COUNT_FROM_SSE(Entry) == 0)
    {
        DPRINT1("Zero share count for unshare (Seg %p Offset %x Page %x)\n", Segment, Offset->LowPart, PFN_FROM_SSE(Entry));
        KeBugCheck(MEMORY_MANAGEMENT);
    }
    if (IS_SWAP_FROM_SSE(Entry))
    {
        KeBugCheck(MEMORY_MANAGEMENT);
    }
    Entry = DECREF_SSE(Entry);
    if (Dirty) Entry = DIRTY_SSE(Entry);

    /* If we are paging-out, pruning the page for real will be taken care of in MmCheckDirtySegment */
    if ((SHARE_COUNT_FROM_SSE(Entry) > 0) || PageOut)
    {
        /* Update the page mapping in the segment and we're done */
        MmSetPageEntrySectionSegment(Segment, Offset, Entry);
        return FALSE;
    }

    /* We are pruning the last mapping on this page. See if we can keep it a bit more. */
    ASSERT(!PageOut);

    if (IsDataMap)
    {
        /*
         * Under memory pressure, do not retain a clean data-file page just
         * because nobody currently maps it.  Without this, MmUnmapViewOfSegment
         * (called from CcRosTrimCache when a VACB is freed) leaves the backing
         * MC_USER pages on the user LRU with SHARE_COUNT==0.  Those pages
         * would only be reclaimed by a subsequent MmTrimUserMemory pass that
         * happens to revisit each of them via MmPageOutPhysicalAddress, which
         * is O(LRU) per balancer wake and lets the install heap exhaust
         * physical memory long before pages flow back to the free list.
         * Reclaiming the page synchronously when CcRosTrimCache drops the
         * last view restores the prompt page-recycle behaviour that the
         * balancer expects.
         *
         * That has to begin above the levels at which faults wait for the
         * pager (MmThrottleForPager). What the pager writes to a mapped file
         * goes through the cache, page for page. Kept, these pages are behind
         * all others on the LRU list: the pager gains nothing until it has
         * been through the whole list, and everybody waits for that long.
         */
        if (MmAvailablePages < max(MmLowMemoryThreshold, 3 * MmPagerHardReserve) &&
            !IS_DIRTY_SSE(Entry) &&
            MmGetSavedSwapEntryPage(Page) == 0)
        {
            MmSetPageEntrySectionSegment(Segment, Offset, 0);
            MmReleasePageMemoryConsumer(MC_USER, Page);
            return TRUE;
        }

        /* We can always keep memory in for data maps */
        MmSetPageEntrySectionSegment(Segment, Offset, Entry);
        return FALSE;
    }

    if (!FlagOn(Segment->Image.Characteristics, IMAGE_SCN_MEM_SHARED))
    {
        ASSERT(Segment->WriteCopy);
        ASSERT(!IS_DIRTY_SSE(Entry));
        ASSERT(MmGetSavedSwapEntryPage(Page) == 0);
        /* So this must have been a read-only page. Keep it ! */
        MmSetPageEntrySectionSegment(Segment, Offset, Entry);
        return FALSE;
    }

    /*
     * So this is a page for a shared section of a DLL.
     * We can keep it if it is not dirty.
     */
    SwapEntry = MmGetSavedSwapEntryPage(Page);
    if ((SwapEntry == 0) && !IS_DIRTY_SSE(Entry))
    {
        MmSetPageEntrySectionSegment(Segment, Offset, Entry);
        return FALSE;
    }

    /*
     * No process maps this modified shared page anymore, but the segment is
     * still alive: its content must survive until the segment itself dies.
     * Ditching it here would hand a fresh zero page to the next process that
     * faults on this offset while others still have the DLL mapped. Keep it
     * resident; under memory pressure the balancer pages it out properly
     * (MmCheckDirtySegment writes it to swap and re-arms the entry), and
     * segment teardown reclaims both the page and any saved swap entry.
     */
    MmSetPageEntrySectionSegment(Segment, Offset, Entry);
    return FALSE;
}

static
NTSTATUS
MiCopyFromUserPage(PFN_NUMBER DestPage, const VOID *SrcAddress)
{
    PEPROCESS Process;
    KIRQL Irql;
    PVOID DestAddress;

    Process = PsGetCurrentProcess();
    DestAddress = MiMapPageInHyperSpace(Process, DestPage, &Irql);
    if (DestAddress == NULL)
    {
        return STATUS_NO_MEMORY;
    }
    ASSERT((ULONG_PTR)DestAddress % PAGE_SIZE == 0);
    ASSERT((ULONG_PTR)SrcAddress % PAGE_SIZE == 0);
    RtlCopyMemory(DestAddress, SrcAddress, PAGE_SIZE);
    MiUnmapPageInHyperSpace(Process, DestAddress, Irql);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
MmMakeSegmentResident(
    _In_ PMM_SECTION_SEGMENT Segment,
    _In_ LONGLONG Offset,
    _In_ ULONG Length,
    _In_opt_ PLARGE_INTEGER ValidDataLength,
    _In_ BOOLEAN SetDirty,
    _In_ BOOLEAN ReadAhead)
{
    /* Let's use a 64K granularity. */
    LONGLONG RangeStart, RangeEnd;
    NTSTATUS Status;
    BOOLEAN Clustered;
    PFILE_OBJECT FileObject = Segment->FileObject;

    /* Calculate our range, aligned on 64K if possible. */
    Status = RtlLongLongAdd(Offset, Length, &RangeEnd);
    ASSERT(NT_SUCCESS(Status));
    if (!NT_SUCCESS(Status))
        return Status;

    /*
     * Read ahead 64K around a page fault, in an image or a data file mapping
     * alike. Cache-manager requests provide their own range. A data file's
     * read-ahead stops at its valid data length: a page past it read ahead
     * now would stay zero-filled after a later extension of the file.
     */
    if (ReadAhead &&
        ((ULONG_PTR)IoGetTopLevelIrp() != FSRTL_MOD_WRITE_TOP_LEVEL_IRP)
        && !FlagOn(FileObject->Flags, FO_RANDOM_ACCESS))
    {
        LONGLONG RequestEnd = RangeEnd;

        if (RequestEnd % PAGE_SIZE)
            RequestEnd += PAGE_SIZE - (RequestEnd % PAGE_SIZE);

        RangeStart = Offset - (Offset % _64K);
        if (RangeEnd % _64K)
            RangeEnd += _64K - (RangeEnd % _64K);

        if (ValidDataLength)
        {
            LONGLONG Limit = ValidDataLength->QuadPart;

            if (Limit % PAGE_SIZE)
                Limit += PAGE_SIZE - (Limit % PAGE_SIZE);
            RangeEnd = max(RequestEnd, min(RangeEnd, Limit));
        }
    }
    else
    {
        RangeStart = Offset  - (Offset % PAGE_SIZE);
        if (RangeEnd % PAGE_SIZE)
            RangeEnd += PAGE_SIZE - (RangeEnd % PAGE_SIZE);
    }

    /* Clamp if needed */
    if (!FlagOn(*Segment->Flags, MM_DATAFILE_SEGMENT))
    {
        if (RangeEnd > Segment->RawLength.QuadPart)
            RangeEnd = Segment->RawLength.QuadPart;
    }

    /* Let's gooooooooo */
    for ( ; RangeStart < RangeEnd; RangeStart += _64K)
    {
        /* First take a look at where we miss pages */
        ULONG ToReadPageBits = 0;
        LONGLONG ChunkEnd = RangeStart + _64K;

        if (ChunkEnd > RangeEnd)
            ChunkEnd = RangeEnd;

        MmLockSectionSegment(Segment);
        for (LONGLONG ChunkOffset = RangeStart; ChunkOffset < ChunkEnd; ChunkOffset += PAGE_SIZE)
        {
            LARGE_INTEGER CurrentOffset;

            CurrentOffset.QuadPart = ChunkOffset;
            ULONG_PTR Entry = MmGetPageEntrySectionSegment(Segment, &CurrentOffset);

            /* Let any pending read proceed */
            while (MM_IS_WAIT_PTE(Entry))
            {
                MmUnlockSectionSegment(Segment);

                KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);

                MmLockSectionSegment(Segment);
                Entry = MmGetPageEntrySectionSegment(Segment, &CurrentOffset);
            }

            if (Entry != 0)
            {
                /* Dirtify it if it's a resident page and we're asked to */
                if (SetDirty && !IS_SWAP_FROM_SSE(Entry))
                {
                    NT_VERIFY(NT_SUCCESS(MmSetPageEntrySectionSegment(Segment, &CurrentOffset, DIRTY_SSE(Entry))));
                }
                continue;
            }

            /*
             * A thread suspending us may itself fault on one of these pages
             * while walking our stack. Defer the suspend APC from the first
             * wait entry until we have replaced or rolled back all of them.
             * Raising IRQL around IoPageRead alone leaves a window when we
             * lower it before publishing the pages.
             */
            if (ToReadPageBits == 0)
                KeEnterCriticalRegion();

            ToReadPageBits |= 1UL << ((ChunkOffset - RangeStart) >> PAGE_SHIFT);

            /* Put a wait entry here */
            Status = MmSetPageEntrySectionSegment(Segment, &CurrentOffset, MAKE_SWAP_SSE(MM_WAIT_ENTRY));
            if (!NT_SUCCESS(Status))
            {
                /* Failed, roll back! */
                DPRINT1("Failed to set wait entry for segment %p at offset %I64d\n", Segment, ChunkOffset);
                LARGE_INTEGER RollbackOffset;
                RollbackOffset.QuadPart = ChunkOffset;
                while (RollbackOffset.QuadPart > RangeStart)
                {
                    RollbackOffset.QuadPart -= PAGE_SIZE;
                    if (MM_IS_WAIT_PTE(MmGetPageEntrySectionSegment(Segment, &RollbackOffset)))
                    {
                        NT_VERIFY(NT_SUCCESS(MmSetPageEntrySectionSegment(Segment, &RollbackOffset, 0)));
                    }
                }

                MmUnlockSectionSegment(Segment);
                KeLeaveCriticalRegion();
                return Status;
            }
            ASSERT(MM_IS_WAIT_PTE(MmGetPageEntrySectionSegment(Segment, &CurrentOffset)));
        }
        MmUnlockSectionSegment(Segment);

        if (ToReadPageBits == 0)
        {
            /* Nothing to do for this chunk */
            continue;
        }

        /* Now perform the actual read */
        LONGLONG ChunkOffset = RangeStart;
        while (ChunkOffset < ChunkEnd)
        {
            /* Move forward if there is a hole */
            ULONG BitSet;
            if (!_BitScanForward(&BitSet, ToReadPageBits))
            {
                /* Nothing more to read */
                break;
            }
            ToReadPageBits >>= BitSet;
            ChunkOffset += BitSet * PAGE_SIZE;
            ASSERT(ChunkOffset < ChunkEnd);

            /* Get the range we have to read */
            _BitScanForward(&BitSet, ~ToReadPageBits);
            ULONG ReadLength = BitSet * PAGE_SIZE;

            ASSERT(ReadLength <= _64K);

            /* Clamp (This is for image mappings */
            if ((ChunkOffset + ReadLength) > ChunkEnd)
                ReadLength = ChunkEnd - ChunkOffset;

            ASSERT(ReadLength != 0);

            /* Allocate a MDL */
            PMDL Mdl = IoAllocateMdl(NULL, ReadLength, FALSE, FALSE, NULL);
            if (!Mdl)
            {
                /* Damn. Roll-back. */
                MmLockSectionSegment(Segment);
                while (ChunkOffset < ChunkEnd)
                {
                    if (ToReadPageBits & 1)
                    {
                        LARGE_INTEGER CurrentOffset;
                        CurrentOffset.QuadPart = ChunkOffset;
                        ASSERT(MM_IS_WAIT_PTE(MmGetPageEntrySectionSegment(Segment, &CurrentOffset)));
                        MmSetPageEntrySectionSegment(Segment, &CurrentOffset, 0);
                    }
                    ToReadPageBits >>= 1;
                    ChunkOffset += PAGE_SIZE;
                }
                MmUnlockSectionSegment(Segment);
                KeLeaveCriticalRegion();
                return STATUS_INSUFFICIENT_RESOURCES;
            }

            /* Get our pages */
            PPFN_NUMBER Pages = MmGetMdlPfnArray(Mdl);
            RtlZeroMemory(Pages, BYTES_TO_PAGES(ReadLength) * sizeof(PFN_NUMBER));
            for (UINT i = 0; i < BYTES_TO_PAGES(ReadLength); i++)
            {
                Status = MmRequestPageMemoryConsumer(MC_USER, FALSE, &Pages[i]);
                if (!NT_SUCCESS(Status))
                {
                    /* Damn. Roll-back. */
                    for (UINT j = 0; j < i; j++)
                        MmReleasePageMemoryConsumer(MC_USER, Pages[j]);
                    goto Failed;
                }
            }

            Mdl->MdlFlags |= MDL_PAGES_LOCKED | MDL_IO_PAGE_READ;

            LARGE_INTEGER FileOffset;
            FileOffset.QuadPart = Segment->Image.FileOffset + ChunkOffset;

            /* If the whole range lies beyond the valid data length there is no
             * file data to read at all, so the zeroed pages are served as-is.
             * Otherwise the read is issued at its full (page-granular) length and
             * the filesystem is left to bound it to the valid data and zero-fill
             * the tail past ValidDataLength, exactly as the Windows data-section
             * fault path does. The pages were allocated zeroed (MiRemoveZeroPage),
             * so any bytes the filesystem leaves untouched beyond the valid data
             * remain zero. Clamping the read down to ValidDataLength here would
             * keep the request from ever crossing the end of file, hiding it from
             * filesystems that only zero-fill (or report STATUS_END_OF_FILE) once
             * a read actually reaches past it. */
            if (ValidDataLength && (FileOffset.QuadPart >= ValidDataLength->QuadPart))
            {
                /* The page comes from the zero list; there is no valid file data to read. */
                goto AssignPagesToSegment;
            }

            KEVENT Event;
            KeInitializeEvent(&Event, NotificationEvent, FALSE);

            /* Disable APCs */
            KIRQL OldIrql;
            KeRaiseIrql(APC_LEVEL, &OldIrql);

            IO_STATUS_BLOCK Iosb;
            Status = IoPageRead(FileObject, Mdl, &FileOffset, &Event, &Iosb);
            if (Status == STATUS_PENDING)
            {
                KeWaitForSingleObject(&Event, WrPageIn, KernelMode, FALSE, NULL);
                Status = Iosb.Status;
            }
            else
            {
                Iosb.Status = Status;
            }
            if (Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA)
            {
                MmUnmapLockedPages(Mdl->MappedSystemVa, Mdl);
            }

            KeLowerIrql(OldIrql);

            if (Status == STATUS_END_OF_FILE)
            {
                DPRINT1("Got STATUS_END_OF_FILE at offset %I64d for file %wZ.\n", FileOffset.QuadPart, &FileObject->FileName);
                Status = STATUS_SUCCESS;
            }

            if (!NT_SUCCESS(Status))
            {
                /* Damn. Roll back. */
                for (UINT i = 0; i < BYTES_TO_PAGES(ReadLength); i++)
                    MmReleasePageMemoryConsumer(MC_USER, Pages[i]);

Failed:
                /* Was anything but the requested page a part of this? */
                Clustered = ReadAhead &&
                            (ReadLength > PAGE_SIZE || ChunkOffset != Offset - (Offset % PAGE_SIZE));

                MmLockSectionSegment(Segment);
                while (ChunkOffset < ChunkEnd)
                {
                    if (ToReadPageBits & 1)
                    {
                        LARGE_INTEGER CurrentOffset;
                        CurrentOffset.QuadPart = ChunkOffset;
                        ASSERT(MM_IS_WAIT_PTE(MmGetPageEntrySectionSegment(Segment, &CurrentOffset)));
                        MmSetPageEntrySectionSegment(Segment, &CurrentOffset, 0);
                    }
                    ToReadPageBits >>= 1;
                    ChunkOffset += PAGE_SIZE;
                }
                MmUnlockSectionSegment(Segment);
                IoFreeMdl(Mdl);
                KeLeaveCriticalRegion();

                /*
                 * Nobody asked for the pages around the requested one. If they
                 * can't be read, for a bad sector or a lack of memory, try the
                 * requested page alone.
                 */
                if (Clustered)
                    return MmMakeSegmentResident(Segment, Offset, Length, ValidDataLength, SetDirty, FALSE);
                return Status;
            }

#ifdef _WIN64
            /* Relocate what came from the file, for every process at once */
            if (!FlagOn(*Segment->Flags, MM_DATAFILE_SEGMENT))
            {
                PMM_IMAGE_SECTION_OBJECT ImageSectionObject = ImageSectionObjectFromSegment(Segment);

                if (ImageSectionObject->RelocationDelta)
                {
                    for (UINT i = 0; i < BYTES_TO_PAGES(ReadLength); i++)
                    {
                        MiRelocateImagePage(ImageSectionObject,
                                            (ULONG)(Segment->Image.VirtualAddress + ChunkOffset + i * PAGE_SIZE),
                                            Pages[i]);
                    }
                }
            }
#endif

AssignPagesToSegment:
            MmLockSectionSegment(Segment);

            for (UINT i = 0; i < BYTES_TO_PAGES(ReadLength); i++)
            {
                ULONG_PTR Entry = MAKE_SSE(Pages[i] << PAGE_SHIFT, 0);
                LARGE_INTEGER CurrentOffset;
                CurrentOffset.QuadPart = ChunkOffset + (i * PAGE_SIZE);

                ASSERT(MM_IS_WAIT_PTE(MmGetPageEntrySectionSegment(Segment, &CurrentOffset)));

                if (SetDirty)
                    Entry = DIRTY_SSE(Entry);

                MmSetPageEntrySectionSegment(Segment, &CurrentOffset, Entry);
            }

            MmUnlockSectionSegment(Segment);

            IoFreeMdl(Mdl);
            ToReadPageBits >>= BitSet;
            ChunkOffset += BitSet * PAGE_SIZE;
        }

        KeLeaveCriticalRegion();
    }

    return STATUS_SUCCESS;
}

static VOID
MmAlterViewAttributes(PMMSUPPORT AddressSpace,
                      PVOID BaseAddress,
                      SIZE_T RegionSize,
                      ULONG OldType,
                      ULONG OldProtect,
                      ULONG NewType,
                      ULONG NewProtect)
{
    PMEMORY_AREA MemoryArea;
    PMM_SECTION_SEGMENT Segment;
    BOOLEAN DoCOW = FALSE;
    ULONG i;
    PEPROCESS Process = MmGetAddressSpaceOwner(AddressSpace);

    MemoryArea = MmLocateMemoryAreaByAddress(AddressSpace, BaseAddress);
    ASSERT(MemoryArea != NULL);
    Segment = MemoryArea->SectionData.Segment;
    MmLockSectionSegment(Segment);

    if ((Segment->WriteCopy) &&
            (NewProtect == PAGE_READWRITE || NewProtect == PAGE_EXECUTE_READWRITE))
    {
        DoCOW = TRUE;
    }

    if (OldProtect != NewProtect)
    {
        for (i = 0; i < PAGE_ROUND_UP(RegionSize) / PAGE_SIZE; i++)
        {
            SWAPENTRY SwapEntry;
            PVOID Address = (char*)BaseAddress + (i * PAGE_SIZE);
            ULONG Protect = NewProtect;

            /* Wait for a wait entry to disappear */
            do
            {
                MmGetPageFileMapping(Process, Address, &SwapEntry);
                if (SwapEntry != MM_WAIT_ENTRY)
                    break;
                MmUnlockSectionSegment(Segment);
                MmUnlockAddressSpace(AddressSpace);
                KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);
                MmLockAddressSpace(AddressSpace);
                MmLockSectionSegment(Segment);
            }
            while (TRUE);

            /*
             * If we doing COW for this segment then check if the page is
             * already private.
             */
            if (DoCOW && (MmIsPagePresent(Process, Address) || MmIsDisabledPage(Process, Address)))
            {
                LARGE_INTEGER Offset;
                ULONG_PTR Entry;
                PFN_NUMBER Page;

                Offset.QuadPart = (ULONG_PTR)Address - MA_GetStartingAddress(MemoryArea)
                                  + MemoryArea->SectionData.ViewOffset;
                Entry = MmGetPageEntrySectionSegment(Segment, &Offset);
                /*
                 * An MM_WAIT_ENTRY is ok in this case...  It'll just count as
                 * IS_SWAP_FROM_SSE and we'll do the right thing.
                 */
                Page = MmGetPfnForProcess(Process, Address);

                /* Choose protection based on what was requested */
                if (NewProtect == PAGE_EXECUTE_READWRITE)
                    Protect = PAGE_EXECUTE_READ;
                else
                    Protect = PAGE_READONLY;

                if (IS_SWAP_FROM_SSE(Entry) || PFN_FROM_SSE(Entry) != Page)
                {
                    Protect = NewProtect;
                }
            }

            if (MmIsPagePresent(Process, Address) || MmIsDisabledPage(Process, Address))
            {
                MmSetPageProtect(Process, Address,
                                 Protect);
            }
        }
    }

    MmUnlockSectionSegment(Segment);
}

NTSTATUS
NTAPI
MmNotPresentFaultSectionView(KPROCESSOR_MODE Mode,
                             PMMSUPPORT AddressSpace,
                             MEMORY_AREA* MemoryArea,
                             PVOID Address,
                             BOOLEAN Locked)
{
    LARGE_INTEGER Offset;
    PFN_NUMBER Page;
    NTSTATUS Status;
    PMM_SECTION_SEGMENT Segment;
    ULONG_PTR Entry;
    ULONG_PTR Entry1;
    ULONG Attributes;
    PMM_REGION Region;
    BOOLEAN HasSwapEntry;
    PVOID PAddress;
    PEPROCESS Process = MmGetAddressSpaceOwner(AddressSpace);
    SWAPENTRY SwapEntry;

    ASSERT(Locked);

    /*
     * There is a window between taking the page fault and locking the
     * address space when another thread could load the page so we check
     * that.
     */
    if (MmIsPagePresent(Process, Address))
    {
        return STATUS_SUCCESS;
    }

    if (MmIsDisabledPage(Process, Address))
    {
        return STATUS_ACCESS_VIOLATION;
    }

    /*
     * Check for the virtual memory area being deleted.
     */
    if (MemoryArea->DeleteInProgress)
    {
        return STATUS_UNSUCCESSFUL;
    }

    PAddress = MM_ROUND_DOWN(Address, PAGE_SIZE);
    Offset.QuadPart = (ULONG_PTR)PAddress - MA_GetStartingAddress(MemoryArea)
                      + MemoryArea->SectionData.ViewOffset;

    Segment = MemoryArea->SectionData.Segment;
    Region = MmFindRegion((PVOID)MA_GetStartingAddress(MemoryArea),
                          &MemoryArea->SectionData.RegionListHead,
                          Address, NULL);
    ASSERT(Region != NULL);

    /* Check for a NOACCESS mapping */
    if (Region->Protect & PAGE_NOACCESS)
    {
        return STATUS_ACCESS_VIOLATION;
    }

    if (Region->Protect & PAGE_GUARD)
    {
        /* Remove it, from the faulting page: regions are page granular */
        Status = MmAlterRegion(AddressSpace, (PVOID)MA_GetStartingAddress(MemoryArea),
                &MemoryArea->SectionData.RegionListHead,
                PAGE_ALIGN(Address), PAGE_SIZE, Region->Type, Region->Protect & ~PAGE_GUARD,
                MmAlterViewAttributes);

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Removing PAGE_GUARD protection failed : 0x%08x.\n", Status);
        }

        return STATUS_GUARD_PAGE_VIOLATION;
    }

    HasSwapEntry = MmIsPageSwapEntry(Process, Address);

    /* See if we should use a private page */
    if (HasSwapEntry)
    {
        SWAPENTRY DummyEntry;

        MmGetPageFileMapping(Process, Address, &SwapEntry);
        if (SwapEntry == MM_WAIT_ENTRY)
        {
            MmUnlockAddressSpace(AddressSpace);
            KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);
            MmLockAddressSpace(AddressSpace);
            return STATUS_MM_RESTART_OPERATION;
        }

        MI_SET_USAGE(MI_USAGE_SECTION);
        if (Process) MI_SET_PROCESS2(Process->ImageFileName);
        if (!Process) MI_SET_PROCESS2("Kernel Section");
        Status = MmRequestPageMemoryConsumer(MC_USER, TRUE, &Page);
        if (!NT_SUCCESS(Status))
        {
            return STATUS_NO_MEMORY;
        }

        /*
         * Must be private page we have swapped out.
         */

        /*
        * Sanity check
        */
        MmDeletePageFileMapping(Process, Address, &DummyEntry);
        ASSERT(DummyEntry == SwapEntry);

        /* Tell everyone else we are serving the fault. */
        MmCreatePageFileMapping(Process, Address, MM_WAIT_ENTRY);

        MmUnlockAddressSpace(AddressSpace);

        Status = MmReadFromSwapPage(SwapEntry, Page);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("MmReadFromSwapPage failed, status = %x\n", Status);

            /* The paging file has the only copy: leave things as they were */
            MmLockAddressSpace(AddressSpace);
            MmDeletePageFileMapping(Process, PAddress, &DummyEntry);
            ASSERT(DummyEntry == MM_WAIT_ENTRY);
            MmCreatePageFileMapping(Process, PAddress, SwapEntry);
            MmReleasePageMemoryConsumer(MC_USER, Page);

            if (Status == STATUS_NO_MEMORY || Status == STATUS_INSUFFICIENT_RESOURCES)
                return STATUS_NO_MEMORY;
            return STATUS_IN_PAGE_ERROR;
        }

        MmLockAddressSpace(AddressSpace);
        MmDeletePageFileMapping(Process, PAddress, &DummyEntry);
        ASSERT(DummyEntry == MM_WAIT_ENTRY);

        Status = MmCreateVirtualMapping(Process,
                                        PAddress,
                                        Region->Protect,
                                        Page);
        if (!NT_SUCCESS(Status))
        {
            DPRINT("MmCreateVirtualMapping failed, not out of memory\n");
            KeBugCheck(MEMORY_MANAGEMENT);
            return Status;
        }

        /*
         * Store the swap entry for later use.
         */
        MmSetSavedSwapEntryPage(Page, SwapEntry);

        /*
         * Add the page to the process's working set
         */
        if (Process) MmInsertRmap(Page, Process, Address);
        /*
         * Finish the operation
         */
        DPRINT("Address 0x%p\n", Address);
        return STATUS_SUCCESS;
    }

    /*
     * Lock the segment
     */
    MmLockSectionSegment(Segment);

    /*
     * Satisfying a page fault on a map of /Device/PhysicalMemory is easy
     */
    if ((*Segment->Flags) & MM_PHYSICALMEMORY_SEGMENT)
    {
        MmUnlockSectionSegment(Segment);
        /*
         * Just map the desired physical page
         */
        Page = (PFN_NUMBER)(Offset.QuadPart >> PAGE_SHIFT);
        Status = MmCreatePhysicalMapping(Process,
                                         PAddress,
                                         Region->Protect,
                                         Page);
        if (!NT_SUCCESS(Status))
        {
            DPRINT("MmCreateVirtualMappingUnsafe failed, not out of memory\n");
            KeBugCheck(MEMORY_MANAGEMENT);
            return Status;
        }

        /*
         * Cleanup and release locks
         */
        DPRINT("Address 0x%p\n", Address);
        return STATUS_SUCCESS;
    }

    /*
     * Check if this page needs to be mapped COW
     */
    if ((Segment->WriteCopy) &&
        (Region->Protect == PAGE_READWRITE || Region->Protect == PAGE_EXECUTE_READWRITE))
    {
        Attributes = Region->Protect == PAGE_READWRITE ? PAGE_READONLY : PAGE_EXECUTE_READ;
    }
    else
    {
        Attributes = Region->Protect;
    }


    /*
     * Get the entry corresponding to the offset within the section
     */
    Entry = MmGetPageEntrySectionSegment(Segment, &Offset);
    if (Entry == 0)
    {
        /*
         * If the entry is zero, then we need to load the page.
         */
        if ((Offset.QuadPart >= (LONGLONG)PAGE_ROUND_UP(Segment->RawLength.QuadPart)) && (MemoryArea->VadNode.u.VadFlags.VadType == VadImageMap))
        {
            /* We are beyond the data which is on file. Just get a new page. */
            MI_SET_USAGE(MI_USAGE_SECTION);
            if (Process) MI_SET_PROCESS2(Process->ImageFileName);
            if (!Process) MI_SET_PROCESS2("Kernel Section");
            Status = MmRequestPageMemoryConsumer(MC_USER, FALSE, &Page);
            if (!NT_SUCCESS(Status))
            {
                MmUnlockSectionSegment(Segment);
                return STATUS_NO_MEMORY;
            }
            MmSetPageEntrySectionSegment(Segment, &Offset, MAKE_SSE(Page << PAGE_SHIFT, 1));
            MmUnlockSectionSegment(Segment);

            Status = MmCreateVirtualMapping(Process, PAddress, Attributes, Page);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("Unable to create virtual mapping\n");
                KeBugCheck(MEMORY_MANAGEMENT);
            }
            ASSERT(MmIsPagePresent(Process, PAddress));
            if (Process)
                MmInsertRmap(Page, Process, Address);

            DPRINT("Address 0x%p\n", Address);
            return STATUS_SUCCESS;
        }

        MmUnlockSectionSegment(Segment);
        MmUnlockAddressSpace(AddressSpace);

        PFSRTL_COMMON_FCB_HEADER FcbHeader = Segment->FileObject->FsContext;
        LARGE_INTEGER ValidDataLengthSnapshot;
        PLARGE_INTEGER ValidDataLength = NULL;

        /*
         * The data must be paged in. A page below the VDL is read: it does not
         * matter whether the file is being extended. Only to be sure that a
         * page is past it, the thread that may be extending the file has to
         * be waited for. Only a fault in user mode can wait. The kernel can
         * have this file or another one locked already, for example for a write
         * whose data is in this view, and the owner of our file may be waiting
         * for that one. Do not hold the lock across IoPageRead: filesystem
         * paging reads may need the same resource and would otherwise deadlock.
         */
        if (MemoryArea->VadNode.u.VadFlags.VadType != VadImageMap)
        {
            ValidDataLengthSnapshot = FcbHeader->ValidDataLength;
            if (Mode != KernelMode && Offset.QuadPart >= ValidDataLengthSnapshot.QuadPart)
            {
                FsRtlAcquireFileExclusive(Segment->FileObject);
                ValidDataLengthSnapshot = FcbHeader->ValidDataLength;
                FsRtlReleaseFile(Segment->FileObject);
            }
            ValidDataLength = &ValidDataLengthSnapshot;
        }

        Status = MmMakeSegmentResident(Segment,
                                       Offset.QuadPart,
                                       PAGE_SIZE,
                                       ValidDataLength,
                                       FALSE,
                                       TRUE);

        /* Lock address space again */
        MmLockAddressSpace(AddressSpace);
        if (!NT_SUCCESS(Status))
        {
            if (Status == STATUS_NO_MEMORY)
            {
                return Status;
            }
            /* Damn */
            DPRINT1("Failed to page data in!\n");
            return STATUS_IN_PAGE_ERROR;
        }

        /* Everything went fine. Restart the operation */
        return STATUS_MM_RESTART_OPERATION;
    }
    else if (IS_SWAP_FROM_SSE(Entry))
    {
        SWAPENTRY SwapEntry;

        SwapEntry = SWAPENTRY_FROM_SSE(Entry);

        /* See if a page op is running on this segment. */
        if (SwapEntry == MM_WAIT_ENTRY)
        {
            MmUnlockSectionSegment(Segment);
            MmUnlockAddressSpace(AddressSpace);
            KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);
            MmLockAddressSpace(AddressSpace);
            return STATUS_MM_RESTART_OPERATION;
        }

        Status = MmRequestPageMemoryConsumer(MC_USER, TRUE, &Page);
        if (!NT_SUCCESS(Status))
        {
            MmUnlockSectionSegment(Segment);
            return STATUS_NO_MEMORY;
        }

        /*
        * Release all our locks and read in the page from disk
        */
        MmSetPageEntrySectionSegment(Segment, &Offset, MAKE_SWAP_SSE(MM_WAIT_ENTRY));
        MmUnlockSectionSegment(Segment);

        MmUnlockAddressSpace(AddressSpace);

        Status = MmReadFromSwapPage(SwapEntry, Page);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("MmReadFromSwapPage failed, status = %x\n", Status);

            /* As above, and others may be waiting for the page */
            MmLockAddressSpace(AddressSpace);
            MmLockSectionSegment(Segment);
            ASSERT(MmGetPageEntrySectionSegment(Segment, &Offset) == MAKE_SWAP_SSE(MM_WAIT_ENTRY));
            MmSetPageEntrySectionSegment(Segment, &Offset, MAKE_SWAP_SSE(SwapEntry));
            MmUnlockSectionSegment(Segment);
            MmReleasePageMemoryConsumer(MC_USER, Page);

            if (Status == STATUS_NO_MEMORY || Status == STATUS_INSUFFICIENT_RESOURCES)
                return STATUS_NO_MEMORY;
            return STATUS_IN_PAGE_ERROR;
        }

        /*
         * Relock the address space and segment
         */
        MmLockAddressSpace(AddressSpace);
        MmLockSectionSegment(Segment);

        /*
         * Check the entry. No one should change the status of a page
         * that has a pending page-in.
         */
        Entry1 = MmGetPageEntrySectionSegment(Segment, &Offset);
        if (Entry1 != MAKE_SWAP_SSE(MM_WAIT_ENTRY))
        {
            DPRINT1("Someone changed ppte entry while we slept (%x vs %x)\n", Entry, Entry1);
            KeBugCheck(MEMORY_MANAGEMENT);
        }

        /*
         * Save the swap entry.
         */
        MmSetSavedSwapEntryPage(Page, SwapEntry);

        /* Map the page into the process address space */
        Status = MmCreateVirtualMapping(Process,
                                        PAddress,
                                        Attributes,
                                        Page);
        if (!NT_SUCCESS(Status))
        {
            /* Out of pages for the page table. Put the offset back the way we
             * found it -- it still reads MM_WAIT_ENTRY from our read-in -- and
             * let the caller retry once the pager has freed something. The
             * saved swap entry has to go first, or releasing the page would
             * free the very slot we are handing back to the segment. */
            MmSetSavedSwapEntryPage(Page, 0);
            MmSetPageEntrySectionSegment(Segment, &Offset, MAKE_SWAP_SSE(SwapEntry));
            MmUnlockSectionSegment(Segment);
            MmReleasePageMemoryConsumer(MC_USER, Page);
            return STATUS_NO_MEMORY;
        }
        if (Process)
            MmInsertRmap(Page, Process, Address);

        /*
         * Mark the offset within the section as having valid, in-memory
         * data
         */
        Entry = MAKE_SSE(Page << PAGE_SHIFT, 1);
        MmSetPageEntrySectionSegment(Segment, &Offset, Entry);
        MmUnlockSectionSegment(Segment);

        DPRINT("Address 0x%p\n", Address);
        return STATUS_SUCCESS;
    }
    else
    {
        /* We already have a page on this section offset. Map it into the process address space. */
        Page = PFN_FROM_SSE(Entry);

        Status = MmCreateVirtualMapping(Process,
                                        PAddress,
                                        Attributes,
                                        Page);
        if (!NT_SUCCESS(Status))
        {
            /* Making the mapping needs a page table page, and there was none
             * left. That is a shortage, not a broken state -- and nothing has
             * been changed yet, so the caller can simply retry once the pager
             * has freed something. This function already reports a failed
             * page allocation that way; bugchecking here instead would turn a
             * transient shortage into a dead machine. */
            MmUnlockSectionSegment(Segment);
            return STATUS_NO_MEMORY;
        }

        if (Process)
        {
            /*
             * Invariant: PTE was 0 (MmCreateVirtualMapping just made it
             * valid), so on the SSE-resident path this rmap MUST be absent.
             * If present, a prior pageout/COW path leaked an rmap; surface
             * it here at the choke point rather than via dup-rmap KeBugCheck
             * inside MmInsertRmap.
             */
#if DBG
            if (MmRmapEntryExists(Page, Process, Address))
            {
                MmValidateRmapChain(Page, Process, Address);
                MmDumpRmapTrace(Page, Process, Address);
                MmDumpPteTrace(Address);
                ASSERT(FALSE);
            }
#endif
            MmInsertRmap(Page, Process, Address);
        }

        /* Take a reference on it */
        MmSharePageEntrySectionSegment(Segment, &Offset);
        MmUnlockSectionSegment(Segment);

        DPRINT("Address 0x%p\n", Address);
        return STATUS_SUCCESS;
    }
}

NTSTATUS
NTAPI
MmAccessFaultSectionView(KPROCESSOR_MODE Mode,
                         PMMSUPPORT AddressSpace,
                         MEMORY_AREA* MemoryArea,
                         PVOID Address,
                         BOOLEAN Locked)
{
    PMM_SECTION_SEGMENT Segment;
    PFN_NUMBER OldPage;
    PFN_NUMBER NewPage;
    PFN_NUMBER UnmappedPage;
    PVOID PAddress;
    LARGE_INTEGER Offset;
    PMM_REGION Region;
    ULONG_PTR Entry;
    PEPROCESS Process = MmGetAddressSpaceOwner(AddressSpace);
    BOOLEAN Cow = FALSE;
    ULONG NewProtect;
    BOOLEAN Unmapped;
    NTSTATUS Status;

    DPRINT("MmAccessFaultSectionView(%p, %p, %p)\n", AddressSpace, MemoryArea, Address);

    /* Get the region for this address */
    Region = MmFindRegion((PVOID)MA_GetStartingAddress(MemoryArea),
                        &MemoryArea->SectionData.RegionListHead,
                        Address, NULL);
    ASSERT(Region != NULL);
    if (!(Region->Protect & PAGE_IS_WRITABLE))
        return STATUS_ACCESS_VIOLATION;

    /* Make sure we have a page mapping for this address.  */
    if (!MmIsPagePresent(Process, Address))
    {
        NTSTATUS Status = MmNotPresentFaultSectionView(Mode, AddressSpace, MemoryArea, Address, Locked);
        if (!NT_SUCCESS(Status))
        {
            /* This is invalid access ! */
            return Status;
        }
    }

    /*
     * Check if the page has already been set readwrite
     */
    if (MmGetPageProtect(Process, Address) & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))
    {
        DPRINT("Address 0x%p\n", Address);
        return STATUS_SUCCESS;
    }

    /* Check if we are doing Copy-On-Write */
    Segment = MemoryArea->SectionData.Segment;
    Cow = Segment->WriteCopy || (Region->Protect & PAGE_IS_WRITECOPY);

    if (!Cow)
    {
        /* Simply update page protection and we're done */
        MmSetPageProtect(Process, Address, Region->Protect);
        return STATUS_SUCCESS;
    }

    /* Calculate the new protection & check if we should update the region */
    NewProtect = Region->Protect;
    if (NewProtect & PAGE_IS_WRITECOPY)
    {
        NewProtect &= ~PAGE_IS_WRITECOPY;
        if (Region->Protect & PAGE_IS_EXECUTABLE)
            NewProtect |= PAGE_EXECUTE_READWRITE;
        else
            NewProtect |= PAGE_READWRITE;
        /*
         * The written page, not PAGE_SIZE bytes from the faulting address:
         * regions are page granular. From an unaligned address the region
         * split would end inside the next page, leaving a piece of it with
         * the new protection, which then applies to the whole next page.
         */
        MmAlterRegion(AddressSpace, (PVOID)MA_GetStartingAddress(MemoryArea),
                &MemoryArea->SectionData.RegionListHead,
                PAGE_ALIGN(Address), PAGE_SIZE, Region->Type, NewProtect,
                MmAlterViewAttributes);
    }

    /*
     * Find the offset of the page
     */
    PAddress = MM_ROUND_DOWN(Address, PAGE_SIZE);
    Offset.QuadPart = (ULONG_PTR)PAddress - MA_GetStartingAddress(MemoryArea)
                      + MemoryArea->SectionData.ViewOffset;

    /* Get the page mapping this section offset. */
    MmLockSectionSegment(Segment);
    Entry = MmGetPageEntrySectionSegment(Segment, &Offset);

    /* Get the current page mapping for the process */
    ASSERT(MmIsPagePresent(Process, PAddress));
    OldPage = MmGetPfnForProcess(Process, PAddress);
    ASSERT(OldPage != 0);

    if (IS_SWAP_FROM_SSE(Entry) ||
            PFN_FROM_SSE(Entry) != OldPage)
    {
        MmUnlockSectionSegment(Segment);
        /* This is a private page. We must only change the page protection. */
        MmSetPageProtect(Process, PAddress, NewProtect);
        return STATUS_SUCCESS;
    }

    /*
     * Allocate a page
     */
    Status = MmRequestPageMemoryConsumer(MC_USER, TRUE, &NewPage);
    if (!NT_SUCCESS(Status))
    {
        MmUnlockSectionSegment(Segment);
        return STATUS_NO_MEMORY;
    }

    /*
     * Copy the old page
     */
    NT_VERIFY(NT_SUCCESS(MiCopyFromUserPage(NewPage, PAddress)));

    /*
     * Unshare the old page.
     */
    DPRINT("Swapping page (Old %x New %x)\n", OldPage, NewPage);
    Unmapped = MmDeleteVirtualMapping(Process, PAddress, NULL, &UnmappedPage);
    if (!Unmapped || (UnmappedPage != OldPage))
    {
        /* Uh , we had a page just before, but suddenly it changes. Someone corrupted us. */
        KeBugCheckEx(MEMORY_MANAGEMENT,
                    (ULONG_PTR)Process,
                    (ULONG_PTR)PAddress,
                    (ULONG_PTR)__FILE__,
                    __LINE__);
    }

    if (Process)
        MmDeleteRmap(OldPage, Process, PAddress);
    MmUnsharePageEntrySectionSegment(MemoryArea, Segment, &Offset, FALSE, FALSE, NULL);
    MmUnlockSectionSegment(Segment);

    /*
     * Set the PTE to point to the new page
     */
    if (!NT_SUCCESS(MmCreateVirtualMapping(Process, PAddress, NewProtect, NewPage)))
    {
        DPRINT1("MmCreateVirtualMapping failed, unable to create virtual mapping, not out of memory\n");
        KeBugCheck(MEMORY_MANAGEMENT);
    }

    if (Process)
        MmInsertRmap(NewPage, Process, PAddress);

    DPRINT("Address 0x%p\n", Address);
    return STATUS_SUCCESS;
}

/*
 * An image view is one allocation on Windows (one VAD), but RosMm maps each
 * segment of an image view as a memory area of its own. Return the memory area
 * that continues the image view of MemoryArea right after its end, or NULL
 * if the view ends there. The caller holds the address space lock.
 */
PMEMORY_AREA
NTAPI
MmGetNextImageViewArea(PMMSUPPORT AddressSpace,
                       PMEMORY_AREA MemoryArea)
{
    PMEMORY_AREA NextArea;
    PMM_SECTION_SEGMENT Segment, NextSegment;

    ASSERT(MemoryArea->Type == MEMORY_AREA_SECTION_VIEW);

    if (MemoryArea->VadNode.u.VadFlags.VadType != VadImageMap)
        return NULL;

    NextArea = MmLocateMemoryAreaByAddress(AddressSpace, (PVOID)MA_GetEndingAddress(MemoryArea));
    if ((NextArea == NULL) ||
        (NextArea->Type != MEMORY_AREA_SECTION_VIEW) ||
        (NextArea->VadNode.u.VadFlags.VadType != VadImageMap))
    {
        return NULL;
    }

    /* Same image section, mapped at the same base */
    Segment = MemoryArea->SectionData.Segment;
    NextSegment = NextArea->SectionData.Segment;
    if ((ImageSectionObjectFromSegment(NextSegment) != ImageSectionObjectFromSegment(Segment)) ||
        (MA_GetStartingAddress(NextArea) - NextSegment->Image.VirtualAddress !=
         MA_GetStartingAddress(MemoryArea) - Segment->Image.VirtualAddress))
    {
        return NULL;
    }

    ASSERT(MA_GetStartingAddress(NextArea) == MA_GetEndingAddress(MemoryArea));
    return NextArea;
}

/*
 * The protection a page of a view gets when Protect is asked for. A page of a
 * copy-on-write view or image that is still shared is copied when it is
 * written, and Windows reports it as PAGE_WRITECOPY or PAGE_EXECUTE_WRITECOPY.
 * One the process has its own copy of is an ordinary writable page.
 */
static
ULONG
MiGetViewPageProtect(PMMSUPPORT AddressSpace,
                     PMEMORY_AREA MemoryArea,
                     PVOID Address,
                     ULONG Protect)
{
    PEPROCESS Process = MmGetAddressSpaceOwner(AddressSpace);
    PMM_SECTION_SEGMENT Segment = MemoryArea->SectionData.Segment;
    BOOLEAN IsPrivate = FALSE;
    LARGE_INTEGER Offset;
    SWAPENTRY SwapEntry;
    ULONG_PTR Entry;

    if (!(Protect & PAGE_IS_WRITECOPY) &&
        !((Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) &&
          (MemoryArea->VadNode.u.VadFlags.VadType == VadImageMap) &&
          Segment->WriteCopy))
    {
        return Protect;
    }

    MmGetPageFileMapping(Process, Address, &SwapEntry);
    if (SwapEntry != 0)
    {
        /* Only private pages go to the page file from here */
        IsPrivate = TRUE;
    }
    else if (MmIsPagePresent(Process, Address) || MmIsDisabledPage(Process, Address))
    {
        Offset.QuadPart = (ULONG_PTR)Address - MA_GetStartingAddress(MemoryArea)
                          + MemoryArea->SectionData.ViewOffset;
        MmLockSectionSegment(Segment);
        Entry = MmGetPageEntrySectionSegment(Segment, &Offset);
        IsPrivate = IS_SWAP_FROM_SSE(Entry) ||
                    (PFN_FROM_SSE(Entry) != MmGetPfnForProcess(Process, Address));
        MmUnlockSectionSegment(Segment);
    }

    if (IsPrivate)
    {
        if (Protect & PAGE_WRITECOPY)
            Protect = (Protect & ~PAGE_WRITECOPY) | PAGE_READWRITE;
        else if (Protect & PAGE_EXECUTE_WRITECOPY)
            Protect = (Protect & ~PAGE_EXECUTE_WRITECOPY) | PAGE_EXECUTE_READWRITE;
    }
    else
    {
        if (Protect & PAGE_READWRITE)
            Protect = (Protect & ~PAGE_READWRITE) | PAGE_WRITECOPY;
        else if (Protect & PAGE_EXECUTE_READWRITE)
            Protect = (Protect & ~PAGE_EXECUTE_READWRITE) | PAGE_EXECUTE_WRITECOPY;
    }
    return Protect;
}

NTSTATUS
NTAPI
MmProtectSectionView(PMMSUPPORT AddressSpace,
                     PMEMORY_AREA MemoryArea,
                     PVOID BaseAddress,
                     SIZE_T Length,
                     ULONG Protect,
                     PULONG OldProtect)
{
    PMM_REGION Region;
    NTSTATUS Status;
    ULONG_PTR Current, Next, End;
    ULONG PageProtect, NextProtect, RegionType;

    ASSERT(MemoryArea->Type == MEMORY_AREA_SECTION_VIEW);

    if (MemoryArea->DeleteInProgress)
    {
        return STATUS_UNSUCCESSFUL;
    }

    /* The caller splits a range at the memory areas it crosses */
    ASSERT((ULONG_PTR)BaseAddress >= MA_GetStartingAddress(MemoryArea));
    ASSERT(Length <= MA_GetEndingAddress(MemoryArea) - (ULONG_PTR)BaseAddress);

    Region = MmFindRegion((PVOID)MA_GetStartingAddress(MemoryArea),
                          &MemoryArea->SectionData.RegionListHead,
                          BaseAddress, NULL);
    ASSERT(Region != NULL);

    PageProtect = MiGetViewPageProtect(AddressSpace, MemoryArea, BaseAddress, Protect);

    if ((MemoryArea->Flags & SEC_NO_CHANGE) &&
            Region->Protect != PageProtect)
    {
        return STATUS_INVALID_PAGE_PROTECTION;
    }

    if (OldProtect != NULL)
        *OldProtect = Region->Protect;
    /* The region may be gone after the first change */
    RegionType = Region->Type;

    /* Pages that are copied already get another protection than the others */
    Status = STATUS_SUCCESS;
    End = (ULONG_PTR)BaseAddress + Length;
    for (Current = (ULONG_PTR)BaseAddress; Current < End; Current = Next)
    {
        NextProtect = PageProtect;
        for (Next = Current + PAGE_SIZE; Next < End; Next += PAGE_SIZE)
        {
            NextProtect = MiGetViewPageProtect(AddressSpace, MemoryArea, (PVOID)Next, Protect);
            if (NextProtect != PageProtect)
                break;
        }

        Status = MmAlterRegion(AddressSpace, (PVOID)MA_GetStartingAddress(MemoryArea),
                               &MemoryArea->SectionData.RegionListHead,
                               (PVOID)Current, min(Next, End) - Current, RegionType, PageProtect,
                               MmAlterViewAttributes);
        if (!NT_SUCCESS(Status))
            break;
        PageProtect = NextProtect;
    }

    return Status;
}

NTSTATUS NTAPI
MmQuerySectionView(PMEMORY_AREA MemoryArea,
                   PVOID Address,
                   PMEMORY_BASIC_INFORMATION Info,
                   PSIZE_T ResultLength)
{
    PMM_REGION Region;
    PVOID RegionBaseAddress;
    PMM_SECTION_SEGMENT Segment;
    ULONG_PTR RegionEnd;

    Region = MmFindRegion((PVOID)MA_GetStartingAddress(MemoryArea),
                          &MemoryArea->SectionData.RegionListHead,
                          Address, &RegionBaseAddress);
    if (Region == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }

    /* Like Windows, the region starts at the queried page and runs up to
     * the first page whose attributes differ. */
    RegionEnd = (ULONG_PTR)RegionBaseAddress + Region->Length;

    if (MemoryArea->VadNode.u.VadFlags.VadType == VadImageMap)
    {
        PMEMORY_AREA NextArea;
        PMM_REGION NextRegion;
        PVOID NextRegionBase;

        Segment = MemoryArea->SectionData.Segment;
        Info->AllocationBase = (PUCHAR)MA_GetStartingAddress(MemoryArea) - Segment->Image.VirtualAddress;
        Info->Type = MEM_IMAGE;
        /* Windows always reports PAGE_EXECUTE_WRITECOPY as the allocation
         * protection for image mappings, independent of the per-page protection. */
        Info->AllocationProtect = PAGE_EXECUTE_WRITECOPY;

        /* An image view is one allocation on Windows (one VAD), but RosMm maps
         * each image segment as its own memory area. Continue the region into
         * the following segments of the same view while the protection
         * matches, so that e.g. a read-only header followed by a read-only
         * section is reported as one region. The caller holds the address
         * space lock, and we are attached to the target process. */
        while (RegionEnd == MA_GetEndingAddress(MemoryArea))
        {
            NextArea = MmGetNextImageViewArea(MmGetCurrentAddressSpace(), MemoryArea);
            if (NextArea == NULL)
                break;

            NextRegion = MmFindRegion((PVOID)MA_GetStartingAddress(NextArea),
                                      &NextArea->SectionData.RegionListHead,
                                      (PVOID)RegionEnd, &NextRegionBase);
            NT_ASSERT(NextRegion != NULL);
            NT_ASSERT((ULONG_PTR)NextRegionBase == RegionEnd);
            if (NextRegion->Protect != Region->Protect)
                break;

            MemoryArea = NextArea;
            RegionEnd += NextRegion->Length;
        }
    }
    else
    {
        Info->AllocationBase = (PVOID)MA_GetStartingAddress(MemoryArea);
        Info->Type = MEM_MAPPED;
        Info->AllocationProtect = MmProtectToValue[MemoryArea->VadNode.u.VadFlags.Protection];
    }
    Info->BaseAddress = PAGE_ALIGN(Address);
    Info->RegionSize = RegionEnd - (ULONG_PTR)Info->BaseAddress;
    Info->State = MEM_COMMIT;
    Info->Protect = Region->Protect;

    *ResultLength = sizeof(MEMORY_BASIC_INFORMATION);
    return STATUS_SUCCESS;
}

VOID NTAPI
MmpDeleteSection(PVOID ObjectBody)
{
    PSECTION Section = ObjectBody;

    /* Check if it's an ARM3, or ReactOS section */
    if (!MiIsRosSectionObject(Section))
    {
        MiDeleteARM3Section(ObjectBody);
        return;
    }

    DPRINT("MmpDeleteSection(ObjectBody %p)\n", ObjectBody);
    if (Section->u.Flags.Image)
    {
        PMM_IMAGE_SECTION_OBJECT ImageSectionObject = (PMM_IMAGE_SECTION_OBJECT)Section->Segment;

        /*
         * NOTE: Section->ImageSection can be NULL for short time
         * during the section creating. If we fail for some reason
         * until the image section is properly initialized we shouldn't
         * process further here.
         */
        if (Section->Segment == NULL)
            return;

        KIRQL OldIrql = MiAcquirePfnLock();
        ImageSectionObject->SectionCount--;

        /* We just dereference the first segment */
        ASSERT(ImageSectionObject->RefCount > 0);
        /* MmDereferenceSegmentWithLock releases PFN lock */
        MmDereferenceSegmentWithLock(ImageSectionObject->Segments, OldIrql);
    }
    else
    {
        PMM_SECTION_SEGMENT Segment = (PMM_SECTION_SEGMENT)Section->Segment;

        /*
         * NOTE: Section->Segment can be NULL for short time
         * during the section creating.
         */
        if (Segment == NULL)
            return;

        KIRQL OldIrql = MiAcquirePfnLock();
        Segment->SectionCount--;
        MiQueueSegmentDiscard(Segment);

        /* MmDereferenceSegmentWithLock releases PFN lock */
        MmDereferenceSegmentWithLock(Segment, OldIrql);
    }
}

VOID NTAPI
MmpCloseSection(IN PEPROCESS Process OPTIONAL,
                IN PVOID Object,
                IN ACCESS_MASK GrantedAccess,
                IN ULONG_PTR ProcessHandleCount,
                IN ULONG_PTR SystemHandleCount)
{
    DPRINT("MmpCloseSection(OB %p, HC %lu)\n", Object, ProcessHandleCount);
}

CODE_SEG("INIT")
NTSTATUS
NTAPI
MmCreatePhysicalMemorySection(VOID)
{
    PSECTION PhysSection;
    NTSTATUS Status;
    OBJECT_ATTRIBUTES Obj;
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\PhysicalMemory");
    LARGE_INTEGER SectionSize;
    HANDLE Handle;
    PMM_SECTION_SEGMENT Segment;

    /*
     * Create the section mapping physical memory
     */
    SectionSize.QuadPart = MmHighestPhysicalPage * PAGE_SIZE;
    InitializeObjectAttributes(&Obj,
                               &Name,
                               OBJ_PERMANENT | OBJ_KERNEL_EXCLUSIVE,
                               NULL,
                               NULL);
    /*
     * Create the Object
     */
    Status = ObCreateObject(KernelMode,
                            MmSectionObjectType,
                            &Obj,
                            ExGetPreviousMode(),
                            NULL,
                            sizeof(*PhysSection),
                            0,
                            0,
                            (PVOID*)&PhysSection);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MmCreatePhysicalMemorySection: failed to create object (0x%lx)\n", Status);
        return Status;
    }

    /*
     * Initialize it
     */
    RtlZeroMemory(PhysSection, sizeof(*PhysSection));

    /* Mark this as a "ROS Section" */
    PhysSection->u.Flags.filler = 1;
    PhysSection->InitialPageProtection = PAGE_EXECUTE_READWRITE;
    PhysSection->u.Flags.PhysicalMemory = 1;
    PhysSection->SizeOfSection = SectionSize;
    Segment = ExAllocatePoolWithTag(NonPagedPool, sizeof(MM_SECTION_SEGMENT),
                                    TAG_MM_SECTION_SEGMENT);
    if (Segment == NULL)
    {
        ObDereferenceObject(PhysSection);
        return STATUS_NO_MEMORY;
    }
    RtlZeroMemory(Segment, sizeof(MM_SECTION_SEGMENT));
    PhysSection->Segment = (PSEGMENT)Segment;
    Segment->RefCount = 1;

    Segment->ReferenceCount = &Segment->RefCount;
    Segment->Flags = &Segment->SegFlags;

    ExInitializeFastMutex(&Segment->Lock);
    Segment->Image.FileOffset = 0;
    Segment->Protection = PAGE_EXECUTE_READWRITE;
    Segment->RawLength = SectionSize;
    Segment->Length = SectionSize;
    Segment->SegFlags = MM_PHYSICALMEMORY_SEGMENT;
    Segment->WriteCopy = FALSE;
    Segment->Image.VirtualAddress = 0;
    Segment->Image.Characteristics = 0;
    MiInitializeSectionPageTable(Segment);

    Status = ObInsertObject(PhysSection,
                            NULL,
                            SECTION_ALL_ACCESS,
                            0,
                            NULL,
                            &Handle);
    if (!NT_SUCCESS(Status))
    {
        /* Note: ObInsertObject dereferences PhysSection on failure */
        return Status;
    }
    ObCloseHandle(Handle, KernelMode);

    return STATUS_SUCCESS;
}

CODE_SEG("INIT")
NTSTATUS
NTAPI
MmInitSectionImplementation(VOID)
{
    OBJECT_TYPE_INITIALIZER ObjectTypeInitializer;
    UNICODE_STRING Name;

    DPRINT("Creating Section Object Type\n");

    /* Initialize the section based root */
    ASSERT(MmSectionBasedRoot.NumberGenericTableElements == 0);
    MmSectionBasedRoot.BalancedRoot.u1.Parent = &MmSectionBasedRoot.BalancedRoot;

    /* Initialize the Section object type  */
    RtlZeroMemory(&ObjectTypeInitializer, sizeof(ObjectTypeInitializer));
    RtlInitUnicodeString(&Name, L"Section");
    ObjectTypeInitializer.Length = sizeof(ObjectTypeInitializer);
    ObjectTypeInitializer.DefaultPagedPoolCharge = sizeof(SECTION);
    ObjectTypeInitializer.PoolType = PagedPool;
    ObjectTypeInitializer.UseDefaultObject = TRUE;
    ObjectTypeInitializer.GenericMapping = MmpSectionMapping;
    ObjectTypeInitializer.DeleteProcedure = MmpDeleteSection;
    ObjectTypeInitializer.CloseProcedure = MmpCloseSection;
    ObjectTypeInitializer.ValidAccessMask = SECTION_ALL_ACCESS;
    ObjectTypeInitializer.InvalidAttributes = OBJ_OPENLINK;
    /*
     * Unnamed sections keep their security descriptor too, as on Windows:
     * duplicating a handle with more access than it has is checked against
     * it. Software shares read-only memory by creating the section with an
     * empty DACL and handing out a read-only handle (Chromium does).
     */
    ObjectTypeInitializer.SecurityRequired = TRUE;
    ObCreateObjectType(&Name, &ObjectTypeInitializer, NULL, &MmSectionObjectType);

    MmCreatePhysicalMemorySection();

    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
MmCreateDataFileSection(PSECTION *SectionObject,
                        ACCESS_MASK DesiredAccess,
                        POBJECT_ATTRIBUTES ObjectAttributes,
                        PLARGE_INTEGER UMaximumSize,
                        ULONG SectionPageProtection,
                        ULONG AllocationAttributes,
                        PFILE_OBJECT FileObject,
                        BOOLEAN GotFileHandle)
/*
 * Create a section backed by a data file
 */
{
    PSECTION Section;
    NTSTATUS Status;
    LARGE_INTEGER MaximumSize;
    PMM_SECTION_SEGMENT Segment;
    KIRQL OldIrql;

    /*
     * Create the section
     */
    Status = ObCreateObject(ExGetPreviousMode(),
                            MmSectionObjectType,
                            ObjectAttributes,
                            ExGetPreviousMode(),
                            NULL,
                            sizeof(*Section),
                            0,
                            0,
                            (PVOID*)&Section);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    /*
     * Initialize it
     */
    RtlZeroMemory(Section, sizeof(*Section));

    /* Mark this as a "ROS" section */
    Section->u.Flags.filler = 1;
    Section->InitialPageProtection = SectionPageProtection;
    Section->u.Flags.File = 1;

    if (AllocationAttributes & SEC_NO_CHANGE)
        Section->u.Flags.NoChange = 1;

    if (!GotFileHandle)
    {
        ASSERT(UMaximumSize != NULL);
        // ASSERT(UMaximumSize->QuadPart != 0);
        MaximumSize = *UMaximumSize;
    }
    else
    {
        LARGE_INTEGER FileSize;
        Status = FsRtlGetFileSize(FileObject, &FileSize);
        if (!NT_SUCCESS(Status))
        {
            ObDereferenceObject(Section);
            return Status;
        }

        /*
         * FIXME: Revise this once a locking order for file size changes is
         * decided
         */
        if ((UMaximumSize != NULL) && (UMaximumSize->QuadPart != 0))
        {
            MaximumSize = *UMaximumSize;
        }
        else
        {
            MaximumSize = FileSize;
            /* Mapping zero-sized files isn't allowed. */
            if (MaximumSize.QuadPart == 0)
            {
                ObDereferenceObject(Section);
                return STATUS_MAPPED_FILE_SIZE_ZERO;
            }
        }

        if (MaximumSize.QuadPart > FileSize.QuadPart)
        {
            if (!(SectionPageProtection & (PAGE_READWRITE |
                                           PAGE_EXECUTE_READWRITE |
                                           PAGE_WRITECOPY |
                                           PAGE_EXECUTE_WRITECOPY)))
            {
                ObDereferenceObject(Section);
                return STATUS_SECTION_TOO_BIG;
            }

            Status = IoSetInformation(FileObject,
                                      FileEndOfFileInformation,
                                      sizeof(LARGE_INTEGER),
                                      &MaximumSize);
            if (!NT_SUCCESS(Status))
            {
                ObDereferenceObject(Section);
                /* An invalid requested size is not a failed valid extension. */
                return (Status == STATUS_INVALID_PARAMETER) ? Status : STATUS_SECTION_NOT_EXTENDED;
            }
        }
        else if (MaximumSize.QuadPart < 0)
        {
            ObDereferenceObject(Section);
            return STATUS_SECTION_TOO_BIG;
        }
    }

    if (FileObject->SectionObjectPointer == NULL)
    {
        ObDereferenceObject(Section);
        return STATUS_INVALID_FILE_FOR_SECTION;
    }

    /*
     * Lock the file
     */
    Status = MmspWaitForFileLock(FileObject);
    if (Status != STATUS_SUCCESS)
    {
        ObDereferenceObject(Section);
        return Status;
    }

    /* Lock the PFN lock while messing with Section Object pointers */
grab_segment:
    OldIrql = MiAcquirePfnLock();
    Segment = FileObject->SectionObjectPointer->DataSectionObject;

    while (Segment && (Segment->SegFlags & (MM_SEGMENT_INDELETE | MM_SEGMENT_INCREATE)))
    {
        MiReleasePfnLock(OldIrql);
        KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);
        OldIrql = MiAcquirePfnLock();
        Segment = FileObject->SectionObjectPointer->DataSectionObject;
    }

    /*
     * If this file hasn't been mapped as a data file before then allocate a
     * section segment to describe the data file mapping
     */
    if (Segment == NULL)
    {
        /* Release the lock. ExAllocatePoolWithTag might acquire it */
        MiReleasePfnLock(OldIrql);

        Segment = ExAllocatePoolWithTag(NonPagedPool, sizeof(MM_SECTION_SEGMENT),
                                        TAG_MM_SECTION_SEGMENT);
        if (Segment == NULL)
        {
            //KeSetEvent((PVOID)&FileObject->Lock, IO_NO_INCREMENT, FALSE);
            ObDereferenceObject(Section);
            return STATUS_NO_MEMORY;
        }

        /* We are creating it */
        RtlZeroMemory(Segment, sizeof(*Segment));
        Segment->SegFlags = MM_DATAFILE_SEGMENT | MM_SEGMENT_INCREATE;
        Segment->RefCount = 1;

        /* Acquire lock again */
        OldIrql = MiAcquirePfnLock();

        if (FileObject->SectionObjectPointer->DataSectionObject != NULL)
        {
            /* Well that's bad luck. Restart it all over */
            MiReleasePfnLock(OldIrql);
            ExFreePoolWithTag(Segment, TAG_MM_SECTION_SEGMENT);
            goto grab_segment;
        }

        FileObject->SectionObjectPointer->DataSectionObject = Segment;

        /* We're safe to release the lock now */
        MiReleasePfnLock(OldIrql);

        Section->Segment = (PSEGMENT)Segment;

        /* Self-referencing segment */
        Segment->Flags = &Segment->SegFlags;
        Segment->ReferenceCount = &Segment->RefCount;

        Segment->SectionCount = 1;

        ExInitializeFastMutex(&Segment->Lock);
        Segment->FileObject = FileObject;
        ObReferenceObject(FileObject);

        Segment->Image.FileOffset = 0;
        Segment->Protection = SectionPageProtection;

        Segment->Image.Characteristics = 0;
        Segment->WriteCopy = (SectionPageProtection & (PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY));
        if (AllocationAttributes & SEC_RESERVE)
        {
            Segment->Length.QuadPart = Segment->RawLength.QuadPart = 0;
        }
        else
        {
            Segment->RawLength.QuadPart = MaximumSize.QuadPart;
            Segment->Length.QuadPart = PAGE_ROUND_UP(Segment->RawLength.QuadPart);
        }
        Segment->Image.VirtualAddress = 0;
        MiInitializeSectionPageTable(Segment);

        /* We're good to use it now */
        OldIrql = MiAcquirePfnLock();
        Segment->SegFlags &= ~MM_SEGMENT_INCREATE;
        MiReleasePfnLock(OldIrql);
    }
    else
    {
        Section->Segment = (PSEGMENT)Segment;
        InterlockedIncrement64(&Segment->RefCount);
        InterlockedIncrementUL(&Segment->SectionCount);

        MiReleasePfnLock(OldIrql);

        MmLockSectionSegment(Segment);

        if (MaximumSize.QuadPart > Segment->RawLength.QuadPart &&
                !(AllocationAttributes & SEC_RESERVE))
        {
            Segment->RawLength.QuadPart = MaximumSize.QuadPart;
            Segment->Length.QuadPart = PAGE_ROUND_UP(Segment->RawLength.QuadPart);
        }

        MmUnlockSectionSegment(Segment);
    }
    Section->SizeOfSection = MaximumSize;

    //KeSetEvent((PVOID)&FileObject->Lock, IO_NO_INCREMENT, FALSE);
    *SectionObject = Section;
    return STATUS_SUCCESS;
}

/*
 TODO: not that great (declaring loaders statically, having to declare all of
 them, having to keep them extern, etc.), will fix in the future
*/
extern NTSTATUS NTAPI PeFmtCreateSection
(
    IN CONST VOID * FileHeader,
    IN SIZE_T FileHeaderSize,
    IN PVOID File,
    OUT PMM_IMAGE_SECTION_OBJECT ImageSectionObject,
    OUT PULONG Flags,
    IN PEXEFMT_CB_READ_FILE ReadFileCb,
    IN PEXEFMT_CB_ALLOCATE_SEGMENTS AllocateSegmentsCb
);

extern NTSTATUS NTAPI ElfFmtCreateSection
(
    IN CONST VOID * FileHeader,
    IN SIZE_T FileHeaderSize,
    IN PVOID File,
    OUT PMM_IMAGE_SECTION_OBJECT ImageSectionObject,
    OUT PULONG Flags,
    IN PEXEFMT_CB_READ_FILE ReadFileCb,
    IN PEXEFMT_CB_ALLOCATE_SEGMENTS AllocateSegmentsCb
);

static PEXEFMT_LOADER ExeFmtpLoaders[] =
{
    PeFmtCreateSection,
#ifdef __ELF
    ElfFmtCreateSection
#endif
};

static
PMM_SECTION_SEGMENT
NTAPI
ExeFmtpAllocateSegments(IN ULONG NrSegments)
{
    SIZE_T SizeOfSegments;
    PMM_SECTION_SEGMENT Segments;

    /* TODO: check for integer overflow */
    SizeOfSegments = sizeof(MM_SECTION_SEGMENT) * NrSegments;

    Segments = ExAllocatePoolWithTag(NonPagedPool,
                                     SizeOfSegments,
                                     TAG_MM_SECTION_SEGMENT);

    if(Segments)
        RtlZeroMemory(Segments, SizeOfSegments);

    return Segments;
}
static
NTSTATUS
NTAPI
ExeFmtpReadFile(IN PVOID File,
                IN PLARGE_INTEGER Offset,
                IN ULONG Length,
                OUT PVOID * Data,
                OUT PVOID * AllocBase,
                OUT PULONG ReadSize)
{
    NTSTATUS Status;
    LARGE_INTEGER FileOffset;
    ULONG AdjustOffset;
    ULONG OffsetAdjustment;
    ULONG BufferSize;
    ULONG UsedSize;
    PVOID Buffer;
    PFILE_OBJECT FileObject = File;
    IO_STATUS_BLOCK Iosb;

    ASSERT_IRQL_LESS(DISPATCH_LEVEL);

    if(Length == 0)
    {
        KeBugCheck(MEMORY_MANAGEMENT);
    }

    FileOffset = *Offset;

    /* Negative/special offset: it cannot be used in this context */
    if(FileOffset.u.HighPart < 0)
    {
        KeBugCheck(MEMORY_MANAGEMENT);
    }

    AdjustOffset = PAGE_ROUND_DOWN(FileOffset.u.LowPart);
    OffsetAdjustment = FileOffset.u.LowPart - AdjustOffset;
    FileOffset.u.LowPart = AdjustOffset;

    BufferSize = Length + OffsetAdjustment;
    BufferSize = PAGE_ROUND_UP(BufferSize);

    /*
     * It's ok to use paged pool, because this is a temporary buffer only used in
     * the loading of executables. The assumption is that MmCreateSection is
     * always called at low IRQLs and that these buffers don't survive a brief
     * initialization phase
     */
    Buffer = ExAllocatePoolWithTag(PagedPool, BufferSize, 'rXmM');
    if (!Buffer)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = MiSimpleRead(FileObject, &FileOffset, Buffer, BufferSize, TRUE, &Iosb);

    UsedSize = (ULONG)Iosb.Information;

    if(NT_SUCCESS(Status) && UsedSize < OffsetAdjustment)
    {
        Status = STATUS_IN_PAGE_ERROR;
        ASSERT(!NT_SUCCESS(Status));
    }

    if(NT_SUCCESS(Status))
    {
        *Data = (PVOID)((ULONG_PTR)Buffer + OffsetAdjustment);
        *AllocBase = Buffer;
        *ReadSize = UsedSize - OffsetAdjustment;
    }
    else
    {
        ExFreePoolWithTag(Buffer, 'rXmM');
    }

    return Status;
}

#ifdef NASSERT
# define MmspAssertSegmentsSorted(OBJ_) ((void)0)
# define MmspAssertSegmentsNoOverlap(OBJ_) ((void)0)
# define MmspAssertSegmentsPageAligned(OBJ_) ((void)0)
#else
static
VOID
NTAPI
MmspAssertSegmentsSorted(IN PMM_IMAGE_SECTION_OBJECT ImageSectionObject)
{
    ULONG i;

    for( i = 1; i < ImageSectionObject->NrSegments; ++ i )
    {
        ASSERT(ImageSectionObject->Segments[i].Image.VirtualAddress >=
               ImageSectionObject->Segments[i - 1].Image.VirtualAddress);
    }
}

static
VOID
NTAPI
MmspAssertSegmentsNoOverlap(IN PMM_IMAGE_SECTION_OBJECT ImageSectionObject)
{
    ULONG i;

    MmspAssertSegmentsSorted(ImageSectionObject);

    for( i = 0; i < ImageSectionObject->NrSegments; ++ i )
    {
        ASSERT(ImageSectionObject->Segments[i].Length.QuadPart > 0);

        if(i > 0)
        {
            ASSERT(ImageSectionObject->Segments[i].Image.VirtualAddress >=
                   (ImageSectionObject->Segments[i - 1].Image.VirtualAddress +
                    ImageSectionObject->Segments[i - 1].Length.QuadPart));
        }
    }
}

static
VOID
NTAPI
MmspAssertSegmentsPageAligned(IN PMM_IMAGE_SECTION_OBJECT ImageSectionObject)
{
    ULONG i;

    for( i = 0; i < ImageSectionObject->NrSegments; ++ i )
    {
        ASSERT((ImageSectionObject->Segments[i].Image.VirtualAddress % PAGE_SIZE) == 0);
        ASSERT((ImageSectionObject->Segments[i].Length.QuadPart % PAGE_SIZE) == 0);
    }
}
#endif

static
int
__cdecl
MmspCompareSegments(const void * x,
                    const void * y)
{
    const MM_SECTION_SEGMENT *Segment1 = (const MM_SECTION_SEGMENT *)x;
    const MM_SECTION_SEGMENT *Segment2 = (const MM_SECTION_SEGMENT *)y;

    if (Segment1->Image.VirtualAddress > Segment2->Image.VirtualAddress)
        return 1;
    else if (Segment1->Image.VirtualAddress < Segment2->Image.VirtualAddress)
        return -1;
    else
        return 0;
}

/*
 * Ensures an image section's segments are sorted in memory
 */
static
VOID
NTAPI
MmspSortSegments(IN OUT PMM_IMAGE_SECTION_OBJECT ImageSectionObject,
                 IN ULONG Flags)
{
    if (Flags & EXEFMT_LOAD_ASSUME_SEGMENTS_SORTED)
    {
        MmspAssertSegmentsSorted(ImageSectionObject);
    }
    else
    {
        qsort(ImageSectionObject->Segments,
              ImageSectionObject->NrSegments,
              sizeof(ImageSectionObject->Segments[0]),
              MmspCompareSegments);
    }
}


/*
 * Ensures an image section's segments don't overlap in memory and don't have
 * gaps and don't have a null size. We let them map to overlapping file regions,
 * though - that's not necessarily an error
 */
static
BOOLEAN
NTAPI
MmspCheckSegmentBounds
(
    IN OUT PMM_IMAGE_SECTION_OBJECT ImageSectionObject,
    IN ULONG Flags
)
{
    ULONG i;

    if (Flags & EXEFMT_LOAD_ASSUME_SEGMENTS_NO_OVERLAP)
    {
        MmspAssertSegmentsNoOverlap(ImageSectionObject);
        return TRUE;
    }

    ASSERT(ImageSectionObject->NrSegments >= 1);

    for ( i = 0; i < ImageSectionObject->NrSegments; ++ i )
    {
        if(ImageSectionObject->Segments[i].Length.QuadPart == 0)
        {
            return FALSE;
        }

        if(i > 0)
        {
            /*
             * TODO: relax the limitation on gaps. For example, gaps smaller than a
             * page could be OK (Windows seems to be OK with them), and larger gaps
             * could lead to image sections spanning several discontiguous regions
             * (NtMapViewOfSection could then refuse to map them, and they could
             * e.g. only be allowed as parameters to NtCreateProcess, like on UNIX)
             */
            if ((ImageSectionObject->Segments[i - 1].Image.VirtualAddress +
                    ImageSectionObject->Segments[i - 1].Length.QuadPart) !=
                    ImageSectionObject->Segments[i].Image.VirtualAddress)
            {
                return FALSE;
            }
        }
    }

    return TRUE;
}

/*
 * Merges and pads an image section's segments until they all are page-aligned
 * and have a size that is a multiple of the page size
 */
static
BOOLEAN
NTAPI
MmspPageAlignSegments
(
    IN OUT PMM_IMAGE_SECTION_OBJECT ImageSectionObject,
    IN ULONG Flags
)
{
    ULONG i;
    ULONG LastSegment;
    PMM_SECTION_SEGMENT EffectiveSegment;

    if (Flags & EXEFMT_LOAD_ASSUME_SEGMENTS_PAGE_ALIGNED)
    {
        MmspAssertSegmentsPageAligned(ImageSectionObject);
        return TRUE;
    }

    LastSegment = 0;
    EffectiveSegment = &ImageSectionObject->Segments[LastSegment];

    for ( i = 0; i < ImageSectionObject->NrSegments; ++ i )
    {
        /*
         * The first segment requires special handling
         */
        if (i == 0)
        {
            ULONG_PTR VirtualAddress;
            ULONG_PTR VirtualOffset;

            VirtualAddress = EffectiveSegment->Image.VirtualAddress;

            /* Round down the virtual address to the nearest page */
            EffectiveSegment->Image.VirtualAddress = PAGE_ROUND_DOWN(VirtualAddress);

            /* Round up the virtual size to the nearest page */
            EffectiveSegment->Length.QuadPart = PAGE_ROUND_UP(VirtualAddress + EffectiveSegment->Length.QuadPart) -
                                                EffectiveSegment->Image.VirtualAddress;

            /* Adjust the raw address and size */
            VirtualOffset = VirtualAddress - EffectiveSegment->Image.VirtualAddress;

            if (EffectiveSegment->Image.FileOffset < VirtualOffset)
            {
                return FALSE;
            }

            /*
             * Garbage in, garbage out: unaligned base addresses make the file
             * offset point in curious and odd places, but that's what we were
             * asked for
             */
            EffectiveSegment->Image.FileOffset -= VirtualOffset;
            EffectiveSegment->RawLength.QuadPart += VirtualOffset;
        }
        else
        {
            PMM_SECTION_SEGMENT Segment = &ImageSectionObject->Segments[i];
            ULONG_PTR EndOfEffectiveSegment;

            EndOfEffectiveSegment = (ULONG_PTR)(EffectiveSegment->Image.VirtualAddress + EffectiveSegment->Length.QuadPart);
            ASSERT((EndOfEffectiveSegment % PAGE_SIZE) == 0);

            /*
             * The current segment begins exactly where the current effective
             * segment ended, therefore beginning a new effective segment
             */
            if (EndOfEffectiveSegment == Segment->Image.VirtualAddress)
            {
                LastSegment ++;
                ASSERT(LastSegment <= i);
                ASSERT(LastSegment < ImageSectionObject->NrSegments);

                EffectiveSegment = &ImageSectionObject->Segments[LastSegment];

                if (LastSegment != i)
                {
                    /*
                     * Copy the current segment. If necessary, the effective segment
                     * will be expanded later
                     */
                    *EffectiveSegment = *Segment;
                }

                /*
                 * Page-align the virtual size. We know for sure the virtual address
                 * already is
                 */
                ASSERT((EffectiveSegment->Image.VirtualAddress % PAGE_SIZE) == 0);
                EffectiveSegment->Length.QuadPart = PAGE_ROUND_UP(EffectiveSegment->Length.QuadPart);
            }
            /*
             * The current segment is still part of the current effective segment:
             * extend the effective segment to reflect this
             */
            else if (EndOfEffectiveSegment > Segment->Image.VirtualAddress)
            {
                static const ULONG FlagsToProtection[16] =
                {
                    PAGE_NOACCESS,
                    PAGE_READONLY,
                    PAGE_READWRITE,
                    PAGE_READWRITE,
                    PAGE_EXECUTE_READ,
                    PAGE_EXECUTE_READ,
                    PAGE_EXECUTE_READWRITE,
                    PAGE_EXECUTE_READWRITE,
                    PAGE_WRITECOPY,
                    PAGE_WRITECOPY,
                    PAGE_WRITECOPY,
                    PAGE_WRITECOPY,
                    PAGE_EXECUTE_WRITECOPY,
                    PAGE_EXECUTE_WRITECOPY,
                    PAGE_EXECUTE_WRITECOPY,
                    PAGE_EXECUTE_WRITECOPY
                };

                unsigned ProtectionFlags;

                /*
                 * Extend the file size
                 */

                /* Unaligned segments must be contiguous within the file */
                if (Segment->Image.FileOffset != (EffectiveSegment->Image.FileOffset +
                                                  EffectiveSegment->RawLength.QuadPart))
                {
                    return FALSE;
                }

                EffectiveSegment->RawLength.QuadPart += Segment->RawLength.QuadPart;

                /*
                 * Extend the virtual size
                 */
                ASSERT(PAGE_ROUND_UP(Segment->Image.VirtualAddress + Segment->Length.QuadPart) >= EndOfEffectiveSegment);

                EffectiveSegment->Length.QuadPart = PAGE_ROUND_UP(Segment->Image.VirtualAddress + Segment->Length.QuadPart) -
                                                    EffectiveSegment->Image.VirtualAddress;

                /*
                 * Merge the protection
                 */
                EffectiveSegment->Protection |= Segment->Protection;

                /* Clean up redundance */
                ProtectionFlags = 0;

                if(EffectiveSegment->Protection & PAGE_IS_READABLE)
                    ProtectionFlags |= 1 << 0;

                if(EffectiveSegment->Protection & PAGE_IS_WRITABLE)
                    ProtectionFlags |= 1 << 1;

                if(EffectiveSegment->Protection & PAGE_IS_EXECUTABLE)
                    ProtectionFlags |= 1 << 2;

                if(EffectiveSegment->Protection & PAGE_IS_WRITECOPY)
                    ProtectionFlags |= 1 << 3;

                ASSERT(ProtectionFlags < 16);
                EffectiveSegment->Protection = FlagsToProtection[ProtectionFlags];

                /* If a segment was required to be shared and cannot, fail */
                if(!(Segment->Protection & PAGE_IS_WRITECOPY) &&
                        EffectiveSegment->Protection & PAGE_IS_WRITECOPY)
                {
                    return FALSE;
                }
            }
            /*
             * We assume no holes between segments at this point
             */
            else
            {
                KeBugCheck(MEMORY_MANAGEMENT);
            }
        }
    }
    ImageSectionObject->NrSegments = LastSegment + 1;

    return TRUE;
}

/*
 * IMAGE RANGES
 *
 * Windows gives every image section that can move (DYNAMIC_BASE) a base of
 * its own and relocates its pages as they are read in, so that all processes
 * share one relocated copy. Without that, two DLLs linked at the same base
 * (as all of Chromium's are) collide in each process, and the loader relocates
 * the second one there, copying every page it fixes up: tens of megabytes and
 * seconds of processor time per process for chrome.dll.
 *
 * Here a 64-bit DLL keeps its preferred base unless another live image
 * section holds that range; then it moves to a range taken from the top of
 * the user address space, its relocations are read once, and
 * MiRelocateImagePage applies them to each page read from the file. A
 * process in which the new range is not free maps the image elsewhere, and
 * its loader relocates from the new base, as before.
 */
#ifdef _WIN64
#define MI_RELOCATED_IMAGE_TOP      0x000007F000000000ULL
#define MI_RELOCATED_IMAGE_BOTTOM   0x0000070000000000ULL

#ifndef IMAGE_REL_BASED_ABSOLUTE
#define IMAGE_REL_BASED_ABSOLUTE    0
#endif
#ifndef IMAGE_REL_BASED_DIR64
#define IMAGE_REL_BASED_DIR64       10
#endif

static LIST_ENTRY MiImageRangeList = { &MiImageRangeList, &MiImageRangeList };
static KSPIN_LOCK MiImageRangeLock;
static ULONG_PTR MiNextRelocatedImageBase = MI_RELOCATED_IMAGE_TOP;

/* Whether no live image section holds part of the range. Lock held. */
static
BOOLEAN
MiIsImageRangeFree(
    _In_ ULONG_PTR Base,
    _In_ SIZE_T Size)
{
    PLIST_ENTRY Entry;
    PMM_IMAGE_SECTION_OBJECT Other;
    ULONG_PTR OtherBase;

    for (Entry = MiImageRangeList.Flink; Entry != &MiImageRangeList; Entry = Entry->Flink)
    {
        Other = CONTAINING_RECORD(Entry, MM_IMAGE_SECTION_OBJECT, ImageRangeEntry);
        OtherBase = (ULONG_PTR)Other->BasedAddress;
        if ((Base < OtherBase + Other->ImageSize) && (OtherBase < Base + Size))
            return FALSE;
    }
    return TRUE;
}

static
VOID
MiReleaseImageRange(
    _Inout_ PMM_IMAGE_SECTION_OBJECT ImageSectionObject)
{
    KIRQL OldIrql;

    if (ImageSectionObject->ImageRangeClaimed)
    {
        KeAcquireSpinLock(&MiImageRangeLock, &OldIrql);
        RemoveEntryList(&ImageSectionObject->ImageRangeEntry);
        KeReleaseSpinLock(&MiImageRangeLock, OldIrql);
        ImageSectionObject->ImageRangeClaimed = FALSE;
    }

    if (ImageSectionObject->Relocations)
    {
        ExFreePoolWithTag(ImageSectionObject->Relocations, TAG_MM_SECTION_SEGMENT);
        ImageSectionObject->Relocations = NULL;
    }
    if (ImageSectionObject->RelocationBlocks)
    {
        ExFreePoolWithTag(ImageSectionObject->RelocationBlocks, TAG_MM_SECTION_SEGMENT);
        ImageSectionObject->RelocationBlocks = NULL;
    }
}

/*
 * Read the base relocations of the image, and index their blocks. Only
 * 64-bit fixups that stay within their page qualify, which is what linkers
 * produce in practice: a page can then be relocated on its own.
 */
static
NTSTATUS
MiLoadImageRelocations(
    _In_ PFILE_OBJECT FileObject,
    _Inout_ PMM_IMAGE_SECTION_OBJECT ImageSectionObject)
{
    PVOID Header, HeaderBuffer, Data, DataBuffer;
    ULONG HeaderSize, DataSize, Rva = 0, Size = 0, i, Offset, Count, Entry;
    PIMAGE_DOS_HEADER DosHeader;
    PIMAGE_NT_HEADERS64 NtHeaders;
    PIMAGE_BASE_RELOCATION Block;
    PMM_SECTION_SEGMENT Segment;
    LARGE_INTEGER FileOffset;
    PUSHORT Fixups;
    ULONG PreviousVa = 0;
    NTSTATUS Status;

    /* Where the relocations are */
    FileOffset.QuadPart = 0;
    Status = ExeFmtpReadFile(FileObject, &FileOffset, PAGE_SIZE, &Header, &HeaderBuffer, &HeaderSize);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = STATUS_INVALID_IMAGE_FORMAT;
    DosHeader = Header;
    if ((HeaderSize >= sizeof(*DosHeader)) && (DosHeader->e_magic == IMAGE_DOS_SIGNATURE) &&
        (DosHeader->e_lfanew > 0) && ((ULONG)DosHeader->e_lfanew + sizeof(IMAGE_NT_HEADERS64) <= HeaderSize))
    {
        NtHeaders = (PIMAGE_NT_HEADERS64)((PUCHAR)Header + DosHeader->e_lfanew);
        if ((NtHeaders->Signature == IMAGE_NT_SIGNATURE) &&
            (NtHeaders->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) &&
            !(NtHeaders->FileHeader.Characteristics & IMAGE_FILE_RELOCS_STRIPPED) &&
            (NtHeaders->OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_BASERELOC))
        {
            Rva = NtHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress;
            Size = NtHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].Size;
            Status = STATUS_SUCCESS;
        }
    }
    ExFreePoolWithTag(HeaderBuffer, 'rXmM');
    if (!NT_SUCCESS(Status) || !Size || (Size > 64 * 1024 * 1024))
        return STATUS_INVALID_IMAGE_FORMAT;

    /* In the file: in the raw data of the segment that maps them */
    FileOffset.QuadPart = -1;
    for (i = 0; i < ImageSectionObject->NrSegments; i++)
    {
        Segment = &ImageSectionObject->Segments[i];
        if ((Rva >= Segment->Image.VirtualAddress) &&
            ((ULONGLONG)Rva + Size <= Segment->Image.VirtualAddress + (ULONGLONG)Segment->RawLength.QuadPart))
        {
            FileOffset.QuadPart = Segment->Image.FileOffset + (Rva - Segment->Image.VirtualAddress);
            break;
        }
    }
    if (FileOffset.QuadPart < 0)
        return STATUS_INVALID_IMAGE_FORMAT;

    Status = ExeFmtpReadFile(FileObject, &FileOffset, Size, &Data, &DataBuffer, &DataSize);
    if (!NT_SUCCESS(Status))
        return Status;
    if (DataSize < Size)
    {
        ExFreePoolWithTag(DataBuffer, 'rXmM');
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    ImageSectionObject->Relocations = ExAllocatePoolWithTag(PagedPool, Size, TAG_MM_SECTION_SEGMENT);
    if (ImageSectionObject->Relocations)
        RtlCopyMemory(ImageSectionObject->Relocations, Data, Size);
    ExFreePoolWithTag(DataBuffer, 'rXmM');
    if (!ImageSectionObject->Relocations)
        return STATUS_INSUFFICIENT_RESOURCES;
    ImageSectionObject->RelocationsSize = Size;

    /* Check the blocks, and count them */
    Count = 0;
    for (Offset = 0; Offset + sizeof(IMAGE_BASE_RELOCATION) <= Size; Offset += Block->SizeOfBlock)
    {
        Block = (PIMAGE_BASE_RELOCATION)(ImageSectionObject->Relocations + Offset);
        if ((Block->SizeOfBlock < sizeof(IMAGE_BASE_RELOCATION)) || (Block->SizeOfBlock & 1) ||
            (Block->SizeOfBlock > Size - Offset) || (Block->VirtualAddress & (PAGE_SIZE - 1)) ||
            (Block->VirtualAddress < PreviousVa) || (Block->VirtualAddress >= ImageSectionObject->ImageSize))
        {
            goto Invalid;
        }
        Fixups = (PUSHORT)(Block + 1);
        for (i = 0; i < (Block->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(USHORT); i++)
        {
            Entry = Fixups[i];
            if ((Entry >> 12) == IMAGE_REL_BASED_ABSOLUTE)
                continue;
            if (((Entry >> 12) != IMAGE_REL_BASED_DIR64) || ((Entry & 0xFFF) > PAGE_SIZE - sizeof(ULONG64)))
                goto Invalid;
        }
        PreviousVa = Block->VirtualAddress;
        Count++;
    }

    ImageSectionObject->RelocationBlocks = ExAllocatePoolWithTag(PagedPool, max(Count, 1) * sizeof(ULONG), TAG_MM_SECTION_SEGMENT);
    if (!ImageSectionObject->RelocationBlocks)
        goto Invalid;
    Count = 0;
    for (Offset = 0; Offset + sizeof(IMAGE_BASE_RELOCATION) <= Size; Offset += Block->SizeOfBlock)
    {
        Block = (PIMAGE_BASE_RELOCATION)(ImageSectionObject->Relocations + Offset);
        ImageSectionObject->RelocationBlocks[Count++] = Offset;
    }
    ImageSectionObject->RelocationBlockCount = Count;
    return STATUS_SUCCESS;

Invalid:
    DPRINT1("Not sharing relocations of %wZ: unexpected relocation blocks\n", &FileObject->FileName);
    MiReleaseImageRange(ImageSectionObject);
    return STATUS_INVALID_IMAGE_FORMAT;
}

static
VOID
MiAssignImageBase(
    _In_ PFILE_OBJECT FileObject,
    _Inout_ PMM_IMAGE_SECTION_OBJECT ImageSectionObject)
{
    ULONG_PTR Base = (ULONG_PTR)ImageSectionObject->BasedAddress, NewBase = 0;
    SIZE_T Size = ALIGN_UP_BY(ImageSectionObject->ImageSize, MM_VIRTMEM_GRANULARITY);
    PSECTION_IMAGE_INFORMATION Information = &ImageSectionObject->ImageInformation;
    KIRQL OldIrql;

    if (!(Information->ImageCharacteristics & IMAGE_FILE_DLL) ||
        (Information->Machine != IMAGE_FILE_MACHINE_AMD64) ||
        !(Information->DllCharacteristics & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE) ||
        ImageSectionObject->MappedFlat || !Size)
    {
        return;
    }

    /* Its own range is free: keep it */
    KeAcquireSpinLock(&MiImageRangeLock, &OldIrql);
    if (MiIsImageRangeFree(Base, Size))
    {
        InsertTailList(&MiImageRangeList, &ImageSectionObject->ImageRangeEntry);
        ImageSectionObject->ImageRangeClaimed = TRUE;
        KeReleaseSpinLock(&MiImageRangeLock, OldIrql);
        return;
    }
    KeReleaseSpinLock(&MiImageRangeLock, OldIrql);

    if (!NT_SUCCESS(MiLoadImageRelocations(FileObject, ImageSectionObject)))
        return;

    /* Take a new range from the top */
    KeAcquireSpinLock(&MiImageRangeLock, &OldIrql);
    while (MiNextRelocatedImageBase - MI_RELOCATED_IMAGE_BOTTOM >= Size)
    {
        NewBase = ALIGN_DOWN_BY(MiNextRelocatedImageBase - Size, MM_VIRTMEM_GRANULARITY);
        MiNextRelocatedImageBase = NewBase;
        if (MiIsImageRangeFree(NewBase, Size))
            break;
        NewBase = 0;
    }
    if (NewBase)
    {
        ImageSectionObject->RelocationDelta = (LONG_PTR)(NewBase - Base);
        ImageSectionObject->BasedAddress = (PVOID)NewBase;
        Information->TransferAddress = (PVOID)((ULONG_PTR)Information->TransferAddress + ImageSectionObject->RelocationDelta);
        InsertTailList(&MiImageRangeList, &ImageSectionObject->ImageRangeEntry);
        ImageSectionObject->ImageRangeClaimed = TRUE;
    }
    KeReleaseSpinLock(&MiImageRangeLock, OldIrql);

    if (!NewBase)
        MiReleaseImageRange(ImageSectionObject);
    else
        DPRINT("Image %wZ moves from %p to %p\n", &FileObject->FileName, (PVOID)Base, (PVOID)NewBase);
}

/* Add Delta to the pointers at these offsets in a page */
static
VOID
MiApplyImageFixups(
    _In_ PFN_NUMBER Page,
    _In_reads_(Count) const USHORT *Offsets,
    _In_ ULONG Count,
    _In_ LONG_PTR Delta)
{
    PUCHAR Address;
    KIRQL OldIrql;
    ULONG i;

    Address = MiMapPageInHyperSpace(PsGetCurrentProcess(), Page, &OldIrql);
    for (i = 0; i < Count; i++)
        *(PULONG64)(Address + Offsets[i]) += Delta;
    MiUnmapPageInHyperSpace(PsGetCurrentProcess(), Address, OldIrql);
}

/*
 * Relocate a page of an image section read from the file, at Rva.
 *
 * The page is mapped at DISPATCH_LEVEL, and the relocations are in paged pool,
 * which may be paged out by now: collect the fixups first, then map the page.
 */
static
VOID
MiRelocateImagePage(
    _In_ PMM_IMAGE_SECTION_OBJECT ImageSectionObject,
    _In_ ULONG Rva,
    _In_ PFN_NUMBER Page)
{
    PUCHAR Address;
    KIRQL OldIrql;
    ULONG Low, High, Middle, i, Count = 0;
    USHORT Offsets[256];
    PIMAGE_BASE_RELOCATION Block;
    PUSHORT Fixups;
    PIMAGE_DOS_HEADER DosHeader;
    PIMAGE_NT_HEADERS64 NtHeaders;
    LONG_PTR Delta = ImageSectionObject->RelocationDelta;

    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);

    /* The headers tell the loader the base the image is relocated to */
    if (Rva == 0)
    {
        Address = MiMapPageInHyperSpace(PsGetCurrentProcess(), Page, &OldIrql);
        DosHeader = (PIMAGE_DOS_HEADER)Address;
        if ((DosHeader->e_magic == IMAGE_DOS_SIGNATURE) && (DosHeader->e_lfanew > 0) &&
            ((ULONG)DosHeader->e_lfanew + sizeof(IMAGE_NT_HEADERS64) <= PAGE_SIZE))
        {
            NtHeaders = (PIMAGE_NT_HEADERS64)(Address + DosHeader->e_lfanew);
            if (NtHeaders->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
                NtHeaders->OptionalHeader.ImageBase += Delta;
        }
        MiUnmapPageInHyperSpace(PsGetCurrentProcess(), Address, OldIrql);
    }

    /* The first block for this page */
    Low = 0;
    High = ImageSectionObject->RelocationBlockCount;
    while (Low < High)
    {
        Middle = (Low + High) / 2;
        Block = (PIMAGE_BASE_RELOCATION)(ImageSectionObject->Relocations + ImageSectionObject->RelocationBlocks[Middle]);
        if (Block->VirtualAddress < Rva)
            Low = Middle + 1;
        else
            High = Middle;
    }

    for (; Low < ImageSectionObject->RelocationBlockCount; Low++)
    {
        Block = (PIMAGE_BASE_RELOCATION)(ImageSectionObject->Relocations + ImageSectionObject->RelocationBlocks[Low]);
        if (Block->VirtualAddress != Rva)
            break;
        Fixups = (PUSHORT)(Block + 1);
        for (i = 0; i < (Block->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(USHORT); i++)
        {
            if ((Fixups[i] >> 12) != IMAGE_REL_BASED_DIR64)
                continue;
            Offsets[Count++] = Fixups[i] & 0xFFF;
            if (Count == RTL_NUMBER_OF(Offsets))
            {
                MiApplyImageFixups(Page, Offsets, Count, Delta);
                Count = 0;
            }
        }
    }

    if (Count)
        MiApplyImageFixups(Page, Offsets, Count, Delta);
}
#endif /* _WIN64 */

NTSTATUS
ExeFmtpCreateImageSection(PFILE_OBJECT FileObject,
                          PMM_IMAGE_SECTION_OBJECT ImageSectionObject)
{
    LARGE_INTEGER Offset;
    PVOID FileHeader;
    PVOID FileHeaderBuffer;
    ULONG FileHeaderSize;
    ULONG Flags;
    ULONG OldNrSegments;
    NTSTATUS Status;
    ULONG i;
    LARGE_INTEGER EndOfFile;
    PMM_SECTION_SEGMENT LastSegment;

    /*
     * Like Windows (MiCreateImageFileMap), get the size of the file first:
     * an image file can't be 4 GB or larger, and the raw data of the image
     * must be inside the file (see below).
     */
    Status = FsRtlGetFileSize(FileObject, &EndOfFile);
    if (Status == STATUS_FILE_IS_A_DIRECTORY)
        return STATUS_INVALID_FILE_FOR_SECTION;
    if (!NT_SUCCESS(Status))
        return Status;
    if (EndOfFile.HighPart != 0)
        return STATUS_INVALID_FILE_FOR_SECTION;

    /*
     * Read the beginning of the file (2 pages). Should be enough to contain
     * all (or most) of the headers
     */
    Offset.QuadPart = 0;

    Status = ExeFmtpReadFile (FileObject,
                              &Offset,
                              PAGE_SIZE * 2,
                              &FileHeader,
                              &FileHeaderBuffer,
                              &FileHeaderSize);

    if (!NT_SUCCESS(Status))
        return Status;

    if (FileHeaderSize == 0)
    {
        ExFreePool(FileHeaderBuffer);
        return STATUS_UNSUCCESSFUL;
    }

    /*
     * Look for a loader that can handle this executable
     */
    for (i = 0; i < RTL_NUMBER_OF(ExeFmtpLoaders); ++ i)
    {
        Flags = 0;

        Status = ExeFmtpLoaders[i](FileHeader,
                                   FileHeaderSize,
                                   FileObject,
                                   ImageSectionObject,
                                   &Flags,
                                   ExeFmtpReadFile,
                                   ExeFmtpAllocateSegments);

        if (!NT_SUCCESS(Status))
        {
            if (ImageSectionObject->Segments)
            {
                ExFreePool(ImageSectionObject->Segments);
                ImageSectionObject->Segments = NULL;
            }
        }

        if (Status != STATUS_ROS_EXEFMT_UNKNOWN_FORMAT)
            break;
    }

    /* Like Windows, the section reports the size of the file it maps */
    ImageSectionObject->ImageInformation.ImageFileSize = EndOfFile.LowPart;

    /* A header too short to hold SizeOfImage: the image ends where its
     * last segment does */
    if (NT_SUCCESS(Status) && ImageSectionObject->ImageSize == 0)
    {
        for (i = 0; i < ImageSectionObject->NrSegments; i++)
        {
            ULONG_PTR End = (ULONG_PTR)(ImageSectionObject->Segments[i].Image.VirtualAddress +
                                        ImageSectionObject->Segments[i].Length.QuadPart);
            ImageSectionObject->ImageSize = max(ImageSectionObject->ImageSize, (ULONG)End);
        }
    }

    ExFreePoolWithTag(FileHeaderBuffer, 'rXmM');

    /*
     * No loader handled the format
     */
    if (Status == STATUS_ROS_EXEFMT_UNKNOWN_FORMAT)
    {
        Status = STATUS_INVALID_IMAGE_NOT_MZ;
        ASSERT(!NT_SUCCESS(Status));
    }

    if (!NT_SUCCESS(Status))
        return Status;

    ASSERT(ImageSectionObject->Segments != NULL);
    ASSERT(ImageSectionObject->RefCount > 0);

    /*
     * A truncated image is not a valid image: like Windows
     * (MiParseImageSectionHeaders), fail it when the raw data of the last
     * section extends past the end of the file, instead of mapping the
     * missing part as zeroes. The loader stores the sections in header order,
     * after the headers segment.
     */
    LastSegment = &ImageSectionObject->Segments[ImageSectionObject->NrSegments - 1];
    if (ImageSectionObject->NrSegments > 1 &&
        LastSegment->Image.FileOffset + LastSegment->RawLength.QuadPart > EndOfFile.QuadPart)
    {
        DPRINT1("Image %wZ is truncated: section data ends at 0x%I64x, the file at 0x%I64x\n",
                &FileObject->FileName,
                LastSegment->Image.FileOffset + LastSegment->RawLength.QuadPart,
                EndOfFile.QuadPart);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    /* Sections are read up to the end of their last disk sector, as far as
     * the file goes. The first segment is the headers. */
    for (i = 1; i < ImageSectionObject->NrSegments; i++)
    {
        PMM_SECTION_SEGMENT Segment = &ImageSectionObject->Segments[i];
        LONGLONG RawEnd = Segment->Image.FileOffset + Segment->RawLength.QuadPart;

        if (Segment->RawLength.QuadPart == 0 || RawEnd >= EndOfFile.QuadPart)
            continue;

        RawEnd = min(ALIGN_UP_BY((ULONG64)RawEnd, IMAGE_SECTOR_SIZE), (ULONG64)EndOfFile.QuadPart);
        Segment->RawLength.QuadPart = RawEnd - Segment->Image.FileOffset;
    }

    /* A flat image maps the file 1:1; what lies past its end reads as zeroes */
    if (ImageSectionObject->MappedFlat)
    {
        ASSERT(ImageSectionObject->NrSegments == 1);
        ImageSectionObject->Segments[0].RawLength.QuadPart =
            min(ImageSectionObject->Segments[0].RawLength.QuadPart, EndOfFile.QuadPart);
    }

    /*
     * Some defaults
     */
    /* FIXME? are these values platform-dependent? */
    if (ImageSectionObject->ImageInformation.MaximumStackSize == 0)
        ImageSectionObject->ImageInformation.MaximumStackSize = 0x40000;

    if(ImageSectionObject->ImageInformation.CommittedStackSize == 0)
        ImageSectionObject->ImageInformation.CommittedStackSize = 0x1000;

    if(ImageSectionObject->BasedAddress == NULL)
    {
        if(ImageSectionObject->ImageInformation.ImageCharacteristics & IMAGE_FILE_DLL)
            ImageSectionObject->BasedAddress = (PVOID)0x10000000;
        else
            ImageSectionObject->BasedAddress = (PVOID)0x00400000;
    }

    /*
     * And now the fun part: fixing the segments
     */

    /* Sort them by virtual address */
    MmspSortSegments(ImageSectionObject, Flags);

    /* Ensure they don't overlap in memory */
    if (!MmspCheckSegmentBounds(ImageSectionObject, Flags))
        return STATUS_INVALID_IMAGE_FORMAT;

    /* Ensure they are aligned */
    OldNrSegments = ImageSectionObject->NrSegments;

    if (!MmspPageAlignSegments(ImageSectionObject, Flags))
        return STATUS_INVALID_IMAGE_FORMAT;

    /* Trim them if the alignment phase merged some of them */
    if (ImageSectionObject->NrSegments < OldNrSegments)
    {
        PMM_SECTION_SEGMENT Segments;
        SIZE_T SizeOfSegments;

        SizeOfSegments = sizeof(MM_SECTION_SEGMENT) * ImageSectionObject->NrSegments;

        Segments = ExAllocatePoolWithTag(PagedPool,
                                         SizeOfSegments,
                                         TAG_MM_SECTION_SEGMENT);

        if (Segments == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        RtlCopyMemory(Segments, ImageSectionObject->Segments, SizeOfSegments);
        ExFreePool(ImageSectionObject->Segments);
        ImageSectionObject->Segments = Segments;
    }

    /* And finish their initialization */
    for ( i = 0; i < ImageSectionObject->NrSegments; ++ i )
    {
        ExInitializeFastMutex(&ImageSectionObject->Segments[i].Lock);
        ImageSectionObject->Segments[i].ReferenceCount = &ImageSectionObject->RefCount;
        ImageSectionObject->Segments[i].Flags = &ImageSectionObject->SegFlags;
        MiInitializeSectionPageTable(&ImageSectionObject->Segments[i]);
        ImageSectionObject->Segments[i].FileObject = FileObject;
    }

    ASSERT(ImageSectionObject->RefCount > 0);

    ImageSectionObject->FileObject = FileObject;

    ASSERT(NT_SUCCESS(Status));
    return Status;
}

NTSTATUS
MmCreateImageSection(PSECTION *SectionObject,
                     ACCESS_MASK DesiredAccess,
                     POBJECT_ATTRIBUTES ObjectAttributes,
                     PLARGE_INTEGER UMaximumSize,
                     ULONG SectionPageProtection,
                     ULONG AllocationAttributes,
                     PFILE_OBJECT FileObject)
{
    PSECTION Section;
    NTSTATUS Status;
    PMM_IMAGE_SECTION_OBJECT ImageSectionObject;
    KIRQL OldIrql;


    if (FileObject == NULL)
        return STATUS_INVALID_FILE_FOR_SECTION;

    if (FileObject->SectionObjectPointer == NULL)
    {
        DPRINT1("Denying section creation due to missing cache initialization\n");
        return STATUS_INVALID_FILE_FOR_SECTION;
    }

    /*
     * Create the section
     */
    Status = ObCreateObject (ExGetPreviousMode(),
                             MmSectionObjectType,
                             ObjectAttributes,
                             ExGetPreviousMode(),
                             NULL,
                             sizeof(*Section),
                             0,
                             0,
                             (PVOID*)(PVOID)&Section);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    /*
     * Initialize it
     */
    RtlZeroMemory(Section, sizeof(*Section));

    /* Mark this as a "ROS" Section */
    Section->u.Flags.filler = 1;

    Section->InitialPageProtection = SectionPageProtection;
    Section->SizeOfSection = *UMaximumSize;
    Section->u.Flags.File = 1;
    Section->u.Flags.Image = 1;
    if (AllocationAttributes & SEC_NO_CHANGE)
        Section->u.Flags.NoChange = 1;

grab_image_section_object:
    OldIrql = MiAcquirePfnLock();

    /* Wait for it to be properly created or deleted */
    ImageSectionObject = FileObject->SectionObjectPointer->ImageSectionObject;
    while(ImageSectionObject && (ImageSectionObject->SegFlags & (MM_SEGMENT_INDELETE | MM_SEGMENT_INCREATE)))
    {
        MiReleasePfnLock(OldIrql);

        KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);

        OldIrql = MiAcquirePfnLock();
        ImageSectionObject = FileObject->SectionObjectPointer->ImageSectionObject;
    }

    if (ImageSectionObject == NULL)
    {
        NTSTATUS StatusExeFmt;

        /* Release the lock because ExAllocatePoolWithTag could need to acquire it */
        MiReleasePfnLock(OldIrql);

        ImageSectionObject = ExAllocatePoolZero(NonPagedPool, sizeof(MM_IMAGE_SECTION_OBJECT), TAG_MM_SECTION_SEGMENT);
        if (ImageSectionObject == NULL)
        {
            ObDereferenceObject(Section);
            return STATUS_NO_MEMORY;
        }

        ImageSectionObject->SegFlags = MM_SEGMENT_INCREATE;
        ImageSectionObject->RefCount = 1;
        ImageSectionObject->SectionCount = 1;

        OldIrql = MiAcquirePfnLock();
        if (FileObject->SectionObjectPointer->ImageSectionObject != NULL)
        {
            MiReleasePfnLock(OldIrql);
            /* Bad luck. Start over */
            ExFreePoolWithTag(ImageSectionObject, TAG_MM_SECTION_SEGMENT);
            goto grab_image_section_object;
        }

        FileObject->SectionObjectPointer->ImageSectionObject = ImageSectionObject;

        MiReleasePfnLock(OldIrql);

        /* Purge the cache */
        CcFlushCache(FileObject->SectionObjectPointer, NULL, 0, NULL);

        StatusExeFmt = ExeFmtpCreateImageSection(FileObject, ImageSectionObject);

        if (!NT_SUCCESS(StatusExeFmt))
        {
            /* Unset */
            OldIrql = MiAcquirePfnLock();
            FileObject->SectionObjectPointer->ImageSectionObject = NULL;
            MiReleasePfnLock(OldIrql);

            if(ImageSectionObject->Segments != NULL)
                ExFreePool(ImageSectionObject->Segments);

            /*
             * If image file is empty, then return that the file is invalid for section
             */
            Status = StatusExeFmt;
            if (StatusExeFmt == STATUS_END_OF_FILE)
            {
                Status = STATUS_INVALID_FILE_FOR_SECTION;
            }

            ExFreePoolWithTag(ImageSectionObject, TAG_MM_SECTION_SEGMENT);
            ObDereferenceObject(Section);
            return Status;
        }

#ifdef _WIN64
        /* Give a DLL that collides with another one a range of its own */
        MiAssignImageBase(FileObject, ImageSectionObject);
#endif

        Section->Segment = (PSEGMENT)ImageSectionObject;
        ASSERT(ImageSectionObject->Segments);
        ASSERT(ImageSectionObject->RefCount > 0);

        /*
         * Lock the file
         */
        Status = MmspWaitForFileLock(FileObject);
        if (!NT_SUCCESS(Status))
        {
            /* Unset */
            OldIrql = MiAcquirePfnLock();
            FileObject->SectionObjectPointer->ImageSectionObject = NULL;
            MiReleasePfnLock(OldIrql);

#ifdef _WIN64
            MiReleaseImageRange(ImageSectionObject);
#endif
            ExFreePool(ImageSectionObject->Segments);
            ExFreePool(ImageSectionObject);
            ObDereferenceObject(Section);
            return Status;
        }

        OldIrql = MiAcquirePfnLock();
        ImageSectionObject->SegFlags &= ~MM_SEGMENT_INCREATE;

        /* Take a ref on the file on behalf of the newly created structure */
        ObReferenceObject(FileObject);

        MiReleasePfnLock(OldIrql);

        Status = StatusExeFmt;
    }
    else
    {
        /* If FS driver called for delete, tell them it's not possible anymore. */
        ImageSectionObject->SegFlags &= ~MM_IMAGE_SECTION_FLUSH_DELETE;

        /* Take one ref */
        InterlockedIncrement64(&ImageSectionObject->RefCount);
        ImageSectionObject->SectionCount++;

        MiReleasePfnLock(OldIrql);

        Section->Segment = (PSEGMENT)ImageSectionObject;

        Status = STATUS_SUCCESS;
    }

    /* Like Windows, an image section is as large as the caller says, or
     * else as the image it maps, but never larger than the image */
    if (Section->SizeOfSection.QuadPart == 0)
    {
        Section->SizeOfSection.QuadPart = PAGE_ROUND_UP(ImageSectionObject->ImageSize);
    }
    else if ((ULONGLONG)Section->SizeOfSection.QuadPart > PAGE_ROUND_UP(ImageSectionObject->ImageSize))
    {
        ObDereferenceObject(Section);
        return STATUS_SECTION_TOO_BIG;
    }

    //KeSetEvent((PVOID)&FileObject->Lock, IO_NO_INCREMENT, FALSE);
    *SectionObject = Section;
    ASSERT(ImageSectionObject->RefCount > 0);

    return Status;
}



static NTSTATUS
MmMapViewOfSegment(
    PMMSUPPORT AddressSpace,
    BOOLEAN AsImage,
    PMM_SECTION_SEGMENT Segment,
    PVOID* BaseAddress,
    SIZE_T ViewSize,
    ULONG Protect,
    LONGLONG ViewOffset,
    ULONG AllocationType,
    ULONG_PTR HighestAddress)
{
    PMEMORY_AREA MArea;
    NTSTATUS Status;
    ULONG Granularity;

    ASSERT(ViewSize != 0);

    if (Segment->WriteCopy && !AsImage)
    {
        /* For data sections we keep the legacy contract: the not present fault
         * and access fault handlers expect the protection that should be
         * granted AFTER the COW fault takes place to be in Region->Protect.
         * The not present fault handler maps the pages read-only so the first
         * write faults; the access fault handler then sets the page protection
         * to these values for the newly copied pages.
         *
         * Image sections are handled differently below: they must report
         * PAGE_WRITECOPY / PAGE_EXECUTE_WRITECOPY until the page is actually
         * written, to match Windows, so we keep the WRITECOPY protection in
         * Region->Protect. The not present fault handler maps such a page with
         * a copy-on-write PTE (read-only at the hardware level), and the access
         * fault handler flips Region->Protect to READWRITE on the first write.
         */
        if (Protect == PAGE_WRITECOPY)
            Protect = PAGE_READWRITE;
        else if (Protect == PAGE_EXECUTE_WRITECOPY)
            Protect = PAGE_EXECUTE_READWRITE;
    }

    if (*BaseAddress == NULL)
        Granularity = MM_ALLOCATION_GRANULARITY;
    else
        Granularity = PAGE_SIZE;

    /* A ZeroBits-constrained blind placement (HighestAddress != 0) must keep the
     * view below the requested ceiling. MmCreateMemoryArea's gap search is
     * unbounded, so locate a bounded gap up-front and hand it the fixed base. */
    if (*BaseAddress == NULL && HighestAddress != 0)
    {
        PVOID Gap = MmFindGap(AddressSpace,
                              (ULONG_PTR)MM_ROUND_UP(ViewSize, PAGE_SIZE),
                              Granularity,
                              FALSE,
                              HighestAddress);
        if (Gap == NULL)
        {
            DPRINT("No suitable gap below the ZeroBits ceiling 0x%p\n", HighestAddress);
            return STATUS_NO_MEMORY;
        }
        *BaseAddress = Gap;
    }

#ifdef NEWCC
    if (Segment->Flags & MM_DATAFILE_SEGMENT)
    {
        LARGE_INTEGER FileOffset;
        FileOffset.QuadPart = ViewOffset;
        ObReferenceObject(Section);
        Status = _MiMapViewOfSegment(AddressSpace, Segment, Section, BaseAddress, ViewSize, Protect, &FileOffset, AllocationType, __FILE__, __LINE__);
        if (!NT_SUCCESS(Status))
            ObDereferenceObject(Section);
        return Status;
    }
#endif
    Status = MmCreateMemoryArea(AddressSpace,
                                MEMORY_AREA_SECTION_VIEW,
                                BaseAddress,
                                ViewSize,
                                Protect,
                                &MArea,
                                AllocationType,
                                Granularity);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Mapping between 0x%p and 0x%p failed (%X).\n",
                (*BaseAddress), (char*)(*BaseAddress) + ViewSize, Status);
        return Status;
    }

    InterlockedIncrement64(Segment->ReferenceCount);

    MArea->SectionData.Segment = Segment;
    MArea->SectionData.ViewOffset = ViewOffset;
    if (AsImage)
    {
        MArea->VadNode.u.VadFlags.VadType = VadImageMap;
    }

    MmInitializeRegion(&MArea->SectionData.RegionListHead,
                       ViewSize, 0, Protect);

    /* A view mapped into system space carries no per-process rmap, so the
     * data-segment cleanup paths (pageout trimmer and purge-on-close) cannot
     * find such a view through the rmap list. Track it explicitly so they
     * leave this segment's pages resident while a system-space view maps it. */
    if (AddressSpace == MmGetKernelAddressSpace())
        InterlockedIncrement(&Segment->SystemMapCount);
    else
        InterlockedIncrement(&Segment->UserMapCount);

    return STATUS_SUCCESS;
}


static VOID
MmFreeSectionPage(PVOID Context, MEMORY_AREA* MemoryArea, PVOID Address,
                  PFN_NUMBER Page, SWAPENTRY SwapEntry, BOOLEAN Dirty)
{
    ULONG_PTR Entry;
    LARGE_INTEGER Offset;
    SWAPENTRY SavedSwapEntry;
    PMM_SECTION_SEGMENT Segment;
    PMMSUPPORT AddressSpace;
    PEPROCESS Process;

    AddressSpace = (PMMSUPPORT)Context;
    Process = MmGetAddressSpaceOwner(AddressSpace);

    Address = (PVOID)PAGE_ROUND_DOWN(Address);

    Offset.QuadPart = ((ULONG_PTR)Address - MA_GetStartingAddress(MemoryArea)) +
                      MemoryArea->SectionData.ViewOffset;

    Segment = MemoryArea->SectionData.Segment;

    Entry = MmGetPageEntrySectionSegment(Segment, &Offset);
    while (Entry && MM_IS_WAIT_PTE(Entry))
    {
        MmUnlockSectionSegment(Segment);
        MmUnlockAddressSpace(AddressSpace);

        KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);

        MmLockAddressSpace(AddressSpace);
        MmLockSectionSegment(Segment);
        Entry = MmGetPageEntrySectionSegment(Segment, &Offset);
    }

    /*
     * For a dirty, datafile, non-private page, there shoulkd be no swap entry
     */
    if (*Segment->Flags & MM_DATAFILE_SEGMENT)
    {
        if (Page == PFN_FROM_SSE(Entry) && Dirty)
        {
            ASSERT(SwapEntry == 0);
        }
    }

    if (SwapEntry != 0)
    {
        /*
         * Sanity check
         */
        MmFreeSwapPage(SwapEntry);
    }
    else if (Page != 0)
    {
        if (IS_SWAP_FROM_SSE(Entry) ||
                Page != PFN_FROM_SSE(Entry))
        {
            /*
             * Just dereference private pages
             */
            if (MI_IS_ROS_PFN(MiGetPfnEntry(Page)))
            {
                SavedSwapEntry = MmGetSavedSwapEntryPage(Page);
                if (SavedSwapEntry != 0)
                {
                    MmFreeSwapPage(SavedSwapEntry);
                    MmSetSavedSwapEntryPage(Page, 0);
                }
                if (Process)
                {
                    MmDeleteRmap(Page, Process, Address);
                }
                MmReleasePageMemoryConsumer(MC_USER, Page);
            }
        }
        else
        {
            if (Process)
            {
                MmDeleteRmap(Page, Process, Address);
            }

            /* We don't dirtify for System Space Maps. We let Cc manage that */
            MmUnsharePageEntrySectionSegment(MemoryArea, Segment, &Offset, Process ? Dirty : FALSE, FALSE, NULL);
        }
    }
}

static NTSTATUS
MmUnmapViewOfSegment(PMMSUPPORT AddressSpace,
                     PVOID BaseAddress)
{
    NTSTATUS Status;
    PMEMORY_AREA MemoryArea;
    PMM_SECTION_SEGMENT Segment;
    PLIST_ENTRY CurrentEntry;
    PMM_REGION CurrentRegion;
    PLIST_ENTRY RegionListHead;

    MemoryArea = MmLocateMemoryAreaByAddress(AddressSpace,
                 BaseAddress);
    if (MemoryArea == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }

    Segment = MemoryArea->SectionData.Segment;

#ifdef NEWCC
    if (Segment->Flags & MM_DATAFILE_SEGMENT)
    {
        MmUnlockAddressSpace(AddressSpace);
        Status = MmUnmapViewOfCacheSegment(AddressSpace, BaseAddress);
        MmLockAddressSpace(AddressSpace);

        return Status;
    }
#endif

    MemoryArea->DeleteInProgress = TRUE;

    MmLockSectionSegment(Segment);

    RegionListHead = &MemoryArea->SectionData.RegionListHead;
    while (!IsListEmpty(RegionListHead))
    {
        CurrentEntry = RemoveHeadList(RegionListHead);
        CurrentRegion = CONTAINING_RECORD(CurrentEntry, MM_REGION, RegionListEntry);
        ExFreePoolWithTag(CurrentRegion, TAG_MM_REGION);
    }

    if ((*Segment->Flags) & MM_PHYSICALMEMORY_SEGMENT)
    {
        Status = MmFreeMemoryArea(AddressSpace,
                                  MemoryArea,
                                  NULL,
                                  NULL);
    }
    else
    {
        Status = MmFreeMemoryArea(AddressSpace,
                                  MemoryArea,
                                  MmFreeSectionPage,
                                  AddressSpace);
    }
    MmUnlockSectionSegment(Segment);

    /* Balance the SystemMapCount bump taken in MmMapViewOfSegment for
     * system-space views (see comment there). */
    if (AddressSpace == MmGetKernelAddressSpace())
        InterlockedDecrement(&Segment->SystemMapCount);
    else
        InterlockedDecrement(&Segment->UserMapCount);

    if (*Segment->Flags & MM_DATAFILE_SEGMENT_DELETE_ON_CLOSE)
    {
        KIRQL OldIrql = MiAcquirePfnLock();
        MiQueueSegmentDiscard(Segment);
        MiReleasePfnLock(OldIrql);
    }

    MmDereferenceSegment(Segment);
    return Status;
}

/* This functions must be called with a locked address space */
NTSTATUS
NTAPI
MiRosUnmapViewOfSection(
    _In_ PEPROCESS Process,
    _In_ PMEMORY_AREA MemoryArea,
    _In_ PVOID BaseAddress,
    _In_ BOOLEAN SkipDebuggerNotify)
{
    NTSTATUS Status;
    PMMSUPPORT AddressSpace;
    PVOID ImageBaseAddress = 0;

    DPRINT("Opening memory area Process %p BaseAddress %p\n",
           Process, BaseAddress);

    ASSERT(Process);
    ASSERT(MemoryArea);

    AddressSpace = &Process->Vm;

    if (MemoryArea == NULL ||
#ifdef NEWCC
            ((MemoryArea->Type != MEMORY_AREA_SECTION_VIEW) && (MemoryArea->Type != MEMORY_AREA_CACHE)) ||
#else
            (MemoryArea->Type != MEMORY_AREA_SECTION_VIEW) ||
#endif
            MemoryArea->DeleteInProgress)

    {
        if (MemoryArea) ASSERT(MemoryArea->Type != MEMORY_AREA_OWNED_BY_ARM3);

        DPRINT1("Unable to find memory area at address %p.\n", BaseAddress);
        return STATUS_NOT_MAPPED_VIEW;
    }

    if (MemoryArea->VadNode.u.VadFlags.VadType == VadImageMap)
    {
        ULONG i;
        ULONG NrSegments;
        PMM_IMAGE_SECTION_OBJECT ImageSectionObject;
        PMM_SECTION_SEGMENT SectionSegments;
        PMM_SECTION_SEGMENT Segment;
        ULONG MapCount;

        Segment = MemoryArea->SectionData.Segment;
        ImageSectionObject = ImageSectionObjectFromSegment(Segment);
        SectionSegments = ImageSectionObject->Segments;
        NrSegments = ImageSectionObject->NrSegments;

        /* Search for the current segment within the section segments
         * and calculate the image base address */
        for (i = 0; i < NrSegments; i++)
        {
            if (Segment == &SectionSegments[i])
            {
                ImageBaseAddress = (char*)BaseAddress - (ULONG_PTR)SectionSegments[i].Image.VirtualAddress;
                break;
            }
        }
        if (i >= NrSegments)
        {
            KeBugCheck(MEMORY_MANAGEMENT);
        }

        /* A view a driver holds part of stays, except when the process ends */
        for (i = 0; (i < NrSegments) && !Process->VmDeleted; i++)
        {
            PMEMORY_AREA SegmentArea;

            SegmentArea = MmLocateMemoryAreaByAddress(AddressSpace,
                                                      (char*)ImageBaseAddress + (ULONG_PTR)SectionSegments[i].Image.VirtualAddress);
            if (SegmentArea &&
                SegmentArea->VadNode.u.VadFlags.VadType == VadImageMap &&
                ImageSectionObjectFromSegment(SegmentArea->SectionData.Segment) == ImageSectionObject &&
                MiVadIsHeldMapped(&SegmentArea->VadNode))
            {
                DPRINT("Trying to unmap an image a driver holds\n");
                return STATUS_INVALID_PAGE_PROTECTION;
            }
        }

        MemoryArea->DeleteInProgress = TRUE;

        for (i = 0; i < NrSegments; i++)
        {
            PVOID SBaseAddress = (PVOID)
                                 ((char*)ImageBaseAddress + (ULONG_PTR)SectionSegments[i].Image.VirtualAddress);
            PMEMORY_AREA SegmentArea;

            SegmentArea = MmLocateMemoryAreaByAddress(AddressSpace, SBaseAddress);
            if (!SegmentArea ||
                SegmentArea->VadNode.u.VadFlags.VadType != VadImageMap ||
                ImageSectionObjectFromSegment(SegmentArea->SectionData.Segment) != ImageSectionObject)
            {
                continue;
            }

            Status = MmUnmapViewOfSegment(AddressSpace, SBaseAddress);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("MmUnmapViewOfSegment failed for %p (Process %p) with %lx\n",
                        SBaseAddress, Process, Status);
                ASSERT(NT_SUCCESS(Status));
            }
        }
        DPRINT("One mapping less for %p\n", ImageSectionObject->FileObject->SectionObjectPointer);
        MapCount = InterlockedDecrement(&ImageSectionObject->MapCount);
        if (MapCount != 0)
            ImageBaseAddress = NULL;
    }
    else
    {
        PMM_SECTION_SEGMENT Segment = MemoryArea->SectionData.Segment;
        PMMVAD Vad = &MemoryArea->VadNode;
        PCONTROL_AREA ControlArea  = Vad->ControlArea;
        PFILE_OBJECT FileObject;
        SIZE_T ViewSize;
        LARGE_INTEGER ViewOffset;
        ViewOffset.QuadPart = MemoryArea->SectionData.ViewOffset;

        /* A view a driver holds stays, except when the process ends */
        if (!Process->VmDeleted && MiVadIsHeldMapped(Vad))
        {
            DPRINT("Trying to unmap a view a driver holds\n");
            return STATUS_INVALID_PAGE_PROTECTION;
        }

        InterlockedIncrement64(Segment->ReferenceCount);

        ViewSize = PAGE_SIZE + ((Vad->EndingVpn - Vad->StartingVpn) << PAGE_SHIFT);

        if (FlagOn(*Segment->Flags, MM_PHYSICALMEMORY_SEGMENT))
        {
            Status = MmUnmapViewOfSegment(AddressSpace, BaseAddress);
            ASSERT(NT_SUCCESS(Status));
            MmDereferenceSegment(Segment);
            return STATUS_SUCCESS;
        }
        ASSERT(FlagOn(*Segment->Flags, MM_DATAFILE_SEGMENT));

        FileObject = Segment->FileObject;
        FsRtlAcquireFileExclusive(FileObject);

        /* Don't bother for auto-delete closed file. */
        if (FlagOn(FileObject->Flags, FO_DELETE_ON_CLOSE) && FlagOn(FileObject->Flags, FO_CLEANUP_COMPLETE))
        {
            FsRtlReleaseFile(FileObject);
            Status = MmUnmapViewOfSegment(AddressSpace, BaseAddress);
            ASSERT(NT_SUCCESS(Status));
            MmDereferenceSegment(Segment);
            return STATUS_SUCCESS;
        }

        /*
         * Flush dirty pages BEFORE unmapping.  MmUnmapViewOfSegment drops
         * PFN reference counts, which can free pages.  If we flush after
         * unmapping, MiWritePage operates on pages whose PFN entries are
         * already on the free list, causing PageLocation != ActiveAndValid
         * assertions in MmProbeAndLockPages.
         */
        if (ControlArea == NULL || ControlArea->NumberOfMappedViews == 1)
        {
            SIZE_T FlushViewSize = ViewSize;
            LARGE_INTEGER FlushOffset = ViewOffset;
            while (FlushViewSize > 0)
            {
                ULONG FlushSize = min(FlushViewSize, PAGE_ROUND_DOWN(MAXULONG));
                MmFlushSegment(FileObject->SectionObjectPointer,
                               &FlushOffset,
                               FlushSize,
                               NULL);
                FlushViewSize -= FlushSize;
                FlushOffset.QuadPart += FlushSize;
            }
        }

        FsRtlReleaseFile(FileObject);

        Status = MmUnmapViewOfSegment(AddressSpace, BaseAddress);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("MmUnmapViewOfSegment failed for %p (Process %p) with %lx\n",
                    BaseAddress, Process, Status);
            ASSERT(NT_SUCCESS(Status));
        }

        /* These might be deleted now */
        Vad = NULL;
        MemoryArea = NULL;

        MmDereferenceSegment(Segment);
    }

    /* Notify debugger */
    if (ImageBaseAddress && !SkipDebuggerNotify) DbgkUnMapViewOfSection(ImageBaseAddress);

    return STATUS_SUCCESS;
}




/**
 * Queries the information of a section object.
 *
 * @param SectionHandle
 *        Handle to the section object. It must be opened with SECTION_QUERY
 *        access.
 * @param SectionInformationClass
 *        Index to a certain information structure. Can be either
 *        SectionBasicInformation or SectionImageInformation. The latter
 *        is valid only for sections that were created with the SEC_IMAGE
 *        flag.
 * @param SectionInformation
 *        Caller supplies storage for resulting information.
 * @param Length
 *        Size of the supplied storage.
 * @param ResultLength
 *        Data written.
 *
 * @return Status.
 *
 * @implemented
 */
NTSTATUS
NTAPI
NtQuerySection(
    _In_ HANDLE SectionHandle,
    _In_ SECTION_INFORMATION_CLASS SectionInformationClass,
    _Out_ PVOID SectionInformation,
    _In_ SIZE_T SectionInformationLength,
    _Out_opt_ PSIZE_T ResultLength)
{
    PSECTION Section;
    KPROCESSOR_MODE PreviousMode;
    NTSTATUS Status;
    PAGED_CODE();

    PreviousMode = ExGetPreviousMode();
    if (PreviousMode != KernelMode)
    {
        _SEH2_TRY
        {
            ProbeForWrite(SectionInformation,
                          SectionInformationLength,
                          __alignof(ULONG));
            if (ResultLength != NULL)
            {
                ProbeForWrite(ResultLength,
                              sizeof(*ResultLength),
                              __alignof(SIZE_T));
            }
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }

    if (SectionInformationClass == SectionBasicInformation)
    {
        if (SectionInformationLength < sizeof(SECTION_BASIC_INFORMATION))
        {
            return STATUS_INFO_LENGTH_MISMATCH;
        }
    }
    else if (SectionInformationClass == SectionImageInformation)
    {
        if (SectionInformationLength < sizeof(SECTION_IMAGE_INFORMATION))
        {
            return STATUS_INFO_LENGTH_MISMATCH;
        }
    }
    else
    {
        return STATUS_INVALID_INFO_CLASS;
    }

    Status = ObReferenceObjectByHandle(SectionHandle,
                                       SECTION_QUERY,
                                       MmSectionObjectType,
                                       PreviousMode,
                                       (PVOID*)(PVOID)&Section,
                                       NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Failed to reference section: 0x%lx\n", Status);
        return Status;
    }

    switch(SectionInformationClass)
    {
        case SectionBasicInformation:
        {
            SECTION_BASIC_INFORMATION Sbi = { 0 };

            Sbi.Size = Section->SizeOfSection;
            Sbi.BaseAddress = NULL;

            if (Section->u.Flags.File)
                Sbi.Attributes |= SEC_FILE;
            if (Section->u.Flags.Image)
                Sbi.Attributes |= SEC_IMAGE;
            if (Section->u.Flags.Commit)
                Sbi.Attributes |= SEC_COMMIT;
            if (Section->u.Flags.Reserve)
                Sbi.Attributes |= SEC_RESERVE;
            if (Section->u.Flags.Based)
                Sbi.Attributes |= SEC_BASED;

            if (Section->u.Flags.Image)
            {
                if (!MiIsRosSectionObject(Section))
                {
                    /* Not supported yet */
                    ASSERT(FALSE);
                }
            }
            else if (MiIsRosSectionObject(Section))
            {
                Sbi.BaseAddress = (PVOID)((PMM_SECTION_SEGMENT)Section->Segment)->Image.VirtualAddress;
            }
            else
            {
                Sbi.BaseAddress = Section->Segment->BasedAddress;
            }

            _SEH2_TRY
            {
                *((SECTION_BASIC_INFORMATION*)SectionInformation) = Sbi;
                if (ResultLength != NULL)
                {
                    *ResultLength = sizeof(Sbi);
                }
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
            break;
        }
        case SectionImageInformation:
        {
            if (!Section->u.Flags.Image)
            {
                Status = STATUS_SECTION_NOT_IMAGE;
            }
            else if (MiIsRosSectionObject(Section))
            {
                PMM_IMAGE_SECTION_OBJECT ImageSectionObject = ((PMM_IMAGE_SECTION_OBJECT)Section->Segment);

                _SEH2_TRY
                {
                    PSECTION_IMAGE_INFORMATION Sii = (PSECTION_IMAGE_INFORMATION)SectionInformation;
                    *Sii = ImageSectionObject->ImageInformation;
                    if (ResultLength != NULL)
                    {
                        *ResultLength = sizeof(*Sii);
                    }
                }
                _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
                {
                    Status = _SEH2_GetExceptionCode();
                }
                _SEH2_END;
            }
            else
            {
                _SEH2_TRY
                {
                    PSECTION_IMAGE_INFORMATION Sii = (PSECTION_IMAGE_INFORMATION)SectionInformation;
                    *Sii = *Section->Segment->u2.ImageInformation;
                    if (ResultLength != NULL)
                        *ResultLength = sizeof(*Sii);
                }
                _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
                {
                    Status = _SEH2_GetExceptionCode();
                }
                _SEH2_END;
            }
            break;
        }
        default:
            DPRINT1("Unknown SectionInformationClass: %d\n", SectionInformationClass);
            Status = STATUS_NOT_SUPPORTED;
    }

    ObDereferenceObject(Section);

    return Status;
}

/**********************************************************************
 * NAME       EXPORTED
 * MmMapViewOfSection
 *
 * DESCRIPTION
 * Maps a view of a section into the virtual address space of a
 * process.
 *
 * ARGUMENTS
 * Section
 *  Pointer to the section object.
 *
 * ProcessHandle
 *  Pointer to the process.
 *
 * BaseAddress
 *  Desired base address (or NULL) on entry;
 *  Actual base address of the view on exit.
 *
 * ZeroBits
 *  Number of high order address bits that must be zero.
 *
 * CommitSize
 *  Size in bytes of the initially committed section of
 *  the view.
 *
 * SectionOffset
 *  Offset in bytes from the beginning of the section
 *  to the beginning of the view.
 *
 * ViewSize
 *  Desired length of map (or zero to map all) on entry
 *  Actual length mapped on exit.
 *
 * InheritDisposition
 *  Specified how the view is to be shared with
 *  child processes.
 *
 * AllocationType
 *  Type of allocation for the pages.
 *
 * Protect
 *  Protection for the committed region of the view.
 *
 * RETURN VALUE
 * Status.
 *
 * @implemented
 */
NTSTATUS NTAPI
MmMapViewOfSection(
    _In_ PVOID SectionObject,
    _In_ PEPROCESS Process,
    _Outptr_result_bytebuffer_(*ViewSize) _Pre_opt_valid_ PVOID *BaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _In_ SIZE_T CommitSize,
    _Inout_opt_ PLARGE_INTEGER SectionOffset,
    _Inout_ PSIZE_T ViewSize,
    _In_range_(ViewShare, ViewUnmap) SECTION_INHERIT InheritDisposition,
    _In_ ULONG AllocationType,
    _In_ ULONG Protect)
{
    PSECTION Section;
    PMMSUPPORT AddressSpace;
    NTSTATUS Status = STATUS_SUCCESS;
    BOOLEAN NotAtBase = FALSE;
    BOOLEAN IsAttached = FALSE;
    KAPC_STATE ApcState;
    ULONG_PTR HighestAddress = 0;

    if (MiIsRosSectionObject(SectionObject) == FALSE)
    {
        DPRINT("Mapping ARM3 section into %s\n", Process->ImageFileName);
        ASSERT(SectionOffset != NULL);
        return MmMapViewOfArm3Section(SectionObject,
                                      Process,
                                      BaseAddress,
                                      ZeroBits,
                                      CommitSize,
                                      SectionOffset,
                                      ViewSize,
                                      InheritDisposition,
                                      AllocationType,
                                      Protect);
    }

    ASSERT(Process);

    if (!Protect || Protect & ~PAGE_FLAGS_VALID_FOR_SECTION)
    {
        return STATUS_INVALID_PAGE_PROTECTION;
    }

    /* A non-zero ZeroBits constrains a blind placement to the low part of the
     * address space. NtMapViewOfSection has already validated the value, so a
     * failed translation here simply leaves the placement unconstrained. */
    if ((ZeroBits != 0) && MiZeroBitsToHighestAddress(ZeroBits, &HighestAddress))
        HighestAddress = MiLimitHighestAddress(Process, HighestAddress);

    if (PsGetCurrentProcess() != Process)
    {
        KeStackAttachProcess(&Process->Pcb, &ApcState);
        IsAttached = TRUE;
    }

    Section = SectionObject;
    AddressSpace = &Process->Vm;

    if (Section->u.Flags.NoChange)
        AllocationType |= SEC_NO_CHANGE;

    MmLockAddressSpace(AddressSpace);

    if (Section->u.Flags.Image)
    {
        ULONG i;
        ULONG NrSegments;
        ULONG_PTR ImageBase;
        SIZE_T ImageSize, MappedImageSize;
        PMM_IMAGE_SECTION_OBJECT ImageSectionObject;
        PMM_SECTION_SEGMENT SectionSegments;

        ImageSectionObject = ((PMM_IMAGE_SECTION_OBJECT)Section->Segment);
        SectionSegments = ImageSectionObject->Segments;
        NrSegments = ImageSectionObject->NrSegments;

#if defined(_M_ARM64) && defined(ENABLE_FEX_ARM64EC)
        /* The initial executable is mapped before Wow64Process is set.
         * Bound automatic i386 placement by the guest address space, even
         * on a preferred-base collision. Keep stricter ZeroBits limits. */
        if (!*BaseAddress &&
            ImageSectionObject->ImageInformation.Machine == IMAGE_FILE_MACHINE_I386 &&
            (!HighestAddress || HighestAddress > MM_HIGHEST_USER_ADDRESS_WOW64))
        {
            HighestAddress = MM_HIGHEST_USER_ADDRESS_WOW64;
        }
#endif

        ASSERT(ImageSectionObject->RefCount > 0);

        ImageBase = (ULONG_PTR)*BaseAddress;
        if (ImageBase == 0)
        {
            ImageBase = (ULONG_PTR)ImageSectionObject->BasedAddress;
        }

        ImageSize = 0;
        for (i = 0; i < NrSegments; i++)
        {
            ULONG_PTR MaxExtent;
            MaxExtent = (ULONG_PTR)(SectionSegments[i].Image.VirtualAddress +
                                    SectionSegments[i].Length.QuadPart);
            ImageSize = max(ImageSize, MaxExtent);
        }

        ImageSectionObject->ImageSize = (ULONG)ImageSize;

        if (*ViewSize)
        {
            MappedImageSize = min(PAGE_ROUND_UP(*ViewSize),
                                  PAGE_ROUND_UP(ImageSize));
        }
        else
        {
            /* The whole image: the section's size is the file's */
            MappedImageSize = PAGE_ROUND_UP(ImageSize);
        }

        /* Check for an illegal base address */
        if (((ImageBase + MappedImageSize) > (ULONG_PTR)MM_HIGHEST_VAD_ADDRESS) ||
                ((ImageBase + MappedImageSize) < MappedImageSize))
        {
            ASSERT(*BaseAddress == NULL);
            ImageBase = ALIGN_DOWN_BY((ULONG_PTR)MM_HIGHEST_VAD_ADDRESS - MappedImageSize,
                                      MM_VIRTMEM_GRANULARITY);
            NotAtBase = TRUE;
        }
        else if (ImageBase != ALIGN_DOWN_BY(ImageBase, MM_VIRTMEM_GRANULARITY))
        {
            ASSERT(*BaseAddress == NULL);
            ImageBase = ALIGN_DOWN_BY(ImageBase, MM_VIRTMEM_GRANULARITY);
            NotAtBase = TRUE;
        }

        /* Check there is enough space to map the section at that point. */
        if ((HighestAddress &&
             (ImageBase + MappedImageSize - 1 > HighestAddress)) ||
            !MmIsAddressRangeFree(AddressSpace, (PVOID)ImageBase, MappedImageSize))
        {
            /* Fail if the user requested a fixed base address. */
            if ((*BaseAddress) != NULL)
            {
                Status = STATUS_CONFLICTING_ADDRESSES;
                goto Exit;
            }
            /* Otherwise find a gap to map the image. */
            ImageBase = (ULONG_PTR)MmFindGap(AddressSpace, MappedImageSize,
                                             MM_VIRTMEM_GRANULARITY,
                                             FALSE, HighestAddress);
            if (ImageBase == 0)
            {
                Status = STATUS_CONFLICTING_ADDRESSES;
                goto Exit;
            }
            /* Remember that we loaded image at a different base address */
            NotAtBase = TRUE;
        }

        for (i = 0; i < NrSegments; i++)
        {
            SIZE_T SegmentSize;
            PVOID SBaseAddress = (PVOID)
                                 ((char*)ImageBase + (ULONG_PTR)SectionSegments[i].Image.VirtualAddress);

            if (SectionSegments[i].Image.VirtualAddress >= MappedImageSize)
                break;

            SegmentSize = min((SIZE_T)SectionSegments[i].Length.QuadPart,
                              MappedImageSize - SectionSegments[i].Image.VirtualAddress);
            MmLockSectionSegment(&SectionSegments[i]);
            Status = MmMapViewOfSegment(AddressSpace,
                                        TRUE,
                                        &SectionSegments[i],
                                        &SBaseAddress,
                                        SegmentSize,
                                        SectionSegments[i].Protection,
                                        0,
                                        0,
                                        0);
            MmUnlockSectionSegment(&SectionSegments[i]);
            if (!NT_SUCCESS(Status))
            {
                /* roll-back */
                while (i--)
                {
                    SBaseAddress =  ((char*)ImageBase + (ULONG_PTR)SectionSegments[i].Image.VirtualAddress);
                    MmLockSectionSegment(&SectionSegments[i]);
                    MmUnmapViewOfSegment(AddressSpace, SBaseAddress);
                    MmUnlockSectionSegment(&SectionSegments[i]);
                }

                goto Exit;
            }
        }

        *BaseAddress = (PVOID)ImageBase;
        *ViewSize = MappedImageSize;

        DPRINT("Mapped %p for section pointer %p\n", ImageSectionObject, ImageSectionObject->FileObject->SectionObjectPointer);

        /* One more map */
        InterlockedIncrement(&ImageSectionObject->MapCount);
    }
    else
    {
        PMM_SECTION_SEGMENT Segment = (PMM_SECTION_SEGMENT)Section->Segment;
        LONGLONG ViewOffset;
        LONGLONG RawViewOffset;

        ASSERT(Segment->RefCount > 0);

        /* check for write access */
        if ((Protect & (PAGE_READWRITE|PAGE_EXECUTE_READWRITE)) &&
                !(Section->InitialPageProtection & (PAGE_READWRITE|PAGE_EXECUTE_READWRITE)))
        {
            Status = STATUS_SECTION_PROTECTION;
            goto Exit;
        }
        /* check for read access */
        if ((Protect & (PAGE_READONLY|PAGE_WRITECOPY|PAGE_EXECUTE_READ|PAGE_EXECUTE_WRITECOPY)) &&
                !(Section->InitialPageProtection & (PAGE_READONLY|PAGE_READWRITE|PAGE_WRITECOPY|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY)))
        {
            Status = STATUS_SECTION_PROTECTION;
            goto Exit;
        }
        /* check for execute access */
        if ((Protect & (PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY)) &&
                !(Section->InitialPageProtection & (PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY)))
        {
            Status = STATUS_SECTION_PROTECTION;
            goto Exit;
        }

        if (SectionOffset == NULL)
        {
            ViewOffset = 0;
            RawViewOffset = 0;
        }
        else
        {
            RawViewOffset = SectionOffset->QuadPart;
            ViewOffset = RawViewOffset & ~(PAGE_SIZE - 1);
            SectionOffset->QuadPart = ViewOffset;
        }

        /* Check if the offset and size would cause an overflow */
        if (((ULONG64)RawViewOffset + *ViewSize) < (ULONG64)RawViewOffset)
        {
            DPRINT1("Section offset overflows\n");
            Status = STATUS_INVALID_VIEW_SIZE;
            goto Exit;
        }

        if (FlagOn(*Segment->Flags, MM_DATAFILE_SEGMENT) &&
            (*ViewSize != 0) &&
            ((ULONG64)RawViewOffset >= (ULONG64)Segment->RawLength.QuadPart))
        {
            DPRINT1("Section offset is larger than section\n");
            Status = STATUS_INVALID_VIEW_SIZE;
            goto Exit;
        }

        /* Check if the offset and size are bigger than the section itself */
        if (((ULONG64)RawViewOffset + *ViewSize > (ULONG64)Section->SizeOfSection.QuadPart) ||
            (FlagOn(*Segment->Flags, MM_DATAFILE_SEGMENT) &&
             ((ULONG64)RawViewOffset + *ViewSize > (ULONG64)Segment->RawLength.QuadPart)))
        {
            /* This is allowed for physical memory sections and kernel mode callers */
            if (!(AllocationType & MEM_RESERVE) && !Section->u.Flags.PhysicalMemory)
            {
                DPRINT1("Section offset and size are larger than section\n");
                Status = STATUS_INVALID_VIEW_SIZE;
                goto Exit;
            }
        }

        if ((*ViewSize) == 0)
        {
            /* Calculate a view size and make sure it doesn't overflow a SIZE_T */
            ULONG64 CalculatedSize = Section->SizeOfSection.QuadPart - ViewOffset;
            if (CalculatedSize > SIZE_T_MAX)
            {
                DPRINT1("ViewSize is larger than SIZE_T_MAX\n");
                Status = STATUS_INVALID_VIEW_SIZE;
                goto Exit;
            }

            *ViewSize = (SIZE_T)CalculatedSize;
        }
        else if ((ExGetPreviousMode() == UserMode) &&
            (((*ViewSize)+ViewOffset) > Section->SizeOfSection.QuadPart) &&
            (!Section->u.Flags.Reserve) &&
            (!Section->u.Flags.PhysicalMemory))
        {
            /* Dubious */
            (*ViewSize) = MIN(Section->SizeOfSection.QuadPart - ViewOffset, SIZE_T_MAX - PAGE_SIZE);
        }

        if ((CommitSize > *ViewSize) && !(AllocationType & MEM_RESERVE))
        {
            Status = STATUS_INVALID_PARAMETER_5;
            goto Exit;
        }

        *ViewSize = PAGE_ROUND_UP(*ViewSize);

        MmLockSectionSegment(Segment);
        Status = MmMapViewOfSegment(AddressSpace,
                                    FALSE,
                                    Segment,
                                    BaseAddress,
                                    *ViewSize,
                                    Protect,
                                    ViewOffset,
                                    AllocationType & (MEM_TOP_DOWN|MEM_RESERVE|SEC_NO_CHANGE),
                                    HighestAddress);
        MmUnlockSectionSegment(Segment);
        if (!NT_SUCCESS(Status))
        {
            goto Exit;
        }
    }

    if (NotAtBase)
        Status = STATUS_IMAGE_NOT_AT_BASE;
    else
        Status = STATUS_SUCCESS;

Exit:

    MmUnlockAddressSpace(AddressSpace);

    if (IsAttached)
    {
        KeUnstackDetachProcess(&ApcState);
    }

    return Status;
}

/*
 * @unimplemented
 */
BOOLEAN
NTAPI
MmCanFileBeTruncated(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER NewFileSize)
{
    BOOLEAN Ret;
    PMM_SECTION_SEGMENT Segment;
    PCONTROL_AREA ControlArea;

    /*
     * Like Windows (MiCanFileBeTruncatedInternal), an image section only
     * blocks the truncation while sections or views of it exist: otherwise
     * its cached pages are purged and it goes away.
     */
    if (SectionObjectPointer->ImageSectionObject != NULL &&
        !MmFlushImageSection(SectionObjectPointer, MmFlushForWrite))
    {
        DPRINT1("File can't be truncated because its image section is in use\n");
        return FALSE;
    }

    Segment = MiGrabDataSection(SectionObjectPointer);
    if (!Segment)
    {
        ControlArea = SectionObjectPointer->DataSectionObject;
        if (ControlArea && MiIsArm3DataSectionObject(ControlArea))
        {
            if (NewFileSize == NULL)
                return FALSE;

            return NewFileSize->QuadPart >= (LONGLONG)ControlArea->Segment->SizeOfSegment;
        }

        /* There is no data section. It's fine to do anything. */
        return TRUE;
    }

    MmLockSectionSegment(Segment);
    if (Segment->UserMapCount != 0)
    {
        Ret = FALSE;
    }
    else if ((Segment->SectionCount == 0) ||
        ((Segment->SectionCount == 1) && (SectionObjectPointer->SharedCacheMap != NULL)))
    {
        /* If the cache is the only one holding a reference to the segment, then it's fine to resize */
        Ret = TRUE;
    }
    else if (NewFileSize != NULL)
    {
        /* We can't shrink, but we can extend */
        Ret = NewFileSize->QuadPart >= Segment->RawLength.QuadPart;
#if DBG
        if (!Ret)
        {
            DPRINT1("Cannot truncate data: New Size %I64d, Segment Size %I64d\n", NewFileSize->QuadPart, Segment->RawLength.QuadPart);
        }
#endif
    }
    else
    {
        DPRINT1("ERROR: File can't be truncated because it has references held to its data section\n");
        Ret = FALSE;
    }

    MmUnlockSectionSegment(Segment);
    MmDereferenceSegment(Segment);

    DPRINT("FIXME: didn't check for outstanding write probes\n");

    return Ret;
}

static
BOOLEAN
MiDataSegmentHasPageEntries(
    _In_ PMM_SECTION_SEGMENT Segment)
{
    PCACHE_SECTION_PAGE_TABLE PageTable;

    for (PageTable = RtlEnumerateGenericTable(&Segment->PageTable, TRUE);
         PageTable != NULL;
         PageTable = RtlEnumerateGenericTable(&Segment->PageTable, FALSE))
    {
        ULONG i;

        for (i = 0; i < _countof(PageTable->PageEntries); i++)
        {
            if (PageTable->PageEntries[i] != 0)
                return TRUE;
        }
    }

    return FALSE;
}

static
BOOLEAN
MiPurgeDataSegmentForClose(
    _In_ PMM_SECTION_SEGMENT Segment)
{
    PCACHE_SECTION_PAGE_TABLE PageTable;

    MmLockSectionSegment(Segment);

    for (PageTable = RtlEnumerateGenericTable(&Segment->PageTable, TRUE);
         PageTable != NULL;
         PageTable = RtlEnumerateGenericTable(&Segment->PageTable, FALSE))
    {
        ULONG i;

        for (i = 0; i < _countof(PageTable->PageEntries); i++)
        {
            ULONG_PTR Entry = PageTable->PageEntries[i];
            LARGE_INTEGER Offset;

            if (Entry == 0)
                continue;

            if (IS_SWAP_FROM_SSE(Entry) || IS_WRITE_SSE(Entry))
            {
                MmUnlockSectionSegment(Segment);
                return FALSE;
            }

            if (SHARE_COUNT_FROM_SSE(Entry) > 0)
            {
                PMM_RMAP_ENTRY Rmap;
                BOOLEAN HasUserRmap;
                KIRQL OldIrql;

                if (SHARE_COUNT_FROM_SSE(Entry) != 1)
                {
                    MmUnlockSectionSegment(Segment);
                    return FALSE;
                }

                OldIrql = MiAcquirePfnLock();
                Rmap = MmGetRmapListHeadPage(PFN_FROM_SSE(Entry));
                while ((Rmap != NULL) && RMAP_IS_SEGMENT(Rmap->Address))
                    Rmap = Rmap->Next;
                HasUserRmap = (Rmap != NULL);
                MiReleasePfnLock(OldIrql);

                if (HasUserRmap)
                {
                    MmUnlockSectionSegment(Segment);
                    return FALSE;
                }
            }

            Offset.QuadPart = PageTable->FileOffset.QuadPart + (i << PAGE_SHIFT);
            MmSetPageEntrySectionSegment(Segment, &Offset, 0);
            MmReleasePageMemoryConsumer(MC_USER, PFN_FROM_SSE(Entry));
        }
    }

    MmUnlockSectionSegment(Segment);
    return TRUE;
}

static
BOOLEAN
MiPurgeImageSegment(PMM_SECTION_SEGMENT Segment)
{
    PCACHE_SECTION_PAGE_TABLE PageTable;

    MmLockSectionSegment(Segment);

    /* Loop over all entries */
    for (PageTable = RtlEnumerateGenericTable(&Segment->PageTable, TRUE);
         PageTable != NULL;
         PageTable = RtlEnumerateGenericTable(&Segment->PageTable, FALSE))
    {
        for (ULONG i = 0; i < _countof(PageTable->PageEntries); i++)
        {
            ULONG_PTR Entry = PageTable->PageEntries[i];
            LARGE_INTEGER Offset;
            SWAPENTRY SwapEntry;

            if (!Entry)
                continue;

            if (IS_SWAP_FROM_SSE(Entry) || (SHARE_COUNT_FROM_SSE(Entry) > 0))
            {
                /* I/O ongoing or swap entry. Someone mapped this file as we were not looking */
                MmUnlockSectionSegment(Segment);
                return FALSE;
            }

            /* Regular entry */
            ASSERT(!IS_WRITE_SSE(Entry));

            /* A page of a shared section keeps its place in the paging file
             * after it was read back */
            SwapEntry = MmGetSavedSwapEntryPage(PFN_FROM_SSE(Entry));
            if (SwapEntry != 0)
            {
                ASSERT(FlagOn(Segment->Image.Characteristics, IMAGE_SCN_MEM_SHARED));
                MmSetSavedSwapEntryPage(PFN_FROM_SSE(Entry), 0);
                MmFreeSwapPage(SwapEntry);
            }

            /* Properly remove using the used API */
            Offset.QuadPart = PageTable->FileOffset.QuadPart + (i << PAGE_SHIFT);
            MmSetPageEntrySectionSegment(Segment, &Offset, 0);
            MmReleasePageMemoryConsumer(MC_USER, PFN_FROM_SSE(Entry));
        }
    }

    MmUnlockSectionSegment(Segment);

    return TRUE;
}

/*
 * @implemented
 */
/*
 * Like Windows (MmFlushImageSection with MmFlushForDelete), a file cannot be
 * deleted while a section object other than the cache manager's own, or a
 * user view, exists on its data: the pages of such a mapping could be written
 * back after the file system has given the file's clusters to another file.
 */
static
BOOLEAN
MiDataSectionInUse(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer)
{
    PMM_SECTION_SEGMENT Segment;
    PCONTROL_AREA ControlArea;
    BOOLEAN InUse;
    KIRQL OldIrql;

    Segment = MiGrabDataSection(SectionObjectPointer);
    if (!Segment)
    {
        OldIrql = MiAcquirePfnLock();
        ControlArea = SectionObjectPointer->DataSectionObject;
        InUse = ControlArea != NULL && MiIsArm3DataSectionObject(ControlArea) &&
                (ControlArea->NumberOfUserReferences != 0 || ControlArea->u.Flags.BeingCreated);
        MiReleasePfnLock(OldIrql);
        return InUse;
    }

    MmLockSectionSegment(Segment);
    InUse = Segment->UserMapCount != 0 ||
            !(Segment->SectionCount == 0 ||
              (Segment->SectionCount == 1 && SectionObjectPointer->SharedCacheMap != NULL));
    MmUnlockSectionSegment(Segment);
    MmDereferenceSegment(Segment);
    return InUse;
}

BOOLEAN NTAPI
MmFlushImageSection (IN PSECTION_OBJECT_POINTERS SectionObjectPointer,
                     IN MMFLUSH_TYPE FlushType)
{
    switch(FlushType)
    {
        case MmFlushForDelete:
        {
            if (MiDataSectionInUse(SectionObjectPointer))
            {
                DPRINT("Denying. The data section is in use\n");
                return FALSE;
            }
        }
        /* Fall-through */
        case MmFlushForWrite:
        {
            KIRQL OldIrql = MiAcquirePfnLock();
            PMM_IMAGE_SECTION_OBJECT ImageSectionObject = SectionObjectPointer->ImageSectionObject;

            DPRINT("Deleting or modifying %p\n", SectionObjectPointer);

            /* Wait for concurrent deletion of image to be done */
            ImageSectionObject = SectionObjectPointer->ImageSectionObject;
            while (ImageSectionObject && (ImageSectionObject->SegFlags & MM_SEGMENT_INDELETE))
            {
                MiReleasePfnLock(OldIrql);
                KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);
                OldIrql = MiAcquirePfnLock();
                ImageSectionObject = SectionObjectPointer->ImageSectionObject;
            }

            if (!ImageSectionObject)
            {
                DPRINT("No image section object. Accepting\n");
                /* Nothing to do */
                MiReleasePfnLock(OldIrql);
                return TRUE;
            }

            /*
             * Do we have open sections or mappings on it ? This includes an image that is
             * just being created. Do not wait for that one: the creation holds the lock of
             * the file, so this is the thread that creates it. Reading the headers made the
             * file system verify the volume, which flushes all of its files.
             */
            if ((ImageSectionObject->SectionCount) || (ImageSectionObject->MapCount))
            {
                /* We do. No way to delete it */
                MiReleasePfnLock(OldIrql);
                DPRINT("Denying. There are mappings open\n");
                return FALSE;
            }

            /* There are no sections open on it, but we must still have pages around. Discard everything */
            ImageSectionObject->SegFlags |= MM_IMAGE_SECTION_FLUSH_DELETE;
            InterlockedIncrement64(&ImageSectionObject->RefCount);
            MiReleasePfnLock(OldIrql);

            DPRINT("Purging\n");

            for (ULONG i = 0; i < ImageSectionObject->NrSegments; i++)
            {
                if (!MiPurgeImageSegment(&ImageSectionObject->Segments[i]))
                    break;
            }

            /* Grab lock again */
            OldIrql = MiAcquirePfnLock();

            if (!(ImageSectionObject->SegFlags & MM_IMAGE_SECTION_FLUSH_DELETE))
            {
                /*
                 * Someone actually created a section while we were not looking.
                 * Drop our ref and deny.
                 * MmDereferenceSegmentWithLock releases Pfn lock
                 */
                MmDereferenceSegmentWithLock(&ImageSectionObject->Segments[0], OldIrql);
                return FALSE;
            }

            /* We should be the last one holding a ref here. */
            ASSERT(ImageSectionObject->RefCount == 1);
            ASSERT(ImageSectionObject->SectionCount == 0);

            /* Dereference the first segment, this will free everything & release the lock */
            MmDereferenceSegmentWithLock(&ImageSectionObject->Segments[0], OldIrql);
            return TRUE;
        }
    }
    return FALSE;
}

/*
 * @implemented
 *
 * MmForceSectionClosed — file-system tear-down helper.
 *
 * Called by file-system drivers (NTFS, FastFAT, ...) during FCB destruction
 * to release any cached or memory-mapped sections backed by the file before
 * the FCB pool memory goes away.  ReactOS shipped this as an UNIMPLEMENTED
 * stub at ARM3/section.c:2679 for years; that returned FALSE on every call,
 * which is why every NTFS FCB with a live data section ends up being LEAKED
 * via the "leaking FCB" path in drivers/filesystems/ntfs/fcb.c — see the
 * kmtest in modules/rostests/kmtests/ntos_mm/MmForceSectionClosed.c and
 * Kreijstal/reactos#14 for the chain of consequences.
 *
 * Contract (matching the Windows IFS docs):
 *   - SectionObjectPointer == NULL or every slot already NULL → trivially TRUE.
 *   - Image section present → delegate to MmFlushImageSection(... ForDelete),
 *     which already implements the "no mappings → purge, mappings → fail"
 *     logic for the legacy image-section path.  If it refuses and the caller
 *     authorised deferral we still return TRUE.
 *   - Data section present → grab the segment to bump the legacy refcount,
 *     peek at it under the PFN lock, and either drop our temporary
 *     reference and report failure (DelayClose=FALSE, other users still
 *     hold the segment) or drop the reference and return TRUE so the caller
 *     can complete FCB tear-down while MM finishes the close lazily on the
 *     last unmap (DelayClose=TRUE, or refcount went to zero on our deref).
 *
 * The function intentionally never zeroes RefCount under another thread:
 * we only undo the grab we took ourselves.  The actual segment teardown is
 * driven by the existing MmDereferenceSegmentWithLock cleanup path that
 * fires when the last real reference goes away — which clears
 * SectionObjectPointer->DataSectionObject from the segment side.
 *
 * Lives in this file (rather than ARM3/section.c) because it needs the
 * static MiGrabDataSection helper that's local to this translation unit.
 */
BOOLEAN
NTAPI
MmForceSectionClosed(IN PSECTION_OBJECT_POINTERS SectionObjectPointer,
                     IN BOOLEAN DelayClose)
{
    PMM_SECTION_SEGMENT Segment;
    BOOLEAN ImageOk = TRUE;
    BOOLEAN DataOk = TRUE;

    if (!SectionObjectPointer)
        return TRUE;

    /* Trivial case: nothing attached.  This is the EmptyPointers kmtest:
     * before the implementation existed it returned FALSE here and that
     * caused NtfsDestroyFCB to leak every FCB whose section pointers were
     * already clean.  Now it correctly says "nothing to do, you're free
     * to release the FCB pool memory". */
    if (SectionObjectPointer->ImageSectionObject == NULL &&
        SectionObjectPointer->DataSectionObject == NULL &&
        SectionObjectPointer->SharedCacheMap == NULL)
    {
        return TRUE;
    }

    /* Image section: reuse MmFlushImageSection. It either purges everything
     * (returning TRUE and clearing ImageSectionObject) or refuses with FALSE
     * when SectionCount/MapCount say there's still a live mapping. The data
     * section is dealt with below, so MmFlushForDelete's check of it is not
     * wanted here. */
    if (SectionObjectPointer->ImageSectionObject != NULL)
    {
        ImageOk = MmFlushImageSection(SectionObjectPointer, MmFlushForWrite);
        if (!ImageOk && DelayClose)
        {
            /* Caller permits deferral; the legacy section code will
             * complete the teardown when the last reference is dropped. */
            ImageOk = TRUE;
        }
    }

    /* Data section: with no open section objects, purge any unshared cached
     * pages so their segment references are dropped and normal segment cleanup
     * can clear DataSectionObject. If a section object or live mapping still
     * holds the segment, only DelayClose callers may proceed. */
    if (SectionObjectPointer->DataSectionObject != NULL)
    {
        Segment = MiGrabDataSection(SectionObjectPointer);
        if (Segment != NULL)
        {
            BOOLEAN CanPurge;

            /* Whoever still uses it does not keep the pages for good: they go
             * with the last section and view. */
            if (DelayClose)
            {
                KIRQL OldIrql = MiAcquirePfnLock();
                Segment->SegFlags |= MM_DATAFILE_SEGMENT_DELETE_ON_CLOSE;
                MiReleasePfnLock(OldIrql);
            }

            MmLockSectionSegment(Segment);
            if (Segment->SectionCount != 0 || Segment->UserMapCount != 0 || SectionObjectPointer->SharedCacheMap != NULL)
            {
                DataOk = DelayClose;
                CanPurge = FALSE;
            }
            else if (Segment->SystemMapCount > 0)
            {
                /* A system-space view (e.g. a win32k font mapping) still maps
                 * this segment. Such a view carries no per-process rmap, so the
                 * MiPurgeDataSegmentForClose rmap walk cannot see it and would
                 * free pages the view is actively reading. Refuse to purge. */
                DataOk = DelayClose;
                CanPurge = FALSE;
            }
            else if (!MiDataSegmentHasPageEntries(Segment))
            {
                DataOk = DelayClose;
                CanPurge = FALSE;
            }
            else
            {
                DataOk = TRUE;
                CanPurge = TRUE;
            }
            MmUnlockSectionSegment(Segment);

            if (CanPurge)
                DataOk = MmPurgeSegment(SectionObjectPointer, NULL, 0);

            if (!DataOk && CanPurge)
                DataOk = MiPurgeDataSegmentForClose(Segment);

            if (DataOk && CanPurge)
            {
                if (SectionObjectPointer->DataSectionObject == Segment)
                {
                    KIRQL OldIrql;

                    OldIrql = MiAcquirePfnLock();
                    if (SectionObjectPointer->DataSectionObject == Segment)
                        SectionObjectPointer->DataSectionObject = NULL;
                    MiReleasePfnLock(OldIrql);
                }
            }
            MmDereferenceSegment(Segment);
        }
    }

    return ImageOk && DataOk;
}

/*
 * @implemented
 */
NTSTATUS
NTAPI
MmMapViewInSystemSpace (IN PVOID SectionObject,
                        OUT PVOID * MappedBase,
                        IN OUT PSIZE_T ViewSize)
{
    LARGE_INTEGER SectionOffset;

    SectionOffset.QuadPart = 0;

    return MmMapViewInSystemSpaceEx(SectionObject, MappedBase, ViewSize, &SectionOffset, 0);
}

NTSTATUS
NTAPI
MmMapViewInSystemSpaceEx (
    _In_ PVOID SectionObject,
    _Outptr_result_bytebuffer_ (*ViewSize) PVOID *MappedBase,
    _Inout_ PSIZE_T ViewSize,
    _Inout_ PLARGE_INTEGER SectionOffset,
    _In_ ULONG_PTR Flags
    )
{
    PSECTION Section = SectionObject;
    PMM_SECTION_SEGMENT Segment;
    PMMSUPPORT AddressSpace;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(Flags);

    PAGED_CODE();

    if (MiIsRosSectionObject(SectionObject) == FALSE)
    {
        return MiMapViewInSystemSpace(SectionObject,
                                      &MmSession,
                                      MappedBase,
                                      ViewSize,
                                      SectionOffset);
    }

    DPRINT("MmMapViewInSystemSpaceEx() called\n");

    /* unsupported for now */
    ASSERT(Section->u.Flags.Image == 0);

    Section = SectionObject;
    Segment = (PMM_SECTION_SEGMENT)Section->Segment;

    if (*ViewSize == 0)
    {
        LONGLONG MapSizeLL;

        /* Page-align the mapping */
        SectionOffset->LowPart = PAGE_ROUND_DOWN(SectionOffset->LowPart);

        if (!NT_SUCCESS(RtlLongLongSub(Section->SizeOfSection.QuadPart, SectionOffset->QuadPart, &MapSizeLL)))
            return STATUS_INVALID_VIEW_SIZE;

        if (!NT_SUCCESS(RtlLongLongToSIZET(MapSizeLL, ViewSize)))
            return STATUS_INVALID_VIEW_SIZE;
    }
    else
    {
        LONGLONG HelperLL;

        /* Get the map end */
        if (!NT_SUCCESS(RtlLongLongAdd(SectionOffset->QuadPart, *ViewSize, &HelperLL)))
            return STATUS_INVALID_VIEW_SIZE;

        /* Round it up, if needed */
        if (HelperLL % PAGE_SIZE)
        {
            if (!NT_SUCCESS(RtlLongLongAdd(HelperLL, PAGE_SIZE - (HelperLL % PAGE_SIZE), &HelperLL)))
                return STATUS_INVALID_VIEW_SIZE;
        }

        /* Now that we have the mapping end, we can align down its start */
        SectionOffset->LowPart = PAGE_ROUND_DOWN(SectionOffset->LowPart);

        /* Get the new size */
        if (!NT_SUCCESS(RtlLongLongSub(HelperLL, SectionOffset->QuadPart, &HelperLL)))
            return STATUS_INVALID_VIEW_SIZE;

        if (!NT_SUCCESS(RtlLongLongToSIZET(HelperLL, ViewSize)))
            return STATUS_INVALID_VIEW_SIZE;
    }

    AddressSpace = MmGetKernelAddressSpace();

    MmLockAddressSpace(AddressSpace);

    MmLockSectionSegment(Segment);

    Status = MmMapViewOfSegment(AddressSpace,
                                Section->u.Flags.Image,
                                Segment,
                                MappedBase,
                                *ViewSize,
                                PAGE_READWRITE,
                                SectionOffset->QuadPart,
                                SEC_RESERVE,
                                0);

    MmUnlockSectionSegment(Segment);
    MmUnlockAddressSpace(AddressSpace);

    return Status;
}

/* This function must be called with address space lock held */
NTSTATUS
NTAPI
MiRosUnmapViewInSystemSpace(IN PVOID MappedBase)
{
    DPRINT("MmUnmapViewInSystemSpace() called\n");

    return MmUnmapViewOfSegment(MmGetKernelAddressSpace(), MappedBase);
}

/**********************************************************************
 * NAME       EXPORTED
 *  MmCreateSection@
 *
 * DESCRIPTION
 *  Creates a section object.
 *
 * ARGUMENTS
 * SectionObject (OUT)
 *  Caller supplied storage for the resulting pointer
 *  to a SECTION_OBJECT instance;
 *
 * DesiredAccess
 *  Specifies the desired access to the section can be a
 *  combination of:
 *   STANDARD_RIGHTS_REQUIRED |
 *   SECTION_QUERY   |
 *   SECTION_MAP_WRITE  |
 *   SECTION_MAP_READ  |
 *   SECTION_MAP_EXECUTE
 *
 * ObjectAttributes [OPTIONAL]
 *  Initialized attributes for the object can be used
 *  to create a named section;
 *
 * MaximumSize
 *  Maximizes the size of the memory section. Must be
 *  non-NULL for a page-file backed section.
 *  If value specified for a mapped file and the file is
 *  not large enough, file will be extended.
 *
 * SectionPageProtection
 *  Can be a combination of:
 *   PAGE_READONLY |
 *   PAGE_READWRITE |
 *   PAGE_WRITEONLY |
 *   PAGE_WRITECOPY
 *
 * AllocationAttributes
 *  Can be a combination of:
 *   SEC_IMAGE |
 *   SEC_RESERVE
 *
 * FileHandle
 *  Handle to a file to create a section mapped to a file
 *  instead of a memory backed section;
 *
 * File
 *  Unknown.
 *
 * RETURN VALUE
 *  Status.
 *
 * @implemented
 */
NTSTATUS NTAPI
MmCreateSection (OUT PVOID  * Section,
                 IN ACCESS_MASK  DesiredAccess,
                 IN POBJECT_ATTRIBUTES ObjectAttributes     OPTIONAL,
                 IN PLARGE_INTEGER  MaximumSize,
                 IN ULONG   SectionPageProtection,
                 IN ULONG   AllocationAttributes,
                 IN HANDLE   FileHandle   OPTIONAL,
                 IN PFILE_OBJECT  FileObject  OPTIONAL)
{
    NTSTATUS Status;
    ULONG Protection;
    PSECTION *SectionObject = (PSECTION *)Section;
    BOOLEAN FileLock = FALSE;
    BOOLEAN HaveFileObject = FALSE;

    // FIXME: Implement support for large pages
    if (AllocationAttributes & SEC_LARGE_PAGES)
    {
        DPRINT1("SEC_LARGE_PAGES is not supported\n");
        return STATUS_INVALID_PARAMETER_6;
    }

    /* Check if an ARM3 section is being created instead */
    if (!(AllocationAttributes & SEC_IMAGE))
    {
        if (!(FileObject) && !(FileHandle))
        {
            return MmCreateArm3Section(Section,
                                       DesiredAccess,
                                       ObjectAttributes,
                                       MaximumSize,
                                       SectionPageProtection,
                                       AllocationAttributes &~ 1,
                                       FileHandle,
                                       FileObject);
        }
    }

    /* Convert section flag to page flag */
    if (AllocationAttributes & SEC_NOCACHE) SectionPageProtection |= PAGE_NOCACHE;

    /* Check to make sure the protection is correct. Nt* does this already */
    Protection = MiMakeProtectionMask(SectionPageProtection);
    if (Protection == MM_INVALID_PROTECTION)
    {
        DPRINT1("Page protection is invalid\n");
        return STATUS_INVALID_PAGE_PROTECTION;
    }

    /* Check if this is going to be a data or image backed file section */
    if ((FileHandle) || (FileObject))
    {
        /* These cannot be mapped with large pages */
        if (AllocationAttributes & SEC_LARGE_PAGES)
        {
            DPRINT1("Large pages cannot be used with an image mapping\n");
            return STATUS_INVALID_PARAMETER_6;
        }

        /* Did the caller pass a file object ? */
        if (FileObject)
        {
            /* Reference the object directly */
            ObReferenceObject(FileObject);
            HaveFileObject = TRUE;
        }
        else
        {
            /* Reference the file handle to get the object */
            Status = ObReferenceObjectByHandle(FileHandle,
                                               MmMakeFileAccess[Protection],
                                               IoFileObjectType,
                                               ExGetPreviousMode(),
                                               (PVOID*)&FileObject,
                                               NULL);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("Failed to get a handle to the FO: %lx\n", Status);
                return Status;
            }

            /* Lock the file */
            Status = FsRtlAcquireToCreateMappedSection(FileObject, SectionPageProtection);
            if (!NT_SUCCESS(Status))
            {
                ObDereferenceObject(FileObject);
                return Status;
            }

            FileLock = TRUE;

            /* Deny access if there are writes on the file */
#if 0
            if ((AllocationAttributes & SEC_IMAGE) && (Status == STATUS_FILE_LOCKED_WITH_WRITERS))
            {
                DPRINT1("Cannot create image maps with writers open on the file!\n");
                Status = STATUS_ACCESS_DENIED;
                goto Quit;
            }
#else
            if ((AllocationAttributes & SEC_IMAGE) && (Status == STATUS_FILE_LOCKED_WITH_WRITERS))
                DPRINT1("Creating image map with writers open on the file!\n");
#endif
        }
    }
    else
    {
        /* A handle must be supplied with SEC_IMAGE, as this is the no-handle path */
        if (AllocationAttributes & SEC_IMAGE) return STATUS_INVALID_FILE_FOR_SECTION;
    }

    if (FileObject == NULL)
    {
        Status = STATUS_INVALID_FILE_FOR_SECTION;
        goto Exit;
    }

    if ((MaximumSize != NULL) && (MaximumSize->QuadPart < 0))
    {
        Status = STATUS_SECTION_TOO_BIG;
        goto Exit;
    }

    if (AllocationAttributes & SEC_IMAGE)
    {
#if (NTDDI_VERSION >= NTDDI_WIN8)
        if (HaveFileObject)
        {
            Status = STATUS_INVALID_PARAMETER_6;
            goto Exit;
        }
#endif

        Status = MmCreateImageSection(SectionObject,
                                      DesiredAccess,
                                      ObjectAttributes,
                                      MaximumSize,
                                      SectionPageProtection,
                                      AllocationAttributes,
                                      FileObject);

        /* If the file was ivalid, and we got a FileObject passed, fall back to data section */
        if (!NT_SUCCESS(Status) && HaveFileObject)
        {
            AllocationAttributes &= ~SEC_IMAGE;
        }
    }

#ifndef NEWCC
    if (!(AllocationAttributes & SEC_IMAGE))
    {
        Status =  MmCreateDataFileSection(SectionObject,
                                          DesiredAccess,
                                          ObjectAttributes,
                                          MaximumSize,
                                          SectionPageProtection,
                                          AllocationAttributes,
                                          FileObject,
                                          FileHandle != NULL);
    }
#else
    else
    {
        Status = MmCreateCacheSection(SectionObject,
                                      DesiredAccess,
                                      ObjectAttributes,
                                      MaximumSize,
                                      SectionPageProtection,
                                      AllocationAttributes,
                                      FileObject);
    }
#endif

Exit:

    if (FileLock)
        FsRtlReleaseFile(FileObject);
    if (FileObject)
        ObDereferenceObject(FileObject);

    return Status;
}

/* This function is not used. It is left for future use, when per-process
 * address space is considered. */
#if 0
BOOLEAN
NTAPI
MmArePagesResident(
    _In_opt_ PEPROCESS Process,
    _In_ PVOID Address,
    _In_ ULONG Length)
{
    PMEMORY_AREA MemoryArea;
    BOOLEAN Ret = TRUE;
    PMM_SECTION_SEGMENT Segment;
    LARGE_INTEGER SegmentOffset, RangeEnd;
    PMMSUPPORT AddressSpace = Process ? &Process->Vm : MmGetKernelAddressSpace();

    MmLockAddressSpace(AddressSpace);

    MemoryArea = MmLocateMemoryAreaByAddress(AddressSpace, Address);
    if (MemoryArea == NULL)
    {
        MmUnlockAddressSpace(AddressSpace);
        return FALSE;
    }

    /* Only supported in old Mm for now */
    ASSERT(MemoryArea->Type == MEMORY_AREA_SECTION_VIEW);
    /* For file mappings */
    ASSERT(MemoryArea->VadNode.u.VadFlags.VadType != VadImageMap);

    Segment = MemoryArea->SectionData.Segment;
    MmLockSectionSegment(Segment);

    SegmentOffset.QuadPart = PAGE_ROUND_DOWN(Address) - MA_GetStartingAddress(MemoryArea)
            + MemoryArea->SectionData.ViewOffset;
    RangeEnd.QuadPart = PAGE_ROUND_UP((ULONG_PTR)Address + Length) - MA_GetStartingAddress(MemoryArea)
            + MemoryArea->SectionData.ViewOffset;

    while (SegmentOffset.QuadPart < RangeEnd.QuadPart)
    {
        ULONG_PTR Entry = MmGetPageEntrySectionSegment(Segment, &SegmentOffset);
        if ((Entry == 0) || IS_SWAP_FROM_SSE(Entry))
        {
            Ret = FALSE;
            break;
        }
        SegmentOffset.QuadPart += PAGE_SIZE;
    }

    MmUnlockSectionSegment(Segment);

    MmUnlockAddressSpace(AddressSpace);
    return Ret;
}
#endif

/* Like CcPurgeCache but for the in-memory segment */
BOOLEAN
NTAPI
MmPurgeSegment(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER Offset,
    _In_ ULONG Length)
{
    LARGE_INTEGER PurgeStart, PurgeEnd;
    PMM_SECTION_SEGMENT Segment;

    PurgeStart.QuadPart = Offset ? Offset->QuadPart : 0LL;
    if (Length && Offset)
    {
        if (!NT_SUCCESS(RtlLongLongAdd(PurgeStart.QuadPart, Length, &PurgeEnd.QuadPart)))
            return FALSE;
    }

    Segment = MiGrabDataSection(SectionObjectPointer);
    if (!Segment)
    {
        /* Nothing to purge */
        return TRUE;
    }

    MmLockSectionSegment(Segment);

    if (!Length || !Offset)
    {
        /* To the last page there is. The table finds its elements by offset,
         * but numbers them in the order they were added. */
        PurgeEnd.QuadPart = MAXLONGLONG;
    }

    /* Find byte offset of the page to start */
    PurgeStart.QuadPart = PAGE_ROUND_DOWN_64(PurgeStart.QuadPart);

    while (PurgeStart.QuadPart < PurgeEnd.QuadPart)
    {
        ULONG_PTR Entry;
        PCACHE_SECTION_PAGE_TABLE PageTable = MiSectionPageTableGetNext(&Segment->PageTable, &PurgeStart);

        /* Skip ranges that no page table covers: there are no pages */
        if (PageTable == NULL || PageTable->FileOffset.QuadPart >= PurgeEnd.QuadPart)
            break;
        if (PageTable->FileOffset.QuadPart > PurgeStart.QuadPart)
            PurgeStart.QuadPart = PageTable->FileOffset.QuadPart;

        Entry = MmGetPageEntrySectionSegment(Segment, &PurgeStart);

        if (Entry == 0)
        {
            PurgeStart.QuadPart += PAGE_SIZE;
            continue;
        }

        if (IS_SWAP_FROM_SSE(Entry))
        {
            ASSERT(SWAPENTRY_FROM_SSE(Entry) == MM_WAIT_ENTRY);
            /* The page is currently being read. Meaning someone will need it soon. Bad luck */
            MmUnlockSectionSegment(Segment);
            MmDereferenceSegment(Segment);
            return FALSE;
        }

        if (IS_WRITE_SSE(Entry))
        {
            /* We're trying to purge an entry which is being written. Restart this loop iteration */
            MmUnlockSectionSegment(Segment);
            KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);
            MmLockSectionSegment(Segment);
            continue;
        }

        if (SHARE_COUNT_FROM_SSE(Entry) > 0)
        {
            /* This page is currently in use. Bad luck */
            MmUnlockSectionSegment(Segment);
            MmDereferenceSegment(Segment);
            return FALSE;
        }

        /* We can let this page go */
        MmSetPageEntrySectionSegment(Segment, &PurgeStart, 0);
        MmReleasePageMemoryConsumer(MC_USER, PFN_FROM_SSE(Entry));

        PurgeStart.QuadPart += PAGE_SIZE;
    }

    /* This page is currently in use. Bad luck */
    MmUnlockSectionSegment(Segment);
    MmDereferenceSegment(Segment);
    return TRUE;
}

BOOLEAN
NTAPI
MmIsDataSectionResident(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ LONGLONG Offset,
    _In_ ULONG Length)
{
    PMM_SECTION_SEGMENT Segment;
    LARGE_INTEGER RangeStart, RangeEnd;
    BOOLEAN Ret = TRUE;

    RangeStart.QuadPart = Offset;
    if (!NT_SUCCESS(RtlLongLongAdd(RangeStart.QuadPart, Length, &RangeEnd.QuadPart)))
        return FALSE;

    Segment = MiGrabDataSection(SectionObjectPointer);
    if (!Segment)
        return FALSE;

    /* Find byte offset of the page to start */
    RangeStart.QuadPart = PAGE_ROUND_DOWN_64(RangeStart.QuadPart);

    MmLockSectionSegment(Segment);

    while (RangeStart.QuadPart < RangeEnd.QuadPart)
    {
        ULONG_PTR Entry = MmGetPageEntrySectionSegment(Segment, &RangeStart);
        if ((Entry == 0) || IS_SWAP_FROM_SSE(Entry))
        {
            Ret = FALSE;
            break;
        }

        RangeStart.QuadPart += PAGE_SIZE;
    }

    MmUnlockSectionSegment(Segment);
    MmDereferenceSegment(Segment);

    return Ret;
}

NTSTATUS
NTAPI
MmMakeDataSectionResident(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ LONGLONG Offset,
    _In_ ULONG Length,
    _In_ PLARGE_INTEGER ValidDataLength)
{
    PMM_SECTION_SEGMENT Segment = MiGrabDataSection(SectionObjectPointer);

    /* There must be a segment for this call */
    ASSERT(Segment);

    NTSTATUS Status = MmMakeSegmentResident(Segment, Offset, Length, ValidDataLength, FALSE, FALSE);

    MmDereferenceSegment(Segment);

    return Status;
}

NTSTATUS
NTAPI
MmMakeSegmentDirty(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ LONGLONG Offset,
    _In_ ULONG Length)
{
    PMM_SECTION_SEGMENT Segment;
    LARGE_INTEGER RangeStart, RangeEnd;
    NTSTATUS Status;

    RangeStart.QuadPart = Offset;
    Status = RtlLongLongAdd(RangeStart.QuadPart, Length, &RangeEnd.QuadPart);
    if (!NT_SUCCESS(Status))
        return Status;

    Segment = MiGrabDataSection(SectionObjectPointer);
    if (!Segment)
        return STATUS_NOT_MAPPED_VIEW;

    /* Find byte offset of the page to start */
    RangeStart.QuadPart = PAGE_ROUND_DOWN_64(RangeStart.QuadPart);

    MmLockSectionSegment(Segment);

    while (RangeStart.QuadPart < RangeEnd.QuadPart)
    {
        ULONG_PTR Entry = MmGetPageEntrySectionSegment(Segment, &RangeStart);

        /* Let any pending read proceed */
        while (MM_IS_WAIT_PTE(Entry))
        {
            MmUnlockSectionSegment(Segment);
            KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);
            MmLockSectionSegment(Segment);
            Entry = MmGetPageEntrySectionSegment(Segment, &RangeStart);
        }

        /* We are called from Cc, this can't be backed by the page files */
        ASSERT(!IS_SWAP_FROM_SSE(Entry));

        /* If there is no page there, there is nothing to make dirty */
        if (Entry != 0)
        {
            /* Dirtify the entry */
            MmSetPageEntrySectionSegment(Segment, &RangeStart, DIRTY_SSE(Entry));
        }

        RangeStart.QuadPart += PAGE_SIZE;
    }

    MmUnlockSectionSegment(Segment);
    MmDereferenceSegment(Segment);

    return STATUS_SUCCESS;
}

/*
 * The volume of the file is gone and does not come back: no later write can
 * succeed. A page that stayed dirty would never leave the memory, and would
 * keep the file, the volume and its device with it.
 */
static
BOOLEAN
MiIsWriteLost(
    _In_ NTSTATUS Status)
{
    switch (Status)
    {
        case STATUS_FILE_INVALID:
        case STATUS_VOLUME_DISMOUNTED:
        case STATUS_DEVICE_REMOVED:
        case STATUS_DEVICE_DOES_NOT_EXIST:
        case STATUS_NO_SUCH_DEVICE:
            return TRUE;
        default:
            return FALSE;
    }
}

/*
 * Flush a run of up to MM_FLUSH_BATCH_PAGES consecutive dirty pages from a
 * data section in a single multi-page write IRP. Returns the number of pages
 * actually included in the run via *PagesFlushed and the IRP status via
 * *RunStatus. Walks forward from *Offset, advancing it past the run.
 *
 * The segment lock must be held on entry; this routine drops it across the
 * IRP and reacquires it before returning, like MmCheckDirtySegment does for
 * a single page.
 */
#define MM_FLUSH_BATCH_PAGES 16

_Requires_exclusive_lock_held_(Segment->Lock)
static
VOID
MiFlushDirtySegmentRun(
    PMM_SECTION_SEGMENT Segment,
    PLARGE_INTEGER Offset,
    PLARGE_INTEGER FlushEnd,
    PULONG PagesFlushed,
    PNTSTATUS RunStatus)
{
    LARGE_INTEGER RunStart = *Offset;
    LARGE_INTEGER Cursor = *Offset;
    PFN_NUMBER Pages[MM_FLUSH_BATCH_PAGES];
    BOOLEAN Held[MM_FLUSH_BATCH_PAGES];
    ULONG Count = 0;
    ULONG i;
    KIRQL PfnIrql;
    NTSTATUS Status = STATUS_SUCCESS;
    /* MDL header followed by inline PFN array. The struct ensures both
     * members get their natural alignment (PVOID-aligned MDL header,
     * PFN_NUMBER-aligned PFN slots), which is required on architectures
     * with strict alignment such as aarch64. MmGetMdlPfnArray locates
     * the PFN slots as (Mdl + 1), so the layout must be contiguous —
     * sizeof(MDL) is a multiple of sizeof(PFN_NUMBER) on every supported
     * target, so the compiler inserts no padding between the two. */
    struct
    {
        MDL Mdl;
        PFN_NUMBER Pfns[MM_FLUSH_BATCH_PAGES];
    } MdlStorage;
    PMDL Mdl = &MdlStorage.Mdl;
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER FileOffset;

    *PagesFlushed = 0;
    *RunStatus = STATUS_SUCCESS;

    ASSERT(Segment->Locked);

    /* Build the run: pin PFNs, mark each page write-in-progress, clear dirty. */
    while (Cursor.QuadPart < FlushEnd->QuadPart && Count < MM_FLUSH_BATCH_PAGES)
    {
        ULONG_PTR Entry = MmGetPageEntrySectionSegment(Segment, &Cursor);
        PFN_NUMBER Page;
        PMMPFN Pfn1;

        if (Entry == 0 || !IS_DIRTY_SSE(Entry))
            break;

        Page = PFN_FROM_SSE(Entry);

        /* Pin the page so it stays ActiveAndValid across the lock-drop. */
        PfnIrql = MiAcquirePfnLock();
        Pfn1 = MiGetPfnEntry(Page);
        if (Pfn1->u3.e2.ReferenceCount == 0)
        {
            /* Already freed; treat as clean and stop the run here. */
            MiReleasePfnLock(PfnIrql);
            Entry = MAKE_SSE(PAGE_FROM_SSE(Entry), SHARE_COUNT_FROM_SSE(Entry));
            MmSetPageEntrySectionSegment(Segment, &Cursor, Entry);
            break;
        }
        MmReferencePage(Page);

        /* Somebody else holds it, maybe a device that writes to it later than
         * we do. Nothing tells us when that is done (MmUnlockPages can't get at
         * the segment), so what we write now may not be the last of it. A lock
         * taken from now on needs a mapping, whose dirty bit remains. */
        Held[Count] = (MmGetReferenceCountPage(Page) > 2);
        MiReleasePfnLock(PfnIrql);

        /* Mark write-in-progress, bump share count, clear dirty. */
        Entry = MAKE_SSE(PAGE_FROM_SSE(Entry), SHARE_COUNT_FROM_SSE(Entry) + 1);
        Entry = WRITE_SSE(Entry);
        MmSetPageEntrySectionSegment(Segment, &Cursor, Entry);

        Pages[Count++] = Page;
        Cursor.QuadPart += PAGE_SIZE;
    }

    if (Count == 0)
    {
        *Offset = Cursor;
        return;
    }

    /* Drop the segment lock for the I/O. */
    MmUnlockSectionSegment(Segment);

    /* Build a single multi-page MDL covering the entire run. */
    RtlZeroMemory(&MdlStorage, sizeof(MdlStorage));
    MmInitializeMdl(Mdl, NULL, Count * PAGE_SIZE);
    MmBuildMdlFromPages(Mdl, Pages);
    Mdl->MdlFlags |= MDL_PAGES_LOCKED;

    FileOffset.QuadPart = Segment->Image.FileOffset + RunStart.QuadPart;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Status = IoSynchronousPageWrite(Segment->FileObject, Mdl, &FileOffset, &Event, &IoStatus);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }
    if (Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA)
        MmUnmapLockedPages(Mdl->MappedSystemVa, Mdl);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MiFlushDirtySegmentRun: IoPageWrite status %lx at off %I64d count %u for %wZ\n",
                Status, FileOffset.QuadPart, Count, &Segment->FileObject->FileName);
    }

    MmLockSectionSegment(Segment);

    /* Resolve per-page state: drop share count, propagate dirty-again or success. */
    for (i = 0; i < Count; i++)
    {
        LARGE_INTEGER PageOff;
        ULONG_PTR Entry;
        BOOLEAN DirtyAgain;

        PageOff.QuadPart = RunStart.QuadPart + (LONGLONG)i * PAGE_SIZE;
        Entry = MmGetPageEntrySectionSegment(Segment, &PageOff);
        ASSERT(PFN_FROM_SSE(Entry) == Pages[i]);

        if ((!NT_SUCCESS(Status) && !MiIsWriteLost(Status)) || Held[i])
            DirtyAgain = TRUE;
        else
            DirtyAgain = IS_DIRTY_SSE(Entry);

        Entry = MAKE_SSE(Pages[i] << PAGE_SHIFT, SHARE_COUNT_FROM_SSE(Entry) - 1);
        if (DirtyAgain)
            Entry = DIRTY_SSE(Entry);
        MmSetPageEntrySectionSegment(Segment, &PageOff, Entry);

        PfnIrql = MiAcquirePfnLock();
        MmDereferencePage(Pages[i]);
        MiReleasePfnLock(PfnIrql);
    }

    *PagesFlushed = NT_SUCCESS(Status) ? Count : 0;
    *RunStatus = Status;
    *Offset = Cursor;
}

NTSTATUS
NTAPI
MmFlushSegment(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER Offset,
    _In_ ULONG Length,
    _Out_opt_ PIO_STATUS_BLOCK Iosb)
{
    LARGE_INTEGER FlushStart, FlushEnd;
    NTSTATUS Status = STATUS_SUCCESS;

    if (Offset)
    {
        FlushStart = *Offset;
        Status = RtlLongLongAdd(FlushStart.QuadPart, Length, &FlushEnd.QuadPart);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    if (Iosb)
        Iosb->Information = 0;

    PMM_SECTION_SEGMENT Segment = MiGrabDataSection(SectionObjectPointer);
    if (!Segment)
    {
        /* Nothing to flush */
        goto Quit;
    }

    ASSERT(*Segment->Flags & MM_DATAFILE_SEGMENT);

    MmLockSectionSegment(Segment);

    if (!Offset)
    {
        /* To the last page there is. The table finds its elements by offset,
         * but numbers them in the order they were added. */
        FlushStart.QuadPart = 0;
        FlushEnd.QuadPart = MAXLONGLONG;
    }

    /* Find byte offset of the page to start */
    FlushStart.QuadPart = PAGE_ROUND_DOWN_64(FlushStart.QuadPart);

    while (FlushStart.QuadPart < FlushEnd.QuadPart)
    {
        PCACHE_SECTION_PAGE_TABLE PageTable;
        ULONG Index;

        /* Skip clean / non-existent pages without I/O. Ranges no page table
         * covers have no pages; within a page table, scan its entries. A
         * flush of a large, mostly clean stream (a volume stream) then costs
         * what is in memory, not a table lookup for every page. */
        PageTable = MiSectionPageTableGetNext(&Segment->PageTable, &FlushStart);
        if (PageTable == NULL || PageTable->FileOffset.QuadPart >= FlushEnd.QuadPart)
            break;
        if (PageTable->FileOffset.QuadPart > FlushStart.QuadPart)
            FlushStart.QuadPart = PageTable->FileOffset.QuadPart;
        for (Index = (ULONG)((FlushStart.QuadPart - PageTable->FileOffset.QuadPart) / PAGE_SIZE);
             Index < ENTRIES_PER_ELEMENT && FlushStart.QuadPart < FlushEnd.QuadPart;
             Index++, FlushStart.QuadPart += PAGE_SIZE)
        {
            if (IS_DIRTY_SSE(PageTable->PageEntries[Index]))
                break;
        }
        if (Index == ENTRIES_PER_ELEMENT || FlushStart.QuadPart >= FlushEnd.QuadPart)
            continue;

        /* Found the start of a dirty run. Flush it as one multi-page IRP. */
        {
            ULONG PagesFlushed = 0;
            NTSTATUS RunStatus = STATUS_SUCCESS;

            MiFlushDirtySegmentRun(Segment, &FlushStart, &FlushEnd,
                                   &PagesFlushed, &RunStatus);

            if (!NT_SUCCESS(RunStatus))
            {
                Status = RunStatus;
                if (!MiIsWriteLost(RunStatus))
                    break;

                /* Nothing of the rest gets written either: give it up as well */
                continue;
            }

            if (Iosb)
                Iosb->Information += (ULONG_PTR)PagesFlushed * PAGE_SIZE;

            /* If the run helper made no progress (e.g. first page had refcount 0
             * and was treated as clean without advancing past it), force a step
             * to avoid an infinite loop. */
            if (PagesFlushed == 0)
                FlushStart.QuadPart += PAGE_SIZE;
        }
    }

    MmUnlockSectionSegment(Segment);
    MmDereferenceSegment(Segment);

Quit:
    if (Iosb)
        Iosb->Status = Status;

    return Status;
}

/*
 * Take over into the segment what the process wrote to its pages through the
 * view at ViewBase. Until then only the page tables know about it.
 */
static
VOID
MiCollectDirtyPagesOfView(
    _In_ PEPROCESS Process,
    _In_ PMM_SECTION_SEGMENT Segment,
    _In_ ULONG_PTR ViewBase,
    _In_ LONGLONG ViewOffset,
    _In_ LONGLONG Start,
    _In_ LONGLONG End)
{
    LARGE_INTEGER Offset;
    BOOLEAN AnyDirty = FALSE;

    MmLockSectionSegment(Segment);

    Offset.QuadPart = Start;
    while (Offset.QuadPart < End)
    {
        PCACHE_SECTION_PAGE_TABLE PageTable;
        ULONG Index;

        /* What is not in memory was not written to */
        PageTable = MiSectionPageTableGetNext(&Segment->PageTable, &Offset);
        if (PageTable == NULL || PageTable->FileOffset.QuadPart >= End)
            break;
        if (PageTable->FileOffset.QuadPart > Offset.QuadPart)
            Offset.QuadPart = PageTable->FileOffset.QuadPart;

        for (Index = (ULONG)((Offset.QuadPart - PageTable->FileOffset.QuadPart) / PAGE_SIZE);
             Index < ENTRIES_PER_ELEMENT && Offset.QuadPart < End;
             Index++, Offset.QuadPart += PAGE_SIZE)
        {
            ULONG_PTR Entry = PageTable->PageEntries[Index];
            PVOID Address = (PVOID)(ViewBase + (ULONG_PTR)(Offset.QuadPart - ViewOffset));

            if (Entry == 0 || IS_SWAP_FROM_SSE(Entry) || SHARE_COUNT_FROM_SSE(Entry) == 0)
                continue;

            if (MmTestAndCleanPage(Process, Address, PFN_FROM_SSE(Entry)))
            {
                MmSetPageEntrySectionSegment(Segment, &Offset, DIRTY_SSE(Entry));
                AnyDirty = TRUE;
            }
        }
    }

    /* Before anyone can write the pages: a processor that still has the old
     * translation would change them without a trace */
    if (AnyDirty)
        MiFlushProcessTb(Process);

    MmUnlockSectionSegment(Segment);
}

/*
 * Write what was changed through a view of a file to the file. The data is
 * then where a write to the file would have put it; making it durable takes
 * a flush of the file, as on Windows.
 */
NTSTATUS
NTAPI
MmFlushVirtualMemory(
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _Inout_ PSIZE_T RegionSize,
    _Out_ PIO_STATUS_BLOCK IoStatusBlock)
{
    ULONG_PTR Address = (ULONG_PTR)PAGE_ALIGN(*BaseAddress);
    ULONG_PTR LastByte, ViewBase, ViewEnd;
    PMM_SECTION_SEGMENT Segment;
    PMEMORY_AREA MemoryArea;
    LARGE_INTEGER Offset;
    LONGLONG ViewOffset, End;
    IO_STATUS_BLOCK Iosb;
    KAPC_STATE ApcState;
    BOOLEAN Attached = FALSE;
    NTSTATUS Status;

    PAGED_CODE();

    IoStatusBlock->Status = STATUS_SUCCESS;
    IoStatusBlock->Information = 0;

    if (Process != PsGetCurrentProcess())
    {
        KeStackAttachProcess(&Process->Pcb, &ApcState);
        Attached = TRUE;
    }

    MmLockAddressSpace(&Process->Vm);

    Segment = NULL;
    MemoryArea = Process->VmDeleted ? NULL : MmLocateMemoryAreaByAddress(&Process->Vm, (PVOID)Address);
    if (Process->VmDeleted)
    {
        Status = STATUS_PROCESS_IS_TERMINATING;
    }
    else if (MemoryArea == NULL)
    {
        /* Memory that is none of ours is no view of a file */
        Status = MiLocateAddress((PVOID)Address) ? STATUS_NOT_MAPPED_DATA : STATUS_NOT_MAPPED_VIEW;
    }
    else if (MemoryArea->Type != MEMORY_AREA_SECTION_VIEW ||
             MemoryArea->VadNode.u.VadFlags.VadType == VadImageMap ||
             !FlagOn(*MemoryArea->SectionData.Segment->Flags, MM_DATAFILE_SEGMENT))
    {
        /* Private memory, an image, or a section without a file */
        Status = STATUS_NOT_MAPPED_DATA;
    }
    else
    {
        ViewBase = MA_GetStartingAddress(MemoryArea);
        ViewEnd = MA_GetEndingAddress(MemoryArea);

        /* No size means the rest of the view */
        if (*RegionSize == 0)
            LastByte = ViewEnd - 1;
        else
            LastByte = (ULONG_PTR)*BaseAddress + *RegionSize - 1;

        if (LastByte < Address || LastByte >= ViewEnd)
        {
            Status = STATUS_INVALID_PARAMETER;
        }
        else
        {
            Segment = MemoryArea->SectionData.Segment;
            InterlockedIncrement64(Segment->ReferenceCount);

            ViewOffset = MemoryArea->SectionData.ViewOffset;
            Offset.QuadPart = ViewOffset + (Address - ViewBase);
            End = ViewOffset + (PAGE_ROUND_DOWN(LastByte) - ViewBase) + PAGE_SIZE;

            MiCollectDirtyPagesOfView(Process, Segment, ViewBase, ViewOffset, Offset.QuadPart, End);
            Status = STATUS_SUCCESS;
        }
    }

    MmUnlockAddressSpace(&Process->Vm);

    if (Attached)
        KeUnstackDetachProcess(&ApcState);

    if (!NT_SUCCESS(Status))
        return Status;

    *BaseAddress = (PVOID)Address;
    *RegionSize = (SIZE_T)(End - Offset.QuadPart);

    Status = FsRtlAcquireFileForCcFlushEx(Segment->FileObject);
    if (NT_SUCCESS(Status))
    {
        while (Offset.QuadPart < End && NT_SUCCESS(Status))
        {
            ULONG Chunk = (ULONG)min(End - Offset.QuadPart, (LONGLONG)PAGE_ROUND_DOWN(MAXULONG));

            Status = MmFlushSegment(Segment->FileObject->SectionObjectPointer, &Offset, Chunk, &Iosb);
            if (NT_SUCCESS(Status))
                IoStatusBlock->Information += Iosb.Information;
            Offset.QuadPart += Chunk;
        }
        FsRtlReleaseFileForCcFlush(Segment->FileObject);
    }

    IoStatusBlock->Status = Status;
    MmDereferenceSegment(Segment);
    return Status;
}

_Requires_exclusive_lock_held_(Segment->Lock)
BOOLEAN
NTAPI
MmCheckDirtySegment(
    PMM_SECTION_SEGMENT Segment,
    PLARGE_INTEGER Offset,
    BOOLEAN ForceDirty,
    BOOLEAN PageOut,
    PIO_STATUS_BLOCK Iosb OPTIONAL)
{
    ULONG_PTR Entry;
    NTSTATUS Status;
    PFN_NUMBER Page;

    if (Iosb)
    {
        Iosb->Status = STATUS_SUCCESS;
        Iosb->Information = 0;
    }

    ASSERT(Segment->Locked);

    ASSERT((Offset->QuadPart % PAGE_SIZE) == 0);

    DPRINT("Checking segment for file %wZ at offset 0x%I64X.\n", &Segment->FileObject->FileName, Offset->QuadPart);

    Entry = MmGetPageEntrySectionSegment(Segment, Offset);
    if (Entry == 0)
        return FALSE;

    Page = PFN_FROM_SSE(Entry);
    if ((IS_DIRTY_SSE(Entry)) || ForceDirty)
    {
        BOOLEAN DirtyAgain;

        /*
         * We got a dirty entry. This path is for the shared data,
         * be-it regular file maps or shared sections of DLLs
         */
        ASSERT(FlagOn(*Segment->Flags, MM_DATAFILE_SEGMENT) ||
               FlagOn(Segment->Image.Characteristics, IMAGE_SCN_MEM_SHARED));

        /* Insert the cleaned entry back. Mark it as write in progress, and clear the dirty bit. */
        Entry = MAKE_SSE(PAGE_FROM_SSE(Entry), SHARE_COUNT_FROM_SSE(Entry) + 1);
        Entry = WRITE_SSE(Entry);
        MmSetPageEntrySectionSegment(Segment, Offset, Entry);

        /*
         * Pin the page so it stays ActiveAndValid while we write it.
         * After unlocking the segment, the page's PFN refcount can be
         * dropped to 0 by concurrent unmaps, moving it to the free list.
         * MmProbeAndLockPages in the storage driver would then find
         * PageLocation != ActiveAndValid and assert.
         *
         * If the refcount is already 0 the page was freed — skip the write.
         */
        {
            KIRQL PfnIrql = MiAcquirePfnLock();
            PMMPFN Pfn1 = MiGetPfnEntry(Page);
            if (Pfn1->u3.e2.ReferenceCount == 0)
            {
                MiReleasePfnLock(PfnIrql);
                /* Page already freed, treat as clean */
                Entry = MAKE_SSE(PAGE_FROM_SSE(Entry), SHARE_COUNT_FROM_SSE(Entry) - 1);
                MmSetPageEntrySectionSegment(Segment, Offset, Entry);
                return FALSE;
            }
            MmReferencePage(Page);
            MiReleasePfnLock(PfnIrql);
        }

        MmUnlockSectionSegment(Segment);

        if (FlagOn(*Segment->Flags, MM_DATAFILE_SEGMENT))
        {
            PERESOURCE ResourceToRelease = NULL;
            KIRQL OldIrql;

            /* We have to write it back to the file. Tell the FS driver who we are */
            if (PageOut)
            {
                LARGE_INTEGER EndOffset = *Offset;

                ASSERT(IoGetTopLevelIrp() == NULL);

                /* We need to disable all APCs */
                KeRaiseIrql(APC_LEVEL, &OldIrql);

                EndOffset.QuadPart += PAGE_SIZE;
                Status = FsRtlAcquireFileForModWriteEx(Segment->FileObject,
                                                       &EndOffset,
                                                       &ResourceToRelease);
                if (NT_SUCCESS(Status))
                {
                    IoSetTopLevelIrp((PIRP)FSRTL_MOD_WRITE_TOP_LEVEL_IRP);
                }
                else
                {
                    /* Make sure we will not try to release anything */
                    ResourceToRelease = NULL;
                }
            }
            else
            {
                /* We don't have to lock. Say this is success */
                Status = STATUS_SUCCESS;
            }

            /* Go ahead and write the page, if previous locking succeeded */
            if (NT_SUCCESS(Status))
            {
                DPRINT("Writing page at offset %I64d for file %wZ, Pageout: %s\n",
                        Offset->QuadPart, &Segment->FileObject->FileName, PageOut ? "TRUE" : "FALSE");
                Status = MiWritePage(Segment, Offset->QuadPart, Page);
            }

            if (PageOut)
            {
                IoSetTopLevelIrp(NULL);
                if (ResourceToRelease != NULL)
                {
                    FsRtlReleaseFileForModWrite(Segment->FileObject, ResourceToRelease);
                }
                KeLowerIrql(OldIrql);
            }
        }
        else
        {
            /* This must only be called by the page-out path */
            ASSERT(PageOut);

            /* And this must be for a shared section in a DLL */
            ASSERT(FlagOn(Segment->Image.Characteristics, IMAGE_SCN_MEM_SHARED));

            SWAPENTRY SwapEntry = MmGetSavedSwapEntryPage(Page);
            if (!SwapEntry)
            {
                SwapEntry = MmAllocSwapPage();
            }

            if (SwapEntry)
            {
                Status = MmWriteToSwapPage(SwapEntry, Page);
                if (NT_SUCCESS(Status))
                {
                    MmSetSavedSwapEntryPage(Page, SwapEntry);
                }
                else
                {
                    /* The page may have had this entry before */
                    MmSetSavedSwapEntryPage(Page, 0);
                    MmFreeSwapPage(SwapEntry);
                }
            }
            else
            {
                DPRINT1("Failed to allocate a swap page!\n");
                Status = STATUS_INSUFFICIENT_RESOURCES;
            }
        }

        /* Release the PFN pin we took before the write */
        {
            KIRQL PfnIrql = MiAcquirePfnLock();
            MmDereferencePage(Page);
            MiReleasePfnLock(PfnIrql);
        }

        MmLockSectionSegment(Segment);

        /* Get the entry again */
        Entry = MmGetPageEntrySectionSegment(Segment, Offset);
        ASSERT(PFN_FROM_SSE(Entry) == Page);

        if (!NT_SUCCESS(Status))
        {
            /* Damn, this failed. Consider this page as still dirty. The file
             * system refusing the page writer its file for now is no failure:
             * the page is written on a later pass. STATUS_RETRY: it did a part
             * of the work. */
            if (Status != STATUS_CANT_WAIT && Status != STATUS_RETRY)
                DPRINT1("MiWritePage FAILED: Status 0x%08x!\n", Status);
            if (Iosb)
            {
                Iosb->Status = Status;
            }
            /* What belongs into the paging file exists nowhere else */
            DirtyAgain = !FlagOn(*Segment->Flags, MM_DATAFILE_SEGMENT) ||
                         !MiIsWriteLost(Status) || IS_DIRTY_SSE(Entry);
        }
        else
        {
            /* Check if someone dirtified this page while we were not looking */
            DirtyAgain = IS_DIRTY_SSE(Entry);
        }

        /* Drop the reference we got, deleting the write altogether. */
        Entry = MAKE_SSE(Page << PAGE_SHIFT, SHARE_COUNT_FROM_SSE(Entry) - 1);
        if (DirtyAgain)
        {
            Entry = DIRTY_SSE(Entry);
        }
        MmSetPageEntrySectionSegment(Segment, Offset, Entry);
    }

    /* Were this page hanging there just for the sake of being present ? */
    if (!IS_DIRTY_SSE(Entry) && (SHARE_COUNT_FROM_SSE(Entry) == 0) && PageOut &&
        (Segment->SystemMapCount == 0))
    {
        /*
         * SystemMapCount == 0 is required: a system-space view (e.g. a Cc VACB
         * mapping) carries no per-process rmap, and MmMakeSegmentResident installs
         * its pages at SHARE_COUNT == 0 until the view's VA is first faulted. So a
         * page can sit here clean with SHARE_COUNT == 0 while a VACB still maps it
         * through Vacb->BaseAddress. Freeing it would return the frame to the free
         * list while Cc can still read it -> page double-use. Same hazard the
         * MmForceSectionClosed purge guard guards against. Leave it resident; it is
         * reclaimed once the view is unmapped and SystemMapCount drops to 0.
         */
        ULONG_PTR NewEntry = 0;
        /* Restore the swap entry here */
        if (!FlagOn(*Segment->Flags, MM_DATAFILE_SEGMENT))
        {
            SWAPENTRY SwapEntry = MmGetSavedSwapEntryPage(Page);
            if (SwapEntry)
                NewEntry = MAKE_SWAP_SSE(SwapEntry);
        }

        /* Yes. Release it */
        MmSetPageEntrySectionSegment(Segment, Offset, NewEntry);
        MmReleasePageMemoryConsumer(MC_USER, Page);
        /* Tell the caller we released the page */
        return TRUE;
    }

    return FALSE;
}

/*
 * @implemented
 *
 * Keeps the page writer off the pages of a data section. They hold metadata a
 * file system changes through BCBs, and only the cache manager knows when a
 * change is complete.
 */
BOOLEAN
NTAPI
MmDisableModifiedWriteOfSection(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer)
{
    PMM_SECTION_SEGMENT Segment = MiGrabDataSection(SectionObjectPointer);

    if (!Segment)
        return FALSE;

    MmLockSectionSegment(Segment);
    *Segment->Flags |= MM_DATAFILE_SEGMENT_NO_MODIFIED_WRITE;
    MmUnlockSectionSegment(Segment);
    MmDereferenceSegment(Segment);

    return TRUE;
}

/*
 * Test support for kmtests: pages out one user page as the balancer does. The
 * caller runs in the System process and knows that the page is in use.
 */
NTSTATUS
NTAPI
MmTestPageOutPage(
    IN PFN_NUMBER Page)
{
    NTSTATUS Status;
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    MmReferencePage(Page);
    MiReleasePfnLock(OldIrql);

    Status = MmPageOutPhysicalAddress(Page);

    OldIrql = MiAcquirePfnLock();
    MmDereferencePage(Page);
    MiReleasePfnLock(OldIrql);

    return Status;
}

/*
 * Regression-test support for the MmPageoutSysView kmtest (ntos_mm). Pages out
 * exactly the data segment's page at Offset - the working-set-trimmer producer
 * path (MmPageOutPhysicalAddress -> WriteSegment -> MmCheckDirtySegment with
 * PageOut) - and reports whether the page survived. The kmtest sets the segment
 * up (via Cc) so this page is clean, SHARE_COUNT == 0 and mapped only by a
 * system-space view (no per-process rmap); without the SystemMapCount guard in
 * MmCheckDirtySegment the trimmer would free it out from under the view.
 *
 * Attaches to the System process because MmPageOutPhysicalAddress asserts that
 * context (it normally runs in the MiBalancerThread). Returns:
 *    1 = page still resident after page-out  (guard held - PASS)
 *    0 = page was freed by the page-out       (bug reproduced - FAIL)
 *   -1 = no segment
 *   -2 = page was not resident to begin with  (test setup invalid)
 */
LONG
NTAPI
MmTestPageOutSegmentOffset(
    IN PVOID DataSectionObject,
    IN LONGLONG Offset)
{
    PMM_SECTION_SEGMENT Segment = (PMM_SECTION_SEGMENT)DataSectionObject;
    LARGE_INTEGER Off;
    ULONG_PTR Entry;
    PFN_NUMBER Page;
    KAPC_STATE ApcState;

    if (Segment == NULL)
        return -1;

    Off.QuadPart = Offset;

    MmLockSectionSegment(Segment);
    Entry = MmGetPageEntrySectionSegment(Segment, &Off);
    MmUnlockSectionSegment(Segment);
    if (Entry == 0 || IS_SWAP_FROM_SSE(Entry) || PFN_FROM_SSE(Entry) == 0)
        return -2;
    Page = PFN_FROM_SSE(Entry);

    KeStackAttachProcess(&PsInitialSystemProcess->Pcb, &ApcState);
    MmTestPageOutPage(Page);
    KeUnstackDetachProcess(&ApcState);

    MmLockSectionSegment(Segment);
    Entry = MmGetPageEntrySectionSegment(Segment, &Off);
    MmUnlockSectionSegment(Segment);
    if (Entry != 0 && !IS_SWAP_FROM_SSE(Entry) && PFN_FROM_SSE(Entry) != 0)
        return 1;
    return 0;
}

/* This function is not used. It is left for future use, when per-process
 * address space is considered. */
#if 0
NTSTATUS
NTAPI
MmMakePagesDirty(
    _In_opt_ PEPROCESS Process,
    _In_ PVOID Address,
    _In_ ULONG Length)
{
    PMEMORY_AREA MemoryArea;
    PMM_SECTION_SEGMENT Segment;
    LARGE_INTEGER SegmentOffset, RangeEnd;
    PMMSUPPORT AddressSpace = Process ? &Process->Vm : MmGetKernelAddressSpace();

    MmLockAddressSpace(AddressSpace);

    MemoryArea = MmLocateMemoryAreaByAddress(AddressSpace, Address);
    if (MemoryArea == NULL)
    {
        DPRINT1("Unable to find memory area at address %p.\n", Address);
        MmUnlockAddressSpace(AddressSpace);
        return STATUS_NOT_MAPPED_VIEW;
    }

    /* Only supported in old Mm for now */
    ASSERT(MemoryArea->Type == MEMORY_AREA_SECTION_VIEW);
    /* For file mappings */
    ASSERT(MemoryArea->VadNode.u.VadFlags.VadType != VadImageMap);

    Segment = MemoryArea->SectionData.Segment;
    MmLockSectionSegment(Segment);

    SegmentOffset.QuadPart = PAGE_ROUND_DOWN(Address) - MA_GetStartingAddress(MemoryArea)
            + MemoryArea->SectionData.ViewOffset;
    RangeEnd.QuadPart = PAGE_ROUND_UP((ULONG_PTR)Address + Length) - MA_GetStartingAddress(MemoryArea)
            + MemoryArea->SectionData.ViewOffset;

    DPRINT("MmMakePagesResident: Segment %p, 0x%I64x -> 0x%I64x\n", Segment, SegmentOffset.QuadPart, RangeEnd.QuadPart);

    while (SegmentOffset.QuadPart < RangeEnd.QuadPart)
    {
        ULONG_PTR Entry = MmGetPageEntrySectionSegment(Segment, &SegmentOffset);

        /* Let any pending read proceed */
        while (MM_IS_WAIT_PTE(Entry))
        {
            MmUnlockSectionSegment(Segment);
            MmUnlockAddressSpace(AddressSpace);
            KeDelayExecutionThread(KernelMode, FALSE, &TinyTime);
            MmLockAddressSpace(AddressSpace);
            MmLockSectionSegment(Segment);
            Entry = MmGetPageEntrySectionSegment(Segment, &SegmentOffset);
        }

        /* We are called from Cc, this can't be backed by the page files */
        ASSERT(!IS_SWAP_FROM_SSE(Entry));

        /* If there is no page there, there is nothing to make dirty */
        if (Entry != 0)
        {
            /* Dirtify the entry */
            MmSetPageEntrySectionSegment(Segment, &SegmentOffset, DIRTY_SSE(Entry));
        }

        SegmentOffset.QuadPart += PAGE_SIZE;
    }

    MmUnlockSectionSegment(Segment);

    MmUnlockAddressSpace(AddressSpace);
    return STATUS_SUCCESS;
}
#endif

/*
 * A file got shorter: what the page with its new end holds behind that end is no
 * longer part of the file, and nobody who maps the file may see it. The page isn't
 * made dirty by this, the file system ignores this part of the file on the disk.
 */
VOID
NTAPI
MmZeroSegmentTail(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ PLARGE_INTEGER FileSize)
{
    PMM_SECTION_SEGMENT Segment;
    LARGE_INTEGER Offset;
    ULONG_PTR Entry;
    PUCHAR Address;
    KIRQL OldIrql;
    ULONG Start = (ULONG)(FileSize->QuadPart & (PAGE_SIZE - 1));

    if (Start == 0)
        return;

    Segment = MiGrabDataSection(SectionObjectPointer);
    if (!Segment)
        return;

    Offset.QuadPart = FileSize->QuadPart - Start;

    MmLockSectionSegment(Segment);

    /* A page that is not here, or only being read, comes with the new size */
    Entry = MmGetPageEntrySectionSegment(Segment, &Offset);
    if (Entry != 0 && !IS_SWAP_FROM_SSE(Entry))
    {
        Address = MiMapPageInHyperSpace(PsGetCurrentProcess(), PFN_FROM_SSE(Entry), &OldIrql);
        RtlZeroMemory(Address + Start, PAGE_SIZE - Start);
        MiUnmapPageInHyperSpace(PsGetCurrentProcess(), Address, OldIrql);
    }

    MmUnlockSectionSegment(Segment);
    MmDereferenceSegment(Segment);
}

NTSTATUS
NTAPI
MmExtendSection(
    _In_ PVOID _Section,
    _Inout_ PLARGE_INTEGER NewSize)
{
    PSECTION Section = _Section;

    /* It makes no sense to extend an image mapping */
    if (Section->u.Flags.Image)
        return STATUS_SECTION_NOT_EXTENDED;

    /* Nor is it possible to extend a page file mapping */
    if (!Section->u.Flags.File)
        return STATUS_SECTION_NOT_EXTENDED;

    if (!MiIsRosSectionObject(Section))
        return STATUS_NOT_IMPLEMENTED;

    /* We just extend the sizes. Shrinking is a no-op ? */
    if (NewSize->QuadPart > Section->SizeOfSection.QuadPart)
    {
        PMM_SECTION_SEGMENT Segment = (PMM_SECTION_SEGMENT)Section->Segment;
        Section->SizeOfSection = *NewSize;

        if (!Section->u.Flags.Reserve)
        {
            MmLockSectionSegment(Segment);
            if (Segment->RawLength.QuadPart < NewSize->QuadPart)
            {
                Segment->RawLength = *NewSize;
                Segment->Length.QuadPart = PAGE_ROUND_UP_64(NewSize->QuadPart);
            }
            MmUnlockSectionSegment(Segment);
        }
    }

    return STATUS_SUCCESS;
}

/* EOF */
