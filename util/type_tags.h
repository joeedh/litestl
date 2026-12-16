#pragma once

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

/**
 * One address per type, the same in every module. The type's name is the compiler's own
 * spelling, so two types in unnamed namespaces that share a name and a signature share a key.
 */
template <typename T> const void *typeKey()
{
#if defined(_MSC_VER) && !defined(__clang__)
  static const void *key = typeKeyForName(__FUNCSIG__);
#else
  static const void *key = typeKeyForName(__PRETTY_FUNCTION__);
#endif
  return key;
}
} // namespace litestl::util
