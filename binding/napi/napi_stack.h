#pragma once

#include <node_api.h>

namespace litestl::binding::napi {

/**
 * The real bounds of the calling thread's stack: `low` is the lowest address it can
 * grow to, `high` its base. False on a platform with no way to ask.
 */
bool threadStackBounds(const void **low, const void **high);

/**
 * The lowest stack address at which V8 still runs JS on this thread (V8's stack limit,
 * give or take a few hundred bytes), or null when there is no floor: the thread's stack
 * can't be found (an unsupported platform or libc), or the measuring never recorded an
 * address (an exception pending at entry, a failed N-API call, a script that threw before
 * recursing). With little stack left the floor is a couple of KB below the caller.
 * See documentation/binding.md, "Foreign dispatch", for how it is measured. Never leaves
 * an exception pending and never recurses past the real stack, whatever the limit V8 was
 * given. Costs well under a millisecond, and commits the stack down to the limit.
 */
const void *measureStackFloor(napi_env env);

} // namespace litestl::binding::napi
