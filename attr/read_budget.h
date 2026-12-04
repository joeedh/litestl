#pragma once

/* ReadBudget: one budget shared by every read of one load (several
 * AttrGroups and a PoolStore), so a crafted stream can't make a load allocate
 * or hash far more than its size suggests.
 *
 * Readers charge it before they allocate: cells (column elements, which also
 * bound hashing time) and bytes (page tables, dense pages, pool entries). The
 * byte charge is an upper-bound estimate, not an exact account. */

#include <cstdint>

#include "../util/function.h"

namespace litestl::attr {

struct ReadBudget {
  /** The sum, over every column read, of its size. */
  uint64_t max_cells = ~uint64_t(0);
  /** Asked before each allocation; false fails the read. Null: bytes are
   * counted but never refused. */
  util::function<bool(uint64_t bytes)> charge;

  uint64_t cells = 0; /* charged so far */
  uint64_t bytes = 0;
  /** Set when a take failed: tells a refusal from a malformed stream. */
  bool refused = false;

  bool take_cells(uint64_t n)
  {
    if (n > max_cells - cells) {
      refused = true;
      return false;
    }
    cells += n;
    return true;
  }
  bool take_bytes(uint64_t n)
  {
    bytes += n;
    if (charge && !charge(n)) {
      refused = true;
      return false;
    }
    return true;
  }
};

} // namespace litestl::attr
