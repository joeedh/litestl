#include "type_tags.h"

#include <mutex>
#include <string>
#include <unordered_set>

namespace litestl::util {
const void *typeKeyForName(const char *name)
{
  /* Standard containers on purpose: the table is never freed and must stay out of the
   * leak tracker's report. Leaked too, so that it outlives every static destructor. */
  static std::mutex *mutex = new std::mutex;
  static std::unordered_set<std::string> *names = new std::unordered_set<std::string>;
  std::lock_guard guard(*mutex);
  return &*names->emplace(name).first;
}
} // namespace litestl::util
