#include "../util/map.h"
#include "../util/rand.h"
#include "../util/vector.h"
#include "test_util.h"
#include <cstdio>

test_init;

static int test_remove()
{
  using namespace litestl::util;
  Random rand;
  Map<int, bool> set;
  Vector<int> keys;
  constexpr int size = 4096;
  int retval = 0;

  for (int i = 0; i < size; i++) {
    int key = rand.get_int();
    set.add(key, true);
    if (!keys.contains(key)) {
      keys.append(key);
    }

    for (auto &key : keys) {
      test_assert(set.contains(key));
    }
    if (rand.get_float() > 0.75) {
      int r = rand.get_int() % keys.size();
      set.remove(keys[r]);
      keys.remove_at(r, true);
    }
  }

  return retval;
}

/* Regression for the find_pair tombstone bug: re-inserting a key whose stale
 * value lingered in a tombstone slot could create a second live entry for the
 * same key (so remove() left a phantom behind). A small key range forces dense
 * collisions and tombstone reuse; after every op we assert the map holds each
 * present key exactly once. */
static int test_no_duplicate_keys()
{
  using namespace litestl::util;
  Random rand;
  Map<int, int> map;
  Vector<int> present;          // model of live keys
  constexpr int key_range = 11; // tiny range → dense chains + tombstone reuse
  int retval = 0;

  for (int iter = 0; iter < 20000; iter++) {
    int key = rand.get_int() % key_range;
    bool have = present.contains(key);

    if (!have && rand.get_float() > 0.4) {
      map[key] = key * 7 + 1;
      present.append(key);
    } else if (have) {
      map.remove(key);
      present.remove(key, false);
    }

    /* Live count via iteration must equal the model — a duplicate key would
     * make the map iterate the same key twice and overshoot. (map.size() is
     * not checked: remove() leaves tombstones and intentionally does not
     * decrement used_count_, so size() overcounts between rehashes.) */
    int seen = 0;
    for (auto &pair : map) {
      test_assert(present.contains(pair.key));
      test_assert(pair.value == pair.key * 7 + 1);
      seen++;
    }
    test_assert(seen == present.size());

    /* contains() must agree with the model for every key in the range. The
     * buggy find_pair matched a removed key's stale bits left in its tombstone,
     * so a just-removed key would still report present (and lookup_ptr would
     * hand back a destructed slot). */
    for (int k = 0; k < key_range; k++) {
      bool live = present.contains(k);
      test_assert(map.contains(k) == live);
      test_assert((map.lookup_ptr(k) != nullptr) == live);
      if (live) {
        test_assert(map.lookup(k) == k * 7 + 1);
      }
    }
  }

  return retval;
}

/* Regression for the copy/move special members. The move ctor used to test the
 * uninitialized destination span (always false) and never invalidate the source,
 * double-freeing a heap table and dangling on an inline one; the copy ctor
 * assigned into unconstructed cells. A non-trivial value type (Vector) forces the
 * construct-don't-memcpy paths, and n=4 vs n=400 covers inline vs heap storage. */
static int test_move_copy()
{
  using namespace litestl::util;
  int retval = 0;

  for (int n : {4, 400}) {
    Map<int, Vector<int>> src;
    for (int i = 0; i < n; i++) {
      Vector<int> v;
      v.append(i);
      v.append(i * 2);
      src.add(i, v);
    }

    /* Copy ctor: src must remain valid and independent. */
    Map<int, Vector<int>> copy = src;
    for (int i = 0; i < n; i++) {
      test_assert(copy.contains(i));
      test_assert(copy.lookup(i).size() == 2);
      test_assert(copy.lookup(i)[0] == i && copy.lookup(i)[1] == i * 2);
      test_assert(src.contains(i));
    }

    /* Move ctor. */
    Map<int, Vector<int>> moved = std::move(src);
    int seen = 0;
    for (auto &pair : moved) {
      seen++;
    }
    test_assert(seen == n);
    for (int i = 0; i < n; i++) {
      test_assert(moved.contains(i));
      test_assert(moved.lookup(i)[1] == i * 2);
    }

    /* Move assignment over a populated target (must free the target's table). */
    Map<int, Vector<int>> target;
    target.add(-1, Vector<int>{});
    target = std::move(moved);
    for (int i = 0; i < n; i++) {
      test_assert(target.contains(i));
      test_assert(target.lookup(i)[0] == i);
    }
    test_assert(!target.contains(-1));
  }

  return retval;
}

/* Regression for the Vector move-ctor capacity lie (see test_vector.cc)
 * triggered through the rehash: buckets holding exactly static_size elements
 * (heap-backed) were moved into the new table pointing at inline storage but
 * keeping the heap capacity_, so later appends overflowed into the neighboring
 * Pair — and a subsequent rehash stole the inline pointer into the freed old
 * table (use-after-free). Mimics the triage weld-grid usage pattern. */
static int test_rehash_bucket_overflow()
{
  using namespace litestl::util;
  int retval = 0;
  Map<int, Vector<int>> grid;
  constexpr int keys = 257;

  /* Bring every bucket to exactly 4 elements (Vector<int>'s static_size). */
  for (int j = 0; j < 4; j++) {
    for (int k = 0; k < keys; k++) {
      grid[k].append(k * 16 + j);
    }
  }
  /* Force at least one rehash while the buckets sit in that state. */
  for (int k = keys; k < keys * 4; k++) {
    grid[k].append(k * 16);
  }
  /* Append past the inline capacity of every original bucket. */
  for (int j = 4; j < 8; j++) {
    for (int k = 0; k < keys; k++) {
      grid[k].append(k * 16 + j);
    }
  }

  for (int k = 0; k < keys; k++) {
    Vector<int> *bucket = grid.lookup_ptr(k);
    test_assert(bucket != nullptr);
    test_assert(bucket->size() == 8);
    for (int j = 0; j < 8; j++) {
      test_assert((*bucket)[j] == k * 16 + j);
    }
  }
  for (int k = keys; k < keys * 4; k++) {
    test_assert(grid.lookup_ptr(k) != nullptr);
    test_assert(grid.lookup(k)[0] == k * 16);
  }

  return retval;
}

/* Regression: operator[] left simple (int/pointer/float) values uninitialized
 * on first insert, so counting patterns like map[k]++ started from garbage. */
static int test_operator_brackets_init()
{
  using namespace litestl::util;
  int retval = 0;
  Map<int, int> count;

  for (int pass = 0; pass < 3; pass++) {
    for (int k = 0; k < 1000; k++) {
      count[k * 7919]++;
    }
  }
  for (int k = 0; k < 1000; k++) {
    test_assert(count.lookup(k * 7919) == 3);
  }

  return retval;
}

/* Stress the control-byte plane at the 7/8 load factor: a wide key range with
 * heavy interleaved add/remove drives tombstone creation, reclamation, and
 * repeated rehashes. After each op the iterated live set must match the model
 * exactly and the internal invariants (ctrl == h2, live count, cloned tail) must
 * hold. */
static int test_high_load_churn()
{
  using namespace litestl::util;
  Random rand;
  Map<int, int> map;
  Vector<int> present;
  constexpr int key_range = 2003; // wide range → many groups + rehashes
  int retval = 0;

  for (int iter = 0; iter < 60000; iter++) {
    int key = rand.get_int() % key_range;
    bool have = present.contains(key);

    if (!have && rand.get_float() > 0.35) {
      map[key] = key * 7 + 1;
      present.append(key);
    } else if (have) {
      map.remove(key);
      present.remove(key, false);
    }

    test_assert(map.size() == size_t(present.size()));

    if ((iter & 1023) == 0) {
      test_assert(map.debugCheckInvariants());
      int seen = 0;
      for (auto &pair : map) {
        test_assert(present.contains(pair.key));
        test_assert(pair.value == pair.key * 7 + 1);
        seen++;
      }
      test_assert(seen == present.size());
    }
  }

  for (int k = 0; k < key_range; k++) {
    test_assert(map.contains(k) == present.contains(k));
  }
  test_assert(map.debugCheckInvariants());

  return retval;
}

/* A near-group-width inline table (static_size=1 → inline cap == kGroupWidth)
 * keeps probing wrapping through the cloned tail constantly. Fill it past the
 * inline capacity, remove and re-add, and verify lookups + invariants survive
 * the wrap and the inline→heap transition. */
static int test_tiny_table_wrap()
{
  using namespace litestl::util;
  int retval = 0;
  Map<int, int, 1> map; // inline cap is one group wide

  /* Grow well past the inline group (forces heap + cloned-tail wraps). */
  for (int k = 0; k < 200; k++) {
    map[k] = k * 3 + 5;
    test_assert(map.debugCheckInvariants());
  }
  for (int k = 0; k < 200; k++) {
    test_assert(map.contains(k));
    test_assert(map.lookup(k) == k * 3 + 5);
  }

  /* Remove evens, re-add them, interleaving so tombstones and live slots share
   * groups across the wrap boundary. */
  for (int k = 0; k < 200; k += 2) {
    test_assert(map.remove(k));
  }
  test_assert(map.debugCheckInvariants());
  for (int k = 1; k < 200; k += 2) {
    test_assert(map.contains(k));
  }
  for (int k = 0; k < 200; k += 2) {
    test_assert(!map.contains(k));
    map[k] = k * 3 + 5;
  }
  test_assert(map.debugCheckInvariants());
  for (int k = 0; k < 200; k++) {
    test_assert(map.lookup(k) == k * 3 + 5);
  }

  return retval;
}

/* Pointer keys exercise hash(T*) (shifted pointer) run through mixHash. Use the
 * addresses of distinct heap-ish objects as keys. */
static int test_pointer_keys()
{
  using namespace litestl::util;
  int retval = 0;
  constexpr int n = 1500;
  Vector<int> storage;
  storage.resize(n);

  Map<int *, int> map;
  for (int i = 0; i < n; i++) {
    map.add(&storage[i], i);
  }
  test_assert(map.size() == size_t(n));
  test_assert(map.debugCheckInvariants());

  for (int i = 0; i < n; i++) {
    test_assert(map.contains(&storage[i]));
    test_assert(map.lookup(&storage[i]) == i);
  }

  int dummy = 0;
  test_assert(!map.contains(&dummy));

  for (int i = 0; i < n; i += 3) {
    test_assert(map.remove(&storage[i]));
  }
  test_assert(map.debugCheckInvariants());
  for (int i = 0; i < n; i++) {
    test_assert(map.contains(&storage[i]) == (i % 3 != 0));
  }

  return retval;
}

/* lookup_ptr on a const map: the same slot as the mutable overload, and
 * nullptr for a missing or removed key */
static int test_const_lookup_ptr()
{
  using namespace litestl::util;
  int retval = 0;
  Map<int, int> map;
  for (int i = 0; i < 100; i++) {
    map.add(i, i * 3);
  }
  map.remove(7);
  const Map<int, int> &cm = map;
  for (int i = 0; i < 100; i++) {
    const int *v = cm.lookup_ptr(i);
    if (i == 7) {
      test_assert(v == nullptr);
    }
    else {
      test_assert(v != nullptr && *v == i * 3 && v == map.lookup_ptr(i));
    }
  }
  test_assert(cm.lookup_ptr(1000) == nullptr);
  return retval;
}

/* Longer than String's inline buffer, so each string owns heap memory. */
static litestl::util::string heap_string(int i)
{
  char buf[96];
  snprintf(buf, sizeof(buf), "a string long enough to live on the heap, number %d", i);
  return litestl::util::string(buf);
}

/* Inserts whose key or value refers into the map itself. Every insert is
 * checked, so each one that rehashes is covered; the rehash used to release
 * the table before the arguments were read. */
static void test_self_reference_insert()
{
  using namespace litestl::util;
  const int n = 2000;

  {
    Map<int, int> m;
    m[0] = 1;
    for (int i = 1; i < n; i++) {
      /* The key m.lookup(i - 1) == i lives in the table. (Not m[i - 1]: that
       * would do the rehash itself, before the outer [] sees the key.) */
      m[m.lookup(i - 1)] = i + 1;
    }
    test_assert(m.size() == size_t(n));
    for (int i = 0; i < n; i++) {
      test_assert(m.contains(i) && m.lookup(i) == i + 1);
    }
  }

  {
    /* Rehashes happen at multiples of 8 entries; cycling through 5 cases puts
     * each aliasing method on at least one of them. */
    Map<int, string> m;
    Vector<string> expect;
    for (int i = 0; i < n; i++) {
      if (i % 5 == 0) {
        m.add(i, heap_string(i));
        expect.append(heap_string(i));
        continue;
      }
      if (i % 5 == 2) {
        m.insert(i, m.lookup(i - 1));
      } else if (i % 5 == 3) {
        m.add_overwrite(i, m.lookup(i - 1));
      } else {
        m.add(i, m.lookup(i - 1));
      }
      string copy = expect[i - 1];
      expect.append(copy);
    }
    test_assert(m.size() == size_t(n));
    for (int i = 0; i < n; i++) {
      test_assert(m.lookup(i) == expect[i]);
    }
  }

  /* A key read out of the table is already present, so nothing is added. One
   * map per method, so each method meets every rehash. */
  for (int method = 0; method < 3; method++) {
    Map<string, int> m;
    for (int i = 0; i < n; i++) {
      m.add(heap_string(i), i);
      const string &first = *m.keys().begin();
      const int value = m.lookup(first);
      if (method == 0) {
        test_assert(m[first] == value);
      } else if (method == 1) {
        int *slot = nullptr;
        test_assert(!m.add_uninitialized(first, &slot) && *slot == value);
      } else {
        auto copy_key = [](const string &k) { return k; };
        auto make_value = [] { return -1; };
        test_assert(m.add_callback(first, copy_key, make_value) == value);
      }
      test_assert(m.size() == size_t(i + 1));
    }
  }
}

int main()
{
  using namespace litestl::util;

  test_self_reference_insert();
  test_remove();
  test_const_lookup_ptr();
  test_no_duplicate_keys();
  test_move_copy();
  test_rehash_bucket_overflow();
  test_operator_brackets_init();
  test_high_load_churn();
  test_tiny_table_wrap();
  test_pointer_keys();

  {
    Map<int, int> imap;
    Random rand;

    const int size = 512;
    Vector<int> keys, values;

    for (int i = 0; i < size; i++) {
      int key = rand.get_int();
      int value = rand.get_int();

      imap.add(key, value);
      keys.append(key);
      values.append(value);

      test_assert(imap.contains(key));
      test_assert(imap.lookup(key) == value);
    }

    for (auto &pair : imap) {
      test_assert(keys.contains(pair.key));
      test_assert(values.contains(pair.value));

      keys.remove(pair.key);

      for (auto &key : keys) {
        test_assert(imap.contains(key));
      }
    }

    test_assert(keys.size() == 0);
  }

  return test_end();
}
