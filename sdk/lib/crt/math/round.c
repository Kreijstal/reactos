/*
 * COPYRIGHT:       BSD - See COPYING.ARM in the top level directory
 * PROJECT:         ReactOS CRT library
 * PURPOSE:         Portable implementation of round
 * PROGRAMMER:      Timo Kreuzer (timo.kreuzer@reactos.org)
 */

#include <math.h>

double round(double arg)
{
    union { double d; unsigned long long u; } bits;
    double integral;

    /* Infinities and NaNs are returned unchanged (no arithmetic, so a
     * signaling NaN keeps its payload) */
    bits.d = arg;
    if ((bits.u & 0x7ff0000000000000ULL) == 0x7ff0000000000000ULL)
        return arg;

    /* Round half away from zero; the result keeps the sign of arg, so
     * -0.0 and (-0.5, 0) give -0.0. Comparing with the truncated value
     * avoids the error of adding 0.5 first. */
    if (arg >= 0.0)
    {
        integral = floor(arg);
        if (arg - integral >= 0.5)
            integral += 1.0;
    }
    else
    {
        integral = ceil(arg);
        if (integral - arg >= 0.5)
            integral -= 1.0;
    }
    return integral;
}
