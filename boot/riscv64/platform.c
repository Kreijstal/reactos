/* SPDX-License-Identifier: GPL-2.0-or-later
 * Minimal flattened device tree reader for QEMU virt's boot memory and timer.
 */
#include "halp.h"

#define FDT_MAGIC 0xd00dfeed
#define FDT_BEGIN_NODE 1
#define FDT_END_NODE 2
#define FDT_PROP 3
#define FDT_NOP 4
#define FDT_END 9

static uint32_t
Read32(const uint8_t *Data)
{
    return ((uint32_t)Data[0] << 24) | ((uint32_t)Data[1] << 16) |
           ((uint32_t)Data[2] << 8) | Data[3];
}

static uint64_t
Read64(const uint8_t *Data)
{
    return ((uint64_t)Read32(Data) << 32) | Read32(Data + 4);
}

static bool
Matches(const uint8_t *Data, size_t Size, const char *Name)
{
    while (Size && *Name && *Data == *Name)
    {
        ++Data;
        ++Name;
        --Size;
    }
    return Size && !*Name && !*Data;
}

bool
RvReadFdt(const void *Tree, RV_BOOT_INFO *Info)
{
    const uint8_t *Base = Tree, *Cursor, *End, *Names;
    uint32_t Total, Offset, Length, NamesOffset, NamesLength;
    unsigned Depth = 0;
    bool InChosen = false, InCpus = false, IsMemory = false, TwoAddress = false, TwoSize = false;
    const uint8_t *Reg = NULL;
    bool IsCpu = false, Enabled = false;
    uint32_t Hart = UINT32_MAX;

    /* OpenSBI supplies a readable header. Check every offset before use. */
    if (!Base || Read32(Base) != FDT_MAGIC)
        return false;
    Total = Read32(Base + 4);
    if (Total < 40 || Total > 2 * 1024 * 1024 || Read32(Base + 20) < 17)
        return false;
    Offset = Read32(Base + 8);
    NamesOffset = Read32(Base + 12);
    NamesLength = Read32(Base + 32);
    Length = Read32(Base + 36);
    if (Offset > Total || Length > Total - Offset ||
        NamesOffset > Total || NamesLength > Total - NamesOffset)
        return false;
    Names = Base + NamesOffset;
    Cursor = Base + Offset;
    End = Cursor + Length;

    while (End - Cursor >= 4)
    {
        uint32_t Token = Read32(Cursor);
        Cursor += 4;
        if (Token == FDT_BEGIN_NODE)
        {
            const uint8_t *Start = Cursor;
            while (Cursor < End && *Cursor)
                ++Cursor;
            if (Cursor == End)
                return false;
            ++Cursor;
            if (++Depth == 2)
            {
                InChosen = Matches(Start, Cursor - Start, "chosen");
                InCpus = Matches(Start, Cursor - Start, "cpus");
                IsMemory = false;
                Reg = NULL;
            }
            else if (Depth == 3 && InCpus)
            {
                IsCpu = false;
                Enabled = true;
                Hart = UINT32_MAX;
            }
        }
        else if (Token == FDT_END_NODE)
        {
            if (!Depth)
                return false;
            if (Depth == 2 && IsMemory && Reg && !Info->RamBytes)
            {
                Info->RamStart = Read64(Reg);
                Info->RamBytes = Read64(Reg + 8);
            }
            if (Depth == 3 && InCpus && IsCpu && Enabled)
            {
                if (Hart >= RV_MAX_HARTS || (Info->HartMask & (1ULL << Hart)))
                    return false;
                Info->HartMask |= 1ULL << Hart;
                ++Info->HartCount;
            }
            --Depth;
        }
        else if (Token == FDT_PROP)
        {
            const uint8_t *Name;
            uint32_t Size, Index, Limit;

            if (!Depth || End - Cursor < 8)
                return false;
            Size = Read32(Cursor);
            Index = Read32(Cursor + 4);
            Cursor += 8;
            if (Index >= NamesLength || Size > (size_t)(End - Cursor))
                return false;
            Name = Names + Index;
            Limit = NamesLength - Index;
            if (Depth == 1 && Size == 4)
            {
                if (Matches(Name, Limit, "#address-cells"))
                    TwoAddress = Read32(Cursor) == 2;
                if (Matches(Name, Limit, "#size-cells"))
                    TwoSize = Read32(Cursor) == 2;
            }
            if (Depth == 2)
            {
                if (InChosen)
                {
                    bool Start = Matches(Name, Limit, "linux,initrd-start");
                    bool EndAddress = Matches(Name, Limit, "linux,initrd-end");
                    if (Start || EndAddress)
                    {
                        if (Size != 4 && Size != 8)
                            return false;
                        uint64_t Address = Size == 4 ? Read32(Cursor) : Read64(Cursor);
                        if (Start)
                            Info->InitrdStart = Address;
                        else
                            Info->InitrdEnd = Address;
                    }
                }
                if (InCpus && Size == 4 && Matches(Name, Limit, "timebase-frequency"))
                    Info->Timebase = Read32(Cursor);
                if (Matches(Name, Limit, "device_type"))
                    IsMemory = Matches(Cursor, Size, "memory");
                if (Matches(Name, Limit, "reg") && Size >= 16)
                    Reg = Cursor;
            }
            if (Depth == 3 && InCpus)
            {
                if (Matches(Name, Limit, "device_type"))
                    IsCpu = Matches(Cursor, Size, "cpu");
                if (Matches(Name, Limit, "status"))
                    Enabled = Matches(Cursor, Size, "okay");
                if (Size == 4 && Matches(Name, Limit, "reg"))
                    Hart = Read32(Cursor);
            }
            Cursor += Size;
        }
        else if (Token == FDT_END)
            return !Depth && TwoAddress && TwoSize && Info->Timebase && Info->RamBytes;
        else if (Token != FDT_NOP)
            return false;

        while (Cursor < End && ((Cursor - Base) & 3))
            ++Cursor;
    }
    return false;
}
