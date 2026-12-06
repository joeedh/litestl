#include "cpu.h"
#include "time.h"

#include <chrono>

#if defined(__x86_64__) || defined(_M_X64)
#if defined(__GNUC__) || defined(__clang__)
#include <cpuid.h>
#else
#include <immintrin.h>
#include <intrin.h>
#endif
#endif

namespace litestl::time {
uint64_t now_ns()
{
  using clock = std::chrono::steady_clock;
  auto d = clock::now().time_since_epoch();
  return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(d).count();
}
} // namespace litestl::time

namespace litestl::platform {
bool cpu_has_avx2()
{
#if defined(__x86_64__) || defined(_M_X64)
  static const bool has = [] {
    unsigned r1[4], r7[4];
    uint64_t xcr0;
#if defined(__GNUC__) || defined(__clang__)
    if (!__get_cpuid_count(1, 0, &r1[0], &r1[1], &r1[2], &r1[3]) ||
        !__get_cpuid_count(7, 0, &r7[0], &r7[1], &r7[2], &r7[3]))
    {
      return false;
    }
    if (!(r1[2] & (1u << 27))) {
      return false;
    }
    unsigned lo, hi;
    __asm__ __volatile__("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    xcr0 = uint64_t(lo) | (uint64_t(hi) << 32);
#else
    int i1[4], i0[4], i7[4];
    __cpuid(i0, 0);
    if (i0[0] < 7) {
      return false;
    }
    __cpuidex(i1, 1, 0);
    __cpuidex(i7, 7, 0);
    for (int i = 0; i < 4; i++) {
      r1[i] = unsigned(i1[i]);
      r7[i] = unsigned(i7[i]);
    }
    if (!(r1[2] & (1u << 27))) {
      return false;
    }
    xcr0 = _xgetbv(0);
#endif
    /* AVX (ecx 28), the OS saving XMM and YMM state, and AVX2 (ebx 5). */
    return (r1[2] & (1u << 28)) && (xcr0 & 6) == 6 && (r7[1] & (1u << 5));
  }();
  return has;
#else
  return false;
#endif
}
} // namespace litestl::platform
