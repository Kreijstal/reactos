/* FAudio - XAudio Reimplementation for FNA
 *
 * Copyright (c) 2011-2020 Ethan Lee, Luigi Auriemma, and the MonoGame Team
 *
 * This software is provided 'as-is', without any express or implied warranty.
 * In no event will the authors be held liable for any damages arising from
 * the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 * claim that you wrote the original software. If you use this software in a
 * product, an acknowledgment in the product documentation would be
 * appreciated but is not required.
 *
 * 2. Altered source versions must be plainly marked as such, and must not be
 * misrepresented as being the original software.
 *
 * 3. This notice may not be removed or altered from any source distribution.
 *
 * Ethan "flibitijibibo" Lee <flibitijibibo@flibitijibibo.com>
 *
 */

#ifdef FAUDIO_WIN32_PLATFORM

#include "FAudio_internal.h"

#include <stddef.h>

/* ReactOS adaptation. Use WinMM because MMDevAPI is not installed on
 * NT 5.2. The engine mixes floats and the device receives PCM16. */
#include <mmsystem.h>

#define OUTPUT_BUFFERS 3

typedef struct FAudioWinMM
{
    FAudio *audio;
    HWAVEOUT device;
    HANDLE stop, ready, thread;
    WAVEHDR buffers[OUTPUT_BUFFERS];
    float *mix;
    UINT samples;
} FAudioWinMM;

void FAudio_Log(char const *msg)
{
    OutputDebugStringA(msg);
}

/* No shared COM state is needed by waveOut. */
void FAudio_PlatformAddRef(void) {}
void FAudio_PlatformRelease(void) {}

uint32_t FAudio_PlatformGetDeviceCount(void)
{
    return waveOutGetNumDevs();
}

static WAVEFORMATEX OutputFormat(UINT channels, UINT rate)
{
    WAVEFORMATEX format = {0};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = channels;
    format.nSamplesPerSec = rate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = channels * sizeof(SHORT);
    format.nAvgBytesPerSec = rate * format.nBlockAlign;
    return format;
}

uint32_t FAudio_PlatformGetDeviceDetails(uint32_t index, FAudioDeviceDetails *details)
{
    static const UINT rates[] = {48000, 44100, 22050};
    WAVEOUTCAPSW caps;
    UINT i, channels;

    if (!details || index >= waveOutGetNumDevs() ||
        waveOutGetDevCapsW(index, &caps, sizeof(caps)) != MMSYSERR_NOERROR)
        return FAUDIO_E_INVALID_CALL;

    FAudio_zero(details, sizeof(*details));
    details->Role = index ? FAudioNotDefaultDevice : FAudioGlobalDefaultDevice;
    lstrcpynW((LPWSTR)details->DisplayName, caps.szPname, ARRAYSIZE(details->DisplayName));
    _snwprintf((LPWSTR)details->DeviceID, ARRAYSIZE(details->DeviceID), L"%u", index);
    for (channels = 2; channels > 0; --channels)
    {
        for (i = 0; i < ARRAYSIZE(rates); ++i)
        {
            WAVEFORMATEX pcm = OutputFormat(channels, rates[i]);
            if (waveOutOpen(NULL, index, &pcm, 0, 0, WAVE_FORMAT_QUERY) == MMSYSERR_NOERROR)
            {
                WriteWaveFormatExtensible(&details->OutputFormat, channels,
                                          rates[i], &DATAFORMAT_SUBTYPE_IEEE_FLOAT);
                return 0;
            }
        }
    }
    return FAUDIO_E_DEVICE_INVALIDATED;
}

static DWORD WINAPI RenderThread(void *arg)
{
    FAudioWinMM *out = arg;
    HANDLE events[] = {out->stop, out->ready};
    UINT i, sample;

    while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
    {
        /* Completion signals may coalesce. Refill every returned buffer. */
        for (i = 0; i < OUTPUT_BUFFERS; ++i)
        {
            WAVEHDR *header = &out->buffers[i];
            SHORT *pcm = (SHORT *)header->lpData;
            if (header->dwFlags & WHDR_INQUEUE)
                continue;
            FAudio_zero(out->mix, out->samples * sizeof(float));
            if (out->audio->active)
                FAudio_INTERNAL_UpdateEngine(out->audio, out->mix);
            for (sample = 0; sample < out->samples; ++sample)
            {
                float value = out->mix[sample];
                pcm[sample] = value >= 1.0f ? 32767 :
                              value <= -1.0f ? -32768 :
                              value == value ? (SHORT)(value * 32768.0f) : 0;
            }
            if (waveOutWrite(out->device, header, sizeof(*header)) != MMSYSERR_NOERROR)
                return 1;
        }
    }
    return 0;
}

void FAudio_PlatformQuit(void *platformDevice)
{
    FAudioWinMM *out = platformDevice;
    UINT i;
    if (out->thread)
    {
        SetEvent(out->stop);
        WaitForSingleObject(out->thread, INFINITE);
        CloseHandle(out->thread);
    }
    if (out->device)
        waveOutReset(out->device);
    for (i = 0; i < OUTPUT_BUFFERS; ++i)
    {
        WAVEHDR *header = &out->buffers[i];
        if (header->dwFlags & WHDR_PREPARED)
            waveOutUnprepareHeader(out->device, header, sizeof(*header));
        FAudio_free(header->lpData);
    }
    if (out->device) waveOutClose(out->device);
    if (out->ready) CloseHandle(out->ready);
    if (out->stop) CloseHandle(out->stop);
    FAudio_free(out->mix);
    FAudio_free(out);
}

void FAudio_PlatformInit(FAudio *audio, uint32_t flags, uint32_t deviceIndex,
                         FAudioWaveFormatExtensible *mixFormat, uint32_t *updateSize,
                         void **platformDevice)
{
    UINT channels = mixFormat->Format.nChannels;
    UINT rate = mixFormat->Format.nSamplesPerSec;
    WAVEFORMATEX pcm;
    FAudioWinMM *out;
    UINT i;

    *platformDevice = NULL;
    if (!channels || channels > 2 || rate < FAUDIO_MIN_SAMPLE_RATE ||
        rate > FAUDIO_MAX_SAMPLE_RATE || deviceIndex >= waveOutGetNumDevs())
        return;

#if defined(__aarch64__) || defined(_M_ARM64) || defined(__arm64ec__) || defined(_M_ARM64EC)
    FAudio_INTERNAL_InitSIMDFunctions(FALSE, TRUE);
#else
    FAudio_INTERNAL_InitSIMDFunctions(IsProcessorFeaturePresent(PF_XMMI64_INSTRUCTIONS_AVAILABLE), FALSE);
#endif
    pcm = OutputFormat(channels, rate);
    out = FAudio_malloc(sizeof(*out));
    if (!out) return;
    FAudio_zero(out, sizeof(*out));
    out->audio = audio;
    out->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    out->ready = CreateEventW(NULL, FALSE, TRUE, NULL);
    if (!out->stop || !out->ready ||
        waveOutOpen(&out->device, deviceIndex, &pcm, (DWORD_PTR)out->ready,
                    0, CALLBACK_EVENT) != MMSYSERR_NOERROR)
        goto fail;

    *updateSize = (flags & FAUDIO_1024_QUANTUM) ? (rate * 1024 / 48000) : (rate / 100);
    out->samples = *updateSize * channels;
    out->mix = FAudio_malloc(out->samples * sizeof(float));
    if (!out->mix) goto fail;
    for (i = 0; i < OUTPUT_BUFFERS; ++i)
    {
        WAVEHDR *header = &out->buffers[i];
        header->dwBufferLength = out->samples * sizeof(SHORT);
        header->lpData = FAudio_malloc(header->dwBufferLength);
        if (!header->lpData ||
            waveOutPrepareHeader(out->device, header, sizeof(*header)) != MMSYSERR_NOERROR)
            goto fail;
    }
    *platformDevice = out;
    return;
fail:
    FAudio_PlatformQuit(out);
}

/* Do not enter the mixer until the mastering voice has its effect cache. */
int FAudio_PlatformStart(void *platformDevice)
{
    FAudioWinMM *out = platformDevice;
    out->thread = CreateThread(NULL, 0, RenderThread, out, 0, NULL);
    return out->thread != NULL;
}

FAudioMutex FAudio_PlatformCreateMutex(void)
{
	CRITICAL_SECTION *cs;

	cs = FAudio_malloc(sizeof(CRITICAL_SECTION));
	if (!cs) return NULL;

	InitializeCriticalSection(cs);

	return cs;
}

void FAudio_PlatformLockMutex(FAudioMutex mutex)
{
	if (mutex) EnterCriticalSection(mutex);
}

void FAudio_PlatformUnlockMutex(FAudioMutex mutex)
{
	if (mutex) LeaveCriticalSection(mutex);
}

void FAudio_PlatformDestroyMutex(FAudioMutex mutex)
{
	if (mutex) DeleteCriticalSection(mutex);
	FAudio_free(mutex);
}

struct FAudioThreadArgs
{
	FAudioThreadFunc func;
	const char *name;
	void* data;
};

static DWORD WINAPI FaudioThreadWrapper(void *user)
{
	struct FAudioThreadArgs *args = user;
	DWORD ret;

	ret = args->func(args->data);

	FAudio_free(args);
	return ret;
}

FAudioThread FAudio_PlatformCreateThread(
	FAudioThreadFunc func,
	const char *name,
	void* data
) {
	struct FAudioThreadArgs *args;

	if (!(args = FAudio_malloc(sizeof(*args)))) return NULL;
	args->func = func;
	args->name = name;
	args->data = data;

	return CreateThread(NULL, 0, &FaudioThreadWrapper, args, 0, NULL);
}

void FAudio_PlatformWaitThread(FAudioThread thread, int32_t *retval)
{
	WaitForSingleObject(thread, INFINITE);
	if (retval != NULL) GetExitCodeThread(thread, (DWORD *)retval);
}

void FAudio_PlatformThreadPriority(FAudioThreadPriority priority)
{
	/* FIXME */
}

uint64_t FAudio_PlatformGetThreadID(void)
{
	return GetCurrentThreadId();
}

void FAudio_sleep(uint32_t ms)
{
	Sleep(ms);
}

uint32_t FAudio_timems()
{
	return GetTickCount();
}

/* FAudio I/O */

static size_t FAUDIOCALL FAudio_FILE_read(
	void *data,
	void *dst,
	size_t size,
	size_t count
) {
	if (!data) return 0;
	return fread(dst, size, count, data);
}

static int64_t FAUDIOCALL FAudio_FILE_seek(
	void *data,
	int64_t offset,
	int whence
) {
	if (!data) return -1;
	fseek(data, offset, whence);
	return ftell(data);
}

static int FAUDIOCALL FAudio_FILE_close(void *data)
{
	if (!data) return 0;
	fclose(data);
	return 0;
}

FAudioIOStream* FAudio_fopen(const char *path)
{
	FAudioIOStream *io;

	io = (FAudioIOStream*) FAudio_malloc(sizeof(FAudioIOStream));
	if (!io) return NULL;

	io->data = fopen(path, "rb");
	io->read = FAudio_FILE_read;
	io->seek = FAudio_FILE_seek;
	io->close = FAudio_FILE_close;
	io->lock = FAudio_PlatformCreateMutex();

	return io;
}

struct FAudio_mem
{
	char *mem;
	int64_t len;
	int64_t pos;
};

static size_t FAUDIOCALL FAudio_mem_read(
	void *data,
	void *dst,
	size_t size,
	size_t count
) {
	struct FAudio_mem *io = data;
	size_t len = size * count;

	if (!data) return 0;

	while (len && len > (io->len - io->pos)) len -= size;
	FAudio_memcpy(dst, io->mem + io->pos, len);
	io->pos += len;

	return len;
}

static int64_t FAUDIOCALL FAudio_mem_seek(
	void *data,
	int64_t offset,
	int whence
) {
	struct FAudio_mem *io = data;
	if (!data) return -1;

	if (whence == SEEK_SET)
	{
		if (io->len > offset) io->pos = offset;
		else io->pos = io->len;
	}
	if (whence == SEEK_CUR)
	{
		if (io->len > io->pos + offset) io->pos += offset;
		else io->pos = io->len;
	}
	if (whence == SEEK_END)
	{
		if (io->len > offset) io->pos = io->len - offset;
		else io->pos = 0;
	}

	return io->pos;
}

static int FAUDIOCALL FAudio_mem_close(void *data)
{
	if (!data) return 0;
	FAudio_free(data);
	return 0;
}

FAudioIOStream* FAudio_memopen(void *mem, int len)
{
	struct FAudio_mem *data;
	FAudioIOStream *io;

	io = (FAudioIOStream*) FAudio_malloc(sizeof(FAudioIOStream));
	if (!io) return NULL;

	data = FAudio_malloc(sizeof(struct FAudio_mem));
	if (!data)
	{
		FAudio_free(io);
		return NULL;
	}

	data->mem = mem;
	data->len = len;
	data->pos = 0;

	io->data = data;
	io->read = FAudio_mem_read;
	io->seek = FAudio_mem_seek;
	io->close = FAudio_mem_close;
	io->lock = FAudio_PlatformCreateMutex();
	return io;
}

uint8_t* FAudio_memptr(FAudioIOStream *io, size_t offset)
{
	struct FAudio_mem *memio = io->data;
	return (uint8_t *)memio->mem + offset;
}

void FAudio_close(FAudioIOStream *io)
{
	io->close(io->data);
	FAudio_PlatformDestroyMutex((FAudioMutex) io->lock);
	FAudio_free(io);
}

#else

extern int this_tu_is_empty;

#endif /* FAUDIO_WIN32_PLATFORM */
