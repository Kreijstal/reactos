/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test that a killed audio client gives its endpoint back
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
#include <strsafe.h>

#define READY_EVENT L"Local\\WinmmApitestAudioClientKill"

/* Open the default render endpoint in shared mode, as an event-driven client */
static HRESULT OpenRender(IAudioClient **Client, IAudioRenderClient **Render, HANDLE Event, UINT32 *Frames)
{
    IMMDeviceEnumerator *Enumerator;
    WAVEFORMATEX *Format;
    IMMDevice *Device;
    HRESULT hr;

    *Client = NULL;
    *Render = NULL;
    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IMMDeviceEnumerator, (void **)&Enumerator);
    if (FAILED(hr))
        return hr;
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(Enumerator, eRender, eConsole, &Device);
    IMMDeviceEnumerator_Release(Enumerator);
    if (FAILED(hr))
        return hr;
    hr = IMMDevice_Activate(Device, &IID_IAudioClient, CLSCTX_INPROC_SERVER, NULL, (void **)Client);
    IMMDevice_Release(Device);
    if (FAILED(hr))
        return hr;
    hr = IAudioClient_GetMixFormat(*Client, &Format);
    if (SUCCEEDED(hr))
    {
        hr = IAudioClient_Initialize(*Client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                     0, 0, Format, NULL);
        CoTaskMemFree(Format);
    }
    if (SUCCEEDED(hr))
        hr = IAudioClient_SetEventHandle(*Client, Event);
    if (SUCCEEDED(hr))
        hr = IAudioClient_GetBufferSize(*Client, Frames);
    if (SUCCEEDED(hr))
        hr = IAudioClient_GetService(*Client, &IID_IAudioRenderClient, (void **)Render);
    if (FAILED(hr))
    {
        IAudioClient_Release(*Client);
        *Client = NULL;
    }
    return hr;
}

/* Keep silence flowing until the parent kills us; if Pause, stop the stream
   with writes still queued first */
static void Child(BOOL Pause)
{
    IAudioRenderClient *Render;
    IAudioClient *Client;
    HANDLE Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE Ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, READY_EVENT);
    UINT32 Frames, Padding, Written = 0;
    BYTE *Data;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(OpenRender(&Client, &Render, Event, &Frames)))
        ExitProcess(2);
    IAudioClient_Start(Client);
    for (;;)
    {
        WaitForSingleObject(Event, 100);
        if (FAILED(IAudioClient_GetCurrentPadding(Client, &Padding)) || Padding >= Frames)
            continue;
        if (SUCCEEDED(IAudioRenderClient_GetBuffer(Render, Frames - Padding, &Data)))
        {
            IAudioRenderClient_ReleaseBuffer(Render, Frames - Padding, AUDCLNT_BUFFERFLAGS_SILENT);
            Written += Frames - Padding;
        }
        /* Writes are in flight once a few buffers went out */
        if (Written >= 4 * Frames)
        {
            if (Pause)
            {
                IAudioClient_Stop(Client);
                SetEvent(Ready);
                Sleep(INFINITE);
            }
            SetEvent(Ready);
        }
    }
}

static void KillChildAndReopen(PCWSTR Mode)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 64];
    PROCESS_INFORMATION ProcessInfo;
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    IAudioRenderClient *Render;
    IAudioClient *Client;
    HANDLE Ready, Event, Handles[2];
    UINT32 Frames;
    DWORD Wait;
    HRESULT hr;

    Ready = CreateEventW(NULL, TRUE, FALSE, READY_EVENT);
    ok(Ready != NULL, "CreateEvent failed with %lu\n", GetLastError());
    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    StringCchPrintfW(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" AudioClientKill child %s", Path, Mode);
    if (!CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        ok(0, "CreateProcess failed with %lu\n", GetLastError());
        CloseHandle(Ready);
        return;
    }

    Handles[0] = Ready;
    Handles[1] = ProcessInfo.hProcess;
    Wait = WaitForMultipleObjects(2, Handles, FALSE, 10000);
    ok(Wait == WAIT_OBJECT_0, "%ls: child did not start rendering: wait returned %lu\n", Mode, Wait);

    /* Kill it with its writes in flight */
    TerminateProcess(ProcessInfo.hProcess, 1);
    ok(WaitForSingleObject(ProcessInfo.hProcess, 10000) == WAIT_OBJECT_0, "%ls: child did not exit\n", Mode);
    CloseHandle(ProcessInfo.hProcess);
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(Ready);

    /* Its stream died with it, so the endpoint can be opened again */
    Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    hr = OpenRender(&Client, &Render, Event, &Frames);
    ok(hr == S_OK, "%ls: opening the render endpoint after the kill returned 0x%lx\n", Mode, hr);
    if (SUCCEEDED(hr))
    {
        hr = IAudioClient_Start(Client);
        ok(hr == S_OK, "%ls: Start returned 0x%lx\n", Mode, hr);
        IAudioClient_Stop(Client);
        IAudioRenderClient_Release(Render);
        IAudioClient_Release(Client);
    }
    CloseHandle(Event);
}

START_TEST(AudioClientKill)
{
    char **argv;

    if (winetest_get_mainargs(&argv) > 3)
    {
        Child(!strcmp(argv[3], "paused"));
        return;
    }

    if (GetNTVersion() < _WIN32_WINNT_VISTA)
    {
        skip("Core Audio arrived with Vista\n");
        return;
    }
    if (waveOutGetNumDevs() == 0)
    {
        skip("No wave output device\n");
        return;
    }

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    KillChildAndReopen(L"running");
    KillChildAndReopen(L"paused");
    CoUninitialize();
}
