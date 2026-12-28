#include "join_parts.h"

namespace litestl::binding {
std::string joinParts(std::initializer_list<std::string_view> parts)
{
  std::string result;
  for (std::string_view part : parts) {
    result += part;
  }
  return result;
}
} // namespace litestl::binding
