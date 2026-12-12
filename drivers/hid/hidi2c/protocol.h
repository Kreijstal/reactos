/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Adapted from LiberNT drivers/hid/hidi2c/hidi2c.c
 * Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#define HIDI2C_REPORT_TYPE_INPUT   1
#define HIDI2C_REPORT_TYPE_OUTPUT  2
#define HIDI2C_REPORT_TYPE_FEATURE 3

typedef struct _HIDI2C_REGISTERS
{
    uint16_t Command;
    uint16_t Data;
    uint16_t Output;
    uint16_t MaxOutputLength;
    uint16_t MaxInputLength;
    uint16_t ReportDescriptor;
    uint16_t ReportDescriptorLength;
} HIDI2C_REGISTERS;

typedef enum _HIDI2C_RESULT
{
    HidI2cInvalid,
    HidI2cResetComplete,
    HidI2cData
} HIDI2C_RESULT;

int HidI2cParseDescriptor(const uint8_t *Bytes, size_t Size, HIDI2C_REGISTERS *Registers);

/* On HidI2cData the payload aliases Bytes. Trailing bus padding is excluded. */
HIDI2C_RESULT HidI2cParseInput(const uint8_t *Bytes, size_t Size,
                              const uint8_t **Payload, size_t *Length);

/* Return bytes to transmit, or zero on failure. Buffers must not overlap.
 * SetReport takes HID-class format, with byte zero set to the report ID
 * (zero for unnumbered reports). */
size_t HidI2cGetReport(const HIDI2C_REGISTERS *Registers, uint8_t Type, uint8_t Id,
                       uint8_t *Command, size_t Capacity);
size_t HidI2cSetReport(const HIDI2C_REGISTERS *Registers, uint8_t Type,
                       const uint8_t *Report, size_t Size, int DirectOutput,
                       uint8_t *Command, size_t Capacity);

typedef struct _HIDI2C_CONNECTION
{
    uint32_t Speed;
    uint16_t Address;
    uint8_t TenBit;
    uint8_t Controller;
} HIDI2C_CONNECTION;

int HidI2cParseResources(const uint8_t *Bytes, size_t Size, HIDI2C_CONNECTION *Connection);
