/* WriteGuard (attr/write_guard.h): writes to bound stores are checked against
 * the owner's guard, binding belongs to the destination object, and builds
 * without LITESTL_WRITE_GUARD compile the checks out. Death cases run in a
 * child process (death_test.h). */

#include "../attr/group.h"
#include "../attr/pool_store.h"

#include "death_test.h"
#include "test_harness.h"

test_init;

using namespace litestl;
using namespace litestl::attr;

using F = Column<float>;
using IdPool = InternPool<uint64_t>;

namespace {

/* A small owner: one group with a builtin and a dynamic column, and a pool. */
struct Owner {
  WriteGuard guard{"test owner"};
  AttrGroup g{4};
  PoolStore pools;
  uint32_t ids = 0;

  Owner()
  {
    g.add_builtin<F>("pos", 0.0f);
    g.ensure<F>("weight", 1.0f);
    g.resize(40);
    ids = pools.add_pool<IdPool>("test.ids");
    g.bind_guard(&guard);
    pools.bind_guard(&guard);
    guard.lock();
  }
  F &pos()
  {
    return g.builtin<F>(0);
  }
};

constexpr const char *kMsg = "locked by 'test owner' outside any write scope";

/* ---- death cases: each writes to a locked owner outside any scope ---- */
void die_column_set()
{
  Owner o;
  o.pos().set(3, 1.0f);
}
void die_column_write_ref()
{
  Owner o;
  o.pos().write(3) = 1.0f;
}
void die_resize()
{
  Owner o;
  o.g.resize(50);
}
void die_column_add()
{
  Owner o;
  o.g.ensure<F>("extra", 0.0f);
}
void die_column_remove()
{
  Owner o;
  o.g.remove("weight");
}
void die_column_rename()
{
  Owner o;
  o.g.rename("weight", "mass");
}
void die_pool_intern()
{
  Owner o;
  o.pools.intern<IdPool>(o.ids, 7);
}
void die_pool_add()
{
  Owner o;
  o.pools.add_pool<IdPool>("test.more");
}
void die_group_assign()
{
  Owner o;
  AttrGroup other = o.g; /* an unbound copy */
  o.g = std::move(other);
}
void die_pool_assign()
{
  Owner o;
  PoolStore other = o.pools;
  o.pools = std::move(other);
}
/* After a move assignment the destination keeps its binding, and the columns
 * it brought are bound too. */
void die_after_assign()
{
  Owner o;
  AttrGroup other = o.g;
  {
    WriteScope s(&o.guard);
    o.g = std::move(other);
  }
  o.pos().set(1, 2.0f);
}
/* permute replaces each column's store by move assignment (compact does this). */
void die_after_permute()
{
  Owner o;
  {
    WriteScope s(&o.guard);
    util::Vector<uint32_t> perm;
    for (uint32_t i = 0; i < 40; i++) {
      perm.append(39 - i);
    }
    test_assert(o.g.permute(util::span<const uint32_t>(perm.data(), perm.size()), 40));
  }
  o.pos().set(1, 2.0f);
}
void die_after_scope_closes()
{
  Owner o;
  {
    WriteScope a(&o.guard);
    WriteScope b(&o.guard);
    o.pos().set(1, 2.0f);
  }
  o.pos().set(2, 2.0f);
}

} // namespace

static void test_scopes_allow_writes()
{
  Owner o;
  test_assert(o.guard.locked() && !o.guard.allows());
  {
    WriteScope s(&o.guard);
    test_assert(o.guard.allows() && o.guard.open_depth() == 1);
    o.pos().set(1, 2.0f);
    o.g.ensure<F>("extra", 0.0f);
    test_assert(o.g.rename("extra", "extra2") && o.g.remove("extra2"));
    o.pools.intern<IdPool>(o.ids, 7);
    o.g.resize(44);
  }
  test_assert(o.guard.open_depth() == 0);
  test_assert(o.pos().get(1) == 2.0f);
  /* reads are always allowed */
  test_assert(o.pos().get(0) == 0.0f && o.g.version() != 0);
  o.guard.unlock();
  o.pos().set(2, 3.0f); /* unlocked: no scope needed */
  WriteScope none(nullptr); /* a null guard is a no-op */
}

static void test_binding_is_the_destinations()
{
  Owner o;
#if LITESTL_WRITE_GUARD
  test_assert(o.g.guard() == &o.guard && o.pools.guard() == &o.guard);
  test_assert(o.pos().store.guard() == &o.guard);
#else
  test_assert(o.g.guard() == nullptr && o.pools.guard() == nullptr);
  test_assert(o.pos().store.guard() == nullptr);
#endif
  /* copies are unbound: a saved or duplicated copy can be changed freely */
  AttrGroup copy = o.g;
  test_assert(copy.guard() == nullptr && copy.builtin<F>(0).store.guard() == nullptr);
  copy.builtin<F>(0).set(1, 5.0f);
  copy.ensure<F>("extra", 0.0f);
  PoolStore pcopy = o.pools;
  test_assert(pcopy.guard() == nullptr);
  pcopy.intern<IdPool>(o.ids, 9);
  /* a moved-to new group is unbound too */
  AttrGroup moved(std::move(copy));
  test_assert(moved.guard() == nullptr);
  moved.builtin<F>(0).set(2, 5.0f);
  /* so is one moved out of a bound group, columns included (PR #22 review) */
  {
    Owner src;
    AttrGroup taken(std::move(src.g));
    test_assert(taken.guard() == nullptr);
    for (uint32_t i = 0; i < taken.column_count(); i++) {
      const auto *c = dynamic_cast<const F *>(&taken.column(i));
      test_assert(c && c->store.guard() == nullptr);
    }
    taken.builtin<F>(0).set(2, 5.0f); /* aborted before the fix */
  }
  /* a store snapshot is unbound */
  PagedStore<float> snap = o.pos().store.share();
  test_assert(snap.guard() == nullptr);
  snap.set(3, 1.0f);
  /* assignment keeps the destination's binding and binds the new columns */
  {
    WriteScope s(&o.guard);
    o.g = AttrGroup(moved);
  }
#if LITESTL_WRITE_GUARD
  test_assert(o.g.guard() == &o.guard);
  for (uint32_t i = 0; i < o.g.column_count(); i++) {
    const auto *c = dynamic_cast<const F *>(&o.g.column(i));
    test_assert(c && c->store.guard() == &o.guard);
  }
#endif
  test_assert(o.g.column_count() == 3); /* pos, weight, extra */
  /* unbinding */
  o.g.bind_guard(nullptr);
  o.pos().set(4, 1.0f);
}

static void test_death_cases(const char *exe)
{
#if LITESTL_WRITE_GUARD
  const char *cases[][2] = {
      {"column_set", "a column write"},
      {"column_write_ref", "a column write"},
      {"resize", "a column write"},
      {"column_add", "a column add"},
      {"column_remove", "a column removal"},
      {"pool_intern", "PoolStore::intern"},
      {"pool_add", "PoolStore::add_pool"},
      {"group_assign", "a group assignment"},
      {"pool_assign", "assignment"},
      {"after_assign", "a column write"},
      {"after_permute", "a column write"},
      {"after_scope_closes", "a column write"},
  };
  for (const auto &c : cases) {
    test_assert(test::dies(exe, c[0], c[1]));
    test_assert(test::dies(exe, c[0], kMsg));
  }
#else
  (void)exe;
  /* compiled out: the same writes succeed */
  die_column_set();
  die_column_add();
  die_pool_intern();
  die_group_assign();
#endif
}

int main(int argc, char **argv)
{
  LT_DEATH_CASES(argc,
                 argv,
                 {"column_set", die_column_set},
                 {"column_write_ref", die_column_write_ref},
                 {"resize", die_resize},
                 {"column_add", die_column_add},
                 {"column_remove", die_column_remove},
                 {"column_rename", die_column_rename},
                 {"pool_intern", die_pool_intern},
                 {"pool_add", die_pool_add},
                 {"group_assign", die_group_assign},
                 {"pool_assign", die_pool_assign},
                 {"after_assign", die_after_assign},
                 {"after_permute", die_after_permute},
                 {"after_scope_closes", die_after_scope_closes});
  test_scopes_allow_writes();
  test_binding_is_the_destinations();
  test_death_cases(argv[0]);
  return test_end();
}
