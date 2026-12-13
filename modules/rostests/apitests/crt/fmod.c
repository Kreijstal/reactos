/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Remainders, including partial x87 FPREM reductions.
 */

#if !defined(_CRTBLD) && !defined(_M_IX86)
#define _CRTBLD /* Test the exported fmodf, not an inline wrapper. */
#endif
#include "math_helpers.h"

#ifdef _MSC_VER
#pragma function(fmod)
#ifdef _M_AMD64
#pragma function(fmodf)
#endif
#endif

START_TEST(fmod)
{
    static const struct
    {
        double x, y, expected;
    } cases[] =
    {
        { 361.25, 360.0, 1.25 },
        { -361.25, 360.0, -1.25 },
        { 721.25, -360.0, 1.25 },
        { 0.125, 360.0, 0.125 },
        { 360.0, 360.0, 0.0 },
        { -720.0, 360.0, -0.0 },
        /* 2^100 is exactly representable in both precisions. */
        { 1.267650600228229401496703205376e30, 3.0, 1.0 },
    };
    unsigned int i;

    for (i = 0; i < _countof(cases); ++i)
    {
        double d = fmod(cases[i].x, cases[i].y);
        float f = fmodf((float)cases[i].x, (float)cases[i].y);

        ok(dbl_to_u64(d) == dbl_to_u64(cases[i].expected),
           "fmod(%g, %g) returned %g, expected %g\n",
           cases[i].x, cases[i].y, d, cases[i].expected);
        ok(flt_to_u32(f) == flt_to_u32((float)cases[i].expected),
           "fmodf(%g, %g) returned %g, expected %g\n",
           cases[i].x, cases[i].y, f, cases[i].expected);
    }
}
