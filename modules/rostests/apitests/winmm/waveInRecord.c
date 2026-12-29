/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test recording with waveIn functions
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#include <windef.h>
#include <winbase.h>
#include <mmsystem.h>

#define BUFFER_COUNT    8
#define BUFFER_FRAMES   2400
#define SAMPLE_RATE     48000

static void TestRecord(UINT Device)
{
    static SHORT Data[BUFFER_COUNT][BUFFER_FRAMES * 2];
    WAVEFORMATEX Format = { WAVE_FORMAT_PCM, 2, SAMPLE_RATE, SAMPLE_RATE * 4, 4, 16, 0 };
    WAVEHDR Headers[BUFFER_COUNT];
    MMRESULT Result;
    HWAVEIN WaveIn;
    HANDLE Event;
    DWORD Start, Elapsed;
    UINT i;

    Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    ok(Event != NULL, "CreateEventW failed, error %lu\n", GetLastError());

    Result = waveInOpen(&WaveIn, Device, &Format, (DWORD_PTR)Event, 0, CALLBACK_EVENT);
    if (Result == WAVERR_BADFORMAT || Result == MMSYSERR_ALLOCATED)
    {
        skip("Device %u can't record now, result %u\n", Device, Result);
        CloseHandle(Event);
        return;
    }
    ok(Result == MMSYSERR_NOERROR, "waveInOpen returned %u\n", Result);
    if (Result != MMSYSERR_NOERROR)
    {
        CloseHandle(Event);
        return;
    }

    for (i = 0; i < BUFFER_COUNT; i++)
    {
        ZeroMemory(&Headers[i], sizeof(Headers[i]));
        Headers[i].lpData = (LPSTR)Data[i];
        Headers[i].dwBufferLength = sizeof(Data[i]);
        Result = waveInPrepareHeader(WaveIn, &Headers[i], sizeof(Headers[i]));
        ok(Result == MMSYSERR_NOERROR, "waveInPrepareHeader returned %u\n", Result);
        Result = waveInAddBuffer(WaveIn, &Headers[i], sizeof(Headers[i]));
        ok(Result == MMSYSERR_NOERROR, "waveInAddBuffer returned %u\n", Result);
    }

    Start = GetTickCount();
    Result = waveInStart(WaveIn);
    ok(Result == MMSYSERR_NOERROR, "waveInStart returned %u\n", Result);

    /* The first half gets filled, and the reset returns all others */
    for (i = 0; i < BUFFER_COUNT / 2; i++)
    {
        while (!(((volatile WAVEHDR *)&Headers[i])->dwFlags & WHDR_DONE))
        {
            if (WaitForSingleObject(Event, 3000) != WAIT_OBJECT_0)
                break;
        }

        ok(Headers[i].dwFlags & WHDR_DONE, "Buffer %u is not done\n", i);
        if (!(Headers[i].dwFlags & WHDR_DONE))
            break;

        ok(Headers[i].dwBytesRecorded == sizeof(Data[i]), "Buffer %u has %lu bytes\n",
           i, Headers[i].dwBytesRecorded);
    }

    /* The sound comes as fast as it is recorded, not any faster */
    Elapsed = GetTickCount() - Start;
    ok(Elapsed >= 150 && Elapsed < 1500, "200 ms of sound took %lu ms\n", Elapsed);

    Result = waveInReset(WaveIn);
    ok(Result == MMSYSERR_NOERROR, "waveInReset returned %u\n", Result);

    for (i = 0; i < BUFFER_COUNT; i++)
    {
        ok(Headers[i].dwFlags & WHDR_DONE, "Buffer %u is not done after the reset\n", i);
        Result = waveInUnprepareHeader(WaveIn, &Headers[i], sizeof(Headers[i]));
        ok(Result == MMSYSERR_NOERROR, "waveInUnprepareHeader returned %u\n", Result);
    }

    Result = waveInClose(WaveIn);
    ok(Result == MMSYSERR_NOERROR, "waveInClose returned %u\n", Result);
    CloseHandle(Event);
}

/* A program that is late with its next buffer doesn't lose the sound of that time */
static void TestLateBuffers(UINT Device)
{
    static SHORT Data[1920 * 2];
    WAVEFORMATEX Format = { WAVE_FORMAT_PCM, 2, SAMPLE_RATE, SAMPLE_RATE * 4, 4, 16, 0 };
    WAVEHDR Header;
    MMRESULT Result;
    HWAVEIN WaveIn;
    HANDLE Event;
    DWORD Start = 0, Elapsed;
    UINT i;

    Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    ok(Event != NULL, "CreateEventW failed, error %lu\n", GetLastError());

    Result = waveInOpen(&WaveIn, Device, &Format, (DWORD_PTR)Event, 0, CALLBACK_EVENT);
    if (Result != MMSYSERR_NOERROR)
    {
        skip("Device %u can't record now, result %u\n", Device, Result);
        CloseHandle(Event);
        return;
    }

    ZeroMemory(&Header, sizeof(Header));
    Header.lpData = (LPSTR)Data;
    Header.dwBufferLength = sizeof(Data);
    Result = waveInPrepareHeader(WaveIn, &Header, sizeof(Header));
    ok(Result == MMSYSERR_NOERROR, "waveInPrepareHeader returned %u\n", Result);

    /* The first buffer of 40 ms contains the start of the device */
    for (i = 0; i < 51; i++)
    {
        Header.dwFlags &= ~WHDR_DONE;
        Result = waveInAddBuffer(WaveIn, &Header, sizeof(Header));
        ok(Result == MMSYSERR_NOERROR, "waveInAddBuffer returned %u\n", Result);
        if (i == 0)
        {
            Result = waveInStart(WaveIn);
            ok(Result == MMSYSERR_NOERROR, "waveInStart returned %u\n", Result);
        }

        while (!(((volatile WAVEHDR *)&Header)->dwFlags & WHDR_DONE))
        {
            if (WaitForSingleObject(Event, 3000) != WAIT_OBJECT_0)
                break;
        }
        if (!(Header.dwFlags & WHDR_DONE))
        {
            ok(FALSE, "Buffer %u is not done\n", i);
            break;
        }
        if (i == 0)
            Start = GetTickCount();
        Sleep(10);
    }

    Elapsed = GetTickCount() - Start;
    trace("Device %u: 2000 ms of sound took %lu ms\n", Device, Elapsed);
    ok(Elapsed >= 1800 && Elapsed < 2400, "2000 ms of sound took %lu ms\n", Elapsed);

    waveInReset(WaveIn);
    waveInUnprepareHeader(WaveIn, &Header, sizeof(Header));
    waveInClose(WaveIn);
    CloseHandle(Event);
}

START_TEST(waveInRecord)
{
    UINT i, Count = waveInGetNumDevs();

    if (Count == 0)
    {
        skip("No recording devices\n");
        return;
    }

    for (i = 0; i < Count; i++)
    {
        /* The device has to be free again after closing it */
        TestRecord(i);
        TestRecord(i);
        TestLateBuffers(i);
    }
}
