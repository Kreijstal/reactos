/*
 * COPYRIGHT:       BSD - See COPYING.ARM in the top level directory
 * PROJECT:         ReactOS CRT library
 * PURPOSE:         Portable implementation of roundf
 * PROGRAMMER:      Timo Kreuzer (timo.kreuzer@reactos.org)
 */

#include <math.h>

float roundf(float arg)
{
    union { float f; unsigned int u; } bits;
    float integral;

    /* Infinities and NaNs are returned unchanged (no arithmetic, so a
     * signaling NaN keeps its payload) */
    bits.f = arg;
    if ((bits.u & 0x7f800000) == 0x7f800000)
        return arg;

    /* Round half away from zero, keeping the sign of arg (see round) */
    if (arg >= 0.0f)
    {
        integral = floorf(arg);
        if (arg - integral >= 0.5f)
            integral += 1.0f;
    }
    else
    {
        integral = ceilf(arg);
        if (integral - arg >= 0.5f)
            integral -= 1.0f;
    }
    return integral;
}
