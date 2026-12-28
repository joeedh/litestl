#pragma once

// std::format of a util::String. Separate from string.h, which nearly every file includes and
// which then would need <format>.
#include "string.h"
#include <format>
#include <string>

template <typename T>
struct std::formatter<litestl::util::String<T>, T> : std::formatter<T> {
  auto format(litestl::util::String<T> const &s, format_context &ctx) const
  {
    auto str = std::basic_string<T>(s.begin(), s.end());
    const auto formatter = std::formatter<std::basic_string<T>>();
    return formatter.format(str, ctx);
  }
};
