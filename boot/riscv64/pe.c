/* SPDX-License-Identifier: GPL-2.0-or-later
 * Freestanding PE32+ loader for the QEMU virt bootstrap. File fields are
 * little endian and need not be naturally aligned on the RISC-V host.
 */
#include "pe.h"
#include <stdbool.h>

#define PE_MACHINE_RISCV64 0x5064
#define PE_NATIVE 1
#define PE_MAGIC_64 0x20b
#define PE_DIR_BASERELOC 5
#define PE_REL_DIR64 10
#define PE_SCN_EXECUTE 0x20000000u
#define PE_SCN_READ 0x40000000u
#define PE_SCN_WRITE 0x80000000u

static uint16_t
Read16(const uint8_t *Bytes)
{
    return Bytes[0] | ((uint16_t)Bytes[1] << 8);
}

static uint32_t
Read32(const uint8_t *Bytes)
{
    return Read16(Bytes) | ((uint32_t)Read16(Bytes + 2) << 16);
}

static uint64_t
Read64(const uint8_t *Bytes)
{
    return Read32(Bytes) | ((uint64_t)Read32(Bytes + 4) << 32);
}

static bool
Within(size_t Offset, size_t Size, size_t Limit)
{
    return Offset <= Limit && Size <= Limit - Offset;
}

static void
Copy(uint8_t *Destination, const uint8_t *Source, size_t Size)
{
    for (size_t Index = 0; Index < Size; ++Index)
        Destination[Index] = Source[Index];
}

/* Only DIR64 is needed by position-independent RV64 code with absolute
 * pointer initializers. Never patch the relocation directory itself. */
static bool
Relocate(uint8_t *Base, uint32_t Size, uint64_t Delta, const RV_PE_IMAGE *Image,
         uint32_t Directory, uint32_t Length)
{
    uint32_t Cursor = Directory, End = Directory + Length;
    bool Patched = false;

    while (Cursor < End)
    {
        if (End - Cursor < 8)
            return false;
        uint32_t Page = Read32(Base + Cursor);
        uint32_t BlockSize = Read32(Base + Cursor + 4);
        if (Page >= Size || (Page % RV_PE_PAGE) || BlockSize < 8 ||
            (BlockSize & 3) || BlockSize > End - Cursor)
            return false;

        for (uint32_t Index = 8; Index < BlockSize; Index += 2)
        {
            uint16_t Fixup = Read16(Base + Cursor + Index);
            uint32_t Target = Page + (Fixup & 0xfff);
            if (!(Fixup >> 12)) /* IMAGE_REL_BASED_ABSOLUTE padding */
                continue;
            if ((Fixup >> 12) != PE_REL_DIR64 || !Within(Target, 8, Size) ||
                Target < RV_PE_PAGE || !Image->Pages[Target / RV_PE_PAGE] ||
                !Image->Pages[(Target + 7) / RV_PE_PAGE] ||
                (Target < End && Target + 8 > Directory))
                return false;
            uint64_t Value = Read64(Base + Target) + Delta;
            for (unsigned Byte = 0; Byte < 8; ++Byte)
                Base[Target + Byte] = (uint8_t)(Value >> (8 * Byte));
            Patched = true;
        }
        Cursor += BlockSize;
    }
    return Patched || !Delta;
}

const char *
RvLoadPe(const uint8_t *File, size_t Length, uint8_t *Destination,
         uint64_t VirtualBase, RV_PE_IMAGE *Image)
{
    if (Length < 64 || Read16(File) != 0x5a4d)
        return "DOS header";
    size_t Offset = Read32(File + 0x3c);
    if (Offset < 64 || !Within(Offset, 24, Length) || Read32(File + Offset) != 0x4550)
        return "PE header";
    const uint8_t *Coff = File + Offset + 4;
    uint16_t Count = Read16(Coff + 2), OptionalSize = Read16(Coff + 16);
    uint16_t Characteristics = Read16(Coff + 18);
    if (Read16(Coff) != PE_MACHINE_RISCV64)
        return "machine";
    if (!Count || Count > 96 || !(Characteristics & 2) || (Characteristics & 0x2000))
        return "COFF flags";
    Offset += 24;
    if (OptionalSize < 112 || !Within(Offset, OptionalSize + Count * 40u, Length))
        return "section table";
    const uint8_t *Optional = File + Offset;
    if (Read16(Optional) != PE_MAGIC_64 || Read16(Optional + 68) != PE_NATIVE)
        return "optional header";

    uint32_t Entry = Read32(Optional + 16);
    uint64_t Delta = VirtualBase - Read64(Optional + 24);
    uint32_t Alignment = Read32(Optional + 36);
    uint32_t Size = Read32(Optional + 56), Headers = Read32(Optional + 60);
    uint32_t Directories = Read32(Optional + 108);
    if (Read32(Optional + 32) != RV_PE_PAGE || Alignment < 512 ||
        Alignment > RV_PE_PAGE || (Alignment & (Alignment - 1)) ||
        !Size || Size > RV_PE_CAPACITY || Size % RV_PE_PAGE ||
        Headers < Offset + OptionalSize + Count * 40u || Headers > RV_PE_PAGE ||
        Headers > Length || Headers % Alignment || (Entry & 1))
        return "image layout";

    if (Directories > 16 || 112 + Directories * 8 > OptionalSize)
        return "directory table";
    uint32_t Reloc = 0, RelocSize = 0;
    for (unsigned Index = 0; Index < Directories; ++Index)
    {
        const uint8_t *Directory = Optional + 112 + 8 * Index;
        if (!Read64(Directory))
            continue;
        if (Index != PE_DIR_BASERELOC)
            return "unsupported directory";
        Reloc = Read32(Directory);
        RelocSize = Read32(Directory + 4);
        if (!RelocSize || !Within(Reloc, RelocSize, Size))
            return "relocation range";
    }

    /* Unmapped holes stay inaccessible. The headers occupy one read-only page. */
    for (unsigned Index = 0; Index < sizeof(Image->Pages); ++Index)
        Image->Pages[Index] = 0;
    Image->Pages[0] = RV_PE_READ;
    for (unsigned Index = 0; Index < Size; ++Index)
        Destination[Index] = 0;
    Copy(Destination, File, Headers);

    bool HasEntry = false, HasReloc = false;
    for (unsigned Index = 0; Index < Count; ++Index)
    {
        const uint8_t *Section = Optional + OptionalSize + Index * 40;
        uint32_t VirtualSize = Read32(Section + 8), Rva = Read32(Section + 12);
        uint32_t RawSize = Read32(Section + 16), Raw = Read32(Section + 20);
        uint32_t Flags = Read32(Section + 36);
        uint32_t Extent = VirtualSize > RawSize ? VirtualSize : RawSize;
        if (!Extent || Rva % RV_PE_PAGE || !Within(Rva, Extent, Size) ||
            (RawSize && (Raw < Headers || Raw % Alignment || RawSize % Alignment ||
                         !Within(Raw, RawSize, Length))))
            return "section range";
        if (!(Flags & PE_SCN_READ) || ((Flags & PE_SCN_WRITE) && (Flags & PE_SCN_EXECUTE)))
            return "section permissions";
        uint8_t Access = RV_PE_READ;
        if (Flags & PE_SCN_WRITE)
            Access |= RV_PE_WRITE;
        if (Flags & PE_SCN_EXECUTE)
            Access |= RV_PE_EXECUTE;
        for (uint32_t Page = Rva; Page < Rva + Extent; Page += RV_PE_PAGE)
        {
            if (Image->Pages[Page / RV_PE_PAGE])
                return "section overlap";
            Image->Pages[Page / RV_PE_PAGE] = Access;
        }
        if (RawSize)
            Copy(Destination + Rva, File + Raw, RawSize);
        if ((Access & RV_PE_EXECUTE) && Entry >= Rva &&
            Within(Entry - Rva, 2, RawSize) && Within(Entry - Rva, 2, VirtualSize))
            HasEntry = true;
        if (RelocSize && Reloc >= Rva && Within(Reloc - Rva, RelocSize, RawSize))
            HasReloc = true;
    }
    if (!HasEntry)
        return "entry";
    if (Delta && (!HasReloc || (Characteristics & 1)))
        return "missing relocations";
    if (RelocSize && (!HasReloc || !Relocate(Destination, Size, Delta, Image, Reloc, RelocSize)))
        return "relocation block";
    Image->EntryRva = Entry;
    return NULL;
}
