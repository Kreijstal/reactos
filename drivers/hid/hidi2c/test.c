/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <string.h>
#include "protocol.h"

#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)

int main(void)
{
    const uint8_t Descriptor[30] = {30,0, 0,1, 48,0, 16,0, 17,0, 64,0, 18,0, 8,0, 19,1, 20,2};
    const uint8_t Input[] = {4,0, 1,42, 0xff,0xff};
    const uint8_t Reset[] = {0,0};
    const uint8_t Empty[] = {2,0};
    const uint8_t Plain[] = {0,42};
    const uint8_t Extended[] = {15,42};
    const uint8_t Get[] = {19,1,0x1e,2,20,2};
    const uint8_t Set[] = {19,1,0x3f,3,15,20,2,4,0,15,42};
    const uint8_t Direct[] = {18,0,3,0,42};
    uint8_t Resources[] = {
        0x22, 1, 0, 0x8e, 25,0, 1,0,1,2,0,0,1,6,0, 0x80,0x1a,6,0, 0x2c,0,
        92,'_','S','B','.','I','2','C','3',0, 0x79,0
    };
    HIDI2C_CONNECTION Connection;
    HIDI2C_REGISTERS Registers;
    const uint8_t *Payload;
    size_t Length;
    uint8_t Buffer[16];

    CHECK(HidI2cParseResources(Resources, sizeof(Resources), &Connection));
    CHECK(Connection.Controller == 3 && Connection.Speed == 400000 && Connection.Address == 0x2c);
    CHECK(!HidI2cParseResources(Resources, sizeof(Resources) - 1, &Connection));
    Resources[19] = 128;
    CHECK(!HidI2cParseResources(Resources, sizeof(Resources), &Connection));
    Resources[10] = 1;
    CHECK(HidI2cParseResources(Resources, sizeof(Resources), &Connection) && Connection.TenBit);

    CHECK(!HidI2cParseDescriptor(Descriptor, 29, &Registers));
    CHECK(HidI2cParseDescriptor(Descriptor, sizeof(Descriptor), &Registers));
    CHECK(Registers.MaxInputLength == 64 && Registers.ReportDescriptorLength == 48);

    CHECK(HidI2cParseInput(Input, 1, &Payload, &Length) == HidI2cInvalid);
    CHECK(HidI2cParseInput(Input, 3, &Payload, &Length) == HidI2cInvalid);
    CHECK(HidI2cParseInput(Empty, 2, &Payload, &Length) == HidI2cInvalid);
    CHECK(HidI2cParseInput(Input, sizeof(Input), &Payload, &Length) == HidI2cData);
    CHECK(Length == 2 && Payload == Input + 2);
    CHECK(HidI2cParseInput(Reset, 2, &Payload, &Length) == HidI2cResetComplete);
    CHECK(!Payload && !Length);

    CHECK(HidI2cGetReport(&Registers, 1, 14, Buffer, sizeof(Get)) == sizeof(Get));
    CHECK(!memcmp(Buffer, Get, sizeof(Get)));
    CHECK(!HidI2cGetReport(&Registers, 1, 15, Buffer, sizeof(Get)));
    CHECK(!HidI2cSetReport(&Registers, 3, Extended, 2, 0, Buffer, sizeof(Set) - 1));
    CHECK(HidI2cSetReport(&Registers, 3, Extended, 2, 0, Buffer, sizeof(Set)) == sizeof(Set));
    CHECK(!memcmp(Buffer, Set, sizeof(Set)));
    CHECK(HidI2cSetReport(&Registers, 2, Plain, 2, 1, Buffer, sizeof(Buffer)) == sizeof(Direct));
    CHECK(!memcmp(Buffer, Direct, sizeof(Direct)));
    Registers.MaxOutputLength = 2;
    CHECK(!HidI2cSetReport(&Registers, 2, Plain, 2, 1, Buffer, sizeof(Buffer)));
    return 0;
}
