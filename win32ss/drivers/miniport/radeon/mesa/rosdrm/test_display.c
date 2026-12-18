/* SPDX-License-Identifier: GPL-2.0-or-later
 * Which DC rosdrm sends its requests to on a desktop of several displays.
 * GDI and USER are replaced by a fake desktop of three displays: DISPLAY1
 * is driven by another driver, DISPLAY2 by radeonfb, DISPLAY3 is not on
 * the desktop. CreateDC("DISPLAY") is the desktop DC, which would give
 * every request to every display: rosdrm must use DISPLAY2's own DC.
 * Built and run under Wine by test-wine.sh (or alone: no other input).
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "xf86drm.h"
#include "rosdrm.h"
#include "rdrm_proto.h"

static int Failed;

#define EXPECT(expr) do { if (!(expr)) { \
    fprintf(stderr, "test_display: line %d: %s\n", __LINE__, #expr); ++Failed; } } while (0)

/* Fake DC handles: 1..3 are DISPLAYn, 0x100 is the desktop. */
#define DESKTOP_DC ((HDC)(uintptr_t)0x100)
static int Created[4], Deleted[4], DesktopCreated;
static int Requests[4], DesktopRequests;

static BOOL WINAPI
FakeEnumDisplayDevicesA(LPCSTR Device, DWORD Index, PDISPLAY_DEVICEA Info, DWORD Flags)
{
    (void)Flags;
    if (Device || Index > 2 || Info->cb < sizeof(*Info))
        return FALSE;
    sprintf(Info->DeviceName, "\\\\.\\DISPLAY%lu", Index + 1);
    strcpy(Info->DeviceString, Index == 1 ? "radeonfb" : "other");
    Info->StateFlags = Index == 2 ? 0 : DISPLAY_DEVICE_ATTACHED_TO_DESKTOP;
    if (!Index)
        Info->StateFlags |= DISPLAY_DEVICE_PRIMARY_DEVICE;
    return TRUE;
}

static HDC WINAPI
FakeCreateDCA(LPCSTR Driver, LPCSTR Device, LPCSTR Output, const DEVMODEA *Mode)
{
    unsigned n;
    (void)Device;
    (void)Output;
    (void)Mode;
    if (Driver && !_stricmp(Driver, "DISPLAY"))
    {
        ++DesktopCreated;
        return DESKTOP_DC;
    }
    if (Driver && sscanf(Driver, "\\\\.\\DISPLAY%u", &n) == 1 && n >= 1 && n <= 3)
    {
        ++Created[n];
        return (HDC)(uintptr_t)n;
    }
    return NULL;
}

static BOOL WINAPI
FakeDeleteDC(HDC Dc)
{
    uintptr_t n = (uintptr_t)Dc;
    if (n >= 1 && n <= 3)
        ++Deleted[n];
    return TRUE;
}

/* radeonfb's answer to VERSION and STATS; the other driver answers 0. The
 * desktop gives the escape to every display (the last answer wins). */
static int
RadeonEscape(int In, LPCSTR InData, int Out, LPSTR OutData)
{
    RDRM_HEADER H;
    if (In < (int)sizeof(H) || Out < (int)(sizeof(H) + sizeof(RDRM_STATS)))
        return 0;
    memcpy(&H, InData, sizeof(H));
    if (H.Protocol != RDRM_PROTOCOL)
        return 0;
    H.Result = 0;
    if (H.Command == RDRM_CMD_VERSION)
    {
        RDRM_VERSION V = {2, 50, 0, 0, "radeon"};
        H.Size = sizeof(V);
        memcpy(OutData + sizeof(H), &V, sizeof(V));
    }
    else if (H.Command == RDRM_CMD_STATS)
    {
        RDRM_STATS S;
        memset(&S, 0, sizeof(S));
        S.Ready = 1;
        H.Size = sizeof(S);
        memcpy(OutData + sizeof(H), &S, sizeof(S));
    }
    else
        H.Result = -RDRM_EINVAL, H.Size = 0;
    memcpy(OutData, &H, sizeof(H));
    return (int)(sizeof(H) + H.Size);
}

static int WINAPI
FakeExtEscape(HDC Dc, int Escape, int In, LPCSTR InData, int Out, LPSTR OutData)
{
    uintptr_t n = (uintptr_t)Dc;
    if (Escape != (int)RDRM_ESCAPE)
        return 0;
    if (Dc == DESKTOP_DC)
    {
        ++DesktopRequests;
        return RadeonEscape(In, InData, Out, OutData);
    }
    if (n < 1 || n > 3)
        return 0;
    ++Requests[n];
    return n == 2 ? RadeonEscape(In, InData, Out, OutData) : 0;
}

/* rosdrm.c calls these through its import table. */
void *__imp_EnumDisplayDevicesA = (void *)FakeEnumDisplayDevicesA;
void *__imp_CreateDCA = (void *)FakeCreateDCA;
void *__imp_DeleteDC = (void *)FakeDeleteDC;
void *__imp_ExtEscape = (void *)FakeExtEscape;

int
main(void)
{
    drmVersionPtr Version;
    int Fd;

    Fd = rosdrm_open();
    EXPECT(Fd >= 0);
    Version = drmGetVersion(Fd);
    EXPECT(Version && !strcmp(Version->name, "radeon"));
    drmFreeVersion(Version);

    /* Not the desktop DC: it would give each request to every display. */
    EXPECT(!DesktopCreated);
    EXPECT(!DesktopRequests);
    /* DISPLAY1 was asked once and let go, DISPLAY2 kept, DISPLAY3 is off
     * the desktop. */
    EXPECT(Created[1] == 1 && Deleted[1] == 1 && Requests[1] == 1);
    EXPECT(Created[2] == 1 && !Deleted[2] && Requests[2] >= 3);
    EXPECT(!Created[3] && !Requests[3]);
    printf("test_display: %d failures\n", Failed);
    return Failed != 0;
}
