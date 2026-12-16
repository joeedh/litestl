#include "task.h"

namespace litestl::task::detail {
static TaskPool pool;

TaskPool &global_pool()
{
  return pool;
}

bool &tl_in_pool_worker()
{
  static thread_local bool flag = false;
  return flag;
}

int &tl_band_override()
{
  static thread_local int count = 0;
  return count;
}
} // namespace litestl::task::detail
