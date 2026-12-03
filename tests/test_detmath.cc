/* math/detmath.h: deterministic elementary functions.
 *
 *  - Accuracy: under GCC the results are compared with libquadmath (an
 *    offline oracle, linked into this test only) against the bounds the
 *    header states. Other compilers skip this part.
 *  - Determinism: digests of the output bits over fixed inputs are pinned
 *    (one for the functions present before atan2, one for the inverse
 *    trigonometric functions), plus the bits of atan2, atan, asin and acos at
 *    listed inputs. They must be the same under every compiler and platform;
 *    LITESTL_PRINT_GOLDENS=1 prints them.
 *  - Special values and identities, everywhere. */

#include "../math/detmath.h"
#include "splitmix64.h"
#include "test_harness.h"

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

#ifdef LITESTL_TEST_QUADMATH
#include <quadmath.h>
#endif

test_init;

namespace dm = litestl::math::detmath;
using litestl::test::SplitMix64;

namespace {

uint64_t bits(double x)
{
  uint64_t u;
  memcpy(&u, &x, 8);
  return u;
}

/* inputs: |x| = 2^e (1 + m), e uniform in [lo, hi], random sign if signed */
double draw(SplitMix64 &r, int lo, int hi, bool sign)
{
  const double v = r.finite(lo, hi);
  return sign ? v : std::fabs(v);
}

double uniform(SplitMix64 &r, double a, double b)
{
  return a + (b - a) * r.unit();
}

/* a positive ratio next to one of atan's reduction boundaries: 1/16, the
 * midpoints (2j + 1)/32 between table points, and 1 */
double near_atan_boundary(SplitMix64 &r)
{
  const int64_t j = r.range(0, 16);
  const double b = j == 0 ? 0x1p-4 : (j == 16 ? 1.0 : double(2 * j + 1) / 32);
  if (r.coin()) {
    return b + double(r.range(-8, 8)) * dm::ulp(b);
  }
  return b * (1 + uniform(r, -1e-9, 1e-9));
}

#ifdef LITESTL_TEST_QUADMATH

struct Stat {
  const char *name;
  double bound;
  bool absolute;
  double worst = 0;
  double worst_x = 0;
  double worst_x2 = NAN; /* second argument (atan2's x) */
  int64_t fails = 0;
  int64_t n = 0;
};

/* error of y against the exact value q, in ulp(q) or absolute */
void record(Stat &s, double x, double y, __float128 q, double x2 = NAN)
{
  s.n++;
  double err;
  if (s.absolute) {
    err = double(fabsq(__float128(y) - q));
  }
  else {
    const double qd = double(q);
    if (!std::isfinite(qd) || std::fabs(qd) < 0x1p-1022) {
      return; /* overflow and subnormal results: no relative bound */
    }
    err = double(fabsq(__float128(y) - q) / __float128(dm::ulp(qd)));
  }
  if (err > s.worst) {
    s.worst = err;
    s.worst_x = x;
    s.worst_x2 = x2;
  }
  if (!(err <= s.bound)) {
    if (s.fails < 5) {
      fprintf(stderr, "[%s] x = %a, %a: got %a, err %.3g > %.3g\n", s.name, x, x2, y, err, s.bound);
    }
    s.fails++;
  }
}

void report(const Stat &s)
{
  printf("%-14s worst %.3g %s (bound %.3g) at x = %a", s.name, s.worst, s.absolute ? "abs" : "ulp", s.bound,
         s.worst_x);
  if (!std::isnan(s.worst_x2)) {
    printf(", %a", s.worst_x2);
  }
  printf(" over %" PRId64 "\n", s.n);
  test_assert(s.fails == 0);
}

__float128 q_reduce(__float128 x)
{
  const __float128 tp = 2 * M_PIq;
  const __float128 k = roundq(x / tp);
  __float128 r = x - k * tp;
  if (r <= -M_PIq) {
    r += tp;
  }
  if (r > M_PIq) {
    r -= tp;
  }
  return r;
}

void test_accuracy()
{
  const int64_t n = litestl::test::cases(200000);
  SplitMix64 r(0xde7);
  Stat sin_small{"sin |x|<pi/4", dm::kSinCosUlp, false}, cos_small{"cos |x|<pi/4", dm::kSinCosUlp, false};
  Stat sin_big{"sin", dm::kSinCosAbs, true}, cos_big{"cos", dm::kSinCosAbs, true};
  Stat ex{"exp", dm::kExpUlp, false}, lg{"log", dm::kLogUlp, false}, l1p{"log1p", dm::kLog1pUlp, false};
  Stat sh{"sinh", dm::kSinhCoshUlp, false}, ch{"cosh", dm::kSinhCoshUlp, false};
  Stat ash{"asinh", dm::kAsinhUlp, false}, red{"reduce_angle", dm::kReduceAngleAbs, true};
  for (int64_t i = 0; i < n; i++) {
    double x = i % 2 ? uniform(r, -0.785398, 0.785398) : draw(r, -60, -1, true);
    record(sin_small, x, dm::sin(x), sinq(x));
    record(cos_small, x, dm::cos(x), cosq(x));
    /* large arguments, and arguments next to multiples of pi/2 */
    x = i % 3 == 0 ? uniform(r, -dm::kMaxTrigArg, dm::kMaxTrigArg)
                   : (i % 3 == 1 ? uniform(r, -100, 100)
                                 : double(int64_t(r.below(1000000)) - 500000) * 1.5707963267948966 +
                                       uniform(r, -1e-6, 1e-6));
    record(sin_big, x, dm::sin(x), sinq(x));
    record(cos_big, x, dm::cos(x), cosq(x));
    record(red, x, dm::reduce_angle(x), q_reduce(x));

    x = i % 2 ? uniform(r, -745, 709.7) : draw(r, -60, 3, true);
    record(ex, x, dm::exp(x), expq(x));

    x = i % 3 == 0 ? draw(r, -1022, 1023, false) : (i % 3 == 1 ? uniform(r, 0.5, 2) : 1 + uniform(r, -1e-6, 1e-6));
    record(lg, x, dm::log(x), logq(x));

    x = i % 2 ? uniform(r, -0.29, 3) : draw(r, -60, 40, false);
    record(l1p, x, dm::log1p(x), log1pq(x));

    x = i % 2 ? uniform(r, -710, 710) : draw(r, -60, 2, true);
    record(sh, x, dm::sinh(x), sinhq(x));
    record(ch, x, dm::cosh(x), coshq(x));

    x = draw(r, -60, 60, true);
    record(ash, x, dm::asinh(x), asinhq(x));
  }
  for (const Stat *s : {&sin_small, &cos_small, &sin_big, &cos_big, &red, &ex, &lg, &l1p, &sh, &ch, &ash}) {
    report(*s);
  }
}

void test_accuracy_inverse()
{
  const int64_t n = litestl::test::cases(200000);
  SplitMix64 r(0xa7a2);
  Stat at{"atan", dm::kAtanUlp, false}, at2{"atan2", dm::kAtanUlp, false};
  Stat as{"asin", dm::kAsinAcosUlp, false}, ac{"acos", dm::kAsinAcosUlp, false};
  Stat at_near{"atan2 boundary", dm::kAtanUlp, false}, at_ratio{"atan2 y/x tiny", dm::kAtanUlp, false};
  Stat ac_one{"acos |x|~1", dm::kAsinAcosUlp, false}, as_one{"asin |x|~1", dm::kAsinAcosUlp, false};
  for (int64_t i = 0; i < n; i++) {
    double x;
    switch (i % 3) {
      case 0:
        x = draw(r, -60, 60, true);
        break;
      case 1:
        x = uniform(r, -1, 1);
        break;
      default:
        x = near_atan_boundary(r);
        x = r.coin() ? -1 / x : x; /* the 1/x branch too */
        break;
    }
    record(at, x, dm::atan(x), atanq(x));

    /* every exponent, subnormals included; in the unit square */
    double y = r.finite(-1074, 1023);
    x = r.finite(-1074, 1023);
    record(at2, y, dm::atan2(y, x), atan2q(y, x), x);
    y = uniform(r, -1, 1);
    x = uniform(r, -1, 1);
    record(at2, y, dm::atan2(y, x), atan2q(y, x), x);

    /* |y/x| or |x/y| next to a reduction boundary, every quadrant */
    x = r.finite(-30, 30);
    y = x * near_atan_boundary(r);
    y = r.coin() ? -y : y;
    if (r.coin()) {
      std::swap(x, y);
    }
    record(at_near, y, dm::atan2(y, x), atan2q(y, x), x);

    /* |y/x| tiny or huge */
    x = r.finite(-100, 100);
    y = x * r.finite(-900, -20);
    if (r.coin()) {
      std::swap(x, y);
    }
    record(at_ratio, y, dm::atan2(y, x), atan2q(y, x), x);

    x = i % 2 ? uniform(r, -1, 1) : draw(r, -60, -1, true);
    record(as, x, dm::asin(x), asinq(x));
    record(ac, x, dm::acos(x), acosq(x));
    /* 1 - d for d down to 2^-53, either sign */
    x = 1 - std::fabs(r.finite(-53, -2));
    x = r.coin() ? -x : x;
    record(as_one, x, dm::asin(x), asinq(x));
    record(ac_one, x, dm::acos(x), acosq(x));
  }
  for (const Stat *s : {&at, &at2, &at_near, &at_ratio, &as, &ac, &as_one, &ac_one}) {
    report(*s);
  }
  /* at the table points k/16 the result is the table's hi word, correctly
   * rounded: this checks the generated constants */
  for (int k = 0; k <= 16; k++) {
    const double x = k / 16.0, y = dm::atan(x), q = double(atanq(x));
    test_assert(bits(y) == bits(q));
  }
}

#endif

/* digest of the output bits over fixed inputs (FNV-1a, 64-bit) */
uint64_t digest()
{
  uint64_t h = 0xcbf29ce484222325ull;
  auto mix = [&](double y) {
    const uint64_t u = bits(y);
    for (int b = 0; b < 8; b++) {
      h = (h ^ ((u >> (8 * b)) & 0xff)) * 0x100000001b3ull;
    }
  };
  SplitMix64 r(0x901d);
  for (int i = 0; i < 20000; i++) {
    const double a = uniform(r, -2000, 2000), b = draw(r, -40, 40, true), c = draw(r, -1000, 1000, false);
    double s, co;
    dm::sincos(a, &s, &co);
    mix(s);
    mix(co);
    mix(dm::reduce_angle(a));
    mix(dm::exp(a * 0.35));
    mix(dm::log(c));
    mix(dm::log1p(std::fabs(b)));
    mix(dm::sinh(a * 0.3));
    mix(dm::cosh(b));
    mix(dm::asinh(b));
  }
  return h;
}

void test_digest()
{
  const uint64_t value = digest();
  const uint64_t expected = 0x01af475f221c2a88ull;
  if (getenv("LITESTL_PRINT_GOLDENS")) {
    printf("detmath digest = 0x%016" PRIx64 "ull\n", value);
    fflush(stdout);
  }
  if (value != expected) {
    fprintf(stderr, "detmath digest changed: 0x%016" PRIx64 "\n", value);
  }
  test_assert(value == expected);
}

void test_special()
{
  const double inf = std::numeric_limits<double>::infinity(), nan = std::numeric_limits<double>::quiet_NaN();
  test_assert(bits(dm::sin(-0.0)) == bits(-0.0) && dm::cos(0.0) == 1.0);
  test_assert(dm::exp(0.0) == 1.0 && dm::log(1.0) == 0.0 && dm::log1p(0.0) == 0.0);
  test_assert(dm::sinh(0.0) == 0.0 && dm::cosh(0.0) == 1.0 && dm::asinh(0.0) == 0.0);
  test_assert(std::isnan(dm::sin(inf)) && std::isnan(dm::cos(nan)) && std::isnan(dm::sin(2 * dm::kMaxTrigArg)));
  test_assert(dm::exp(inf) == inf && dm::exp(-inf) == 0.0 && dm::exp(800) == inf && dm::exp(-800) == 0.0);
  test_assert(dm::log(0.0) == -inf && std::isnan(dm::log(-1.0)) && dm::log(inf) == inf);
  test_assert(dm::log1p(-1.0) == -inf && std::isnan(dm::log1p(-2.0)));
  test_assert(dm::cosh(711) == inf && dm::sinh(-711) == -inf && dm::asinh(-inf) == -inf);
  test_assert(std::isnan(dm::exp(nan)) && std::isnan(dm::asinh(nan)));
  /* odd and even symmetry is exact */
  SplitMix64 r(5);
  for (int i = 0; i < 1000; i++) {
    const double x = uniform(r, -50, 50);
    test_assert(bits(dm::sin(-x)) == bits(-dm::sin(x)) && bits(dm::cos(-x)) == bits(dm::cos(x)));
    test_assert(bits(dm::sinh(-x)) == bits(-dm::sinh(x)) && bits(dm::asinh(-x)) == bits(-dm::asinh(x)));
  }
  /* sin^2 + cos^2 = 1 and exp(log x) = x, to a few ulp */
  for (int i = 0; i < 10000; i++) {
    const double x = uniform(r, -1e5, 1e5);
    double s, c;
    dm::sincos(x, &s, &c);
    test_assert(std::fabs(s * s + c * c - 1.0) <= 8 * 0x1p-53);
    const double y = draw(r, -300, 300, false);
    test_assert(std::fabs(dm::exp(dm::log(y)) - y) <= 1000 * dm::ulp(y));
    const double a = dm::reduce_angle(x);
    test_assert(a > -3.1415926535897931 - 1e-15 && a <= 3.1415926535897931 + 1e-15);
  }
}

void test_special_inverse()
{
  const double inf = std::numeric_limits<double>::infinity(), nan = std::numeric_limits<double>::quiet_NaN();
  const double pi = 0x1.921fb54442d18p+1, pio2 = 0x1.921fb54442d18p+0, pio4 = 0x1.921fb54442d18p-1;
  const double tpio4 = 0x1.2d97c7f3321d2p+1;
  auto same = [](double a, double b) { return bits(a) == bits(b); };
  /* C99 Annex F, for both signs of y */
  for (const double s : {1.0, -1.0}) {
    const double z = s * 0.0;
    test_assert(same(dm::atan2(z, -0.0), s * pi) && same(dm::atan2(z, 0.0), z));
    test_assert(same(dm::atan2(z, -2.5), s * pi) && same(dm::atan2(z, 2.5), z));
    test_assert(same(dm::atan2(z, -inf), s * pi) && same(dm::atan2(z, inf), z));
    test_assert(same(dm::atan2(z, -0x1p-1074), s * pi) && same(dm::atan2(z, 0x1p-1074), z));
    test_assert(same(dm::atan2(s * 3.0, 0.0), s * pio2) && same(dm::atan2(s * 3.0, -0.0), s * pio2));
    test_assert(same(dm::atan2(s * 0x1p-1074, -0.0), s * pio2));
    test_assert(same(dm::atan2(s * 7.0, -inf), s * pi) && same(dm::atan2(s * 7.0, inf), s * 0.0));
    test_assert(same(dm::atan2(s * 1e308, -inf), s * pi) && same(dm::atan2(s * 1e308, inf), s * 0.0));
    test_assert(same(dm::atan2(s * inf, 2.0), s * pio2) && same(dm::atan2(s * inf, -2.0), s * pio2));
    test_assert(same(dm::atan2(s * inf, 0.0), s * pio2) && same(dm::atan2(s * inf, -0.0), s * pio2));
    test_assert(same(dm::atan2(s * inf, inf), s * pio4) && same(dm::atan2(s * inf, -inf), s * tpio4));
    test_assert(same(dm::atan2(s, 1.0), s * pio4) && same(dm::atan2(s, -1.0), s * tpio4));
    test_assert(same(dm::atan(s * inf), s * pio2) && same(dm::atan(z), z) && same(dm::asin(z), z));
    test_assert(same(dm::asin(s), s * pio2) && same(dm::atan(s), s * pio4));
    test_assert(std::isnan(dm::atan2(nan, s)) && std::isnan(dm::atan2(s, nan)) && std::isnan(dm::atan2(s * inf, nan)));
    test_assert(std::isnan(dm::asin(s * 1.0000000000000002)) && std::isnan(dm::acos(s * 1.0000000000000002)));
    test_assert(std::isnan(dm::asin(s * inf)) && std::isnan(dm::acos(s * inf)));
  }
  test_assert(std::isnan(dm::atan2(nan, nan)) && std::isnan(dm::atan(nan)));
  test_assert(std::isnan(dm::asin(nan)) && std::isnan(dm::acos(nan)));
  test_assert(same(dm::acos(1.0), 0.0) && same(dm::acos(-1.0), pi));
  test_assert(same(dm::acos(0.0), pio2) && same(dm::acos(-0.0), pio2));
  /* the extremes of the ratio: underflow to a subnormal or zero, and 1/x
   * for huge x */
  test_assert(same(dm::atan2(0x1p-1074, 1e300), 0.0) && same(dm::atan2(-0x1p-1074, -1e300), -pi));
  test_assert(same(dm::atan2(0x1p-1000, 0x1p+20), 0x1p-1020) && same(dm::atan(0x1p-1074), 0x1p-1074));
  test_assert(same(dm::atan(1e300), pio2) && same(dm::atan2(1e300, 0x1p-1074), pio2));
  test_assert(same(dm::atan2(0x1.fffffffffffffp+1023, 0x1.fffffffffffffp+1023), pio4));
  test_assert(same(dm::atan2(0x1p-1074, 0x1p-1074), pio4) && same(dm::atan2(-0x1p-1074, -0x1p-1074), -tpio4));
  /* odd symmetry is exact; acos(-x) = pi - acos(x) and tan(atan x) = x to a
   * few ulp; |atan2| <= pi */
  SplitMix64 r(0xa7);
  for (int i = 0; i < 10000; i++) {
    const double y = r.finite(-60, 60), x = r.finite(-60, 60), u = uniform(r, -1, 1);
    test_assert(same(dm::atan2(-y, x), -dm::atan2(y, x)) && same(dm::atan(-x), -dm::atan(x)));
    test_assert(same(dm::asin(-u), -dm::asin(u)));
    test_assert(std::fabs(dm::atan2(y, x)) <= pi);
    test_assert(std::fabs(dm::acos(-u) - (pi - dm::acos(u))) <= 4 * dm::ulp(pi));
    test_assert(std::fabs(dm::acos(u) + dm::asin(u) - pio2) <= 4 * dm::ulp(pio2));
    const double a = dm::atan(u), c = dm::cos(a);
    test_assert(std::fabs(dm::sin(a) / c - u) <= 16 * dm::ulp(u));
  }
}

/* atan2, atan, asin and acos at fixed inputs, pinned bit for bit */
void test_goldens_inverse()
{
  struct Case {
    char fn; /* 'y': atan2(a, b), 't': atan(a), 's': asin(a), 'c': acos(a) */
    double a, b;
    uint64_t expected;
  };
  static const Case cases[] = {
      {'y', 0x1p+0, 0x1p+0, 0x3fe921fb54442d18ull},
      {'y', 0x1.8p+1, -0x1p+2, 0x4003fc176b7a8560ull},
      {'y', -0x1.8p-3, 0x1.1p+1, 0xbfb687a6b71bc6d6ull},
      {'y', 0x1.5p-700, -0x1.3p+200, 0x400921fb54442d18ull},
      {'y', -0x1.7e43c8800759cp+996, 0x1.01297d23ab683p-995, 0xbff921fb54442d18ull},
      {'y', 0x1.7fffffffffff8p-4, 0x1p+0, 0x3fb7ee182602f107ull},
      {'y', -0x1.6a09e667f3bcdp-1, -0x1.6a09e667f3bccp-1, 0xc002d97c7f3321d2ull},
      {'t', 0x1.999999999999ap-4, 0, 0x3fb983e282e2cc4dull},
      {'t', -0x1.0000000000001p-4, 0, 0xbfaff55bb72cfdecull},
      {'t', 0x1.f7ffffffffffep-1, 0, 0x3fe8e17aa99cc05dull},
      {'t', 0x1.2a05f2p+33, 0, 0x3ff921fb543d4de0ull},
      {'t', -0x1.4p+1, 0, 0xbff30b6d796a4da8ull},
      {'s', 0x1.3333333333333p-2, 0, 0x3fd380159e14f6ffull},
      {'s', -0x1.fffffffffffffp-1, 0, 0xbff921fb50442d18ull},
      {'c', 0x1p-1, 0, 0x3ff0c152382d7365ull},
      {'c', -0x1p-1, 0, 0x4000c152382d7366ull},
      {'c', 0x1.fffffffffffffp-1, 0, 0x3e50000000000001ull},
      {'c', 0x1.fffffff8p-1, 0, 0x3f06a09e6686c6acull},
      {'c', -0x1.fffffffffep-1, 0, 0x400921fa9f3f39e4ull},
      {'c', 0x1.6a09e667f3bcdp-1, 0, 0x3fe921fb54442d18ull},
      {'c', 0x1.70ef54646d497p-57, 0, 0x3ff921fb54442d18ull},
  };
  const bool print = getenv("LITESTL_PRINT_GOLDENS") != nullptr;
  for (const Case &c : cases) {
    double y;
    switch (c.fn) {
      case 'y':
        y = dm::atan2(c.a, c.b);
        break;
      case 't':
        y = dm::atan(c.a);
        break;
      case 's':
        y = dm::asin(c.a);
        break;
      default:
        y = dm::acos(c.a);
        break;
    }
    if (print) {
      printf("      {'%c', %a, %a, 0x%016" PRIx64 "ull},\n", c.fn, c.a, c.b, bits(y));
    }
    if (bits(y) != c.expected) {
      fprintf(stderr, "detmath golden changed: '%c' (%a, %a) = %a\n", c.fn, c.a, c.b, y);
    }
    test_assert(bits(y) == c.expected);
  }
  if (print) {
    fflush(stdout);
  }
}

/* digest of the inverse functions' output bits, kept apart from digest() so
 * that its pinned value did not change when they were added */
uint64_t digest_inverse()
{
  uint64_t h = 0xcbf29ce484222325ull;
  auto mix = [&](double y) {
    const uint64_t u = bits(y);
    for (int b = 0; b < 8; b++) {
      h = (h ^ ((u >> (8 * b)) & 0xff)) * 0x100000001b3ull;
    }
  };
  SplitMix64 r(0xa7a7);
  for (int i = 0; i < 20000; i++) {
    const double y = r.finite(-40, 40), x = r.finite(-40, 40), u = uniform(r, -1, 1);
    const double v = 1 - std::fabs(r.finite(-53, -2));
    mix(dm::atan2(y, x));
    mix(dm::atan2(u, x * 1e-3));
    mix(dm::atan(y));
    mix(dm::asin(u));
    mix(dm::acos(u));
    mix(dm::acos(v));
    mix(dm::acos(-v));
  }
  return h;
}

void test_digest_inverse()
{
  const uint64_t value = digest_inverse();
  const uint64_t expected = 0x95787485cf01e355ull;
  if (getenv("LITESTL_PRINT_GOLDENS")) {
    printf("detmath inverse digest = 0x%016" PRIx64 "ull\n", value);
    fflush(stdout);
  }
  if (value != expected) {
    fprintf(stderr, "detmath inverse digest changed: 0x%016" PRIx64 "\n", value);
  }
  test_assert(value == expected);
}

} // namespace

int main()
{
  test_special();
  test_special_inverse();
#ifdef LITESTL_TEST_QUADMATH
  test_accuracy();
  test_accuracy_inverse();
#else
  printf("quad oracle not available with this compiler: accuracy checks skipped\n");
#endif
  test_digest();
  test_digest_inverse();
  test_goldens_inverse();
  return test_end();
}
