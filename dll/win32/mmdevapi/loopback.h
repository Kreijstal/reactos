/* SPDX-License-Identifier: LGPL-2.1-or-later
 * WDMAUD shared-mode render monitor. One timeline per logon and endpoint.
 * Only capture clients create the section. Audio renderers never wait for
 * a reader. Each reader has an independent cursor, including across wraps.
 */
#pragma once

#define MONITOR_FRAMES 32768
#define MONITOR_PERIOD 480

struct monitor_buffer
{
    volatile LONG readers;
    volatile LONG heartbeat;
    DECLSPEC_ALIGN(8) volatile LONG64 samples[MONITOR_FRAMES];
};

struct monitor_stream
{
    HANDLE mapping;
    struct monitor_buffer *buffer;
    DWORD cursor, retry;
    BOOL capture, valid;
};

static BOOL monitor_open(struct monitor_stream *monitor, DWORD index)
{
    TOKEN_STATISTICS stats;
    HANDLE token, mapping;
    DWORD size;
    WCHAR name[96];
    BOOL ok;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return FALSE;
    ok = GetTokenInformation(token, TokenStatistics, &stats, sizeof(stats), &size);
    CloseHandle(token);
    if (!ok)
        return FALSE;

    wsprintfW(name, L"Local\\ReactOS.WDMAUD.PCM.v1.%08lx%08lx.%lu",
              (DWORD)stats.AuthenticationId.HighPart, stats.AuthenticationId.LowPart, index);
    if (monitor->capture)
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                     sizeof(struct monitor_buffer), name);
    else
        mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, name);
    if (!mapping)
        return FALSE;
    monitor->buffer = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(struct monitor_buffer));
    if (!monitor->buffer)
    {
        CloseHandle(mapping);
        return FALSE;
    }
    monitor->mapping = mapping;
    if (monitor->capture)
    {
        InterlockedIncrement(&monitor->buffer->readers);
        InterlockedExchange(&monitor->buffer->heartbeat, GetTickCount());
    }
    monitor->valid = FALSE;
    return TRUE;
}

static void monitor_close(struct monitor_stream *monitor)
{
    if (!monitor->buffer)
        return;
    if (monitor->capture)
        InterlockedDecrement(&monitor->buffer->readers);
    UnmapViewOfFile(monitor->buffer);
    CloseHandle(monitor->mapping);
    monitor->mapping = NULL;
    monitor->buffer = NULL;
    monitor->valid = FALSE;
}

static WORD monitor_add(SHORT x, SHORT y)
{
    int sum = x + y;
    return (WORD)(sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum);
}

static void monitor_submit(struct monitor_stream *monitor, DWORD index, const WAVEFORMATEX *format,
                           const BYTE *data, UINT32 frames)
{
    DWORD now = GetTickCount(), start = now * 48, count, i;
    const SHORT *input = (const SHORT *)data;
    if (format->wBitsPerSample != 16 || !format->nChannels || !format->nSamplesPerSec)
        return;
    if (!monitor->buffer)
    {
        if (monitor->retry && (LONG)(monitor->retry - now) > 0)
            return;
        monitor->retry = now + 250;
        if (!monitor_open(monitor, index))
            return;
    }
    if (!monitor->buffer->readers || now - (DWORD)monitor->buffer->heartbeat > 1000)
    {
        monitor_close(monitor);
        return;
    }
    count = MulDiv(frames, 48000, format->nSamplesPerSec);
    if (!count || count > MONITOR_FRAMES / 2)
        return;
    if (!monitor->valid || (LONG)(monitor->cursor - start) < -960 ||
        (LONG)(monitor->cursor - start) > MONITOR_FRAMES / 2)
    {
        monitor->cursor = start;
        monitor->valid = TRUE;
    }
    for (i = 0; i < count; ++i)
    {
        DWORD pos = monitor->cursor++;
        volatile LONG64 *slot = &monitor->buffer->samples[pos % MONITOR_FRAMES];
        const SHORT *p = input + (UINT32)((UINT64)i * frames / count) * format->nChannels;
        LONG64 old, sample;
        unsigned tries = 0;
        /* The timestamp and the stereo pair are one atomic value. Never
         * block the render thread on another process mixing the same frame. */
        do
        {
            SHORT l = p[0], r = p[format->nChannels > 1];
            old = InterlockedCompareExchange64(slot, 0, 0);
            if ((DWORD)((UINT64)old >> 32) == pos)
            {
                l = monitor_add(l, (SHORT)old);
                r = monitor_add(r, (SHORT)(old >> 16));
            }
            sample = ((UINT64)pos << 32) | ((DWORD)(WORD)r << 16) | (WORD)l;
        } while (InterlockedCompareExchange64(slot, sample, old) != old && ++tries < 4);
    }
}

static BOOL monitor_read(struct monitor_stream *monitor, SHORT *data)
{
    DWORD now = GetTickCount(), end = now * 48;
    unsigned i;
    if (!monitor->buffer)
        return FALSE;
    InterlockedExchange(&monitor->buffer->heartbeat, now);
    if (!monitor->valid || (LONG)(end - monitor->cursor) > MONITOR_FRAMES / 2)
    {
        monitor->cursor = end;
        monitor->valid = TRUE;
    }
    if ((LONG)(end - monitor->cursor) < MONITOR_PERIOD + 960)
        return FALSE;
    for (i = 0; i < MONITOR_PERIOD; ++i)
    {
        DWORD pos = monitor->cursor++;
        LONG64 value = InterlockedCompareExchange64(&monitor->buffer->samples[pos % MONITOR_FRAMES], 0, 0);
        if ((DWORD)((UINT64)value >> 32) != pos)
            value = 0;
        *data++ = (SHORT)value;
        *data++ = (SHORT)(value >> 16);
    }
    return TRUE;
}
