/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test that several clients render to one device at once
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#define COBJMACROS
#include <windef.h>
#include <winbase.h>
#include <objbase.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

/* A wave out stream playing one buffer of silence */
typedef struct
{
    HWAVEOUT Handle;
    WAVEHDR Header;
    PBYTE Data;
    MMRESULT Result;
} WAVE_STREAM;

/* A shared mode stream fed whenever it asks */
typedef struct
{
    IAudioClient *Client;
    IAudioRenderClient *Render;
    IAudioClock *Clock;
    HANDLE Event;
    UINT32 Frames;
    UINT32 Rate;
    UINT64 Frequency;
    UINT64 Written;
    UINT64 Position;
    HRESULT Result;
} SHARED_STREAM;

static void WaveOpenAndPlay(WAVE_STREAM *Stream, DWORD Rate, WORD Channels, WORD Bits, DWORD Milliseconds)
{
    WAVEFORMATEX Format = { WAVE_FORMAT_PCM, Channels, Rate, 0, Channels * Bits / 8, Bits, 0 };

    ZeroMemory(Stream, sizeof(*Stream));
    Format.nAvgBytesPerSec = Rate * Format.nBlockAlign;
    Stream->Result = waveOutOpen(&Stream->Handle, 0, &Format, 0, 0, CALLBACK_NULL);
    if (Stream->Result != MMSYSERR_NOERROR)
        return;

    Stream->Header.dwBufferLength = Format.nAvgBytesPerSec * Milliseconds / 1000 / Format.nBlockAlign * Format.nBlockAlign;
    Stream->Data = HeapAlloc(GetProcessHeap(), 0, Stream->Header.dwBufferLength);
    FillMemory(Stream->Data, Stream->Header.dwBufferLength, Bits == 8 ? 0x80 : 0);
    Stream->Header.lpData = (LPSTR)Stream->Data;
    Stream->Result = waveOutPrepareHeader(Stream->Handle, &Stream->Header, sizeof(WAVEHDR));
    if (Stream->Result == MMSYSERR_NOERROR)
        Stream->Result = waveOutWrite(Stream->Handle, &Stream->Header, sizeof(WAVEHDR));
}

static BOOL WaveDone(WAVE_STREAM *Stream, DWORD Timeout)
{
    DWORD Start = GetTickCount();

    while (!(Stream->Header.dwFlags & WHDR_DONE))
    {
        if (GetTickCount() - Start > Timeout)
            return FALSE;
        Sleep(20);
    }
    return TRUE;
}

static DWORD WavePosition(WAVE_STREAM *Stream)
{
    MMTIME Time = { TIME_BYTES };

    if (waveOutGetPosition(Stream->Handle, &Time, sizeof(Time)) != MMSYSERR_NOERROR || Time.wType != TIME_BYTES)
        return MAXDWORD;
    return Time.u.cb;
}

static void WaveClose(WAVE_STREAM *Stream)
{
    if (!Stream->Handle)
        return;
    waveOutReset(Stream->Handle);
    waveOutUnprepareHeader(Stream->Handle, &Stream->Header, sizeof(WAVEHDR));
    waveOutClose(Stream->Handle);
    HeapFree(GetProcessHeap(), 0, Stream->Data);
}

static HRESULT SharedOpen(SHARED_STREAM *Stream)
{
    IMMDeviceEnumerator *Enumerator;
    WAVEFORMATEX *Format;
    IMMDevice *Device;
    HRESULT hr;

    ZeroMemory(Stream, sizeof(*Stream));
    Stream->Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IMMDeviceEnumerator, (void **)&Enumerator);
    if (FAILED(hr))
        return hr;
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(Enumerator, eRender, eConsole, &Device);
    IMMDeviceEnumerator_Release(Enumerator);
    if (FAILED(hr))
        return hr;
    hr = IMMDevice_Activate(Device, &IID_IAudioClient, CLSCTX_INPROC_SERVER, NULL, (void **)&Stream->Client);
    IMMDevice_Release(Device);
    if (FAILED(hr))
        return hr;
    hr = IAudioClient_GetMixFormat(Stream->Client, &Format);
    if (SUCCEEDED(hr))
    {
        Stream->Rate = Format->nSamplesPerSec;
        hr = IAudioClient_Initialize(Stream->Client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                     0, 0, Format, NULL);
        CoTaskMemFree(Format);
    }
    if (SUCCEEDED(hr))
        hr = IAudioClient_SetEventHandle(Stream->Client, Stream->Event);
    if (SUCCEEDED(hr))
        hr = IAudioClient_GetBufferSize(Stream->Client, &Stream->Frames);
    if (SUCCEEDED(hr))
        hr = IAudioClient_GetService(Stream->Client, &IID_IAudioRenderClient, (void **)&Stream->Render);
    if (SUCCEEDED(hr))
        hr = IAudioClient_GetService(Stream->Client, &IID_IAudioClock, (void **)&Stream->Clock);
    if (SUCCEEDED(hr))
        hr = IAudioClock_GetFrequency(Stream->Clock, &Stream->Frequency);
    return hr;
}

/* Fill what the stream has room for, and check its padding and position */
static void SharedFeed(SHARED_STREAM *Stream, const char *Name)
{
    UINT32 Padding;
    UINT64 Position, Frames;
    BYTE *Data;
    HRESULT hr;

    hr = IAudioClient_GetCurrentPadding(Stream->Client, &Padding);
    ok(hr == S_OK, "%s: GetCurrentPadding returned 0x%lx\n", Name, hr);
    if (FAILED(hr))
        return;
    ok(Padding <= Stream->Frames, "%s: padding %u is over the buffer size %u\n", Name, Padding, Stream->Frames);
    if (Padding < Stream->Frames &&
        SUCCEEDED(IAudioRenderClient_GetBuffer(Stream->Render, Stream->Frames - Padding, &Data)))
    {
        IAudioRenderClient_ReleaseBuffer(Stream->Render, Stream->Frames - Padding, AUDCLNT_BUFFERFLAGS_SILENT);
        Stream->Written += Stream->Frames - Padding;
    }

    hr = IAudioClock_GetPosition(Stream->Clock, &Position, NULL);
    ok(hr == S_OK, "%s: GetPosition returned 0x%lx\n", Name, hr);
    ok(Position >= Stream->Position, "%s: position went back from %I64u to %I64u\n", Name, Stream->Position, Position);
    Stream->Position = Position;
    Frames = Position * Stream->Rate / Stream->Frequency;
    ok(Frames <= Stream->Written, "%s: played %I64u frames of %I64u written\n", Name, Frames, Stream->Written);
}

static void SharedRun(SHARED_STREAM *Streams, ULONG Count, DWORD Milliseconds)
{
    static const char *Names[] = { "first", "second" };
    DWORD Start = GetTickCount();
    ULONG Index;

    while (GetTickCount() - Start < Milliseconds)
    {
        for (Index = 0; Index < Count; Index++)
        {
            WaitForSingleObject(Streams[Index].Event, 20);
            SharedFeed(&Streams[Index], Names[Index]);
        }
    }
}

static UINT64 SharedPlayed(SHARED_STREAM *Stream)
{
    UINT64 Position = 0;

    IAudioClock_GetPosition(Stream->Clock, &Position, NULL);
    return Position * Stream->Rate / Stream->Frequency;
}

static void SharedClose(SHARED_STREAM *Stream)
{
    if (Stream->Client)
        IAudioClient_Stop(Stream->Client);
    if (Stream->Clock)
        IAudioClock_Release(Stream->Clock);
    if (Stream->Render)
        IAudioRenderClient_Release(Stream->Render);
    if (Stream->Client)
        IAudioClient_Release(Stream->Client);
    CloseHandle(Stream->Event);
}

/* Two wave out streams in different formats play at once */
static void TestTwoWaveOut(void)
{
    WAVE_STREAM First, Second;
    DWORD Position;

    WaveOpenAndPlay(&First, 44100, 2, 16, 1000);
    ok(First.Result == MMSYSERR_NOERROR, "Playing the first stream failed with %u\n", First.Result);
    WaveOpenAndPlay(&Second, 22050, 1, 8, 500);
    ok(Second.Result == MMSYSERR_NOERROR, "Playing the second stream beside it failed with %u\n", Second.Result);

    if (First.Result == MMSYSERR_NOERROR && Second.Result == MMSYSERR_NOERROR)
    {
        ok(WaveDone(&Second, 5000), "The second stream did not play out\n");
        /* the first one plays on, counting only its own bytes */
        Position = WavePosition(&First);
        ok(Position <= First.Header.dwBufferLength, "First position %lu is past its %lu bytes\n",
           Position, First.Header.dwBufferLength);
        ok(WaveDone(&First, 5000), "The first stream did not play out\n");
        Position = WavePosition(&Second);
        ok(Position == Second.Header.dwBufferLength, "Second position %lu, expected %lu\n",
           Position, Second.Header.dwBufferLength);
    }
    WaveClose(&Second);
    WaveClose(&First);
}

/* Two shared mode streams play at once, each with its own position */
static void TestTwoShared(void)
{
    SHARED_STREAM Streams[2];
    UINT64 Played, Padding0;
    UINT32 Padding;
    HRESULT hr;

    hr = SharedOpen(&Streams[0]);
    ok(hr == S_OK, "Opening the first stream failed with 0x%lx\n", hr);
    if (FAILED(hr))
    {
        SharedClose(&Streams[0]);
        return;
    }
    SharedFeed(&Streams[0], "first");
    hr = IAudioClient_Start(Streams[0].Client);
    ok(hr == S_OK, "Starting the first stream failed with 0x%lx\n", hr);
    SharedRun(Streams, 1, 200);

    /* the second client opens while the first plays */
    hr = SharedOpen(&Streams[1]);
    ok(hr == S_OK, "Opening a second stream beside a playing one failed with 0x%lx\n", hr);
    if (SUCCEEDED(hr))
    {
        SharedFeed(&Streams[1], "second");
        hr = IAudioClient_Start(Streams[1].Client);
        ok(hr == S_OK, "Starting the second stream failed with 0x%lx\n", hr);
        SharedRun(Streams, 2, 1000);
        ok(SharedPlayed(&Streams[1]) > 0, "The second stream did not play\n");

        /* a stopped stream keeps its position and padding while the other plays */
        IAudioClient_Stop(Streams[0].Client);
        Played = SharedPlayed(&Streams[0]);
        IAudioClient_GetCurrentPadding(Streams[0].Client, &Padding);
        Padding0 = Padding;
        SharedRun(&Streams[1], 1, 500);
        ok(SharedPlayed(&Streams[0]) == Played, "The stopped stream moved from %I64u to %I64u\n",
           Played, SharedPlayed(&Streams[0]));
        IAudioClient_GetCurrentPadding(Streams[0].Client, &Padding);
        ok(Padding == Padding0, "The stopped stream's padding went from %I64u to %u\n", Padding0, Padding);

        /* and the other one played on meanwhile */
        Played = SharedPlayed(&Streams[1]);
        SharedRun(&Streams[1], 1, 500);
        ok(SharedPlayed(&Streams[1]) > Played, "The second stream stopped at %I64u\n", Played);
    }
    SharedClose(&Streams[1]);
    SharedClose(&Streams[0]);
}

/* A shared mode stream opens while a wave out stream (the startup sound) plays */
static void TestSharedBesideWaveOut(void)
{
    WAVE_STREAM Wave;
    SHARED_STREAM Stream;
    HRESULT hr;

    WaveOpenAndPlay(&Wave, 44100, 2, 16, 2000);
    ok(Wave.Result == MMSYSERR_NOERROR, "Playing the wave out stream failed with %u\n", Wave.Result);
    Sleep(200);

    hr = SharedOpen(&Stream);
    ok(hr == S_OK, "Opening a shared stream beside wave out failed with 0x%lx\n", hr);
    if (SUCCEEDED(hr))
    {
        SharedFeed(&Stream, "shared");
        hr = IAudioClient_Start(Stream.Client);
        ok(hr == S_OK, "Starting the shared stream failed with 0x%lx\n", hr);
        SharedRun(&Stream, 1, 700);
        ok(SharedPlayed(&Stream) > 0, "The shared stream did not play\n");
    }
    if (Wave.Result == MMSYSERR_NOERROR)
        ok(WaveDone(&Wave, 5000), "The wave out stream did not play out\n");
    SharedClose(&Stream);
    WaveClose(&Wave);
}

START_TEST(AudioMixing)
{
    if (waveOutGetNumDevs() == 0)
    {
        skip("No wave out device\n");
        return;
    }

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    TestTwoWaveOut();
    TestTwoShared();
    TestSharedBesideWaveOut();
    CoUninitialize();
}
