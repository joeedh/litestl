#include "../util/alloc.h"
#include "../util/vector.h"
#include "test_util.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>

test_init;

/* Owning element type: counts live objects and detects double releases. */
static int g_live = 0, g_double_free = 0;
struct Owner {
  int *p = nullptr;
  Owner() = default;
  explicit Owner(int v) : p(new int(v))
  {
    g_live++;
  }
  Owner(Owner &&b) noexcept : p(b.p)
  {
    b.p = nullptr;
  }
  Owner &operator=(Owner &&b) noexcept
  {
    if (this != &b) {
      release();
      p = b.p;
      b.p = nullptr;
    }
    return *this;
  }
  Owner(const Owner &) = delete;
  ~Owner()
  {
    release();
  }
  void release()
  {
    if (p) {
      if (*p < 0) {
        g_double_free++;
      }
      *p = -1;
      delete p;
      p = nullptr;
      g_live--;
    }
  }
};

/* An element that knows whether it was constructed. Its constructors set a
 * magic value, which assignment and destruction check, so assigning into (or
 * destroying) storage that holds no object is counted as an error. */
static int g_probe_bad = 0, g_probe_ctor = 0, g_probe_dtor = 0;
struct Probe {
  static constexpr uint32_t kLive = 0x5eed1e55u, kDead = 0xdead0000u;
  uint32_t magic;
  int v;
  explicit Probe(int x = 0) : magic(kLive), v(x)
  {
    g_probe_ctor++;
  }
  Probe(const Probe &b) : magic(kLive), v(b.v)
  {
    check(b);
    g_probe_ctor++;
  }
  Probe(Probe &&b) noexcept : magic(kLive), v(b.v)
  {
    check(b);
    b.v = -1;
    g_probe_ctor++;
  }
  Probe &operator=(const Probe &b)
  {
    check(*this);
    check(b);
    v = b.v;
    return *this;
  }
  Probe &operator=(Probe &&b) noexcept
  {
    check(*this);
    check(b);
    v = b.v;
    b.v = -1;
    return *this;
  }
  ~Probe()
  {
    check(*this);
    magic = kDead;
    g_probe_dtor++;
  }
  static void check(const Probe &p)
  {
    if (p.magic != kLive) {
      g_probe_bad++;
    }
  }
};

/* A Vector<Probe, 4> whose inline storage starts as junk, as it may on the stack. */
using ProbeVec = litestl::util::Vector<Probe, 4>;
struct JunkVec {
  alignas(ProbeVec) unsigned char buf[sizeof(ProbeVec)];
  ProbeVec *v;
  JunkVec()
  {
    memset(buf, 0xcd, sizeof(buf));
    v = new (buf) ProbeVec();
  }
  ~JunkVec()
  {
    v->~ProbeVec();
  }
};

static bool probesAre(const ProbeVec &v, int n)
{
  if (int(v.size()) != n) {
    return false;
  }
  for (int i = 0; i < n; i++) {
    if (v[i].v != i || v[i].magic != Probe::kLive) {
      return false;
    }
  }
  return true;
}

/* contract(), clear_and_contract() and copy assignment move elements into
 * storage that holds no objects; they must construct there, not assign. */
static void test_unconstructed_storage()
{
  /* contracting from the heap into the inline storage */
  {
    JunkVec j;
    ProbeVec &v = *j.v;
    for (int i = 0; i < 10; i++) {
      v.append(Probe(i));
    }
    while (v.size() > 3) {
      v.pop_back();
    }
    v.contract();
    test_assert(!v.using_heap() && probesAre(v, 3));
  }
  test_assert(g_probe_bad == 0 && g_probe_ctor == g_probe_dtor);
  /* contracting to an exact heap size */
  {
    JunkVec j;
    ProbeVec &v = *j.v;
    for (int i = 0; i < 20; i++) {
      v.append(Probe(i));
    }
    while (v.size() > 6) {
      v.pop_back();
    }
    v.contract();
    test_assert(v.using_heap() && probesAre(v, 6));
    v.append(Probe(6));
    test_assert(probesAre(v, 7));
  }
  test_assert(g_probe_bad == 0 && g_probe_ctor == g_probe_dtor);
  /* clear_and_contract, then reuse */
  {
    JunkVec j;
    ProbeVec &v = *j.v;
    for (int i = 0; i < 9; i++) {
      v.append(Probe(i));
    }
    v.clear_and_contract();
    test_assert(v.size() == 0 && !v.using_heap());
    for (int i = 0; i < 3; i++) {
      v.append(Probe(i));
    }
    test_assert(probesAre(v, 3));
  }
  test_assert(g_probe_bad == 0 && g_probe_ctor == g_probe_dtor);
  /* copy assignment that grows past the inline storage, and one that shrinks */
  {
    JunkVec a, b;
    for (int i = 0; i < 2; i++) {
      a.v->append(Probe(i));
    }
    for (int i = 0; i < 12; i++) {
      b.v->append(Probe(i));
    }
    *a.v = *b.v;
    test_assert(probesAre(*a.v, 12) && probesAre(*b.v, 12));
    JunkVec c;
    c.v->append(Probe(0));
    *a.v = *c.v;
    test_assert(probesAre(*a.v, 1));
  }
  test_assert(g_probe_bad == 0 && g_probe_ctor == g_probe_dtor);
  /* growth, reserve_exact, and moves out of the inline storage and the heap */
  {
    JunkVec a;
    for (int i = 0; i < 3; i++) {
      a.v->append(Probe(i));
    }
    a.v->reserve_exact(50);
    test_assert(probesAre(*a.v, 3));
    JunkVec b, c;
    b.v->append(Probe(0));
    *c.v = std::move(*b.v);
    test_assert(probesAre(*c.v, 1));
    ProbeVec moved(std::move(*a.v));
    test_assert(probesAre(moved, 3));
    a.v->prepend(Probe(9));
    test_assert(a.v->size() == 1 && (*a.v)[0].v == 9);
  }
  test_assert(g_probe_bad == 0 && g_probe_ctor == g_probe_dtor);
}

static void test_remove_owning()
{
  for (int remove_idx = 0; remove_idx < 5; remove_idx++) {
    for (bool swap_end : {false, true}) {
      {
        litestl::util::Vector<Owner, 2> v;
        for (int k = 0; k < 5; k++) {
          v.append(Owner(k));
        }
        test_assert(g_live == 5);
        v.remove_at(remove_idx, swap_end);
        test_assert(v.size() == 4 && g_live == 4);
        for (int k = 0; k < v.size(); k++) {
          test_assert(v[k].p != nullptr && *v[k].p != remove_idx);
        }
        if (!swap_end) {
          int expect = 0;
          for (int k = 0; k < v.size(); k++, expect++) {
            if (expect == remove_idx) {
              expect++;
            }
            test_assert(*v[k].p == expect);
          }
        }
      }
      test_assert(g_live == 0 && g_double_free == 0);
    }
  }
}

/* reserve_exact keeps the elements, and a resize up to the reserved size
 * doesn't reallocate. */
static void test_reserve_exact()
{
  {
    litestl::util::Vector<Owner, 2> v;
    for (int k = 0; k < 5; k++) {
      v.append(Owner(k));
    }
    v.reserve_exact(1000);
    test_assert(v.size() == 5 && g_live == 5);
    for (int k = 0; k < 5; k++) {
      test_assert(*v[k].p == k);
    }
  }
  test_assert(g_live == 0 && g_double_free == 0);

  litestl::util::Vector<double> d;
  d.reserve_exact(12345);
  const double *before = d.data();
  d.resize<false>(12345);
  test_assert(d.data() == before && d.size() == 12345);
  d.reserve_exact(10); /* never shrinks */
  test_assert(d.data() == before);
}

/* Longer than String's inline buffer, so each string owns heap memory. */
static litestl::util::string heap_string(int i)
{
  char buf[96];
  snprintf(buf, sizeof(buf), "a string long enough to live on the heap, number %d", i);
  return litestl::util::string(buf);
}

/* append/prepend of the vector's own element, through many reallocations. A
 * growth used to release the old buffer before copying from it; Debug's freed-
 * memory fill or ASan turns that into wrong values or a crash. `expect` is a
 * model built from copies, so it never aliases. */
template <typename T, typename MakeT> static void test_self_append_prepend(MakeT make)
{
  using litestl::util::Vector;

  for (bool front : {false, true}) {
    Vector<T, 2> v;
    Vector<T> expect;
    v.append(make(0));
    expect.append(make(0));
    for (int i = 1; i < 300; i++) {
      const int src = (i * 7) % int(v.size());
      T value = expect[src];
      if (front) {
        v.prepend(v[src]);
        expect.prepend(value);
      } else {
        v.append(v[src]);
        expect.append(value);
      }
    }
    test_assert(v.size() == expect.size());
    for (int i = 0; i < int(v.size()); i++) {
      test_assert(v[i] == expect[i]);
    }
  }

  /* Both ends, from inline storage up. */
  Vector<T, 2> v;
  Vector<T> expect;
  for (int i = 0; i < 64; i++) {
    v.append(make(i));
    expect.append(make(i));

    T last = expect[expect.size() - 1];
    v.append(v[v.size() - 1]);
    expect.append(last);
    v.prepend(v[v.size() - 1]);
    expect.prepend(last);

    T first = expect[0];
    v.prepend(v[0]);
    expect.prepend(first);
    v.append(v[0]);
    expect.append(first);
  }
  test_assert(v.size() == expect.size());
  for (int i = 0; i < int(v.size()); i++) {
    test_assert(v[i] == expect[i]);
  }
}

/* The rvalue overloads: the source element is left moved-from, as with
 * std::vector, and the moved value lands intact. */
static void test_self_move_append_prepend()
{
  using litestl::util::Vector;
  {
    Vector<Owner, 2> v;
    v.append(Owner(0));
    for (int i = 1; i < 200; i++) {
      int *p = v[v.size() - 1].p;
      v.append(std::move(v[v.size() - 1]));
      test_assert(v[v.size() - 1].p == p && v[v.size() - 2].p == nullptr);
      v[v.size() - 2] = Owner(i);
      test_assert(*v[v.size() - 1].p == 0 && *v[v.size() - 2].p == i);
    }
    test_assert(g_live == 200);
  }
  test_assert(g_live == 0 && g_double_free == 0);

  {
    Vector<Owner, 2> v;
    v.append(Owner(0));
    for (int i = 1; i < 200; i++) {
      const int src = (i * 5) % int(v.size());
      int *p = v[src].p;
      v.prepend(std::move(v[src]));
      test_assert(v[0].p == p && v[src + 1].p == nullptr);
      v[src + 1] = Owner(i);
    }
    test_assert(g_live == 200);
  }
  test_assert(g_live == 0 && g_double_free == 0);
}

/* concat of the vector itself, or of a span of its own elements. */
static void test_self_concat()
{
  using litestl::util::Vector;
  Vector<int, 2> v;
  v.append(1);
  for (int round = 0; round < 8; round++) {
    const int n = int(v.size());
    v.concat(v);
    test_assert(int(v.size()) == 2 * n);
    for (int i = 0; i < n; i++) {
      test_assert(v[i + n] == v[i]);
    }
    v[0] = round + 2;
  }

  Vector<litestl::util::string, 2> s;
  for (int i = 0; i < 3; i++) {
    s.append(heap_string(i));
  }
  for (int round = 0; round < 6; round++) {
    const int n = int(s.size());
    s.concat(std::span<const litestl::util::string>(s.data() + 1, n - 1));
    test_assert(int(s.size()) == 2 * n - 1);
    for (int i = 1; i < n; i++) {
      test_assert(s[n + i - 1] == s[i]);
    }
  }
}

int main()
{
  test_remove_owning();
  test_unconstructed_storage();
  test_reserve_exact();
  test_self_append_prepend<int>([](int i) { return i * 3 + 1; });
  test_self_append_prepend<litestl::util::string>(heap_string);
  test_self_move_append_prepend();
  test_self_concat();
  using namespace litestl::util;

  {
    Vector<int, 32> list;

    const int size = 2048;

    for (int i = 0; i < size; i++) {
      list.append(i);
    }

    for (int i = 0; i < size; i++) {
      test_assert(list[i] == i);
    }

    int i = 0;
    for (int item : list) {
      test_assert(item == i);
      i++;
    }

    list.remove(5);
    list.append_once(5);
    test_assert(list.size() == size);
  }

  /* Regression: the move ctor branched on size_ <= static_size instead of on
   * where b's data lived, keeping b's heap capacity_ while pointing data_ at
   * the inline storage — later appends then overflowed into adjacent memory.
   * A vector hits that source state at its static_size-th append (ensure_size
   * grows at newsize == capacity_), so size 4 here is heap-backed. p.b sits
   * directly after p.a, so an overflow stomps it and the asserts catch it. */
  {
    struct PairLike {
      Vector<int, 4> a;
      Vector<int, 4> b;
    } p;

    Vector<int, 4> src;
    for (int i = 0; i < 4; i++) {
      src.append(i);
    }

    p.a = std::move(src);
    for (int i = 0; i < 4; i++) {
      p.b.append(100 + i);
    }
    for (int i = 4; i < 12; i++) {
      p.a.append(i);
    }

    for (int i = 0; i < 12; i++) {
      test_assert(p.a[i] == i);
    }
    for (int i = 0; i < 4; i++) {
      test_assert(p.b[i] == 100 + i);
    }

    /* The copy ctor had the same capacity lie. */
    Vector<int, 4> heap4;
    for (int i = 0; i < 4; i++) {
      heap4.append(i);
    }
    Vector<int, 4> copy(heap4);
    for (int i = 4; i < 12; i++) {
      copy.append(i);
    }
    for (int i = 0; i < 12; i++) {
      test_assert(copy[i] == i);
    }
  }

  return test_end();
}
