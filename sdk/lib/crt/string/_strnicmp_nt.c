/*
 * PROJECT:     ReactOS NT CRT library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Implementation of _strnicmp
 * COPYRIGHT:   Copyright 2025 Timo Kreuzer <timo.kreuzer@reactos.org>
 */

#include <string.h>

_Check_return_
int
__cdecl
_strnicmp(
    _In_reads_or_z_(_MaxCount) char const* _String1,
    _In_reads_or_z_(_MaxCount) char const* _String2,
    _In_ size_t _MaxCount)
{
    unsigned char const* p1 = (unsigned char const*)_String1;
    unsigned char const* p2 = (unsigned char const*)_String2;
    size_t remaining = _MaxCount;
    unsigned char chr1, chr2;

    while (remaining-- != 0)
    {
        chr1 = *p1++;
        chr2 = *p2++;

        if (chr1 != chr2)
        {
            if ((chr1 >= 'A') && (chr1 <= 'Z'))
                chr1 += ('a' - 'A');
            if ((chr2 >= 'A') && (chr2 <= 'Z'))
                chr2 += ('a' - 'A');

            if (chr1 != chr2)
            {
#ifdef _M_IX86
                /* The x86 version returns the sign only */
                return (chr1 < chr2) ? -1 : 1;
#else
                return chr1 - chr2;
#endif
            }
        }
        else if (chr1 == 0)
        {
            break;
        }
    }

    return 0;
}
