/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Adapted from LiberNT drivers/hid/hidi2c/hidi2c.c
 * Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 *
 * Allocation-free HID over I2C v1.0 report framing, independent of SPB.
 */
#include "protocol.h"

#define HIDI2C_OPCODE_GET_REPORT 0x02
#define HIDI2C_OPCODE_SET_REPORT 0x03

static uint16_t
ReadWord(const uint8_t *Data)
{
    return (uint16_t)(Data[0] | (Data[1] << 8));
}

static void
WriteWord(uint8_t *Data, uint16_t Value)
{
    Data[0] = (uint8_t)Value;
    Data[1] = (uint8_t)(Value >> 8);
}

int
HidI2cParseDescriptor(const uint8_t *Bytes, size_t Size, HIDI2C_REGISTERS *Registers)
{
    if (!Bytes || !Registers || Size < 30 || ReadWord(Bytes) != 30 ||
        ReadWord(Bytes + 2) != 0x0100 || !ReadWord(Bytes + 4) || ReadWord(Bytes + 10) < 2)
        return 0;

    Registers->ReportDescriptorLength = ReadWord(Bytes + 4);
    Registers->ReportDescriptor = ReadWord(Bytes + 6);
    Registers->MaxInputLength = ReadWord(Bytes + 10);
    Registers->Output = ReadWord(Bytes + 12);
    Registers->MaxOutputLength = ReadWord(Bytes + 14);
    Registers->Command = ReadWord(Bytes + 16);
    Registers->Data = ReadWord(Bytes + 18);
    return 1;
}

HIDI2C_RESULT
HidI2cParseInput(const uint8_t *Bytes, size_t Size, const uint8_t **Payload, size_t *Length)
{
    uint16_t Count;

    if (!Payload || !Length)
        return HidI2cInvalid;
    *Payload = NULL;
    *Length = 0;
    if (!Bytes || Size < 2)
        return HidI2cInvalid;
    Count = ReadWord(Bytes);
    if (!Count)
        return HidI2cResetComplete;
    if (Count <= 2 || Count > Size)
        return HidI2cInvalid;
    *Payload = Bytes + 2;
    *Length = Count - 2;
    return HidI2cData;
}

static size_t
HidI2cEncodeCommand(const HIDI2C_REGISTERS *Registers, uint8_t *Buffer,
                    uint8_t Opcode, uint8_t ReportType, uint8_t ReportId)
{
    size_t Length = 4;
    WriteWord(Buffer, Registers->Command);
    Buffer[2] = (uint8_t)((ReportType << 4) | (ReportId < 15 ? ReportId : 15));
    Buffer[3] = Opcode;
    if (ReportId >= 15)
        Buffer[Length++] = ReportId;
    WriteWord(Buffer + Length, Registers->Data);
    return Length + 2;
}

size_t
HidI2cGetReport(const HIDI2C_REGISTERS *Registers, uint8_t Type, uint8_t Id,
                uint8_t *Command, size_t Capacity)
{
    if (!Registers || !Command || Capacity < (Id >= 15 ? 7u : 6u) ||
        (Type != HIDI2C_REPORT_TYPE_INPUT && Type != HIDI2C_REPORT_TYPE_FEATURE))
        return 0;
    return HidI2cEncodeCommand(Registers, Command, HIDI2C_OPCODE_GET_REPORT, Type, Id);
}

size_t
HidI2cSetReport(const HIDI2C_REGISTERS *Registers, uint8_t Type,
                const uint8_t *Report, size_t Size, int DirectOutput,
                uint8_t *Command, size_t Capacity)
{
    size_t Offset, Count, Start, Index;
    if (!Registers || !Command || !Report || Size < 2 || Size > 0xfff1 ||
        (Type != HIDI2C_REPORT_TYPE_OUTPUT && Type != HIDI2C_REPORT_TYPE_FEATURE))
        return 0;

    Start = Report[0] ? 0 : 1;
    Count = 2 + Size - Start;
    Offset = DirectOutput ? 2 : (Report[0] >= 15 ? 7 : 6);
    if (Capacity < Offset + Count)
        return 0;
    if (DirectOutput)
    {
        if (Type != HIDI2C_REPORT_TYPE_OUTPUT || Count > Registers->MaxOutputLength)
            return 0;
        WriteWord(Command, Registers->Output);
    }
    else
    {
        HidI2cEncodeCommand(Registers, Command, HIDI2C_OPCODE_SET_REPORT, Type, Report[0]);
    }
    WriteWord(Command + Offset, (uint16_t)Count);
    for (Index = Start; Index < Size; ++Index)
        Command[Offset + 2 + Index - Start] = Report[Index];
    return Offset + Count;
}

/*
 * ACPI 6.5 section 6.4.3.8.2, I2C Serial Bus Connection Resource Descriptor.
 * Match the terminal I2Cn name used by LiberNT's Intel controller, never a
 * bus-looking substring in a parent node. Reject ambiguous connections.
 */
int
HidI2cParseResources(const uint8_t *Bytes, size_t Size, HIDI2C_CONNECTION *Connection)
{
    int Found = 0;
    HIDI2C_CONNECTION Result = {0};

    while (Size)
    {
        size_t Length;
        if (Bytes[0] & 0x80)
        {
            if (Size < 3)
                return 0;
            Length = 3u + ReadWord(Bytes + 1);
        }
        else
            Length = 1u + (Bytes[0] & 7);
        if (Length > Size)
            return 0;
        if (Bytes[0] == 0x79)
        {
            if (Found)
                *Connection = Result;
            return Found;
        }
        if (Bytes[0] == 0x8e && Length >= 6 && Bytes[5] == 1)
        {
            size_t Source;
            size_t Last;
            if (Found || Length < 23 || ReadWord(Bytes + 10) < 6)
                return 0;
            Source = 12u + ReadWord(Bytes + 10);
            Last = Length - 5;
            if (Last < Source || (Last > Source && Bytes[Last - 1] != '.') ||
                Bytes[Last] != 'I' || Bytes[Last + 1] != '2' || Bytes[Last + 2] != 'C' ||
                Bytes[Last + 3] < '0' || Bytes[Last + 3] > '9' || Bytes[Last + 4])
                return 0;
            Result.Controller = Bytes[Last + 3] - '0';
            Result.Speed = ReadWord(Bytes + 12) | ((uint32_t)ReadWord(Bytes + 14) << 16);
            Result.Address = ReadWord(Bytes + 16);
            Result.TenBit = Bytes[7] & 1;
            if (Result.Address > (Result.TenBit ? 0x3ff : 0x7f) ||
                Result.Speed < 10000 || Result.Speed > 1000000)
                return 0;
            Found = 1;
        }
        Bytes += Length;
        Size -= Length;
    }
    return 0;
}
