/*
 * Copyright 2014 Austin English (MFGetSystemTime)
 * Copyright 2017 Alistair Leslie-Hughes
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include <windef.h>
#include <winbase.h>

struct frame_rate
{
    UINT64 time;
    UINT64 rate;
};

static const struct frame_rate known_rates[] =
{
#define KNOWN_RATE(ft,n,d) { ft, ((UINT64)n << 32) | d }
    KNOWN_RATE(417188, 24000, 1001),
    KNOWN_RATE(416667,    24,    1),
    KNOWN_RATE(400000,    25,    1),
    KNOWN_RATE(333667, 30000, 1001),
    KNOWN_RATE(333333,    30,    1),
    KNOWN_RATE(200000,    50,    1),
    KNOWN_RATE(166833, 60000, 1001),
    KNOWN_RATE(166667,    60,    1),
#undef KNOWN_RATE
};

static const struct frame_rate *known_rate_from_rate(UINT64 rate)
{
    UINT i;
    for (i = 0; i < ARRAYSIZE(known_rates); i++)
    {
        if (rate == known_rates[i].rate)
            return known_rates + i;
    }
    return NULL;
}

static const struct frame_rate *known_rate_from_time(UINT64 time)
{
    UINT i;
    for (i = 0; i < ARRAYSIZE(known_rates); i++)
    {
        if (time >= known_rates[i].time - 30
                && time <= known_rates[i].time + 30)
            return known_rates + i;
    }
    return NULL;
}

/***********************************************************************
 *      MFFrameRateToAverageTimePerFrame (mfplat.@)
 */
HRESULT WINAPI MFFrameRateToAverageTimePerFrame(UINT32 numerator, UINT32 denominator, UINT64 *avgframetime)
{
    UINT64 rate = ((UINT64)numerator << 32) | denominator;
    const struct frame_rate *entry;

    if (!avgframetime) return E_POINTER;

    if ((entry = known_rate_from_rate(rate)))
        *avgframetime = entry->time;
    else
        *avgframetime = numerator ? denominator * (UINT64)10000000 / numerator : 0;

    return S_OK;
}

static unsigned int get_gcd(unsigned int a, unsigned int b)
{
    unsigned int m;

    while (b)
    {
        m = a % b;
        a = b;
        b = m;
    }

    return a;
}

/***********************************************************************
 *      MFAverageTimePerFrameToFrameRate (mfplat.@)
 */
HRESULT WINAPI MFAverageTimePerFrameToFrameRate(UINT64 avgtime, UINT32 *numerator, UINT32 *denominator)
{
    const struct frame_rate *entry;
    unsigned int gcd;

    if (!numerator || !denominator) return E_POINTER;

    if ((entry = known_rate_from_time(avgtime)))
    {
        *numerator = entry->rate >> 32;
        *denominator = entry->rate;
    }
    else if (avgtime)
    {
        if (avgtime > 100000000) avgtime = 100000000;
        gcd = get_gcd(10000000, avgtime);
        *numerator = 10000000 / gcd;
        *denominator = avgtime / gcd;
    }
    else
    {
        *numerator = *denominator = 0;
    }

    return S_OK;
}

LONGLONG WINAPI MFGetSystemTime(void)
{
    LARGE_INTEGER frequency, counter;

    if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&counter))
        return 0;

    /* Split whole seconds out before scaling to avoid overflowing on long uptimes. */
    return (counter.QuadPart / frequency.QuadPart) * 10000000 +
           (counter.QuadPart % frequency.QuadPart) * 10000000 / frequency.QuadPart;
}
