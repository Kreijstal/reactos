/* SPDX-License-Identifier: GPL-3.0-or-later */
#define COBJMACROS
#include "screen.h"
#include <objbase.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <stdio.h>
#include <stdlib.h>

struct CAST_AUDIO
{
    IAudioClient *client;
    IAudioCaptureClient *capture;
    unsigned count;
    int16_t pcm[960];
};

void CastAudioClose(CAST_AUDIO *a)
{
    if (!a)
        return;
    if (a->client)
        IAudioClient_Stop(a->client);
    if (a->capture)
        IAudioCaptureClient_Release(a->capture);
    if (a->client)
        IAudioClient_Release(a->client);
    CoUninitialize();
    free(a);
}

/* Never substitute a capture endpoint or the microphone for loopback. */
CAST_AUDIO *CastAudioOpen(void)
{
    IMMDeviceEnumerator *list = NULL;
    IMMDevice *device = NULL;
    WAVEFORMATEX format = {WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
    CAST_AUDIO *a = calloc(1, sizeof(*a));
    HRESULT hr;
    if (!a || FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED)))
    {
        free(a);
        return NULL;
    }
    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IMMDeviceEnumerator, (void **)&list);
    if (SUCCEEDED(hr))
        hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(list, eRender, eMultimedia, &device);
    if (SUCCEEDED(hr))
        hr = IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_INPROC_SERVER, NULL, (void **)&a->client);
    if (SUCCEEDED(hr))
        hr = IAudioClient_Initialize(a->client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                     1000000, 0, &format, NULL);
    if (SUCCEEDED(hr))
        hr = IAudioClient_GetService(a->client, &IID_IAudioCaptureClient, (void **)&a->capture);
    if (SUCCEEDED(hr))
        hr = IAudioClient_Start(a->client);
    if (device)
        IMMDevice_Release(device);
    if (list)
        IMMDeviceEnumerator_Release(list);
    if (FAILED(hr))
    {
        printf("Output loopback unavailable (0x%08lx).\n", (unsigned long)hr);
        CastAudioClose(a);
        return NULL;
    }
    return a;
}

/* Return one complete 10 ms block or zero while waiting for the clock. */
int CastAudioRead(CAST_AUDIO *a, const int16_t **samples)
{
    BYTE *data;
    UINT32 frames;
    DWORD flags;
    HRESULT hr = IAudioCaptureClient_GetBuffer(a->capture, &data, &frames, &flags, NULL, NULL);
    if (hr == AUDCLNT_S_BUFFER_EMPTY)
        return 0;
    if (FAILED(hr))
        return -1;
    if (frames > 480 - a->count)
    {
        IAudioCaptureClient_ReleaseBuffer(a->capture, frames);
        return -1;
    }
    if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
        ZeroMemory(a->pcm + a->count * 2, frames * 4);
    else
        CopyMemory(a->pcm + a->count * 2, data, frames * 4);
    if (FAILED(IAudioCaptureClient_ReleaseBuffer(a->capture, frames)))
        return -1;
    a->count += frames;
    if (a->count != 480)
        return 0;
    a->count = 0;
    *samples = a->pcm;
    return 1;
}
