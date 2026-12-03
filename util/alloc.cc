#include "atomicLinkedList.h"
// #include "compiler_util.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#ifdef WASM
#include "wasm.h"
#endif

#ifndef __SANITIZE_ADDRESS__
#define WITH_MEM_TAIL
#endif
#define WITH_MEM_TAIL

#define MAKE_TAG(a, b, c, d) (a | (b << 8) | (c << 16) | d << 24)
static constexpr int TAG1 = MAKE_TAG('t', 'a', 'g', '1');
static constexpr int TAG2 = ('T' | ('A' << 8) | ('g' << 16));

#define FREE MAKE_TAG('f', 'r', 'e', 'e')

std::atomic<size_t> memorySize = {0};
std::atomic<size_t> permanentMemorySize = {
    0}; // size of things allocated when disableLeakTracking > 0
/* Per thread: a PermanentGuard on one thread must not hide another thread's leaks. */
thread_local int allocatingPermanent = 0;

enum { MEM_PERMANENT = 1 << 0 };

#ifdef WITH_MEM_TAIL
struct MemTail {
  char check[8];
};
#endif

struct MemHead {
  int tag1;
  int tag2 : 24;
  int flag : 8;

  // MemHeads are their own nodes
  struct MemHead *next, *prev;
  struct MemHead *data()
  {
    return this;
  }
  static MemHead *wrapData(MemHead *mh)
  {
    return mh;
  }

  size_t size;
  const char *tag;
  void *listref;
#ifdef WASM
  // pad to 8 bytes
  char _pad[4];
#endif
};
static_assert(sizeof(MemHead) % 8 == 0);

using MemHeadPtr = MemHead *;
using MemList = litestl::util::AtomicLinkedList<MemHead, MemHead *>;

/**
 * Each thread creates its own list of memory blocks.
 * We allow these to leak when threads are destroyed
 * (remember the actual memory blocks are kept alive)
 * though this shouldn't happen if you use the
 * `litestil::task` api.
 */
thread_local MemList *atomic_mem_list = nullptr;

static MemList *getMemList()
{
  if (!atomic_mem_list) {
    atomic_mem_list = new MemList();
  }
  return atomic_mem_list;
}
namespace litestl::alloc {
#ifndef NO_DEBUG_ALLOC

bool check_mem(void *ptr);

void print_block(const void *vmem)
{
  std::lock_guard guard(getMemList()->mutex);

  const MemHead *mem = static_cast<const MemHead *>(vmem);
  printf("\"%s:%d\"  (%p)\n", mem->tag, int(mem->size), mem + 1);
}

bool print_blocks(bool printPermanent)
{
  std::lock_guard guard(getMemList()->mutex);
  int count = 0;
  MemHead *mem = getMemList()->first;
  while (mem) {
    if (!(mem->flag & MEM_PERMANENT) != printPermanent) {
      printf("\"%s:%d\"  (%p)\n", mem->tag, int(mem->size), mem + 1);
      count++;
    }
    mem = mem->next;
  }

  return count != 0;
}

void freeFormatBlocks(char *s)
{
  free(s);
}

std::string formatBlock(void *vmem)
{
  if (!vmem) {
    return "nullptr";
  }
  if (!check_mem(vmem)) {
    return "corrupted memory block";
  }
  MemHead *mem = static_cast<MemHead *>(vmem);
  mem--;

  char buf[512];
  sprintf(buf, ":%d\"  (%p)\n", int(mem->size), mem + 1);
  return std::string("\"") + mem->tag + buf;
}

/** free result with freeFormatBlocks()*/
std::string formatBlocks(bool printPermanent)
{
  std::lock_guard guard(getMemList()->mutex);
  std::string s;
  char buf[512];

  int count = 0;
  MemHead *mem = getMemList()->first;
  while (mem) {
    if (!(mem->flag & MEM_PERMANENT) != printPermanent) {
      s += formatBlock(static_cast<void *>(mem + 1));
    }
    mem = mem->next;
  }

  return s;
}

size_t getMemorySize()
{
  return memorySize.load();
}

size_t getPermanentMemorySize()
{
  return permanentMemorySize.load();
}

void *tryAlloc(const char *tag, size_t size);

void *alloc(const char *tag, size_t size)
{
  void *mem = tryAlloc(tag, size);
  if (mem == nullptr) {
    /* Containers don't check for null, and under WASM address 0 is writable memory, so
     * carrying on would corrupt the heap rather than crash. */
    fprintf(stderr, "allocation error of size %zu (%s)\n", size, tag ? tag : "");
    abort();
  }
  return mem;
}

void *tryAlloc(const char *tag, size_t size)
{
#ifdef WITH_MEM_TAIL
  constexpr size_t overhead = sizeof(MemHead) + sizeof(MemTail);
#else
  constexpr size_t overhead = sizeof(MemHead);
#endif
  if (size > SIZE_MAX - overhead) {
    return nullptr;
  }
  MemHead *mem = reinterpret_cast<MemHead *>(malloc(size + overhead));

  if (mem == nullptr) {
    return nullptr;
  }

#if defined(ALLOC_SAVE_STACK_TRACES) && defined(WASM)
  tag = litestl::util::wasm::getStackTrace(tag);
#endif

  mem->tag1 = TAG1;
  mem->tag2 = TAG2;
  mem->tag = tag;
  mem->size = size;
  mem->listref = static_cast<void *>(getMemList());
  mem->flag = 0;

#ifdef WITH_MEM_TAIL
  MemTail *tail = reinterpret_cast<MemTail *>(
      static_cast<char *>(static_cast<void *>(mem + 1)) + size);
  tail->check[0] = 'C';
  tail->check[1] = 'H';
  tail->check[2] = 'E';
  tail->check[3] = 'C';
  tail->check[4] = 'K';
  tail->check[5] = '1';
  tail->check[6] = '2';
  tail->check[7] = '3';
#endif

  if (allocatingPermanent > 0) {
    mem->flag |= MEM_PERMANENT;
    std::atomic_fetch_add(&permanentMemorySize, mem->size + sizeof(MemHead));
  } else {
    std::atomic_fetch_add(&memorySize, mem->size + sizeof(MemHead));
  }

  getMemList()->push(std::move(mem));

  return reinterpret_cast<void *>(mem + 1);
}

bool check_mem(void *ptr)
{
  if (!ptr) {
    return false;
  }

  if (reinterpret_cast<size_t>(ptr) < 1024) {
    fprintf(stderr, "litestl::alloc::check_mem: invalid pointer\n");
    return false;
  }

  MemHead *mem = static_cast<MemHead *>(ptr);
  mem--;

  if (mem->tag1 == FREE) {
    fprintf(stderr, "litestl::alloc::check_mem: error: double free\n");
    return false;
  } else if (mem->tag1 != TAG1 || mem->tag2 != TAG2) {
    fprintf(stderr, "litestl::alloc::check_mem: error: invalid memory block\n");
    return false;
  }

#ifdef WITH_MEM_TAIL
  MemTail *t = reinterpret_cast<MemTail *>(
      static_cast<char *>(static_cast<void *>(mem + 1)) + mem->size);
  const char *c = t->check;
  if (c[0] != 'C' || c[1] != 'H' || c[2] != 'E' || c[3] != 'C' || c[4] != 'K' ||
      c[5] != '1' || c[6] != '2' || c[7] != '3')
  {
    fprintf(stderr, "litestl::alloc::check_mem: error: corrupted block %s\n", mem->tag);
    return false;
  }
#endif

  return true;
}

const char *check_all(void **out_ptr)
{
  std::lock_guard guard(getMemList()->mutex);
  MemHead *mem = getMemList()->first;
  while (mem) {
    bool bad = false;
    if (mem->tag1 == FREE) {
      bad = true;
    } else if (mem->tag1 != TAG1 || mem->tag2 != TAG2) {
      bad = true;
    }
#ifdef WITH_MEM_TAIL
    if (!bad) {
      MemTail *t = reinterpret_cast<MemTail *>(
          static_cast<char *>(static_cast<void *>(mem + 1)) + mem->size);
      const char *c = t->check;
      if (c[0] != 'C' || c[1] != 'H' || c[2] != 'E' || c[3] != 'C' || c[4] != 'K' ||
          c[5] != '1' || c[6] != '2' || c[7] != '3')
      {
        bad = true;
      }
    }
#endif
    if (bad) {
      if (out_ptr) {
        *out_ptr = static_cast<void *>(mem + 1);
      }
      return mem->tag;
    }
    mem = mem->next;
  }
  return nullptr;
}

void release(void *ptr)
{
  if (!ptr) {
    fprintf(stderr, "Null pointer dereference\n");
    return;
  }

  if (!check_mem(ptr)) {
    return;
  }

  MemHead *mem = static_cast<MemHead *>(ptr);
  mem--;

  bool permanent = mem->flag & MEM_PERMANENT;

  MemList *list = static_cast<MemList *>(mem->listref);

#if 0
  std::lock_guard guard(list->mutex);
  if (mem->next && !check_mem(static_cast<void *>(mem->next + 1))) {
    fprintf(stderr, "corrupted heap\n");
    return;
  }
  if (mem->prev && !check_mem(static_cast<void *>(mem->prev + 1))) {
    fprintf(stderr, "corrupted heap\n");
    return;
  }
#endif

  mem->tag1 = FREE;

  /* Unlink from list. */
  list->remove(mem);

  if (permanent) {
    std::atomic_fetch_sub(&permanentMemorySize, mem->size + sizeof(MemHead));
  } else {
    std::atomic_fetch_sub(&memorySize, mem->size + sizeof(MemHead));
  }
#if defined(ALLOC_SAVE_STACK_TRACES) && defined(WASM)
  free(static_cast<void *>(const_cast<char *>(mem->tag)));
#endif

  free(static_cast<void *>(mem));
}

namespace detail {
const char *getMemoryTag(void *vmem)
{
  if (!check_mem(vmem)) {
    return nullptr;
  }
  MemHead *mem = static_cast<MemHead *>(vmem);
  mem--;
  return mem->tag;
}
} // namespace detail
#endif

void pushPermanentAlloc()
{
  allocatingPermanent++;
}
void popPermanentAlloc()
{
  allocatingPermanent--;
}
} // namespace litestl::alloc