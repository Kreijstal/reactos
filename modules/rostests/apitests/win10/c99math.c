/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     C99 math and floating-point environment functions of ucrtbase
 */
#include <apitest.h>

/* From the UCRT fenv.h */
#define UCRT_FE_TONEAREST  0x0000
#define UCRT_FE_UPWARD     0x0200
#define UCRT_FE_INEXACT    0x0001
#define UCRT_FE_DIVBYZERO  0x0008
typedef struct { unsigned long Ctl, Stat; } UCRT_FENV;

static HMODULE Ucrt;
typedef double (__cdecl *D_D)(double);
typedef float (__cdecl *F_F)(float);
typedef long (__cdecl *L_D)(double);
typedef long (__cdecl *L_F)(float);
typedef long long (__cdecl *LL_D)(double);
typedef double (__cdecl *D_DDP)(double, double, int *);
typedef double (__cdecl *D_DD)(double, double);
typedef int (__cdecl *I_V)(void);
typedef int (__cdecl *I_I)(int);
typedef int (__cdecl *I_E)(UCRT_FENV *);
typedef int (__cdecl *I_CE)(const UCRT_FENV *);
#define GET(Type, Name) Type p##Name = (Type)GetProcAddress(Ucrt, #Name)

START_TEST(c99math)
{
    volatile double Zero = 0.0, Three = 3.0;
    UCRT_FENV Env, Held;
    int Quo;

    Ucrt = LoadLibraryW(L"ucrtbase.dll");
    if (!Ucrt)
    {
        skip("No ucrtbase\n");
        return;
    }
    {
        GET(D_D, cbrt);
        GET(F_F, cbrtf);
        GET(L_D, lround);
        GET(L_F, lroundf);
        GET(LL_D, llround);
        GET(D_D, rint);
        GET(D_D, nearbyint);
        GET(D_DDP, remquo);
        GET(D_DD, remainder);
        GET(D_DD, fdim);
        GET(I_V, fegetround);
        GET(I_I, fesetround);
        GET(I_I, fetestexcept);
        GET(I_I, feclearexcept);
        GET(I_E, fegetenv);
        GET(I_CE, fesetenv);
        GET(I_E, feholdexcept);

        ok(pcbrt(27.0) == 3.0, "cbrt(27) = %f\n", pcbrt(27.0));
        ok(pcbrt(-8.0) == -2.0, "cbrt(-8) = %f\n", pcbrt(-8.0));
        ok(pcbrt(0.001) > 0.0999999 && pcbrt(0.001) < 0.1000001, "cbrt(0.001) = %f\n", pcbrt(0.001));
        ok(pcbrtf(64.0f) == 4.0f, "cbrtf(64) = %f\n", pcbrtf(64.0f));

        ok(plround(2.5) == 3 && plround(-2.5) == -3 && plround(100.0) == 100 && plround(2.4) == 2,
           "lround: %ld %ld %ld %ld\n", plround(2.5), plround(-2.5), plround(100.0), plround(2.4));
        ok(plroundf(0.5f) == 1, "lroundf(0.5) = %ld\n", plroundf(0.5f));
        ok(pllround(1e10) == 10000000000LL, "llround(1e10) wrong\n");

        /* Round to nearest, ties to even */
        ok(print(2.5) == 2.0 && print(3.5) == 4.0 && print(-2.5) == -2.0, "rint: %f %f %f\n",
           print(2.5), print(3.5), print(-2.5));
        ok(pnearbyint(1.4) == 1.0, "nearbyint(1.4) = %f\n", pnearbyint(1.4));

        ok(premquo(10.0, 3.0, &Quo) == 1.0 && Quo == 3, "remquo(10, 3) = %f, %d\n", premquo(10.0, 3.0, &Quo), Quo);
        ok(premquo(11.0, 3.0, &Quo) == -1.0 && Quo == 4, "remquo(11, 3) = %f, %d\n", premquo(11.0, 3.0, &Quo), Quo);
        ok(premainder(5.0, 2.0) == 1.0, "remainder(5, 2) = %f\n", premainder(5.0, 2.0));
        ok(pfdim(5.0, 3.0) == 2.0 && pfdim(3.0, 5.0) == 0.0, "fdim wrong\n");

        ok(pfegetround() == UCRT_FE_TONEAREST, "Rounding mode %x\n", pfegetround());
        ok(pfesetround(UCRT_FE_UPWARD) == 0, "fesetround failed\n");
        ok(pfegetround() == UCRT_FE_UPWARD, "Rounding mode %x\n", pfegetround());
        ok(print(2.1) == 3.0, "rint(2.1) upward = %f\n", print(2.1));
        pfesetround(UCRT_FE_TONEAREST);

        pfeclearexcept(0x1f);
        ok(!pfetestexcept(UCRT_FE_INEXACT), "Inexact still set\n");
        ok(1.0 / Three > 0.0, "Division\n");
        ok(pfetestexcept(UCRT_FE_INEXACT), "1/3 did not set inexact\n");
        ok(pfeclearexcept(UCRT_FE_INEXACT) == 0 && !pfetestexcept(UCRT_FE_INEXACT), "Clearing inexact failed\n");

        /* nearbyint does not raise inexact */
        ok(pnearbyint(2.7) == 3.0 && !pfetestexcept(UCRT_FE_INEXACT), "nearbyint raised inexact\n");

        ok(pfegetenv(&Env) == 0, "fegetenv failed\n");
        ok(pfeholdexcept(&Held) == 0, "feholdexcept failed\n");
        ok(1.0 / Zero > 0.0, "Division by zero\n");
        ok(pfetestexcept(UCRT_FE_DIVBYZERO), "1/0 did not set divide by zero\n");
        ok(pfesetenv(&Env) == 0, "fesetenv failed\n");
        ok(!pfetestexcept(UCRT_FE_DIVBYZERO), "fesetenv did not restore the flags\n");
    }
    FreeLibrary(Ucrt);
}
