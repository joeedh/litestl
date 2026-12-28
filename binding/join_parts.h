#pragma once

#include <initializer_list>
#include <string>
#include <string_view>

namespace litestl::binding {
/**
 * The parts one after another, for the error messages in the binding headers. Out of line, so that
 * those headers, which nearly every file includes, don't instantiate std::format.
 */
std::string joinParts(std::initializer_list<std::string_view> parts);
} // namespace litestl::binding
