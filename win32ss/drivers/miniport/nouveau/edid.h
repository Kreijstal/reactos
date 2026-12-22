/* SPDX-License-Identifier: GPL-2.0-or-later
 * EDID 1.x base block parsing (VESA E-EDID). Header-only, shared with the
 * host tests. ULONG is 32 bits.
 */
#pragma once

#define EDID_BLOCK 128

typedef struct
{
    ULONG Clock;        /* kHz */
    ULONG HActive, HFront, HSync, HBlank;
    ULONG VActive, VFront, VSync, VBlank;
    BOOLEAN HSyncPositive, VSyncPositive, Interlaced;
} NV_MODE;

typedef struct
{
    char Vendor[4];
    USHORT Product;
    ULONG Serial;
    UCHAR Version, Revision;
    BOOLEAN Digital;
    UCHAR Extensions;
    NV_MODE Preferred;  /* first detailed timing descriptor */
    ULONG MinVRate, MaxVRate, MinHRateKhz, MaxHRateKhz, MaxClockKhz;
    char Name[14];
    char SerialText[14];
} NV_EDID;

static BOOLEAN
EdidHeaderValid(const UCHAR *E)
{
    static const UCHAR Header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    ULONG i;
    for (i = 0; i < 8; i++)
        if (E[i] != Header[i])
            return FALSE;
    return TRUE;
}

static BOOLEAN
EdidChecksumValid(const UCHAR *E)
{
    UCHAR Sum = 0;
    ULONG i;
    for (i = 0; i < EDID_BLOCK; i++)
        Sum += E[i];
    return Sum == 0;
}

static VOID
EdidText(const UCHAR *D, char *Out)
{
    ULONG i;
    for (i = 0; i < 13 && D[i] != 0x0a; i++)
        Out[i] = (D[i] >= 0x20 && D[i] < 0x7f) ? (char)D[i] : '?';
    while (i && Out[i - 1] == ' ')
        i--;
    Out[i] = 0;
}

/* 18-byte detailed timing descriptor; FALSE for a display descriptor. */
static BOOLEAN
EdidDetailedTiming(const UCHAR *D, NV_MODE *M)
{
    ULONG Clock = D[0] | (ULONG)D[1] << 8;
    if (!Clock)
        return FALSE;
    M->Clock = Clock * 10;
    M->HActive = D[2] | (ULONG)(D[4] & 0xf0) << 4;
    M->HBlank = D[3] | (ULONG)(D[4] & 0x0f) << 8;
    M->VActive = D[5] | (ULONG)(D[7] & 0xf0) << 4;
    M->VBlank = D[6] | (ULONG)(D[7] & 0x0f) << 8;
    M->HFront = D[8] | (ULONG)(D[11] & 0xc0) << 2;
    M->HSync = D[9] | (ULONG)(D[11] & 0x30) << 4;
    M->VFront = (D[10] >> 4) | (ULONG)(D[11] & 0x0c) << 2;
    M->VSync = (D[10] & 0x0f) | (ULONG)(D[11] & 0x03) << 4;
    M->Interlaced = !!(D[17] & 0x80);
    /* Digital separate sync carries both polarities; others default low. */
    M->HSyncPositive = (D[17] & 0x18) == 0x18 && (D[17] & 0x02);
    M->VSyncPositive = (D[17] & 0x18) == 0x18 && (D[17] & 0x04);
    return M->HActive && M->VActive && M->HFront + M->HSync <= M->HBlank &&
           M->VFront + M->VSync <= M->VBlank;
}

/* Parse a base block. Rejects a bad header, checksum or missing timing. */
static BOOLEAN
EdidParse(const UCHAR *E, ULONG Length, NV_EDID *Out)
{
    ULONG i, Id;
    BOOLEAN HavePreferred = FALSE;

    RtlZeroMemory(Out, sizeof(*Out));
    if (Length < EDID_BLOCK || !EdidHeaderValid(E) || !EdidChecksumValid(E) ||
        E[18] != 1)
        return FALSE;
    Id = (ULONG)E[8] << 8 | E[9];
    Out->Vendor[0] = (char)('@' + ((Id >> 10) & 0x1f));
    Out->Vendor[1] = (char)('@' + ((Id >> 5) & 0x1f));
    Out->Vendor[2] = (char)('@' + (Id & 0x1f));
    Out->Product = (USHORT)(E[10] | E[11] << 8);
    Out->Serial = E[12] | (ULONG)E[13] << 8 | (ULONG)E[14] << 16 | (ULONG)E[15] << 24;
    Out->Version = E[18];
    Out->Revision = E[19];
    Out->Digital = !!(E[20] & 0x80);
    Out->Extensions = E[126];

    for (i = 0; i < 4; i++)
    {
        const UCHAR *D = &E[54 + i * 18];
        if (D[0] | D[1])
        {
            if (!HavePreferred && EdidDetailedTiming(D, &Out->Preferred))
                HavePreferred = TRUE;
            continue;
        }
        switch (D[3])
        {
            case 0xfd: /* range limits; EDID 1.4 offset flags ignored */
                Out->MinVRate = D[5];
                Out->MaxVRate = D[6];
                Out->MinHRateKhz = D[7];
                Out->MaxHRateKhz = D[8];
                Out->MaxClockKhz = D[9] * 10000;
                break;
            case 0xfc:
                EdidText(&D[5], Out->Name);
                break;
            case 0xff:
                EdidText(&D[5], Out->SerialText);
                break;
        }
    }
    return HavePreferred;
}

static ULONG
NvModeRefresh(const NV_MODE *M)
{
    ULONGLONG Total = (ULONGLONG)(M->HActive + M->HBlank) * (M->VActive + M->VBlank);
    return Total ? (ULONG)(((ULONGLONG)M->Clock * 1000 + Total / 2) / Total) : 0;
}
