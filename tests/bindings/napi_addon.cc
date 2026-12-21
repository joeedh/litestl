/* The fixture as a Node addon: the N-API half of the conformance tests. */

#include "fixture.h"

#include "../../binding/foreign.h"
#include "../../binding/napi/napi_runtime.h"
#include "../../binding/napi/napi_stack.h"

#include <cmath>

namespace {

/* N-API only: probeScale(h, 1) with a JS exception already pending ("pending"), which
 * the foreign call must refuse and leave for JS to see. */
napi_value probeScaleWithPendingException(napi_env env, napi_callback_info info)
{
  size_t argc = 1;
  napi_value argv[1];
  napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
  uint32_t h = 0;
  napi_get_value_uint32(env, argv[0], &h);
  napi_throw_error(env, nullptr, "pending");
  fixture::probeScale(h, 1);
  return nullptr;
}

/* Stack-floor tests (js/stack_floor.test.mjs). Addresses cross as doubles. */

napi_value addr(napi_env env, const void *p)
{
  napi_value v;
  napi_create_double(env, double(reinterpret_cast<uintptr_t>(p)), &v);
  return v;
}

napi_value arg0(napi_env env, napi_callback_info info)
{
  size_t argc = 1;
  napi_value argv[1] = {nullptr};
  napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
  return argc ? argv[0] : nullptr;
}

/* The floor of this thread's host (0: none). */
napi_value stackFloor(napi_env env, napi_callback_info)
{
  return addr(env, litestl::binding::foreign::stackFloor());
}

napi_value setStackFloor(napi_env env, napi_callback_info info)
{
  double d = 0;
  napi_get_value_double(env, arg0(env, info), &d);
  litestl::binding::foreign::setStackFloor(
      reinterpret_cast<const void *>(static_cast<uintptr_t>(d)));
  return nullptr;
}

/* The thread's stack: {low, high}, or null where it can't be found. */
napi_value stackBounds(napi_env env, napi_callback_info)
{
  const void *lo = nullptr, *hi = nullptr;
  if (!litestl::binding::napi::threadStackBounds(&lo, &hi)) {
    return nullptr;
  }
  napi_value o;
  napi_create_object(env, &o);
  napi_set_named_property(env, o, "low", addr(env, lo));
  napi_set_named_property(env, o, "high", addr(env, hi));
  return o;
}

/* The frame address of this native function: where JS's frame meets native code. */
napi_value frameAddress(napi_env env, napi_callback_info)
{
  return addr(env, LSTL_FRAME_ADDRESS());
}

/* A new measuring, as an install would do; does not change the host's floor. */
napi_value measureFloor(napi_env env, napi_callback_info)
{
  return addr(env, litestl::binding::napi::measureStackFloor(env));
}

/* The probe* functions without the generated TS: probeScale(h, x) returns x*2 or NaN. */
napi_value rawProbeScale(napi_env env, napi_callback_info info)
{
  size_t argc = 2;
  napi_value argv[2] = {nullptr, nullptr};
  napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
  uint32_t h = 0;
  double x = 0;
  napi_get_value_uint32(env, argv[0], &h);
  napi_get_value_double(env, argv[1], &x);
  const float r = fixture::probeScale(h, float(x));
  napi_value out;
  napi_create_double(env, fixture::probeFailed() ? NAN : double(r), &out);
  return out;
}

napi_value rawProbeError(napi_env env, napi_callback_info)
{
  napi_value out;
  napi_create_string_utf8(env, fixture::probeLastError().c_str(), NAPI_AUTO_LENGTH, &out);
  return out;
}

napi_value rawProbeRelease(napi_env env, napi_callback_info info)
{
  uint32_t h = 0;
  napi_get_value_uint32(env, arg0(env, info), &h);
  fixture::probeRelease(h);
  return nullptr;
}

napi_value Init(napi_env env, napi_value exports)
{
  litestl::alloc::PermanentGuard guard;
  auto *rt = new litestl::binding::napi::Runtime(env, fixture::fixtureManager());
  rt->installExports(exports);
  napi_value fn;
  napi_create_function(
      env, nullptr, 0, probeScaleWithPendingException, nullptr, &fn);
  napi_set_named_property(env, exports, "probeScaleWithPendingException", fn);
  const struct {
    const char *name;
    napi_callback cb;
  } stackFns[] = {{"stackFloor", stackFloor},
                  {"setStackFloor", setStackFloor},
                  {"stackBounds", stackBounds},
                  {"frameAddress", frameAddress},
                  {"measureFloor", measureFloor},
                  {"rawProbeScale", rawProbeScale},
                  {"rawProbeError", rawProbeError},
                  {"rawProbeRelease", rawProbeRelease}};
  for (const auto &f : stackFns) {
    napi_create_function(env, f.name, NAPI_AUTO_LENGTH, f.cb, nullptr, &fn);
    napi_set_named_property(env, exports, f.name, fn);
  }
  return exports;
}

} // namespace

NAPI_MODULE(binding_fixture, Init)
