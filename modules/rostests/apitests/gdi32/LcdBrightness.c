/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the brightness requests of \\.\LCD
 * COPYRIGHT:   Copyright 2026 ReactOS Project
 */

#include "precomp.h"

#include <winioctl.h>
#include <ntddvdeo.h>

static
BOOL
Get(HANDLE Lcd, PDISPLAY_BRIGHTNESS Brightness)
{
    DWORD Size = 0;

    ZeroMemory(Brightness, sizeof(*Brightness));
    return DeviceIoControl(Lcd, IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS, NULL, 0,
                           Brightness, sizeof(*Brightness), &Size, NULL) &&
           Size == sizeof(*Brightness);
}

START_TEST(LcdBrightness)
{
    DISPLAY_BRIGHTNESS Old, New;
    VIDEO_NUM_MODES Modes;
    UCHAR Levels[256];
    DWORD Size, Count = 0, i;
    HANDLE Lcd;

    Lcd = CreateFileW(L"\\\\.\\LCD", GENERIC_READ | GENERIC_WRITE,
                      FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (Lcd == INVALID_HANDLE_VALUE)
    {
        ok_err(ERROR_FILE_NOT_FOUND);
        skip("No panel with a brightness\n");
        return;
    }

    ok(DeviceIoControl(Lcd, IOCTL_VIDEO_QUERY_SUPPORTED_BRIGHTNESS, NULL, 0,
                       Levels, sizeof(Levels), &Count, NULL), "Error %lu\n", GetLastError());
    ok(Count != 0 && Count <= 256, "%lu levels\n", Count);
    for (i = 1; i < Count; i++)
        ok(Levels[i] > Levels[i - 1], "Level %lu: %u after %u\n", i, Levels[i], Levels[i - 1]);

    ok(Get(Lcd, &Old), "Error %lu\n", GetLastError());

    if (Count != 0)
    {
        New.ucDisplayPolicy = DISPLAYPOLICY_BOTH;
        New.ucACBrightness = New.ucDCBrightness = Levels[Count / 2];
        ok(DeviceIoControl(Lcd, IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS, &New, sizeof(New),
                           NULL, 0, &Size, NULL), "Error %lu\n", GetLastError());
        ok(Get(Lcd, &New), "Error %lu\n", GetLastError());
        ok(New.ucACBrightness == Levels[Count / 2], "Brightness %u, not %u\n",
           New.ucACBrightness, Levels[Count / 2]);

        New.ucACBrightness = New.ucDCBrightness = 101;
        ok(!DeviceIoControl(Lcd, IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS, &New, sizeof(New),
                            NULL, 0, &Size, NULL), "Set 101%%\n");

        Old.ucDisplayPolicy = DISPLAYPOLICY_BOTH;
        ok(DeviceIoControl(Lcd, IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS, &Old, sizeof(Old),
                           NULL, 0, &Size, NULL), "Error %lu\n", GetLastError());
    }

    /* Not a way to the other requests of the display driver */
    ok(!DeviceIoControl(Lcd, IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES, NULL, 0,
                        &Modes, sizeof(Modes), &Size, NULL), "Got the modes\n");

    CloseHandle(Lcd);
}
