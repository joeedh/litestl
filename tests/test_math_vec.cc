
#include "../math/vector.h"
#include "test_util.h"
#include <cstdio>
#include <cstring>
#include <limits>

#include "../util/compiler_util.h"
#include <type_traits>

/* Attribute columns (litestl::attr) store Vec in pages copied with memcpy. */
static_assert(std::is_trivially_copyable_v<litestl::math::float3>);
static_assert(std::is_trivially_copyable_v<litestl::math::double4>);
static_assert(std::is_trivially_copyable_v<litestl::math::int2>);
static_assert(sizeof(litestl::math::float3) == 3 * sizeof(float));
static_assert(sizeof(litestl::math::double4) == 4 * sizeof(double));

test_init;

/* Vec must work with strong scalar types that only convert from integers
 * explicitly (no float literals in the constructors). */
struct StrongScalar {
  int64_t v = 0;
  constexpr StrongScalar() = default;
  constexpr explicit StrongScalar(int64_t x) : v(x) {}
  constexpr bool operator==(const StrongScalar &) const = default;
};
static_assert(litestl::math::Vec<StrongScalar, 3>(StrongScalar(1), StrongScalar(2))[2] == StrongScalar(0));
static_assert(litestl::math::Vec<StrongScalar, 4>(StrongScalar(1), StrongScalar(2), StrongScalar(3))[3] ==
              StrongScalar(0));

static_assert(litestl::math::int3(1, 2, 3) == litestl::math::int3(1, 2, 3));
static_assert(litestl::math::int3(1, 2, 3) != litestl::math::int3(1, 2, 4));
static_assert(litestl::math::Vec<StrongScalar, 2>(StrongScalar(5)) ==
              litestl::math::Vec<StrongScalar, 2>(StrongScalar(5), StrongScalar(5)));

static litestl::math::double3 make_point(double x)
{
  return litestl::math::double3(x, 2.0, 3.0);
}

static void test_equality()
{
  using namespace litestl::math;

  /* Two temporaries used to compare their array addresses, so they were never
   * equal. */
  test_assert(make_point(1.0) == make_point(1.0));
  test_assert(!(make_point(1.0) != make_point(1.0)));
  test_assert(make_point(1.0) != make_point(1.5));
  test_assert(!(make_point(1.0) == make_point(1.5)));

  const double3 a(1.0, 2.0, 3.0), b(1.0, 2.0, 3.0);
  test_assert(a == b && !(a != b));
  for (int i = 0; i < 3; i++) {
    double3 c = a;
    c[i] += 1.0;
    test_assert(a != c && c != a && !(a == c));
  }

  /* Exact IEEE semantics, component by component. */
  test_assert(double3(-0.0, 0.0, 1.0) == double3(0.0, -0.0, 1.0));
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double3 n(0.0, nan, 0.0);
  test_assert(!(n == n));
  test_assert(n != n);
  test_assert(float2(1.0f, 2.0f) != float2(1.0f, 2.0f + 1e-6f));
}

int main()
{
  using namespace litestl;
  using namespace litestl::math;

  static_assert(litestl::util::is_simple<litestl::math::float3>());

  test_equality();

#if 1
  {
    float3 vec1(1.0), vec2(2.0);

    vec1 -= vec2;

    vec1.print();
    printf(" ");
    vec2.print();
    printf("\n");
  }
#endif

  return test_end();
}
