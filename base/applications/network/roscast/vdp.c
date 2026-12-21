/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screen.h"
#include <stdio.h>
#include <winioctl.h>
#include <bthsdpdef.h>
#include <bluetoothapis.h>
#include <libernt/drivers/bthlocal.h>

C_ASSERT(VDP_BYTES == BTH_VIDEO_MAX_FRAME);

static int Request(HANDLE radio, BTHMINI_VIDEO_REQUEST *request, DWORD operation,
                   DWORD size, ULONG *ready)
{
    DWORD bytes;
    request->Operation = operation;
    return DeviceIoControl(radio, IOCTL_BTHMINI_VIDEO, request,
                           FIELD_OFFSET(BTHMINI_VIDEO_REQUEST, Picture) + size,
                           ready, ready ? sizeof(*ready) : 0, &bytes, NULL) &&
           (!ready || bytes == sizeof(*ready));
}

int CastBluetooth(uint64_t address, unsigned duration)
{
    BLUETOOTH_FIND_RADIO_PARAMS params = {sizeof(params)};
    HANDLE radio;
    HBLUETOOTH_RADIO_FIND find;
    static uint8_t yuv[VDP_WIDTH * VDP_HEIGHT * 3 / 2];
    union
    {
        BTHMINI_VIDEO_REQUEST request;
        uint8_t buffer[sizeof(BTHMINI_VIDEO_REQUEST) + VDP_BYTES];
    } input = {0};
    BTHMINI_VIDEO_REQUEST *request = &input.request;
    DWORD start, elapsed, next = 0, frames = 0;
    ULONG ready = 0;
    int opened = 0, ok = 0;

    request->Address = address;
    find = BluetoothFindFirstRadio(&params, &radio);
    if (find)
    {
        do
        {
            opened = Request(radio, request, BTH_VIDEO_START, 0, NULL);
            if (opened)
                break;
            CloseHandle(radio);
        } while (BluetoothFindNextRadio(find, &radio));
        BluetoothFindRadioClose(find);
    }
    if (!opened)
    {
        fputs("No available radio with this paired Classic device.\n", stderr);
        return 0;
    }
    puts("Looking for a Video Sink with H.263 baseline level 10.");
    start = GetTickCount();
    do
    {
        if (CastCanceled() || GetTickCount() - start > 30000)
            goto cleanup;
        Sleep(50);
        if (!Request(radio, request, BTH_VIDEO_STATUS, 0, &ready))
        {
            fprintf(stderr, "VDP negotiation failed (error %lu).\n", GetLastError());
            goto cleanup;
        }
    } while (!ready);

    puts("Sending desktop via Bluetooth VDP. Press Ctrl+C to stop.");
    start = GetTickCount();
    while (!CastCanceled() && (elapsed = GetTickCount() - start) < duration)
    {
        size_t bytes;
        if (elapsed < next)
        {
            Sleep(min(50, next - elapsed));
            continue;
        }
        if (!CastCapture(yuv, VDP_WIDTH, VDP_HEIGHT))
            goto cleanup;
        request->Clock90k = elapsed * 90;
        bytes = VdpEncode(request->Picture, yuv, (uint8_t)(request->Clock90k / 3003));
        if (!Request(radio, request, BTH_VIDEO_FRAME, (DWORD)bytes, NULL))
        {
            fprintf(stderr, "VDP transfer failed (error %lu).\n", GetLastError());
            goto cleanup;
        }
        ++frames;
        next = elapsed + 200;
    }
    ok = frames != 0;
cleanup:
    Request(radio, request, BTH_VIDEO_STOP, 0, NULL);
    CloseHandle(radio);
    printf("Sent %lu VDP frames.\n", frames);
    return ok;
}
