/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test that the wave devices of winmm are Core Audio endpoints
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#define COBJMACROS
#include <windef.h>
#include <winbase.h>
#include <objbase.h>
#include <mmsystem.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

static UINT CountEndpoints(IMMDeviceEnumerator *Enumerator, EDataFlow Flow)
{
    IMMDeviceCollection *Collection;
    UINT Count = 0;
    HRESULT hr;

    hr = IMMDeviceEnumerator_EnumAudioEndpoints(Enumerator, Flow, DEVICE_STATE_ACTIVE, &Collection);
    ok(hr == S_OK, "EnumAudioEndpoints(%d) returned 0x%lx\n", Flow, hr);
    if (FAILED(hr))
        return 0;
    hr = IMMDeviceCollection_GetCount(Collection, &Count);
    ok(hr == S_OK, "GetCount returned 0x%lx\n", hr);
    IMMDeviceCollection_Release(Collection);
    return Count;
}

/* Play one buffer of silence through the default render endpoint in shared mode */
static void TestRenderStream(IMMDeviceEnumerator *Enumerator)
{
    IAudioRenderClient *Render;
    IAudioClient *Client;
    WAVEFORMATEX *Format;
    IMMDevice *Device;
    UINT32 Frames, Padding;
    BYTE *Data;
    HRESULT hr;

    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(Enumerator, eRender, eConsole, &Device);
    ok(hr == S_OK, "GetDefaultAudioEndpoint returned 0x%lx\n", hr);
    if (FAILED(hr))
        return;

    hr = IMMDevice_Activate(Device, &IID_IAudioClient, CLSCTX_INPROC_SERVER, NULL, (void **)&Client);
    ok(hr == S_OK, "Activate(IAudioClient) returned 0x%lx\n", hr);
    if (SUCCEEDED(hr))
    {
        hr = IAudioClient_GetMixFormat(Client, &Format);
        ok(hr == S_OK, "GetMixFormat returned 0x%lx\n", hr);
        if (SUCCEEDED(hr))
        {
            ok(Format->nChannels > 0 && Format->nSamplesPerSec > 0, "mix format %u channels %lu Hz\n",
               Format->nChannels, Format->nSamplesPerSec);

            hr = IAudioClient_Initialize(Client, AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, Format, NULL);
            ok(hr == S_OK, "Initialize returned 0x%lx\n", hr);
            if (SUCCEEDED(hr))
            {
                hr = IAudioClient_GetBufferSize(Client, &Frames);
                ok(hr == S_OK && Frames > 0, "GetBufferSize returned 0x%lx, %u frames\n", hr, Frames);
                hr = IAudioClient_GetService(Client, &IID_IAudioRenderClient, (void **)&Render);
                ok(hr == S_OK, "GetService(IAudioRenderClient) returned 0x%lx\n", hr);
                if (SUCCEEDED(hr))
                {
                    hr = IAudioRenderClient_GetBuffer(Render, Frames / 2, &Data);
                    ok(hr == S_OK, "GetBuffer returned 0x%lx\n", hr);
                    if (SUCCEEDED(hr))
                    {
                        hr = IAudioRenderClient_ReleaseBuffer(Render, Frames / 2, AUDCLNT_BUFFERFLAGS_SILENT);
                        ok(hr == S_OK, "ReleaseBuffer returned 0x%lx\n", hr);
                    }
                    hr = IAudioClient_Start(Client);
                    ok(hr == S_OK, "Start returned 0x%lx\n", hr);
                    Sleep(100);
                    hr = IAudioClient_GetCurrentPadding(Client, &Padding);
                    ok(hr == S_OK && Padding <= Frames / 2, "GetCurrentPadding returned 0x%lx, %u of %u frames\n",
                       hr, Padding, Frames / 2);
                    hr = IAudioClient_Stop(Client);
                    ok(hr == S_OK, "Stop returned 0x%lx\n", hr);
                    IAudioRenderClient_Release(Render);
                }
            }
            CoTaskMemFree(Format);
        }
        IAudioClient_Release(Client);
    }
    IMMDevice_Release(Device);
}

START_TEST(AudioEndpoints)
{
    IMMDeviceEnumerator *Enumerator;
    UINT WaveOut = waveOutGetNumDevs(), WaveIn = waveInGetNumDevs();
    HRESULT hr;

    if (GetNTVersion() < _WIN32_WINNT_VISTA)
    {
        skip("Core Audio arrived with Vista\n");
        return;
    }

    CoInitializeEx(NULL, COINIT_MULTITHREADED);

    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IMMDeviceEnumerator, (void **)&Enumerator);
    ok(hr == S_OK, "CoCreateInstance(MMDeviceEnumerator) returned 0x%lx\n", hr);
    if (FAILED(hr))
    {
        CoUninitialize();
        return;
    }

    if (WaveOut == 0)
    {
        skip("No wave output device\n");
    }
    else
    {
        ok(CountEndpoints(Enumerator, eRender) > 0, "%u wave output devices but no active render endpoint\n", WaveOut);
        TestRenderStream(Enumerator);
    }

    if (WaveIn == 0)
        skip("No wave input device\n");
    else
        ok(CountEndpoints(Enumerator, eCapture) > 0, "%u wave input devices but no active capture endpoint\n", WaveIn);

    IMMDeviceEnumerator_Release(Enumerator);
    CoUninitialize();
}
