/* Measures where V8's stack limit lies on this thread (napi_stack.h). */
#include "napi_stack.h"

#include "../foreign.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#elif defined(__linux__)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#endif

#include <cstdint>

namespace litestl::binding::napi {

namespace {

/* The measuring stops this far above the end of the real stack, whatever V8 thinks. */
constexpr uintptr_t kRealStackMargin = 64 * 1024;

/* A JS function that recurses until V8 throws RangeError. The frame that survives last
 * catches it and calls `rec` once; `chk` is asked every 32 frames whether the real stack
 * is nearly gone, and ends the recursion when it says so. */
const char kScript[] =
    "(function (rec, chk) {"
    "  var saved = Error.stackTraceLimit, n = 0;"
    "  Error.stackTraceLimit = 0;"
    "  function f() {"
    "    if ((++n & 31) === 0 && chk()) return;"
    "    try { f(); } catch (e) { rec(); }"
    "  }"
    "  try { f(); } catch (e) { rec(); } finally { Error.stackTraceLimit = saved; }"
    "})";

struct Probe {
  uintptr_t realEnd = 0; /* the lowest address the recursion may reach */
  const void *floor = nullptr;
};

#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
napi_value record(napi_env env, napi_callback_info info)
{
  /* Taken first, before anything adds to this frame. */
  const void *here = LSTL_FRAME_ADDRESS();
  void *data = nullptr;
  napi_get_cb_info(env, info, nullptr, nullptr, nullptr, &data);
  Probe *p = static_cast<Probe *>(data);
  if (!p->floor) {
    p->floor = here;
  }
  return nullptr;
}

#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
napi_value nearEnd(napi_env env, napi_callback_info info)
{
  const void *here = LSTL_FRAME_ADDRESS();
  void *data = nullptr;
  napi_get_cb_info(env, info, nullptr, nullptr, nullptr, &data);
  Probe *p = static_cast<Probe *>(data);
  const bool stop = reinterpret_cast<uintptr_t>(here) < p->realEnd;
  if (stop && !p->floor) {
    p->floor = here;
  }
  napi_value out = nullptr;
  napi_get_boolean(env, stop, &out);
  return out;
}

} // namespace

bool threadStackBounds(const void **low, const void **high)
{
#if defined(_WIN32)
  ULONG_PTR lo = 0, hi = 0;
  GetCurrentThreadStackLimits(&lo, &hi);
  *low = reinterpret_cast<const void *>(lo);
  *high = reinterpret_cast<const void *>(hi);
  return lo && hi > lo;
#elif defined(__linux__)
  pthread_attr_t attr;
  if (pthread_getattr_np(pthread_self(), &attr) != 0) {
    return false;
  }
  void *addr = nullptr;
  size_t size = 0;
  const bool ok = pthread_attr_getstack(&attr, &addr, &size) == 0 && addr && size;
  pthread_attr_destroy(&attr);
  if (ok) {
    *low = addr;
    *high = static_cast<const char *>(addr) + size;
  }
  return ok;
#elif defined(__APPLE__)
  const pthread_t self = pthread_self();
  const size_t size = pthread_get_stacksize_np(self);
  void *base = pthread_get_stackaddr_np(self); /* the high end */
  if (!base || !size) {
    return false;
  }
  *high = base;
  *low = static_cast<const char *>(base) - size;
  return true;
#else
  (void)low;
  (void)high;
  return false;
#endif
}

#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
const void *measureStackFloor(napi_env env)
{
  const void *atEntry = LSTL_FRAME_ADDRESS();
  const void *low = nullptr, *high = nullptr;
  if (!threadStackBounds(&low, &high)) {
    return nullptr;
  }
  /* JS can't run while an exception is pending, and it isn't ours to clear. */
  bool pending = false;
  napi_is_exception_pending(env, &pending);
  if (pending) {
    return atEntry;
  }

  Probe probe;
  probe.realEnd = reinterpret_cast<uintptr_t>(low) + kRealStackMargin;
  napi_value src, script, recFn, chkFn, undef, ignored;
  napi_get_undefined(env, &undef);
  /* A script that can't be compiled or run (the stack is nearly gone) leaves the floor
   * at this frame, which is as far down as we know JS runs. */
  if (napi_create_string_utf8(env, kScript, sizeof(kScript) - 1, &src) == napi_ok &&
      napi_run_script(env, src, &script) == napi_ok &&
      napi_create_function(env, "rec", NAPI_AUTO_LENGTH, record, &probe, &recFn) ==
          napi_ok &&
      napi_create_function(env, "chk", NAPI_AUTO_LENGTH, nearEnd, &probe, &chkFn) ==
          napi_ok)
  {
    napi_value argv[2] = {recFn, chkFn};
    napi_call_function(env, undef, script, 2, argv, &ignored);
  }
  napi_is_exception_pending(env, &pending);
  if (pending) {
    napi_value e;
    napi_get_and_clear_last_exception(env, &e);
  }
  return probe.floor ? probe.floor : atEntry;
}

} // namespace litestl::binding::napi
