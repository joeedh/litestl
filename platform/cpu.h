#pragma once

#include <cfenv>
#include <cstdint>

#if defined(__x86_64__) || defined(_M_X64) || (defined(__i386__) && defined(__SSE2__)) || \
    (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <xmmintrin.h>
#define LITESTL_FPENV_MXCSR 1
#elif defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
#define LITESTL_FPENV_FPCR 1
#endif

namespace litestl::platform {
int cpu_core_count();
int max_thread_count();
/** Whether the CPU and the OS support AVX2. False except on x86-64. */
bool cpu_has_avx2();

/**
 * Puts the calling thread in the default floating-point environment (round to
 * nearest; on x86 and AArch64 also no flush-to-zero or denormals-are-zero)
 * for the guard's lifetime, then restores the caller's. For code whose bits
 * must not depend on the caller's environment or on which thread runs it:
 * pool threads keep the environment of the thread that started the pool.
 */
class ScopedDefaultFpEnv {
public:
  ScopedDefaultFpEnv()
  {
#if defined(LITESTL_FPENV_MXCSR)
    /* All exceptions masked, round to nearest, FTZ and DAZ off. */
    saved_ = _mm_getcsr();
    _mm_setcsr(0x1F80u);
#elif defined(LITESTL_FPENV_FPCR)
    uint64_t v;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(v));
    saved_ = v;
    /* RMode (bits 22-23) round to nearest, FZ (24) and FZ16 (19) off. */
    v &= ~((uint64_t(3) << 22) | (uint64_t(1) << 24) | (uint64_t(1) << 19));
    __asm__ __volatile__("msr fpcr, %0" : : "r"(v));
#else
    saved_ = uint64_t(std::fegetround());
    std::fesetround(FE_TONEAREST);
#endif
  }
  ~ScopedDefaultFpEnv()
  {
#if defined(LITESTL_FPENV_MXCSR)
    _mm_setcsr(unsigned(saved_));
#elif defined(LITESTL_FPENV_FPCR)
    __asm__ __volatile__("msr fpcr, %0" : : "r"(saved_));
#else
    std::fesetround(int(saved_));
#endif
  }
  ScopedDefaultFpEnv(const ScopedDefaultFpEnv &) = delete;
  ScopedDefaultFpEnv &operator=(const ScopedDefaultFpEnv &) = delete;

private:
  uint64_t saved_;
};
} // namespace litestl::platform
