/*
 * PROJECT: ReactOS Media Foundation tests
 * LICENSE: LGPL-2.1-or-later
 * PURPOSE: Read a PCM WAVE through MF, checking timestamps and optionally
 *          playing samples through WinMM on systems without MMDevAPI.
 */

#define COBJMACROS
#include <windows.h>
#include <mmsystem.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>

struct slot
{
    WAVEHDR header;
    IMFMediaBuffer *buffer;
};

static HRESULT retire(HWAVEOUT device, HANDLE ready, struct slot *slot)
{
    if (!slot->buffer)
        return S_OK;
    while (slot->header.dwFlags & WHDR_INQUEUE)
        if (WaitForSingleObject(ready, 10000) != WAIT_OBJECT_0)
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    if ((slot->header.dwFlags & WHDR_PREPARED) &&
        waveOutUnprepareHeader(device, &slot->header, sizeof(slot->header)) != MMSYSERR_NOERROR)
        return E_FAIL;
    IMFMediaBuffer_Unlock(slot->buffer);
    IMFMediaBuffer_Release(slot->buffer);
    ZeroMemory(slot, sizeof(*slot));
    return S_OK;
}

static HRESULT read_wave(IMFSourceReader *reader, BOOL play)
{
    const DWORD stream = MF_SOURCE_READER_FIRST_AUDIO_STREAM;
    struct slot slots[3] = {0};
    IMFMediaType *type;
    WAVEFORMATEX *format;
    HANDLE ready = NULL;
    HWAVEOUT device = NULL;
    ULONGLONG bytes = 0;
    DWORD flags = 0;
    UINT32 size;
    UINT i = 0;
    HRESULT hr;

    if (FAILED(hr = IMFSourceReader_GetCurrentMediaType(reader, stream, &type)))
        return hr;
    hr = MFCreateWaveFormatExFromMFMediaType(type, &format, &size, 0);
    IMFMediaType_Release(type);
    if (FAILED(hr))
        return hr;
    if (!format->nBlockAlign || !format->nAvgBytesPerSec)
    {
        hr = E_INVALIDARG;
        goto done;
    }
    if (play)
    {
        ready = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!ready || waveOutOpen(&device, WAVE_MAPPER, format, (DWORD_PTR)ready,
                                  0, CALLBACK_EVENT) != MMSYSERR_NOERROR)
        {
            hr = E_FAIL;
            goto done;
        }
    }

    while (!(flags & MF_SOURCE_READERF_ENDOFSTREAM))
    {
        struct slot *slot = &slots[i++ % ARRAYSIZE(slots)];
        IMFSample *sample = NULL;
        IMFMediaBuffer *buffer;
        LONGLONG timestamp;
        DWORD length;
        BYTE *data;

        if (FAILED(hr = retire(device, ready, slot)))
            break;
        hr = IMFSourceReader_ReadSample(reader, stream, 0, NULL, &flags, &timestamp, &sample);
        if (FAILED(hr))
            break;
        if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED))
        {
            if (sample) IMFSample_Release(sample);
            hr = E_UNEXPECTED;
            break;
        }
        if (!sample)
            continue;
        hr = IMFSample_ConvertToContiguousBuffer(sample, &buffer);
        IMFSample_Release(sample);
        if (FAILED(hr))
            break;
        if (FAILED(hr = IMFMediaBuffer_Lock(buffer, &data, NULL, &length)))
        {
            IMFMediaBuffer_Release(buffer);
            break;
        }
        slot->buffer = buffer;
        if (!length || length % format->nBlockAlign ||
            timestamp != (LONGLONG)(bytes * 10000000 / format->nAvgBytesPerSec))
        {
            hr = E_UNEXPECTED;
            break;
        }
        bytes += length;
        if (play)
        {
            slot->header.lpData = (LPSTR)data;
            slot->header.dwBufferLength = length;
            if (waveOutPrepareHeader(device, &slot->header, sizeof(slot->header)) != MMSYSERR_NOERROR ||
                waveOutWrite(device, &slot->header, sizeof(slot->header)) != MMSYSERR_NOERROR)
            {
                hr = E_FAIL;
                break;
            }
        }
    }
    for (i = 0; i < ARRAYSIZE(slots); ++i)
    {
        if (device && FAILED(hr))
            waveOutReset(device);
        if (FAILED(retire(device, ready, &slots[i])))
        {
            waveOutReset(device);
            retire(device, ready, &slots[i]);
            hr = E_FAIL;
        }
    }
    if (!bytes && SUCCEEDED(hr)) hr = E_FAIL;
    if (SUCCEEDED(hr))
        wprintf(L"%I64u PCM bytes, %lu Hz, %u channels\n", bytes, format->nSamplesPerSec, format->nChannels);
done:
    if (device) waveOutClose(device);
    if (ready) CloseHandle(ready);
    CoTaskMemFree(format);
    return hr;
}

int wmain(int argc, WCHAR **argv)
{
    IMFSourceReader *reader;
    HRESULT hr;
    if (argc != 2 && (argc != 3 || _wcsicmp(argv[2], L"/play")))
    {
        wprintf(L"Usage: mfwave <absolute-path.wav> [/play]\n");
        return 2;
    }
    if (SUCCEEDED(hr = CoInitializeEx(NULL, COINIT_MULTITHREADED)))
    {
        if (SUCCEEDED(hr = MFStartup(MF_VERSION, MFSTARTUP_FULL)))
        {
            if (SUCCEEDED(hr = MFCreateSourceReaderFromURL(argv[1], NULL, &reader)))
            {
                hr = read_wave(reader, argc == 3);
                IMFSourceReader_Release(reader);
            }
            MFShutdown();
        }
        CoUninitialize();
    }
    if (FAILED(hr))
        wprintf(L"Media Foundation WAVE test failed (0x%08lx)\n", hr);
    return FAILED(hr);
}
