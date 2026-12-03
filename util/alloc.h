#pragma once

#include <cstddef>
#include <string>
#include <utility>

#ifdef NO_DEBUG_ALLOC
#include <cstdio>
#include <cstdlib>
#endif

/*
 * Leak debugger allocator.
 *
 * We don't use operator new or delete, instead
 * we have alloc::New and alloc::Delete.  These
 * take a string tag identifying the allocated object
 *
 * All allocated objects (well, memory blocks) are stored in a linked list,
 * which is used to identify leaks.  This is done by calling alloc::print_blocks,
 * typically on application exit after everything has been deallocated.
 */
namespace litestl::alloc {

#ifndef NO_DEBUG_ALLOC
/** Allocates a block of memory with a named tag. Tag is usually a string literal.
 * Aborts when the memory can't be had: containers never check for null. */
void *alloc(const char *tag, size_t size);
/** Like alloc, but returns null on failure, for callers that can recover (a buffer sized
 * from untrusted input, say). Release the result with alloc::release as usual. */
void *tryAlloc(const char *tag, size_t size);
/** Release a block of memory allocated with alloc::alloc. */
void release(void *mem);
/** Returns true if the pointer refers to a live allocation made via alloc::alloc. Logs to
 * stderr on failure. */
bool check_mem(void *ptr);
/** Walks every live block on this thread and verifies head+tail canaries.
 * Returns the tag of the first corrupted block (and writes its user pointer to
 * *out_ptr if non-null), or nullptr if all blocks are intact. Diagnostic only. */
const char *check_all(void **out_ptr = nullptr);
std::string formatBlocks(bool printPermanent);
std::string formatBlock(void *mem);
/** Prints all the blocks allocated by this thread. */
bool print_blocks(bool printPermanent);
/** Print a block */
void print_block(const void *mem);
/** Returns the total memory allocated by all threads. */
size_t getMemorySize();
/** Returns the total permanent memory allocated by all threads. */
size_t getPermanentMemorySize();
/** Begins a permanent allocation scope on the calling thread. That thread's allocations
 * made while it is active are excluded from leak reports; other threads are unaffected. */
void pushPermanentAlloc();
/** Ends a permanent allocation scope. */
void popPermanentAlloc();

namespace detail {
/** Retrieves the debug tag string associated with an allocation. */
const char *getMemoryTag(void *vmem);
} // namespace detail
/** Retrieves the debug tag string associated with an allocation. */
template <typename T> static const char *getMemoryTag(T *mem)
{
  return detail::getMemoryTag(static_cast<void *>(mem));
}

#else
static void pushPermanentAlloc()
{
}
static void popPermanentAlloc()
{
}
static size_t getMemorySize()
{
  return size_t(-1);
}
static size_t getPermanentMemorySize()
{
  return size_t(-1);
}
static void *tryAlloc(const char *tag, size_t size)
{
  return malloc(size);
}
static void *alloc(const char *tag, size_t size)
{
  void *mem = malloc(size);
  if (mem == nullptr) {
    fprintf(stderr, "allocation error of size %zu\n", size);
    abort();
  }
  return mem;
}
static void release(void *mem)
{
  free(mem);
}
static bool check_mem(void *ptr)
{
  return ptr != nullptr;
}
template <typename T> static const char *getMemoryTag(T *mem)
{
  return nullptr;
}

static bool print_blocks(bool printPermanent)
{
  return false;
}

static void print_block(const void *mem)
{
}

static std::string formatBlocks(bool printPermanent)
{
}

static std::string formatBlock(void *mem)
{
}

#endif

/** Allocates and constructs a single object using placement new. */
template <typename T, typename... Args> inline T *New(const char *tag, Args... args)
{
  void *mem = alloc(tag, sizeof(T));

  return new (mem) T(std::forward<Args>(args)...);
}

/** Allocates and constructs an array of objects using placement new. Returns nullptr if
 * size is 0. */
template <typename T, typename... Args>
inline T *NewArray(const char *tag, size_t size, Args... args)
{
  if (size == 0) {
    return nullptr;
  }

  void *mem = alloc(tag, sizeof(T) * size);
  T *elems = static_cast<T *>(mem);

  /* args are passed as lvalues (not forwarded) so every element is constructed
   * from the same values rather than from moved-from ones. */
  for (size_t i = 0; i < size; i++) {
    new (static_cast<void *>(elems + i)) T(args...);
  }

  return elems;
}

/** Destructs and releases a single object allocated with New. */
template <typename T> inline void Delete(T *arg)
{
  if (arg) {
    arg->~T();
    release(static_cast<void *>(arg));
  }
}

/** Destructs and releases an array of objects allocated with NewArray. */
template <typename T> inline void DeleteArray(T *arg, size_t size)
{
  if (arg) {
    for (size_t i = 0; i < size; i++) {
      arg[i].~T();
    }

    release(static_cast<void *>(arg));
  }
}

/**
 * Allocate permanent things that shouldn't show up
 * in the leak list.
 *
 * {
 *    alloc::PermanentGuard guard;
 *    string *s = alloc::New<string>("a permanent string");
 * }
 *
 */
struct PermanentGuard {
  PermanentGuard()
  {
    pushPermanentAlloc();
  }
  ~PermanentGuard()
  {
    popPermanentAlloc();
  }
};

}; // namespace litestl::alloc
