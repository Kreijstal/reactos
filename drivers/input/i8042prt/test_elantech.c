/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host test of the actual ISR packet decoder and timer logic. Run with
 * cc -std=c11 -Wall -Wextra -Werror test_elantech.c -o /tmp/test_elantech && /tmp/test_elantech
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t BOOLEAN, UCHAR, *PUCHAR;
typedef int8_t SCHAR;
typedef uint16_t USHORT;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef int32_t LONG;
typedef const char *PCSTR;
#define VOID void
#define IN
#define CONST const
#define TRUE 1
#define FALSE 0
#define ASSERT assert
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlZeroMemory(p,n) memset(p,0,n)
#define RtlCopyMemory memcpy
#define RtlCompareMemory(a,b,n) (memcmp(a,b,n) == 0 ? (n) : 0)
#define max(a,b) ((a) > (b) ? (a) : (b))
#define min(a,b) ((a) < (b) ? (a) : (b))
#define TRACE_(...)
static void Ignore(PCSTR Format, ...) { (void)Format; }
#define DPRINT1 Ignore
#define ELANTECH_HOST_TEST
#include "../../../sdk/include/reactos/drivers/touchpad.h"
#include "elantech.h"

enum { MouseIdle, XMovement, TimeoutCancel, Elantech, GenericPS2,
       ExpectingReset, ExpectingSetResolutionDefaultACK, WHEELMOUSE_I8042_HARDWARE };
enum { MOUSE_MOVE_RELATIVE = 0, MOUSE_LEFT_BUTTON_DOWN = 1, MOUSE_RIGHT_BUTTON_DOWN = 4,
       MOUSE_MIDDLE_BUTTON_DOWN = 16, MOUSE_WHEEL = 0x400, WHEEL_DELTA = 120 };
enum { MOUSE_PRESENT = 1, MOU_ENAB = 0xf4, MOUSE_ACK = 0xfa, MOUSE_NACK = 0xfe,
       MOU_CMD_RESET = 0xff };

typedef struct
{
    ULONG RawButtons, Flags;
    union { ULONG Buttons; struct { USHORT ButtonFlags, ButtonData; }; };
    LONG LastX, LastY;
} MOUSE_INPUT_DATA, *PMOUSE_INPUT_DATA;

typedef struct { struct { ULONG TouchpadScroll; } Settings; ULONG Flags; } PORT;
typedef struct
{
    struct { PORT *PortDeviceExtension; } Common;
    struct { void *CallContext; void (*IsrWritePort)(void *, UCHAR); void (*QueueMousePacket)(void *); } MouseHook;
    struct { ULONG MouseIdentifier, NumberOfButtons; } MouseAttributes;
    ULONG MouseType, MouseState, MouseResetState, MouseTimeoutState, MouseInBuffer;
    BOOLEAN MouseComplete;
    MOUSE_INPUT_DATA MouseBuffer[32];
    ELANTECH_EXTENSION ElantechData;
} MOUSE, *PI8042_MOUSE_EXTENSION;

static PORT Port;
static MOUSE Mouse;
static ULONGLONG Now;
static UCHAR Command;
static ULONGLONG KeQueryInterruptTime(void) { return Now; }
static void Write(void *Context, UCHAR Byte) { (void)Context; Command = Byte; }
static void Queue(void *Context)
{
    MOUSE *Device = Context;
    assert(++Device->MouseInBuffer < RTL_NUMBER_OF(Device->MouseBuffer));
}
static void i8042MouHandleButtons(MOUSE *Device, USHORT Mask)
{
    PMOUSE_INPUT_DATA Event = &Device->MouseBuffer[Device->MouseInBuffer];
    Event->ButtonFlags = Event->RawButtons & (Mask | MOUSE_WHEEL);
}
void ElantechStartDetection(PI8042_MOUSE_EXTENSION);
#include "elantech.c"

static void Reset(ULONG Firmware)
{
    Mouse = (MOUSE){ .Common = {&Port}, .MouseHook = {&Mouse, Write, Queue} };
    Port = (PORT){ .Settings = {TOUCHPAD_DEFAULT} };
    Now = 0;
    if (Firmware)
    {
        ElantechStartDetection(&Mouse);
        Mouse.ElantechData.FwVersion = Firmware;
        assert(ElantechSetProperties(&Mouse.ElantechData));
    }
}

static void Reply(UCHAR A, UCHAR B, UCHAR C)
{
    ElantechInitIsr(&Mouse, A);
    ElantechInitIsr(&Mouse, B);
    ElantechInitIsr(&Mouse, C);
}

static void Ack(const UCHAR *Bytes, size_t Count)
{
    for (size_t i = 0; i < Count; ++i)
    {
        assert(Command == Bytes[i]);
        ElantechInitIsr(&Mouse, 0xfa);
    }
}
#define ACK(...) Ack((UCHAR[]){__VA_ARGS__}, sizeof((UCHAR[]){__VA_ARGS__}))

static void TestDetection(void)
{
    Reset(0);
    ElantechKnock(&Mouse);
    Reply(0xfe, 0xfe, 0xfe);
    assert(Command == 0xe8 && Mouse.MouseResetState == ExpectingSetResolutionDefaultACK);

    Reset(0);
    ElantechStartDetection(&Mouse);
    ACK(0xe6, 0xe8, 0, 0xe8, 0, 0xe8, 0, 0xe8, 1, 0xe9);
    Reply(0, 0, 0);
    assert(Mouse.ElantechData.Failed && Mouse.MouseType == GenericPS2 && Command == 0xff);

    Reset(0);
    ElantechKnock(&Mouse);
    ACK(0xf6, 0xf5, 0xe6, 0xe6, 0xe6, 0xe9);
    Reply(0x3c, 3, 0xc8);
    ACK(0xe6, 0xe8, 0, 0xe8, 0, 0xe8, 0, 0xe8, 1, 0xe9);
    Reply(0x38, 0x1f, 0x17);
    ACK(0xf8, 2, 0xe9);
    Reply(0, 16, 8);
    ACK(0xf8, 3, 0xe9);
    Reply(0, 0, 0);
    ACK(0xf8, 0, 0xe9);
    Reply(7, 0xd0, 0);
    ACK(0xf8, 0, 0xf8, 7, 0xf8, 0, 0xf8, 1, 0xe6, 0xf4);
    assert(Mouse.MouseType == Elantech && Mouse.ElantechData.EdgeStart == 1840);
    assert(Mouse.ElantechData.HwVersion == 4 && (Port.Flags & MOUSE_PRESENT));
}

static void Packet(const UCHAR *Data, size_t Length)
{
    assert(Length == Mouse.ElantechData.PacketSize);
    for (size_t i = 0; i < Length; ++i)
        ElantechMouHandle(&Mouse, Data[i]);
    assert(Mouse.MouseState == MouseIdle);
}
#define PACKET(...) Packet((UCHAR[]){__VA_ARGS__}, sizeof((UCHAR[]){__VA_ARGS__}))

static void CheckWheel(ULONG Index, LONG Delta)
{
    PMOUSE_INPUT_DATA Event = &Mouse.MouseBuffer[Index];
    assert(Mouse.MouseInBuffer == Index + 1);
    assert(!Event->LastX && !Event->LastY);
    assert(Event->ButtonFlags == MOUSE_WHEEL && (int16_t)Event->ButtonData == Delta);
}

static void TestOlderPads(void)
{
    Reset(0x020022);
    PACKET(0x98, 0, 1, 1);
    PACKET(0x98, 0, 1, 16);
    CheckWheel(0, 120);

    /* Only the second contact moves on v2 and v3. */
    Reset(0x020800);
    PACKET(0x84, 100, 100, 2, 120, 110);
    PACKET(0x84, 100, 100, 2, 120, 125);
    CheckWheel(0, 120);

    Reset(0x050001);
    PACKET(0x8c, 3, 0, 12, 2, 220); /* Orphan tail */
    PACKET(0x84, 2, 0, 2, 2, 0);
    PACKET(0x8c, 3, 0, 12, 2, 0);
    PACKET(0x8c, 3, 0, 12, 2, 210); /* Repeated tail */
    PACKET(0x84, 2, 0, 2, 2, 0);
    PACKET(0x8c, 3, 0, 12, 2, 120);
    CheckWheel(0, 120);
    assert(Mouse.ElantechData.TwoFingerReports == 2);
}

static void TwoContacts(void)
{
    PACKET(0, 1, 0, 0x10, 0, 0);
    PACKET(0, 1, 244, 0x31, 2, 188);
    PACKET(0, 3, 0, 0x10, 0, 0);
    PACKET(0, 3, 32, 0x51, 3, 132);
}

static void TestV4(void)
{
    Reset(0x381f17);
    TwoContacts();
    PACKET(0x20, 0, 90, 0x52, 0, -90); /* Stationary midpoint */
    PACKET(0x20, 0, 0, 0x52, 0, 119);
    assert(!Mouse.MouseInBuffer);
    PACKET(0x20, 0, 0, 0x52, 0, 1);
    CheckWheel(0, 120);
    PACKET(0x20, 0, -60, 0x52, 0, -60);
    CheckWheel(1, -120);
    PACKET(0, 2, 0, 0x10, 0, 0);
    PACKET(0x40, 16, 0, 0x12, 0, 0);
    assert(Mouse.MouseInBuffer == 3 && Mouse.MouseBuffer[2].LastX == 2);

    Reset(0x381f17);
    Port.Settings.TouchpadScroll &= ~TOUCHPAD_TWO_FINGER;
    TwoContacts();
    PACKET(0x20, 0, 60, 0x52, 0, 60);
    assert(!Mouse.MouseInBuffer);
}

static void TestEdge(void)
{
    Reset(0x381f17);
    Port.Settings.TouchpadScroll = TOUCHPAD_RIGHT_EDGE | TOUCHPAD_NATURAL |
                                   (9 << TOUCHPAD_SPEED_SHIFT);
    Mouse.ElantechData.EdgeStart = 1840;
    PACKET(0, 7, 40, 0x31, 2, 188); /* X = 1832, outside strip */
    PACKET(0x20, 32, -40, 0x12, 0, 0);
    assert(!Mouse.ElantechData.EdgeScroll && Mouse.MouseBuffer[0].LastX == 4);
    PACKET(0, 0, 0, 0x10, 0, 0);
    PACKET(0, 7, 48, 0x31, 2, 188); /* New contact at X = 1840 */
    PACKET(0x20, 0, -60, 0x12, 0, 0);
    CheckWheel(1, 120);
    PACKET(0x20, 0, -60, 0x12, 0, 0);
    CheckWheel(2, 240);
    PACKET(0x21, 0, -60, 0x12, 0, 0); /* Click and drag */
    assert(!Mouse.ElantechData.EdgeScroll && Mouse.MouseBuffer[3].LastY == 7);
}

static void Flick(void)
{
    Reset(0x381f17);
    Port.Settings.TouchpadScroll |= TOUCHPAD_INERTIA;
    TwoContacts();
    PACKET(0x20, 0, -60, 0x52, 0, -60);
    Now += 300000;
    PACKET(0x20, 0, -60, 0x52, 0, -60);
    Now += 300000;
    PACKET(0, 0, 0, 0x10, 0, 0);
}

static void TestInertia(void)
{
    MOUSE_INPUT_DATA Wheel = {0};
    LONG Delay;
    Flick();
    Delay = ElantechScrollTick(&Mouse, &Wheel);
    assert(Delay == 350000 && !Wheel.ButtonFlags);
    for (int i = 0; i < 3; ++i)
    {
        Now += Delay;
        Wheel.Buttons = 0;
        Delay = ElantechScrollTick(&Mouse, &Wheel);
        assert(Wheel.ButtonFlags == MOUSE_WHEEL && (int16_t)Wheel.ButtonData == -120);
    }
    assert(!Delay && Mouse.ElantechData.WheelReports == 5);

    Flick();
    PACKET(0, 1, 244, 0x31, 2, 188); /* A new touch must cancel all pending ticks. */
    Now += 350000;
    Wheel.Buttons = 0;
    assert(!ElantechScrollTick(&Mouse, &Wheel) && !Wheel.ButtonFlags);
    Flick();
    Now += 2000000; /* Never replay a stale timer after a stall. */
    assert(!ElantechScrollTick(&Mouse, &Wheel) && !Wheel.ButtonFlags);
}

int main(void)
{
    TestDetection();
    TestOlderPads();
    TestV4();
    TestEdge();
    TestInertia();
    puts("Elantech detection, v1-v4 gestures, edge and inertia passed");
    return 0;
}
