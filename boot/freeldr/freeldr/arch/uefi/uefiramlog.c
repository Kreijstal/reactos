/*
 * PROJECT:     FreeLoader UEFI Support
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Persistent RAM debug log: keep it across resets, save it to disk
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * See sdk/include/reactos/ramlog.h. When the loader starts, before it takes
 * the free memory for itself:
 * - it looks for the log of the previous boot at the address remembered in
 *   the EFI variable ReactOSRamLog (or at the default address), and keeps
 *   the region with AllocatePages(AllocateAddress, EfiReservedMemoryType);
 * - if the region holds a log with something in it, writes it out as
 *   \rosdebug-prev.log, the older one becoming \rosdebug-prev2.log, on the
 *   FAT volume that has \rosdebug.tag, or else on the loader's own volume if
 *   that is FAT; never on anything else;
 * - resets the log. If the old address cannot be had, another region is
 *   taken and its address remembered for the next boot.
 * The region is reported to the kernel as LoaderFirmwarePermanent, mapped at
 * KSEG0_BASE + its address, and passed with /PSTORE=<address>,<size>.
 */

#include <uefildr.h>
#include <reactos/ramlog.h>

#include <debug.h>
DBG_DEFAULT_CHANNEL(WARNING);

/* Minimal EFI_SIMPLE_FILE_SYSTEM_PROTOCOL / EFI_FILE_PROTOCOL */
typedef struct _RL_EFI_FILE RL_EFI_FILE;
typedef EFI_STATUS (EFIAPI *RL_FILE_OPEN)(RL_EFI_FILE *This, RL_EFI_FILE **NewHandle,
                                          CHAR16 *FileName, UINT64 OpenMode, UINT64 Attributes);
typedef EFI_STATUS (EFIAPI *RL_FILE_CLOSE)(RL_EFI_FILE *This);
typedef EFI_STATUS (EFIAPI *RL_FILE_IO)(RL_EFI_FILE *This, UINTN *BufferSize, VOID *Buffer);
typedef EFI_STATUS (EFIAPI *RL_FILE_INFO)(RL_EFI_FILE *This, EFI_GUID *InformationType,
                                          UINTN *BufferSize, VOID *Buffer);
typedef EFI_STATUS (EFIAPI *RL_FILE_SETINFO)(RL_EFI_FILE *This, EFI_GUID *InformationType,
                                             UINTN BufferSize, VOID *Buffer);
struct _RL_EFI_FILE
{
    UINT64 Revision;
    RL_FILE_OPEN Open;
    RL_FILE_CLOSE Close;
    RL_FILE_CLOSE Delete;
    RL_FILE_IO Read;
    RL_FILE_IO Write;
    VOID *GetPosition;
    VOID *SetPosition;
    RL_FILE_INFO GetInfo;
    RL_FILE_SETINFO SetInfo;
    RL_FILE_CLOSE Flush;
};

typedef struct _RL_EFI_SIMPLE_FS
{
    UINT64 Revision;
    EFI_STATUS (EFIAPI *OpenVolume)(struct _RL_EFI_SIMPLE_FS *This, RL_EFI_FILE **Root);
} RL_EFI_SIMPLE_FS;

typedef struct _RL_EFI_FILE_INFO
{
    UINT64 Size;
    UINT64 FileSize;
    UINT64 PhysicalSize;
    EFI_TIME CreateTime;
    EFI_TIME LastAccessTime;
    EFI_TIME ModificationTime;
    UINT64 Attribute;
    CHAR16 FileName[64];
} RL_EFI_FILE_INFO;

#define RL_FILE_MODE_READ   0x0000000000000001ULL
#define RL_FILE_MODE_WRITE  0x0000000000000002ULL
#define RL_FILE_MODE_CREATE 0x8000000000000000ULL

static EFI_GUID RlSimpleFsGuid = {0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static EFI_GUID RlFileInfoGuid = {0x09576e92, 0x6d3f, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static EFI_GUID RlBlockIoGuid = EFI_BLOCK_IO_PROTOCOL_GUID;

/* The variable that remembers where the log is */
static EFI_GUID RlVariableGuid = {0x5c1e3f7a, 0x2b4d, 0x4e8a, {0x9f, 0x31, 0x6d, 0x0b, 0x8e, 0x52, 0xa4, 0x17}};
static CHAR16 RlVariableName[] = L"ReactOSRamLog";

typedef struct _RL_VARIABLE
{
    UINT64 PhysicalAddress;
    UINT32 Size;
    UINT32 Reserved;
} RL_VARIABLE;

/* Where the log goes if nothing is remembered */
#define RAMLOG_DEFAULT_ADDRESS 0x10000000ULL

extern EFI_SYSTEM_TABLE *GlobalSystemTable;
extern EFI_HANDLE PublicBootHandle;

static PRAMLOG_HEADER RamLogHeader;
static UINT64 RamLogAddress;
static UINT32 RamLogSize;
static CHAR RamLogNote[96];

/* FUNCTIONS *****************************************************************/

/* Is this range RAM that the firmware hands out, by the memory map? */
static
BOOLEAN
RamLogIsRam(
    _In_ EFI_MEMORY_DESCRIPTOR *Map,
    _In_ UINTN MapSize,
    _In_ UINTN DescriptorSize,
    _In_ UINT64 Address,
    _In_ UINT64 Size)
{
    EFI_MEMORY_DESCRIPTOR *Descriptor;
    UINT64 End = Address + Size, Start, DescEnd;
    UINTN Offset;
    BOOLEAN Progress = TRUE;

    /* Walk the range descriptor by descriptor, in whatever order they come */
    while ((Address < End) && Progress)
    {
        Progress = FALSE;
        for (Offset = 0; Offset + DescriptorSize <= MapSize; Offset += DescriptorSize)
        {
            Descriptor = (EFI_MEMORY_DESCRIPTOR *)((PUCHAR)Map + Offset);
            Start = Descriptor->PhysicalStart;
            DescEnd = Start + Descriptor->NumberOfPages * EFI_PAGE_SIZE;
            if ((Address < Start) || (Address >= DescEnd))
                continue;
            switch (Descriptor->Type)
            {
                case EfiConventionalMemory:
                case EfiBootServicesCode:
                case EfiBootServicesData:
                case EfiLoaderCode:
                case EfiLoaderData:
                    Address = DescEnd;
                    Progress = TRUE;
                    break;
                default:
                    return FALSE;
            }
            break;
        }
    }
    return (Address >= End);
}

/* A FAT file system: the boot sector says so */
static
BOOLEAN
RamLogIsFat(
    _In_ EFI_HANDLE Handle)
{
    EFI_BLOCK_IO *BlockIo;
    EFI_PHYSICAL_ADDRESS Buffer;
    PUCHAR Sector;
    EFI_STATUS Status;
    BOOLEAN Fat = FALSE;

    Status = GlobalSystemTable->BootServices->HandleProtocol(Handle, &RlBlockIoGuid, (VOID **)&BlockIo);
    if (Status != EFI_SUCCESS || !BlockIo || !BlockIo->Media ||
        BlockIo->Media->BlockSize < 512 || BlockIo->Media->BlockSize > EFI_PAGE_SIZE)
    {
        return FALSE;
    }

    Status = GlobalSystemTable->BootServices->AllocatePages(AllocateAnyPages, EfiLoaderData, 1, &Buffer);
    if (Status != EFI_SUCCESS)
        return FALSE;
    Sector = (PUCHAR)(ULONG_PTR)Buffer;

    Status = BlockIo->ReadBlocks(BlockIo, BlockIo->Media->MediaId, 0, BlockIo->Media->BlockSize, Sector);
    if (Status == EFI_SUCCESS &&
        Sector[510] == 0x55 && Sector[511] == 0xAA &&
        RtlCompareMemory(Sector + 3, "NTFS", 4) != 4 &&
        RtlCompareMemory(Sector + 3, "EXFAT", 5) != 5 &&
        (RtlCompareMemory(Sector + 0x36, "FAT", 3) == 3 ||
         RtlCompareMemory(Sector + 0x52, "FAT", 3) == 3))
    {
        Fat = TRUE;
    }

    GlobalSystemTable->BootServices->FreePages(Buffer, 1);
    return Fat;
}

static
RL_EFI_FILE *
RamLogOpenVolume(
    _In_ EFI_HANDLE Handle)
{
    RL_EFI_SIMPLE_FS *Fs;
    RL_EFI_FILE *Root;

    if (GlobalSystemTable->BootServices->HandleProtocol(Handle, &RlSimpleFsGuid, (VOID **)&Fs) != EFI_SUCCESS)
        return NULL;
    if (!RamLogIsFat(Handle))
        return NULL;
    if (Fs->OpenVolume(Fs, &Root) != EFI_SUCCESS)
        return NULL;
    return Root;
}

/* The volume with \rosdebug.tag, else the loader's own if it is FAT */
static
RL_EFI_FILE *
RamLogFindVolume(VOID)
{
    EFI_HANDLE *Handles = NULL;
    UINTN Count = 0, i;
    RL_EFI_FILE *Root, *Tag;

    if (GlobalSystemTable->BootServices->LocateHandleBuffer(ByProtocol, &RlSimpleFsGuid, NULL,
                                                            &Count, &Handles) == EFI_SUCCESS)
    {
        for (i = 0; i < Count; i++)
        {
            Root = RamLogOpenVolume(Handles[i]);
            if (!Root)
                continue;
            if (Root->Open(Root, &Tag, L"\\rosdebug.tag", RL_FILE_MODE_READ, 0) == EFI_SUCCESS)
            {
                Tag->Close(Tag);
                GlobalSystemTable->BootServices->FreePool(Handles);
                return Root;
            }
            Root->Close(Root);
        }
        GlobalSystemTable->BootServices->FreePool(Handles);
    }

    return PublicBootHandle ? RamLogOpenVolume(PublicBootHandle) : NULL;
}

static
EFI_STATUS
RamLogWrite(
    _In_ RL_EFI_FILE *File,
    _In_ const VOID *Buffer,
    _In_ UINTN Size)
{
    UINTN Length = Size;
    EFI_STATUS Status;

    if (Size == 0)
        return EFI_SUCCESS;
    Status = File->Write(File, &Length, (VOID *)Buffer);
    if (Status == EFI_SUCCESS && Length != Size)
        Status = EFI_DEVICE_ERROR;
    return Status;
}

/* \rosdebug-prev.log becomes \rosdebug-prev2.log */
static
VOID
RamLogRotate(
    _In_ RL_EFI_FILE *Root)
{
    RL_EFI_FILE *File;
    RL_EFI_FILE_INFO Info;
    UINTN InfoSize;
    static const CHAR16 NewName[] = L"rosdebug-prev2.log";

    if (Root->Open(Root, &File, L"\\rosdebug-prev2.log",
                   RL_FILE_MODE_READ | RL_FILE_MODE_WRITE, 0) == EFI_SUCCESS)
    {
        File->Delete(File);
    }

    if (Root->Open(Root, &File, L"\\rosdebug-prev.log",
                   RL_FILE_MODE_READ | RL_FILE_MODE_WRITE, 0) != EFI_SUCCESS)
    {
        return;
    }

    InfoSize = sizeof(Info);
    if (File->GetInfo(File, &RlFileInfoGuid, &InfoSize, &Info) == EFI_SUCCESS)
    {
        RtlCopyMemory(Info.FileName, NewName, sizeof(NewName));
        Info.Size = FIELD_OFFSET(RL_EFI_FILE_INFO, FileName) + sizeof(NewName);
        if (File->SetInfo(File, &RlFileInfoGuid, (UINTN)Info.Size, &Info) == EFI_SUCCESS)
        {
            File->Close(File);
            return;
        }
    }

    /* Cannot rename: rather lose the older log than keep a stale one */
    File->Delete(File);
}

/* Write the log of the previous boot out; returns the bytes written */
static
UINT64
RamLogSave(
    _In_ PRAMLOG_HEADER Header)
{
    PUCHAR Data = (PUCHAR)Header + Header->HeaderSize;
    UINT64 Written = Header->Written, Lost, Total = 0;
    ULONG Ring, Start;
    RL_EFI_FILE *Root, *File;
    CHAR Line[160];
    EFI_STATUS Status;

    Root = RamLogFindVolume();
    if (!Root)
    {
        RtlStringCbPrintfA(RamLogNote, sizeof(RamLogNote),
                           "Previous boot log (%I64u bytes) not saved: no FAT volume with \\rosdebug.tag",
                           Written);
        return 0;
    }

    RamLogRotate(Root);
    Status = Root->Open(Root, &File, L"\\rosdebug-prev.log",
                        RL_FILE_MODE_READ | RL_FILE_MODE_WRITE | RL_FILE_MODE_CREATE, 0);
    if (Status != EFI_SUCCESS)
    {
        Root->Close(Root);
        RtlStringCbPrintfA(RamLogNote, sizeof(RamLogNote),
                           "Previous boot log not saved: cannot create \\rosdebug-prev.log (0x%lx)",
                           (ULONG)Status);
        return 0;
    }

    RtlStringCbPrintfA(Line, sizeof(Line),
                       "=== ReactOS RAM log of boot %lu at 0x%I64x: %I64u bytes written, flags 0x%lx ===\r\n",
                       Header->BootId, Header->PhysicalAddress, Written, Header->Flags);
    Status = RamLogWrite(File, Line, strlen(Line));

    Ring = Header->DataSize - Header->HeadSize;
    if (Written <= Header->DataSize)
    {
        if (Status == EFI_SUCCESS)
            Status = RamLogWrite(File, Data, (UINTN)Written);
        Total = Written;
    }
    else
    {
        /* The start of the boot, then the ring from its oldest byte */
        Lost = Written - Header->DataSize;
        Start = (ULONG)((Written - Header->HeadSize) % Ring);
        if (Status == EFI_SUCCESS)
            Status = RamLogWrite(File, Data, Header->HeadSize);
        RtlStringCbPrintfA(Line, sizeof(Line), "\r\n=== %I64u bytes lost here ===\r\n", Lost);
        if (Status == EFI_SUCCESS)
            Status = RamLogWrite(File, Line, strlen(Line));
        if (Status == EFI_SUCCESS)
            Status = RamLogWrite(File, Data + Header->HeadSize + Start, Ring - Start);
        if (Status == EFI_SUCCESS)
            Status = RamLogWrite(File, Data + Header->HeadSize, Start);
        Total = Header->DataSize;
    }

    File->Flush(File);
    File->Close(File);
    Root->Close(Root);

    if (Status != EFI_SUCCESS)
    {
        RtlStringCbPrintfA(RamLogNote, sizeof(RamLogNote),
                           "Previous boot log: writing \\rosdebug-prev.log failed (0x%lx)",
                           (ULONG)Status);
        return 0;
    }

    RtlStringCbPrintfA(RamLogNote, sizeof(RamLogNote),
                       "Previous boot log saved: %I64u bytes in \\rosdebug-prev.log", Total);
    return Total;
}

static
VOID
RamLogReset(
    _In_ ULONG BootId)
{
    PRAMLOG_HEADER Header = RamLogHeader;

    RtlZeroMemory(Header, RAMLOG_HEADER_SIZE);
    Header->Magic = RAMLOG_MAGIC;
    Header->Version = RAMLOG_VERSION;
    Header->HeaderSize = RAMLOG_HEADER_SIZE;
    Header->PhysicalAddress = RamLogAddress;
    Header->DataSize = RamLogSize - RAMLOG_HEADER_SIZE;
    Header->HeadSize = Header->DataSize / 4;
    Header->BootId = BootId;
    Header->Checksum = RamLogChecksum(Header);
    RamLogFlush(Header, sizeof(*Header));
}

static
BOOLEAN
RamLogClaim(
    _In_ UINT64 Address)
{
    EFI_PHYSICAL_ADDRESS Base = Address;

    if (GlobalSystemTable->BootServices->AllocatePages(AllocateAddress, EfiReservedMemoryType,
                                                       RamLogSize / EFI_PAGE_SIZE, &Base) != EFI_SUCCESS)
    {
        return FALSE;
    }
    RamLogAddress = Address;
    RamLogHeader = (PRAMLOG_HEADER)(ULONG_PTR)Address;
    return TRUE;
}

/*
 * Called once, before the loader takes the free memory and before anything
 * else could have been allocated over the old log.
 */
VOID
UefiRamLogInitialize(VOID)
{
    EFI_BOOT_SERVICES *BootServices = GlobalSystemTable->BootServices;
    EFI_MEMORY_DESCRIPTOR *Map = NULL;
    UINTN MapSize = 0, MapKey, DescriptorSize = 0;
    UINT32 DescriptorVersion, Attributes;
    RL_VARIABLE Variable;
    UINTN VariableSize = sizeof(Variable);
    UINT64 Candidates[2];
    ULONG i, BootId = 1;
    EFI_PHYSICAL_ADDRESS Base;
    EFI_STATUS Status;
    BOOLEAN Remembered;

    RamLogSize = RAMLOG_DEFAULT_SIZE;

    /* Where the log was */
    Remembered = (GlobalSystemTable->RuntimeServices->GetVariable(RlVariableName, &RlVariableGuid,
                                                                  &Attributes, &VariableSize,
                                                                  &Variable) == EFI_SUCCESS) &&
                 (VariableSize == sizeof(Variable)) &&
                 (Variable.Size == RamLogSize) &&
                 !(Variable.PhysicalAddress & (EFI_PAGE_SIZE - 1));
    Candidates[0] = Remembered ? Variable.PhysicalAddress : RAMLOG_DEFAULT_ADDRESS;
    Candidates[1] = RAMLOG_DEFAULT_ADDRESS;

    /* The memory map tells which candidates are RAM at all */
    Status = BootServices->GetMemoryMap(&MapSize, NULL, &MapKey, &DescriptorSize, &DescriptorVersion);
    MapSize += 16 * DescriptorSize;
    if (BootServices->AllocatePool(EfiLoaderData, MapSize, (VOID **)&Map) != EFI_SUCCESS)
        return;
    Status = BootServices->GetMemoryMap(&MapSize, Map, &MapKey, &DescriptorSize, &DescriptorVersion);
    if (Status != EFI_SUCCESS || DescriptorSize == 0)
    {
        BootServices->FreePool(Map);
        return;
    }

    for (i = 0; i < RTL_NUMBER_OF(Candidates); i++)
    {
        if (i > 0 && Candidates[i] == Candidates[0])
            break;
        if (!RamLogIsRam(Map, MapSize, DescriptorSize, Candidates[i], RamLogSize))
            continue;

        /* Hold the region first: saving it allocates memory */
        if (!RamLogClaim(Candidates[i]))
            continue;

        if (RamLogIsValid(RamLogHeader, RamLogAddress, RamLogSize))
        {
            BootId = RamLogHeader->BootId + 1;
            if (RamLogHeader->Written != 0)
                RamLogSave(RamLogHeader);
        }
        break;
    }
    BootServices->FreePool(Map);

    if (!RamLogHeader)
    {
        /* Take what the firmware gives, highest below 4 GB first */
        Base = 0xFFFFFFFFULL;
        if (BootServices->AllocatePages(AllocateMaxAddress, EfiReservedMemoryType,
                                        RamLogSize / EFI_PAGE_SIZE, &Base) != EFI_SUCCESS)
        {
            ERR("RAM log: no memory for it\n");
            return;
        }
        RamLogAddress = Base;
        RamLogHeader = (PRAMLOG_HEADER)(ULONG_PTR)Base;
    }

    RamLogReset(BootId);

    /* Remember the address for the next boot, writing the variable only if it changes */
    if (!Remembered || Variable.PhysicalAddress != RamLogAddress)
    {
        Variable.PhysicalAddress = RamLogAddress;
        Variable.Size = RamLogSize;
        Variable.Reserved = 0;
        Status = GlobalSystemTable->RuntimeServices->SetVariable(RlVariableName, &RlVariableGuid,
                                                                 EFI_VARIABLE_NON_VOLATILE |
                                                                 EFI_VARIABLE_BOOTSERVICE_ACCESS,
                                                                 sizeof(Variable), &Variable);
        if (Status != EFI_SUCCESS)
            ERR("RAM log: cannot remember the address: 0x%lx\n", (ULONG)Status);
    }

    TRACE("RAM log at 0x%I64x, 0x%lx bytes, boot %lu\n", RamLogAddress, RamLogSize, BootId);
}

/* Where the region is, for the memory map and the kernel mappings */
BOOLEAN
UefiRamLogGetRegion(
    _Out_ PULONG64 PhysicalAddress,
    _Out_ PULONG Size)
{
    if (!RamLogHeader)
        return FALSE;
    *PhysicalAddress = RamLogAddress;
    *Size = RamLogSize;
    return TRUE;
}

/* Write a line from the loader into the log */
VOID
UefiRamLogPrint(
    _In_ PCSTR Format,
    ...)
{
    CHAR Buffer[512];
    va_list Args;

    if (!RamLogHeader)
        return;

    va_start(Args, Format);
    RtlStringCbVPrintfA(Buffer, sizeof(Buffer), Format, Args);
    va_end(Args);

    RamLogAppend(RamLogHeader, (PUCHAR)RamLogHeader + RAMLOG_HEADER_SIZE, Buffer, (ULONG)strlen(Buffer));
    RamLogHeader->Flags |= RAMLOG_FLAG_LOADER;
}

/* Tell the kernel where the log is, and note the boot in it */
VOID
UefiRamLogAppendOptions(
    _Inout_updates_z_(Size) PSTR Options,
    _In_ SIZE_T Size)
{
    CHAR Option[64];

    if (!RamLogHeader)
        return;

    RtlStringCbPrintfA(Option, sizeof(Option), " /PSTORE=0x%I64x,0x%lx", RamLogAddress, RamLogSize);
    RtlStringCbCatA(Options, Size, Option);

    UefiRamLogPrint("FreeLoader: boot %lu, options:%s\n", RamLogHeader->BootId, Options);
}

/* The one-line note about the previous log, on the boot menu */
VOID
UefiRamLogDisplayNote(VOID)
{
    if (!RamLogNote[0])
        return;
    UiDrawText(0, UiGetScreenHeight() - 3, RamLogNote, ATTR(COLOR_YELLOW, UiGetMenuBgColor()));
}
