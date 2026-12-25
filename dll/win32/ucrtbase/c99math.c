/*
 * PROJECT:     ReactOS UCRT
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     C99 math and floating-point environment functions
 * COPYRIGHT:   The math functions follow musl libc (MIT license),
 *              Copyright 2005-2020 Rich Felker, et al.
 */

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <float.h>
#include <fenv.h>
#define _USE_MATH_DEFINES
#include <math.h>
#ifdef _M_AMD64
#include <xmmintrin.h>
#endif

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable:4163 4164)
#pragma function(lrint, lrintf, rint, rintf)
#pragma warning(pop)
#endif

/* The status flags the C99 interfaces deal with, as _statusfp reports them */
#define STATUS_FLAGS (FE_INEXACT | FE_UNDERFLOW | FE_OVERFLOW | FE_DIVBYZERO | FE_INVALID)

/* The control bits fenv_t carries: exception masks and rounding mode */
#define CONTROL_BITS (_EM_INEXACT | _EM_UNDERFLOW | _EM_OVERFLOW | _EM_ZERODIVIDE | _EM_INVALID | _MCW_RC)

/*
 * Sets the status flags to exactly Flags (FE_* bits). _clearfp clears them;
 * there is no CRT interface to set them. On x64, where code computes with
 * SSE, they are set in the SSE status register. Elsewhere they are raised by
 * operations that raise them, which also raises inexact with overflow and
 * underflow.
 */
static void set_status_flags(unsigned int Flags)
{
    _clearfp();
#ifdef _M_AMD64
    if (Flags & STATUS_FLAGS)
    {
        unsigned int Csr = _mm_getcsr() & ~0x3fu;

        if (Flags & FE_INVALID)   Csr |= 0x01;
        if (Flags & FE_DIVBYZERO) Csr |= 0x04;
        if (Flags & FE_OVERFLOW)  Csr |= 0x08;
        if (Flags & FE_UNDERFLOW) Csr |= 0x10;
        if (Flags & FE_INEXACT)   Csr |= 0x20;
        _mm_setcsr(Csr);
    }
#else
    {
        volatile double Zero = 0.0, One = 1.0, Three = 3.0, Max = DBL_MAX, Min = DBL_MIN, Result;

        if (Flags & FE_INVALID)   Result = Zero / Zero;
        if (Flags & FE_DIVBYZERO) Result = One / Zero;
        if (Flags & FE_OVERFLOW)  Result = Max * Max;
        if (Flags & FE_UNDERFLOW) Result = Min * Min;
        if (Flags & FE_INEXACT)   Result = One / Three;
        (void)Result;
    }
#endif
}

/* FLOATING-POINT ENVIRONMENT ************************************************/

int __cdecl fegetround(void)
{
    return _controlfp(0, 0) & _MCW_RC;
}

int __cdecl fesetround(int Round)
{
    if (Round & ~_MCW_RC)
        return 1;
    _controlfp(Round, _MCW_RC);
    return 0;
}

int __cdecl fetestexcept(int Excepts)
{
    return _statusfp() & Excepts & STATUS_FLAGS;
}

int __cdecl feclearexcept(int Excepts)
{
    if (Excepts & ~STATUS_FLAGS)
        return 1;
    set_status_flags(_statusfp() & STATUS_FLAGS & ~Excepts);
    return 0;
}

int __cdecl fegetexceptflag(fexcept_t *Flags, int Excepts)
{
    *Flags = _statusfp() & Excepts & STATUS_FLAGS;
    return 0;
}

int __cdecl fesetexceptflag(const fexcept_t *Flags, int Excepts)
{
    unsigned int Status;

    if (Excepts & ~STATUS_FLAGS)
        return 1;
    Status = _statusfp() & STATUS_FLAGS & ~Excepts;
    set_status_flags(Status | (*Flags & Excepts));
    return 0;
}

/*
 * fenv_t keeps the exception masks and the rounding mode as _controlfp
 * reports them, the masks again in the top byte as the SSE ones (the
 * layout of the FE_DFL_ENV the headers compile into programs), and the
 * status flags.
 */
int __cdecl fegetenv(fenv_t *Env)
{
    unsigned int Control = _controlfp(0, 0);

    Env->_Fe_ctl = (Control & CONTROL_BITS) | ((Control & 0x3f) << 24);
    Env->_Fe_stat = _statusfp() & STATUS_FLAGS;
    return 0;
}

int __cdecl fesetenv(const fenv_t *Env)
{
    _controlfp(Env->_Fe_ctl & CONTROL_BITS, CONTROL_BITS);
    set_status_flags(Env->_Fe_stat & STATUS_FLAGS);
    return 0;
}

int __cdecl feholdexcept(fenv_t *Env)
{
    fegetenv(Env);
    _clearfp();
    _controlfp(_MCW_EM, _MCW_EM);
    return 0;
}

/* CUBE ROOTS ****************************************************************/

double __cdecl cbrt(double x)
{
    static const uint32_t B1 = 715094163, B2 = 696219795;
    static const double P0 =  1.87595182427177009643,
                        P1 = -1.88497979543377169875,
                        P2 =  1.621429720105354466140,
                        P3 = -0.758397934778766047437,
                        P4 =  0.145996192886612446982;
    union { double f; uint64_t i; } u = { x };
    double r, s, t, w;
    uint32_t hx = u.i >> 32 & 0x7fffffff;

    if (hx >= 0x7ff00000) /* NaN, infinity */
        return x + x;

    if (hx < 0x00100000) /* zero or subnormal */
    {
        u.f = x * 0x1p54;
        hx = u.i >> 32 & 0x7fffffff;
        if (hx == 0)
            return x;
        hx = hx / 3 + B2;
    }
    else
    {
        hx = hx / 3 + B1;
    }
    u.i &= 1ULL << 63;
    u.i |= (uint64_t)hx << 32;
    t = u.f;

    /* Polynomial to about 23 bits */
    r = (t * t) * (t / x);
    t = t * ((P0 + r * (P1 + r * P2)) + ((r * r) * r) * (P3 + r * P4));

    /* Round to 23 bits, then one Newton step to 53 bits */
    u.f = t;
    u.i = (u.i + 0x80000000) & 0xffffffffc0000000ULL;
    t = u.f;
    s = t * t;
    r = x / s;
    w = t + t;
    r = (r - t) / (w + r);
    return t + t * r;
}

float __cdecl cbrtf(float x)
{
    static const unsigned B1 = 709958130, B2 = 642849266;
    union { float f; uint32_t i; } u = { x };
    double r, T;
    uint32_t hx = u.i & 0x7fffffff;

    if (hx >= 0x7f800000) /* NaN, infinity */
        return x + x;

    if (hx < 0x00800000) /* zero or subnormal */
    {
        if (hx == 0)
            return x;
        u.f = x * 0x1p24f;
        hx = u.i & 0x7fffffff;
        hx = hx / 3 + B2;
    }
    else
    {
        hx = hx / 3 + B1;
    }
    u.i &= 0x80000000;
    u.i |= hx;

    /* Two Halley steps in double precision */
    T = u.f;
    r = T * T * T;
    T = T * ((double)x + x + r) / (x + r + r);
    r = T * T * T;
    T = T * ((double)x + x + r) / (x + r + r);
    return (float)T;
}

/* ROUNDING ******************************************************************/

/* To the integer in the current rounding mode */
double __cdecl rint(double x)
{
    union { double f; uint64_t i; } u = { x };
    int e = u.i >> 52 & 0x7ff;
    int s = u.i >> 63;
    volatile double y;

    if (e >= 0x3ff + 52)
        return x;
    /* Round at the declared precision even when x87 keeps intermediates
     * in extended precision. */
    y = s ? x - 0x1p52 : x + 0x1p52;
    y = s ? y + 0x1p52 : y - 0x1p52;
    if (y == 0)
        return s ? -0.0 : 0.0;
    return y;
}

float __cdecl rintf(float x)
{
    union { float f; uint32_t i; } u = { x };
    int e = u.i >> 23 & 0xff;
    int s = u.i >> 31;
    volatile float y;

    if (e >= 0x7f + 23)
        return x;
    y = s ? x - 0x1p23f : x + 0x1p23f;
    y = s ? y + 0x1p23f : y - 0x1p23f;
    if (y == 0)
        return s ? -0.0f : 0.0f;
    return y;
}

/* rint without raising the inexact exception */
double __cdecl nearbyint(double x)
{
    int Inexact = fetestexcept(FE_INEXACT);

    x = rint(x);
    if (!Inexact)
        feclearexcept(FE_INEXACT);
    return x;
}

float __cdecl nearbyintf(float x)
{
    int Inexact = fetestexcept(FE_INEXACT);

    x = rintf(x);
    if (!Inexact)
        feclearexcept(FE_INEXACT);
    return x;
}

#ifdef __clang__
/* An inline function of <fenv.h>, that clang calls: this makes it exist here */
extern int __cdecl feraiseexcept(int Excepts);
#endif

/* Windows long is 32 bits even on Win64. Check the rounded value in
 * double precision since (float)LONG_MAX rounds up to 2^31. */
static long rounded_to_long(double value)
{
    if (value >= LONG_MIN && value <= LONG_MAX)
        return (long)value;

    errno = EDOM;
    feraiseexcept(FE_INVALID);
    return 0;
}

long __cdecl lrint(double x)
{
    return rounded_to_long(rint(x));
}

long __cdecl lrintf(float x)
{
    return rounded_to_long(rintf(x));
}

long long __cdecl llrint(double x)
{
    return (long long)rint(x);
}

long long __cdecl llrintf(float x)
{
    return (long long)rintf(x);
}

/* Half way cases away from zero */
long __cdecl lround(double x)
{
    return (long)round(x);
}

long __cdecl lroundf(float x)
{
    return (long)roundf(x);
}

long long __cdecl llround(double x)
{
    return (long long)round(x);
}

long long __cdecl llroundf(float x)
{
    return (long long)roundf(x);
}

/* REMAINDERS ****************************************************************/

/* x - n * y with n the integer nearest x / y; the low bits of n in *quo */
double __cdecl remquo(double x, double y, int *quo)
{
    union { double f; uint64_t i; } ux = { x }, uy = { y };
    int ex = ux.i >> 52 & 0x7ff;
    int ey = uy.i >> 52 & 0x7ff;
    int sx = ux.i >> 63;
    int sy = uy.i >> 63;
    uint32_t q;
    uint64_t i;
    uint64_t uxi = ux.i;

    *quo = 0;
    if (uy.i << 1 == 0 || _isnan(y) || ex == 0x7ff)
        return (x * y) / (x * y);
    if (ux.i << 1 == 0)
        return x;

    /* Normalize x and y */
    if (!ex)
    {
        for (i = uxi << 12; i >> 63 == 0; ex--, i <<= 1);
        uxi <<= -ex + 1;
    }
    else
    {
        uxi &= ~0ULL >> 12;
        uxi |= 1ULL << 52;
    }
    if (!ey)
    {
        for (i = uy.i << 12; i >> 63 == 0; ey--, i <<= 1);
        uy.i <<= -ey + 1;
    }
    else
    {
        uy.i &= ~0ULL >> 12;
        uy.i |= 1ULL << 52;
    }

    q = 0;
    if (ex < ey)
    {
        if (ex + 1 == ey)
            goto end;
        return x;
    }

    /* x mod y */
    for (; ex > ey; ex--)
    {
        i = uxi - uy.i;
        if (i >> 63 == 0)
        {
            uxi = i;
            q++;
        }
        uxi <<= 1;
        q <<= 1;
    }
    i = uxi - uy.i;
    if (i >> 63 == 0)
    {
        uxi = i;
        q++;
    }
    if (uxi == 0)
        ex = -60;
    else
        for (; uxi >> 52 == 0; uxi <<= 1, ex--);

end:
    /* Scale the result and choose between |x| and |x| - |y| */
    if (ex > 0)
    {
        uxi -= 1ULL << 52;
        uxi |= (uint64_t)ex << 52;
    }
    else
    {
        uxi >>= -ex + 1;
    }
    ux.i = uxi;
    x = ux.f;
    if (sy)
        y = -y;
    if (ex == ey || (ex + 1 == ey && (2 * x > y || (2 * x == y && q % 2))))
    {
        x -= y;
        q++;
    }
    q &= 0x7fffffff;
    *quo = sx ^ sy ? -(int)q : (int)q;
    return sx ? -x : x;
}

/* The remainder of floats is exact in double precision */
float __cdecl remquof(float x, float y, int *quo)
{
    return (float)remquo(x, y, quo);
}

double __cdecl remainder(double x, double y)
{
    int q;
    return remquo(x, y, &q);
}

float __cdecl remainderf(float x, float y)
{
    int q;
    return (float)remquo(x, y, &q);
}

/* POSITIVE DIFFERENCE *******************************************************/

double __cdecl fdim(double x, double y)
{
    if (_isnan(x)) return x;
    if (_isnan(y)) return y;
    return x > y ? x - y : 0;
}

float __cdecl fdimf(float x, float y)
{
    if (_isnan(x)) return x;
    if (_isnan(y)) return y;
    return x > y ? x - y : 0;
}
