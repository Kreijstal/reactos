/* SPDX-License-Identifier: GPL-3.0-or-later
 * Host test for the AR3012 download sequence, without a radio or firmware.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define AR3012_HOST_TEST
#define BTHUSB_AR3012_BLOCK_SIZE 4096
typedef unsigned char UCHAR, BOOLEAN, *PUCHAR;
typedef unsigned short USHORT;
typedef unsigned long ULONG;
typedef wchar_t WCHAR;
typedef int NTSTATUS;
typedef struct { BOOLEAN Ar3012Reenumerating; } BTHUSB_DEVICE, *PBTHUSB_DEVICE;

#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_NOT_CONNECTED (-1)
#define STATUS_NO_SUCH_DEVICE (-2)
#define STATUS_CANCELLED (-3)
#define STATUS_IO_TIMEOUT (-4)
#define STATUS_INVALID_IMAGE_FORMAT (-5)
#define STATUS_DEVICE_DATA_ERROR (-6)
#define STATUS_NOT_SUPPORTED (-7)
#define STATUS_INSUFFICIENT_RESOURCES (-8)
#define STATUS_OBJECT_NAME_NOT_FOUND (-9)
#define NT_SUCCESS(s) ((s) >= 0)
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlStringCbPrintfW(buf, size, ...) swprintf(buf, (size)/sizeof(WCHAR), __VA_ARGS__)
#define RtlCopyMemory memcpy
#define ExAllocatePoolWithTag(pool, size, tag) malloc(size)
#define ExFreePoolWithTag(ptr, tag) free(ptr)
#define PAGED_CODE() ((void)0)
#define DPRINT1(...) ((void)0)
#define KeStallExecutionProcessor(us) assert((us) >= 50)
#define min(a,b) ((a) < (b) ? (a) : (b))

static NTSTATUS Ar3012Transfer(PBTHUSB_DEVICE, UCHAR, PUCHAR, ULONG);
static NTSTATUS BthUsbReadFirmware(const WCHAR *, ULONG, PUCHAR *, ULONG *);
#include "ar3012.c"

static struct
{
    BTHUSB_DEVICE Device;
    UCHAR Patch[20 + 4096 + 17], Config[20 + 94];
    const UCHAR *Image;
    ULONG Remaining, Writes, Files;
    UCHAR State, Clock, FailRequest;
    BOOLEAN MissingConfig, RejectPatch, Disconnect, FailBulk;
} Sim;

static void
Put32(PUCHAR Data, uint32_t Value)
{
    unsigned i;
    for (i = 0; i < 4; ++i)
        Data[i] = Value >> (8 * i);
}

static void
Reset(void)
{
    size_t i;
    memset(&Sim, 0, sizeof(Sim));
    for (i = 20; i < sizeof(Sim.Patch); ++i)
        Sim.Patch[i] = (UCHAR)(i * 3);
    Put32(Sim.Patch + 8, sizeof(Sim.Patch) - 20);
    Put32(Sim.Patch + 16, 4);
    Put32(Sim.Patch + sizeof(Sim.Patch) - 8, 0x01020201);
    Put32(Sim.Patch + sizeof(Sim.Patch) - 4, 17);
    Put32(Sim.Config + 8, sizeof(Sim.Config) - 20);
    Put32(Sim.Config + 16, 2);
}

static NTSTATUS
BthUsbReadFirmware(const WCHAR *Name, ULONG Max, PUCHAR *Buffer, ULONG *Length)
{
    const UCHAR *Image;
    static const WCHAR *ConfigNames[] =
    {
        L"ramps_0x01020201_26.dfu", L"ramps_0x01020201_40.dfu", L"ramps_0x01020201_19.dfu"
    };
    const WCHAR *Dir = L"\\SystemRoot\\System32\\drivers\\ar3k\\";

    assert(!wcsncmp(Dir, Name, wcslen(Dir)));
    Name += wcslen(Dir);
    Sim.Files++;
    if (!wcscmp(Name, L"AthrBT_0x01020201.dfu"))
    {
        assert(!(Sim.State & 0x80));
        Image = Sim.Patch;
        *Length = sizeof(Sim.Patch);
    }
    else
    {
        assert(Sim.Clock < 3 && !wcscmp(Name, ConfigNames[Sim.Clock]));
        if (Sim.MissingConfig)
            return STATUS_OBJECT_NAME_NOT_FOUND;
        Image = Sim.Config;
        *Length = sizeof(Sim.Config);
    }
    assert(*Length <= Max);
    *Buffer = malloc(*Length);
    assert(*Buffer);
    memcpy(*Buffer, Image, *Length);
    return STATUS_SUCCESS;
}

static NTSTATUS
Ar3012Transfer(PBTHUSB_DEVICE Dev, UCHAR Request, PUCHAR Buffer, ULONG Length)
{
    assert(Dev == &Sim.Device && !Dev->Ar3012Reenumerating);
    if (Request && Request == Sim.FailRequest)
        return STATUS_IO_TIMEOUT;
    switch (Request)
    {
        case 0x05:
            assert(Length == 1 && !Sim.Remaining);
            Buffer[0] = Sim.State;
            break;
        case 0x09:
            assert(Length == 20);
            memset(Buffer, 0, Length);
            Put32(Buffer, 0x01020201);
            Put32(Buffer + 4, 16);
            Buffer[12] = Sim.Clock;
            break;
        case 0x01:
            assert(Length == 20 && !Sim.Remaining);
            if (!(Sim.State & 0x80))
            {
                Sim.Image = Sim.Patch;
                Sim.Remaining = sizeof(Sim.Patch);
            }
            else
            {
                Sim.Image = Sim.Config;
                Sim.Remaining = sizeof(Sim.Config);
            }
            assert(!memcmp(Buffer, Sim.Image, Length));
            Sim.Remaining -= Length;
            Sim.Image += Length;
            Sim.Writes++;
            break;
        case 0:
            assert(Length && Length == min(Sim.Remaining, 4096));
            assert(!memcmp(Buffer, Sim.Image, Length));
            Sim.Writes++;
            if (Sim.FailBulk)
                return STATUS_DEVICE_DATA_ERROR;
            Sim.Image += Length;
            Sim.Remaining -= Length;
            if (!Sim.Remaining && !Sim.RejectPatch)
                Sim.State |= (Sim.State & 0x80) ? 0x40 : 0x80;
            break;
        case 0x07:
            assert(!Length && !Buffer && Sim.State == 0xc0);
            Sim.State = 0xce;
            Sim.Writes++;
            break;
        case 0x0a:
            assert(!Length && !Buffer && Sim.State == 0xce);
            Sim.Writes++;
            if (Sim.Disconnect)
                return STATUS_DEVICE_NOT_CONNECTED;
            break;
        default:
            abort();
    }
    return STATUS_SUCCESS;
}

static void
Check(NTSTATUS Expected, ULONG Writes, BOOLEAN Reenumerating)
{
    assert(BthUsbAr3012Initialize(&Sim.Device) == Expected);
    assert(Sim.Writes == Writes);
    assert(Sim.Device.Ar3012Reenumerating == Reenumerating);
}

int main(void)
{
    unsigned i;
    assert(BthUsbIsAr3012(0x13d3, 0x3362, 1));
    assert(BthUsbIsAr3012(0x0cf3, 0x3004, 0));
    assert(!BthUsbIsAr3012(0x13d3, 0x3362, 2));
    assert(!BthUsbIsAr3012(0x0cf3, 0x3000, 1));
    assert(!BthUsbIsAr3012(0x13d3, 0x5188, 1));
    assert(!BthUsbIsAr3012(0x8087, 0x0033, 1));
    for (i = 0; i < 3; ++i)
    {
        Reset();
        Sim.Clock = i;
        Sim.Disconnect = i == 2;
        Check(STATUS_SUCCESS, 7, TRUE);
        assert(Sim.Files == 2);
        Check(STATUS_SUCCESS, 7, TRUE);
    }
    Reset();
    Sim.State = 0x80;
    Check(STATUS_SUCCESS, 4, TRUE);
    assert(Sim.Files == 1);
    Reset();
    Sim.State = 0x0e;
    Check(STATUS_SUCCESS, 6, TRUE);
    Reset();
    Sim.State = 0xce;
    Check(STATUS_SUCCESS, 0, FALSE);
    assert(!Sim.Files);
    Reset();
    Sim.Clock = 3;
    Check(STATUS_SUCCESS, 0, FALSE);
    assert(!Sim.Files);
    Reset();
    Sim.MissingConfig = TRUE;
    Check(STATUS_SUCCESS, 0, FALSE);
    Reset();
    Sim.Config[16] = 4;
    Check(STATUS_SUCCESS, 0, FALSE);
    Reset();
    Sim.Patch[8]++;
    Check(STATUS_SUCCESS, 0, FALSE);
    Reset();
    Sim.Patch[sizeof(Sim.Patch) - 8]++;
    Check(STATUS_SUCCESS, 0, FALSE);
    Reset();
    Sim.Patch[sizeof(Sim.Patch) - 4] = 16;
    Check(STATUS_SUCCESS, 0, FALSE);
    Reset();
    for (i = 0; i < 28; i++)
    {
        UCHAR Tiny[28] = {0};
        Put32(Tiny + 8, i - 20);
        Put32(Tiny + 16, 4);
        assert(!Ar3012ValidImage(Tiny, i, 4, 0, 0));
    }
    Reset();
    Sim.FailRequest = 0x05;
    Check(STATUS_IO_TIMEOUT, 0, FALSE);
    Reset();
    Sim.FailBulk = TRUE;
    Check(STATUS_DEVICE_DATA_ERROR, 2, FALSE);
    Reset();
    Sim.RejectPatch = TRUE;
    Check(STATUS_DEVICE_DATA_ERROR, 3, FALSE);
    Reset();
    Sim.FailRequest = 0x07;
    Check(STATUS_IO_TIMEOUT, 5, FALSE);
    Reset();
    Sim.FailRequest = 0x0a;
    Check(STATUS_IO_TIMEOUT, 6, FALSE);
    puts("AR3012 firmware tests passed");
    return 0;
}
