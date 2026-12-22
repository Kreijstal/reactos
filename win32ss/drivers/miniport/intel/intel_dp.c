/*
 * PROJECT:     ReactOS Intel HD Graphics (Broadwell) miniport
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     DisplayPort AUX channel, link training, and the GMBUS I2C controller
 * COPYRIGHT:   Copyright (c) 2006-2024 Intel Corporation (Linux drivers/gpu/drm/i915:
 *              intel_dp_aux.c, intel_dp_link_training.c, intel_ddi_buf_trans.c, intel_gmbus.c)
 *              Copyright 2026 Kreijstal
 */

#include "intel.h"

/* DPCD */
#define DP_MAX_DOWNSPREAD       0x003
#define DP_LINK_BW_SET          0x100
#define DP_TRAINING_PATTERN     0x102
#define DP_TRAINING_LANE0       0x103
#define DP_DOWNSPREAD_CTRL      0x107
#define DP_LANE0_1_STATUS       0x202

/* Address and data dwords of the 9 or 10 swing and emphasis levels of a DDI */
static const ULONG TransEdp[] =
{
    0x00FFFFFF, 0x00000012, 0x00EBAFFF, 0x00020011, 0x00C71FFF, 0x0006000F,
    0x00AAAFFF, 0x000E000A, 0x00FFFFFF, 0x00020011, 0x00DB6FFF, 0x0005000F,
    0x00BEEFFF, 0x000A000C, 0x00FFFFFF, 0x0005000F, 0x00DB6FFF, 0x000A000C,
};
static const ULONG TransDp[] =
{
    0x00FFFFFF, 0x0007000E, 0x00D75FFF, 0x000E000A, 0x00BEFFFF, 0x00140006,
    0x80B2CFFF, 0x001B0002, 0x00FFFFFF, 0x000E000A, 0x00DB6FFF, 0x00160005,
    0x80C71FFF, 0x001A0002, 0x00F7DFFF, 0x00180004, 0x80D75FFF, 0x001B0002,
};
static const ULONG TransHdmi[] =
{
    0x00FFFFFF, 0x0007000E, 0x00D75FFF, 0x000E000A, 0x00BEFFFF, 0x00140006,
    0x00FFFFFF, 0x0009000D, 0x00FFFFFF, 0x000E000A, 0x00D7FFFF, 0x00140006,
    0x80CB2FFF, 0x001B0002, 0x00FFFFFF, 0x00140006, 0x80E79FFF, 0x001B0002,
    0x80FFFFFF, 0x001B0002,
};

VOID
IntelLoadBufTrans(PINTEL_GPU Gpu, INTEL_OUTPUT *Output)
{
    const ULONG *Table;
    ULONG i, Level;

    if (Output->Type == OutputHdmi)
    {
        /* Entry 9 is the one TMDS modes use */
        Level = Output->Vbt ? Output->Vbt->HdmiLevel : 7;
        IntelWrite(Gpu, DDI_BUF_TRANS(Output->Port, 18), TransHdmi[2 * Level]);
        IntelWrite(Gpu, DDI_BUF_TRANS(Output->Port, 19), TransHdmi[2 * Level + 1]);
        return;
    }
    if (Output->Type == OutputEdp && Gpu->HasFirmwareTrans)
        Table = Gpu->FirmwareTrans;     /* the board's own values */
    else if (Output->Type == OutputEdp && Gpu->Vbt.LowVswing)
        Table = TransEdp;
    else
        Table = TransDp;
    for (i = 0; i < 18; ++i)
        IntelWrite(Gpu, DDI_BUF_TRANS(Output->Port, i), Table[i]);
}

/* One AUX transaction. Returns the reply length, or 0 on failure. */
static ULONG
AuxTransfer(PINTEL_GPU Gpu, ULONG Aux, const UCHAR *Send, ULONG SendSize, PUCHAR Reply, ULONG ReplySize)
{
    ULONG Ctl = AUX_CTL(Aux), Control, Status = 0, Value, i, Try, Size;
    ULONG Divider = (Aux == 0 ? Gpu->CdClk : Gpu->RawClk) / 2000;

    if (IntelRead(Gpu, Ctl) & AUX_SEND_BUSY)
    {
        if (!IntelWait(Gpu, Ctl, AUX_SEND_BUSY, 0, 3))
            return 0;
    }
    Control = AUX_SEND_BUSY | AUX_DONE | AUX_TIMEOUT | AUX_RECEIVE_ERROR | AUX_TIMEOUT_600US |
              AUX_SIZE(SendSize) | AUX_PRECHARGE(3) | Divider;

    for (Try = 0; Try < 5; ++Try)
    {
        for (i = 0; i < SendSize; i += 4)
        {
            Value = Send[i] << 24;
            if (i + 1 < SendSize) Value |= Send[i + 1] << 16;
            if (i + 2 < SendSize) Value |= Send[i + 2] << 8;
            if (i + 3 < SendSize) Value |= Send[i + 3];
            IntelWrite(Gpu, Ctl + 4 + i, Value);
        }
        IntelWrite(Gpu, Ctl, Control);
        for (i = 0; i < 1000; ++i)
        {
            Status = IntelRead(Gpu, Ctl);
            if (!(Status & AUX_SEND_BUSY))
                break;
            IntelStallUs(10);
        }
        IntelWrite(Gpu, Ctl, (Status & ~AUX_SEND_BUSY) | AUX_DONE | AUX_TIMEOUT | AUX_RECEIVE_ERROR);
        if (Status & (AUX_SEND_BUSY | AUX_TIMEOUT))
            continue;
        if (Status & AUX_RECEIVE_ERROR)
        {
            IntelStallUs(400);
            continue;
        }
        if (Status & AUX_DONE)
            break;
    }
    if (Try == 5)
        return 0;

    Size = (Status >> 20) & 0x1f;
    if (Size == 0 || Size > 20)
        return 0;
    if (Size > ReplySize)
        Size = ReplySize;
    for (i = 0; i < Size; ++i)
        Reply[i] = (UCHAR)(IntelRead(Gpu, Ctl + 4 + (i & ~3)) >> (24 - 8 * (i & 3)));
    return Size;
}

/* A request with retries while the sink defers. Command is the upper nibble. */
static BOOLEAN
AuxRequest(PINTEL_GPU Gpu, ULONG Aux, UCHAR Command, ULONG Address, PUCHAR Data, ULONG Length)
{
    UCHAR Message[20], Reply[20];
    BOOLEAN IsRead = (Command & 1) != 0;
    ULONG Try, i, Size, HeaderSize = Length ? 4 : 3;

    for (Try = 0; Try < 32; ++Try)
    {
        Message[0] = (UCHAR)(Command << 4 | ((Address >> 16) & 0xf));
        Message[1] = (UCHAR)(Address >> 8);
        Message[2] = (UCHAR)Address;
        Message[3] = (UCHAR)(Length - 1);
        if (!IsRead)
            for (i = 0; i < Length; ++i)
                Message[4 + i] = Data[i];
        Size = AuxTransfer(Gpu, Aux, Message, HeaderSize + (IsRead ? 0 : Length), Reply, sizeof(Reply));
        if (!Size)
            return FALSE;
        /* Bits 5:4 are the native reply, 7:6 the I2C one; 2 defers in both */
        if ((Reply[0] & 0x30) == 0x20 || (Reply[0] & 0xc0) == 0x80)
        {
            IntelStallUs(500);
            continue;
        }
        if (Reply[0] & 0xf0)
            return FALSE;
        if (IsRead)
        {
            if (Size < 1 + Length)
                return FALSE;
            for (i = 0; i < Length; ++i)
                Data[i] = Reply[1 + i];
        }
        return TRUE;
    }
    return FALSE;
}

BOOLEAN
IntelDpcdRead(PINTEL_GPU Gpu, ULONG Aux, ULONG Address, PUCHAR Data, ULONG Length)
{
    return AuxRequest(Gpu, Aux, 9, Address, Data, Length);
}

BOOLEAN
IntelDpcdWrite(PINTEL_GPU Gpu, ULONG Aux, ULONG Address, const UCHAR *Data, ULONG Length)
{
    return AuxRequest(Gpu, Aux, 8, Address, (PUCHAR)Data, Length);
}

BOOLEAN
IntelAuxReadEdid(PINTEL_GPU Gpu, ULONG Aux, PUCHAR Edid)
{
    ULONG Block, Offset, Try;
    UCHAR Start;

    RtlZeroMemory(Edid, 256);
    for (Block = 0; Block < 2; ++Block)
    {
        for (Try = 0; Try < 3; ++Try)
        {
            UCHAR Sum = 0;

            /* 4 and 5: I2C write and read with "middle of transaction" set */
            Start = (UCHAR)(Block * 128);
            if (!AuxRequest(Gpu, Aux, 4, 0x50, &Start, 1))
                return Block != 0;
            for (Offset = 0; Offset < 128; Offset += 16)
                if (!AuxRequest(Gpu, Aux, 5, 0x50, Edid + Block * 128 + Offset, 16))
                    break;
            /* An address only read without the bit ends the transaction */
            AuxRequest(Gpu, Aux, 1, 0x50, &Start, 0);
            if (Offset < 128)
                continue;
            for (Offset = 0; Offset < 128; ++Offset)
                Sum += Edid[Block * 128 + Offset];
            if (!Sum && (Block || IntelEdidValid(Edid)))
                break;
        }
        if (Try == 3)
        {
            if (!Block)
                return FALSE;
            Edid[126] = 0;
            return TRUE;
        }
        if (!Edid[126])
            break;
    }
    return TRUE;
}

/* GMBUS *********************************************************************/

static BOOLEAN
GmbusWait(PINTEL_GPU Gpu, ULONG Mask)
{
    ULONG i, Status;

    for (i = 0; i < 5000; ++i)
    {
        Status = IntelRead(Gpu, GMBUS2);
        if (Status & GMBUS_NAK)
            return FALSE;
        if (Status & Mask)
            return TRUE;
        IntelStallUs(10);
    }
    return FALSE;
}

BOOLEAN
IntelGmbusReadEdid(PINTEL_GPU Gpu, UCHAR Pin, PUCHAR Edid)
{
    ULONG Block, i, j, Value, Try;
    BOOLEAN Ok = FALSE;

    if (!Pin)
        return FALSE;
    RtlZeroMemory(Edid, 256);
    for (Try = 0; Try < 3 && !Ok; ++Try)
    {
        Ok = TRUE;
        IntelWrite(Gpu, GMBUS4, 0);
        IntelWrite(Gpu, GMBUS5, 0);
        IntelWrite(Gpu, GMBUS0, Pin);   /* 100 kHz */
        for (Block = 0; Block < 2 && Ok; ++Block)
        {
            UCHAR Sum = 0;

            IntelWrite(Gpu, GMBUS1, GMBUS_SW_RDY | GMBUS_CYCLE_WAIT | GMBUS_CYCLE_INDEX |
                                    128 << 16 | (Block * 128) << 8 | 0x50 << 1 | 1);
            for (i = 0; i < 128 && Ok; i += 4)
            {
                Ok = GmbusWait(Gpu, GMBUS_HW_RDY);
                if (!Ok)
                    break;
                Value = IntelRead(Gpu, GMBUS3);
                for (j = 0; j < 4; ++j)
                {
                    Edid[Block * 128 + i + j] = (UCHAR)(Value >> (8 * j));
                    Sum += (UCHAR)(Value >> (8 * j));
                }
            }
            if (Ok)
                Ok = GmbusWait(Gpu, GMBUS_HW_WAIT);
            if (Ok && (Sum || (!Block && !IntelEdidValid(Edid))))
                Ok = FALSE;
            if (Ok && !Edid[126])
                break;
        }
        /* Stop, and clear a NAK by toggling the interrupt clear bit */
        IntelWrite(Gpu, GMBUS1, GMBUS_CYCLE_STOP | GMBUS_SW_RDY);
        IntelWait(Gpu, GMBUS2, GMBUS_ACTIVE, 0, 10);
        if (!Ok)
        {
            IntelWrite(Gpu, GMBUS1, GMBUS_SW_CLR_INT);
            IntelWrite(Gpu, GMBUS1, 0);
        }
        IntelWrite(Gpu, GMBUS0, 0);
    }
    return Ok;
}

/* LINK TRAINING *************************************************************/

/* The buffer entry for a voltage swing and pre-emphasis */
static ULONG
SignalLevel(ULONG Swing, ULONG Emphasis)
{
    static const UCHAR First[3] = {0, 4, 7};
    static const UCHAR MaxEmphasis[3] = {3, 2, 1};

    if (Swing > 2)
        Swing = 2;
    if (Emphasis > MaxEmphasis[Swing])
        Emphasis = MaxEmphasis[Swing];
    return First[Swing] + Emphasis;
}

typedef struct
{
    ULONG Swing, Emphasis;
} DRIVE;

static BOOLEAN
SetPattern(PINTEL_GPU Gpu, INTEL_OUTPUT *Output, ULONG Pattern, const DRIVE *Drive, BOOLEAN PatternChanged)
{
    ULONG Port = Output->Port, Aux = Output->Vbt ? Output->Vbt->AuxPort : Port, i, Value;
    UCHAR Data[5], Lane;
    static const ULONG HwPattern[4] = {DP_TP_NORMAL, DP_TP_PAT1, DP_TP_PAT2, DP_TP_PAT3};

    Value = IntelRead(Gpu, DDI_BUF_CTL(Port)) & ~DDI_BUF_LEVEL(0xf);
    IntelWrite(Gpu, DDI_BUF_CTL(Port), Value | DDI_BUF_LEVEL(SignalLevel(Drive->Swing, Drive->Emphasis)));
    if (PatternChanged)
    {
        Value = IntelRead(Gpu, DP_TP_CTL(Port)) & ~DP_TP_PAT_MASK;
        IntelWrite(Gpu, DP_TP_CTL(Port), Value | HwPattern[Pattern]);
        IntelRead(Gpu, DP_TP_CTL(Port));
    }

    /* Bits 2 and 5: the maximum is reached */
    Lane = (UCHAR)(Drive->Swing | Drive->Emphasis << 3);
    if (Drive->Swing == 2)
        Lane |= 1 << 2;
    if (Drive->Swing + Drive->Emphasis >= 3)
        Lane |= 1 << 5;
    Data[0] = (UCHAR)(Pattern | 0x20);          /* scrambling off */
    for (i = 0; i < Output->Lanes; ++i)
        Data[1 + i] = Lane;
    return PatternChanged ?
        IntelDpcdWrite(Gpu, Aux, DP_TRAINING_PATTERN, Data, 1 + Output->Lanes) :
        IntelDpcdWrite(Gpu, Aux, DP_TRAINING_LANE0, Data + 1, Output->Lanes);
}

/* What the sink asks for: the highest request of the lanes */
static VOID
AdjustDrive(const UCHAR *Status, ULONG Lanes, DRIVE *Drive)
{
    ULONG i;

    Drive->Swing = Drive->Emphasis = 0;
    for (i = 0; i < Lanes; ++i)
    {
        UCHAR Request = Status[4 + i / 2] >> (4 * (i & 1));

        Drive->Swing = max(Drive->Swing, (ULONG)(Request & 3));
        Drive->Emphasis = max(Drive->Emphasis, (ULONG)(Request >> 2) & 3);
    }
    if (Drive->Swing > 2)
        Drive->Swing = 2;
    if (Drive->Swing + Drive->Emphasis > 3)
        Drive->Emphasis = 3 - Drive->Swing;
}

static BOOLEAN
LanesHave(const UCHAR *Status, ULONG Lanes, UCHAR Bits)
{
    ULONG i;

    for (i = 0; i < Lanes; ++i)
        if (((Status[i / 2] >> (4 * (i & 1))) & Bits) != Bits)
            return FALSE;
    return TRUE;
}

/*
 * Trains the link at Output->LinkRate and Lanes. The port clock must run. On
 * return the port sends idle patterns; IntelDpTrainEnd lets the pixels through.
 */
BOOLEAN
IntelDpTrain(PINTEL_GPU Gpu, INTEL_OUTPUT *Output)
{
    ULONG Port = Output->Port, Aux = Output->Vbt ? Output->Vbt->AuxPort : Port;
    ULONG Value, Try, SameSwing = 0, Pattern;
    BOOLEAN Enhanced = (Output->Dpcd[2] & 0x80) != 0;
    UCHAR Status[6], Data[2];
    DRIVE Drive = {0, 0}, Next;

    /* Stop what runs, then send pattern 1 */
    Value = IntelRead(Gpu, DP_TP_CTL(Port));
    if (Value & DP_TP_ENABLE)
    {
        ULONG Buf = IntelRead(Gpu, DDI_BUF_CTL(Port));

        if (Buf & DDI_BUF_ENABLE)
        {
            IntelWrite(Gpu, DDI_BUF_CTL(Port), Buf & ~DDI_BUF_ENABLE);
            IntelWrite(Gpu, DP_TP_CTL(Port), Value & ~DP_TP_ENABLE);
            IntelWait(Gpu, DDI_BUF_CTL(Port), DDI_BUF_IS_IDLE, DDI_BUF_IS_IDLE, 2);
        }
        else
            IntelWrite(Gpu, DP_TP_CTL(Port), Value & ~DP_TP_ENABLE);
    }
    IntelWrite(Gpu, DP_TP_CTL(Port), DP_TP_ENABLE | DP_TP_PAT1 | (Enhanced ? DP_TP_ENHANCED : 0));
    IntelRead(Gpu, DP_TP_CTL(Port));
    Value = IntelRead(Gpu, DDI_BUF_CTL(Port)) & (DDI_BUF_REVERSAL | DDI_A_4_LANES);
    IntelWrite(Gpu, DDI_BUF_CTL(Port), Value | DDI_BUF_ENABLE | DDI_BUF_WIDTH(Output->Lanes));
    IntelRead(Gpu, DDI_BUF_CTL(Port));
    IntelStallUs(600);

    Data[0] = (UCHAR)(Output->LinkRate / 27000);
    Data[1] = (UCHAR)(Output->Lanes | (Enhanced ? 0x80 : 0));
    if (!IntelDpcdWrite(Gpu, Aux, DP_LINK_BW_SET, Data, 2))
        return FALSE;
    Data[0] = 0;                        /* no spread spectrum */
    Data[1] = 1;                        /* 8b/10b */
    IntelDpcdWrite(Gpu, Aux, DP_DOWNSPREAD_CTRL, Data, 2);

    /* Clock recovery */
    if (!SetPattern(Gpu, Output, 1, &Drive, TRUE))
        return FALSE;
    for (Try = 0; ; ++Try)
    {
        IntelStallUs(100);
        if (!IntelDpcdRead(Gpu, Aux, DP_LANE0_1_STATUS, Status, 6))
            return FALSE;
        if (LanesHave(Status, Output->Lanes, 1))
            break;
        AdjustDrive(Status, Output->Lanes, &Next);
        SameSwing = Next.Swing == Drive.Swing ? SameSwing + 1 : 0;
        if (Try == 80 || SameSwing == 5)
            return FALSE;
        Drive = Next;
        if (!SetPattern(Gpu, Output, 1, &Drive, FALSE))
            return FALSE;
    }

    /* Channel equalization, with pattern 3 for HBR2 and sinks that know it */
    Pattern = Output->LinkRate == 540000 && (Output->Dpcd[2] & 0x40) ? 3 : 2;
    if (!SetPattern(Gpu, Output, Pattern, &Drive, TRUE))
        return FALSE;
    for (Try = 0; Try < 6; ++Try)
    {
        ULONG Interval = Output->Dpcd[0xe] & 0x7f;

        IntelStallUs(Interval ? min(Interval, 4) * 4000 : 400);
        if (!IntelDpcdRead(Gpu, Aux, DP_LANE0_1_STATUS, Status, 6) ||
            !LanesHave(Status, Output->Lanes, 1))
            return FALSE;
        if (LanesHave(Status, Output->Lanes, 7) && (Status[2] & 1))
        {
            /* The pipe may only be enabled while the port sends idle patterns.
             * DDI A, which has nothing but the panel, has no status for them. */
            Value = IntelRead(Gpu, DP_TP_CTL(Port)) & ~DP_TP_PAT_MASK;
            IntelWrite(Gpu, DP_TP_CTL(Port), Value | DP_TP_IDLE);
            if (Port != 0)
                IntelWait(Gpu, DP_TP_STATUS(Port), DP_TP_IDLE_DONE, DP_TP_IDLE_DONE, 2);
            return TRUE;
        }
        AdjustDrive(Status, Output->Lanes, &Drive);
        if (!SetPattern(Gpu, Output, Pattern, &Drive, FALSE))
            return FALSE;
    }
    return FALSE;
}

VOID
IntelDpTrainEnd(PINTEL_GPU Gpu, INTEL_OUTPUT *Output)
{
    ULONG Port = Output->Port, Aux = Output->Vbt ? Output->Vbt->AuxPort : Port, Value;
    UCHAR Zero = 0;

    IntelDpcdWrite(Gpu, Aux, DP_TRAINING_PATTERN, &Zero, 1);
    Value = IntelRead(Gpu, DP_TP_CTL(Port)) & ~DP_TP_PAT_MASK;
    IntelWrite(Gpu, DP_TP_CTL(Port), Value | DP_TP_NORMAL);
}
