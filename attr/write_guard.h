#pragma once

/* WriteGuard: an owner's lock on the attribute stores it holds, checked in
 * builds with LITESTL_WRITE_GUARD (a PUBLIC compile definition on the attr
 * target, so every translation unit agrees on the store layout).
 *
 * An owner (UberTopo's ComplexBlock, say) binds its AttrGroups and PoolStore
 * to a guard and locks it. Every mutation of a bound store then checks the
 * guard: a write while the guard is locked and no WriteScope is open reports
 * the guard's label and the kind of write, and aborts, so the writer's stack
 * is in the debugger or crash dump. The owner's sanctioned writer (its editor)
 * opens a WriteScope around each bounded write.
 *
 * Binding belongs to the destination object:
 * - copy and move construction produce an unbound object (a copy of a held
 *   complex, for saving or duplicating, is free to change);
 * - copy and move assignment keep the destination's binding, and are
 *   themselves checked mutations; the owner of the assigned object rebinds
 *   the parts the assignment replaced (AttrGroup does this for its columns).
 *
 * The open depth is a plain member, not thread_local: a thread-local counter
 * would let one owner's open scope open every guard on the thread. Concurrent
 * writers inside one open scope are fine (the depth only changes at scope
 * entry and exit, on the opening thread).
 *
 * Limits: a span or reference obtained while a scope was open and written
 * after it closed isn't caught, because that write doesn't reach the store.
 * Plain members of an owner that aren't stores are invisible to the guard. */

#include <cstdio>
#include <cstdlib>

#ifndef LITESTL_WRITE_GUARD
#define LITESTL_WRITE_GUARD 0
#endif

namespace litestl::attr {

class WriteGuard {
public:
  explicit WriteGuard(const char *label = "write guard") : label_(label) {}
  WriteGuard(const WriteGuard &) = delete;
  WriteGuard &operator=(const WriteGuard &) = delete;

  void lock()
  {
    locked_ = true;
  }
  void unlock()
  {
    locked_ = false;
  }
  bool locked() const
  {
    return locked_;
  }
  int open_depth() const
  {
    return open_;
  }
  const char *label() const
  {
    return label_;
  }
  /** True if a write is allowed now. */
  bool allows() const
  {
    return !locked_ || open_ > 0;
  }
  /** Aborts, naming the guard and @p what, if a write isn't allowed now. */
  void check(const char *what) const
  {
    if (!allows()) {
      fprintf(stderr,
              "litestl::attr: %s on a store locked by '%s' outside any write scope\n",
              what,
              label_);
      fflush(stderr);
      abort();
    }
  }

private:
  friend class WriteScope;
  const char *label_;
  bool locked_ = false;
  int open_ = 0;
};

/** Opens a guard for its lifetime (nestable); a null guard is a no-op. */
class WriteScope {
public:
  explicit WriteScope(WriteGuard *g) : g_(g)
  {
    if (g_) {
      g_->open_++;
    }
  }
  ~WriteScope()
  {
    if (g_) {
      g_->open_--;
    }
  }
  WriteScope(const WriteScope &) = delete;
  WriteScope &operator=(const WriteScope &) = delete;

private:
  WriteGuard *g_;
};

#if LITESTL_WRITE_GUARD
/** A store's link to its guard, with the destination-owns-binding rules:
 * copying or moving a link gives an unbound one, and assigning to a link keeps
 * its binding and checks the guard (an assignment replaces the store's
 * contents). */
class GuardLink {
public:
  GuardLink() = default;
  GuardLink(const GuardLink &) noexcept {}
  GuardLink(GuardLink &&) noexcept {}
  GuardLink &operator=(const GuardLink &) noexcept
  {
    check("assignment");
    return *this;
  }
  GuardLink &operator=(GuardLink &&) noexcept
  {
    check("assignment");
    return *this;
  }

  void bind(const WriteGuard *g)
  {
    g_ = g;
  }
  const WriteGuard *get() const
  {
    return g_;
  }
  void check(const char *what) const
  {
    if (g_) {
      g_->check(what);
    }
  }

private:
  const WriteGuard *g_ = nullptr;
};
#endif

} // namespace litestl::attr
