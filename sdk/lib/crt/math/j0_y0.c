#include <math.h>
#include <float.h>
#include "ieee754/ieee754.h"

int *_errno(void);

/* A NaN argument comes back quiet, an infinite one gives the default NaN;
 * both are domain errors */
static double bessel_j0y0_nonfinite(double num)
{
  union { unsigned long long l; double d; } nan_ind = { 0xFFF8000000000000ULL };

  *_errno() = EDOM;
  return _isnan(num) ? num + num : nan_ind.d;
}

/*
 * @implemented
 */
double _j0(double num)
{
  if (!_finite(num)) return bessel_j0y0_nonfinite(num);
  return __ieee754_j0(num);
}

/*
 * @implemented
 */
double _y0(double num)
{
  int fpclass = _fpclass(num);

  if (!_finite(num)) return bessel_j0y0_nonfinite(num);

  /* The pole at 0 is a range error, for either sign of zero */
  if (fpclass == _FPCLASS_PZ || fpclass == _FPCLASS_NZ)
  {
    *_errno() = ERANGE;
    return -HUGE_VAL;
  }

  if (fpclass == _FPCLASS_NN || fpclass == _FPCLASS_ND)
    *_errno() = EDOM;

  /* An overflow to -inf next to the pole stays -inf without an error */
  return __ieee754_y0(num);
}
