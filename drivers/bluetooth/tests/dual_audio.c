/* SPDX-License-Identifier: GPL-3.0-or-later
 * Explicit two-sink waveOut regression test. Sends 500 ms of quiet PCM
 * at 500 Hz and 375 Hz. Never selects a default or unrelated endpoint.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <string.h>

static int FindSpeaker(const char *address, UINT *device)
{
    WAVEOUTCAPSA caps;
    char name[32];
    UINT i;

    if (strlen(address) != 12 || strspn(address, "0123456789abcdefABCDEF") != 12)
        return 0;
    sprintf(name, "Bluetooth A2DP %s", address);
    for (i = 0; i < waveOutGetNumDevs(); ++i)
    {
        if (!waveOutGetDevCapsA(i, &caps, sizeof(caps)) && !_stricmp(name, caps.szPname))
        {
            *device = i;
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    WAVEFORMATEX format = {WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
    static short samples[2][24000 * 2];
    WAVEHDR buffers[2] = {{0}};
    HWAVEOUT wave[2] = {NULL, NULL};
    UINT device[2], i, j;
    MMRESULT result = MMSYSERR_NOERROR;
    BOOL ok = FALSE;
    DWORD start;

    if (argc != 3 || !FindSpeaker(argv[1], &device[0]) || !FindSpeaker(argv[2], &device[1]) ||
        device[0] == device[1])
    {
        fputs("Specify two different Bluetooth A2DP addresses, 12 hex digits each.\n", stderr);
        return 2;
    }
    for (i = 0; i < 2; ++i)
    {
        result = waveOutOpen(&wave[i], device[i], &format, 0, 0, CALLBACK_NULL);
        if (result)
            goto cleanup;
        for (j = 0; j < 24000; ++j)
        {
            short sample = (j / (i ? 64 : 48)) & 1 ? 400 : -400;
            samples[i][j * 2] = samples[i][j * 2 + 1] = sample;
        }
        buffers[i].lpData = (LPSTR)samples[i];
        buffers[i].dwBufferLength = sizeof(samples[i]);
        result = waveOutPrepareHeader(wave[i], &buffers[i], sizeof(buffers[i]));
        if (result)
            goto cleanup;
    }
    for (i = 0; i < 2; ++i)
    {
        result = waveOutWrite(wave[i], &buffers[i], sizeof(buffers[i]));
        if (result)
            goto cleanup;
    }
    start = GetTickCount();
    do
    {
        Sleep(25);
        ok = (buffers[0].dwFlags & buffers[1].dwFlags & WHDR_DONE) != 0;
    } while (!ok && GetTickCount() - start < 10000);

    /* A completed write may leave the last period in the hardware ring. */
    if (ok)
        Sleep(250);
cleanup:
    if (result)
        fprintf(stderr, "waveOut operation failed with %u\n", result);
    for (i = 0; i < 2; ++i)
    {
        if (!wave[i])
            continue;
        printf("Device %u (%s) flags 0x%lx\n", device[i], argv[i + 1], buffers[i].dwFlags);
        if (waveOutReset(wave[i]))
            ok = FALSE;
        if ((buffers[i].dwFlags & WHDR_PREPARED) &&
            waveOutUnprepareHeader(wave[i], &buffers[i], sizeof(buffers[i])))
            ok = FALSE;
        if (waveOutClose(wave[i]))
            ok = FALSE;
    }
    puts(ok ? "Both waveOut writes completed" : "Dual playback test failed");
    return ok ? 0 : 1;
}
