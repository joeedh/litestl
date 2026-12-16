#pragma once

#include <atomic>
#include <type_traits>

namespace litestl::util::detail {
template <typename T> struct is_simple_override : std::false_type {};

#define force_type_is_simple(Type)                                                       \
  template <>                                                                            \
  struct litestl::util::detail::is_simple_override<Type> : public std::true_type {}
} // namespace litestl::util::detail

namespace litestl::util {
/**
 * The address that stands for the type whose compiler-written name is `name`. Two calls with
 * the same name return one address, in whichever module they are made. Defined once, in
 * util.cc: a static in a template or an inline function gets a copy in each DLL and
 * executable on Windows, so its address can't tell types apart across them. Never freed.
 */
const void *typeKeyForName(const char *name);

namespace detail {
/* typeKey's answer, kept per module. Not a function-local static: its thread-safety check
 * costs a thread-local read on every call, and type keys are compared in inner loops. */
template <typename T> struct TypeKeyCache {
  static inline std::atomic<const void *> key{nullptr};
};
} // namespace detail

/**
 * One address per type, the same in every module. The type's name is the compiler's own
 * spelling, so two types in unnamed namespaces that share a name and a signature share a key.
 */
template <typename T> const void *typeKey()
{
  std::atomic<const void *> &cache = detail::TypeKeyCache<T>::key;
  const void *key = cache.load(std::memory_order_relaxed);
  if (!key) [[unlikely]] {
    /* Two threads may both ask; they get the same address. */
#if defined(_MSC_VER) && !defined(__clang__)
    key = typeKeyForName(__FUNCSIG__);
#else
    key = typeKeyForName(__PRETTY_FUNCTION__);
#endif
    cache.store(key, std::memory_order_relaxed);
  }
  return key;
}
} // namespace litestl::util
