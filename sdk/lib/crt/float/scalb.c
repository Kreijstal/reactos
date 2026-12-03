/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS system libraries
 * FILE:        lib/sdk/crt/float/scalb.c
 * PURPOSE:     Floating-point number scaling
 * PROGRAMER:   Pierre Schweitzer (pierre@reactos.org)
 */

#include <precomp.h>

/*
 * @implemented
 */
double _scalb(double x, long exp)
{
    /* Any NaN is a domain error; x + x quiets a signaling one */
    if (_isnan(x))
    {
        errno = EDOM;
        return x + x;
    }

    return ldexp(x, exp);
}
