#pragma once
#include "alloc.h"
#include "compiler_util.h"
#include "concepts.h"
#include "index_range.h"
#include <algorithm>
#include <concepts>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

template <typename Iter, typename QualVec, typename QualT>
static Iter operator+(int n, const Iter &b)
{
  return Iter(b.vector(), n + b.index());
}
namespace litestl::util {

/**
 * Concept for sort comparators. Must return negative for a < b, zero for a == b,
 * positive for a > b.
 * Note: this can often be done with subtraction, e.g. `a - b`.
 *
 * A `bool` result is rejected: it converts to an int, but `a < b` style comparators
 * are never negative, so the vector would be left in an unspecified order.
 */
template <typename BASE, typename ITEM>
concept VectorSortComparator = requires(BASE base, const ITEM &a, const ITEM &b) {
  { base(a, b) } -> std::convertible_to<std::int32_t>;
  requires !std::same_as<std::remove_cvref_t<decltype(base(a, b))>, bool>;
};

namespace detail {
template <typename T, VectorSortComparator<T> CB> struct Comparator {
  CB &cb;

  Comparator(CB &cb_) : cb(cb_)
  {
    //
  }

  bool operator()(const T &a, const T &b)
  {
    return cb(a, b) < 0;
  }
};
} // namespace detail

static constexpr int VectorDefaultStaticSize = 4;
/**
 * Small-buffer-optimized dynamic array.
 *
 * Stores up to @p static_size elements inline to avoid heap allocation.
 * Falls back to heap via alloc::alloc when the element count exceeds the
 * static capacity. Supports move semantics, range-based for loops, and
 * std::ranges algorithms.
 */
template <typename T, int static_size = VectorDefaultStaticSize, bool nullable = false>
class alignas(ContainerAlign<T>()) Vector {
  static_assert(!nullable || std::is_pointer_v<T>,
                "only pointer elements can be nullable");

public:
  using value_type = T;
  using is_litestl_vector = std::true_type;
  /** Bindings type pointer elements as optional when set; see NullablePtrVector. */
  static constexpr bool isNullable = nullable;

  // c++ doesn't allow us to shadow template parameters
  static const int staticSize = static_size;

  template <typename Iter> struct iterator_diff {
    LSTL_FLATTEN iterator_diff()
    {
    }
    LSTL_FLATTEN iterator_diff(int i) : i_(i)
    {
    }
    LSTL_FLATTEN iterator_diff(const iterator_diff &b) : i_(b.i_)
    {
    }

    operator int()
    {
      return i_;
    }

    LSTL_FLATTEN iterator_diff &operator=(iterator_diff &b)
    {
      i_ = b.i_;
      return *this;
    }
    LSTL_FLATTEN iterator_diff &operator=(int b)
    {
      i_ = b;
      return *this;
    }

    LSTL_FLATTEN Iter operator+(const Iter &b) const
    {
      return Iter(b.vector(), i_ + b.index());
    }
    LSTL_FLATTEN iterator_diff operator+(const iterator_diff &b) const
    {
      return iterator_diff(i_ + b.i_);
    }
    LSTL_FLATTEN iterator_diff operator+(int b) const
    {
      return iterator_diff(i_ + b);
    }
    LSTL_FLATTEN iterator_diff &operator+=(const Iter &b)
    {
      i_ += b.index();
      return *this;
    }
    LSTL_FLATTEN iterator_diff &operator+=(const iterator_diff &b)
    {
      i_ += b.i_;
      return *this;
    }
    LSTL_FLATTEN iterator_diff &operator+=(int b)
    {
      i_ += b;
      return *this;
    }

    LSTL_FLATTEN Iter operator-(const Iter &b) const
    {
      return Iter(b.vector(), i_ - b.index());
    }
    LSTL_FLATTEN iterator_diff operator-(const iterator_diff &b) const
    {
      return iterator_diff(i_ - b.i_);
    }
    LSTL_FLATTEN iterator_diff operator-(int b) const
    {
      return iterator_diff(i_ - b);
    }
    LSTL_FLATTEN iterator_diff &operator-=(const Iter &b)
    {
      i_ -= b.index();
      return *this;
    }
    LSTL_FLATTEN iterator_diff &operator-=(const iterator_diff &b)
    {
      i_ -= b.i_;
      return *this;
    }
    LSTL_FLATTEN iterator_diff &operator-=(int b)
    {
      i_ -= b;
      return *this;
    }

    LSTL_FLATTEN auto operator<=>(const iterator_diff &b) const
    {
      return i_ <=> b.i_;
    }

    LSTL_FLATTEN int value() const
    {
      return i_;
    }

  private:
    int i_;
  };
  template <typename QualifiedVector, typename QualT> struct iterator_base {
    using difference_type = int;
    using value_type = QualT;

    LSTL_FLATTEN QualifiedVector &vector()
    {
      return *vec_;
    }
    LSTL_FLATTEN int index()
    {
      return i_;
    }

    // default constructor deliberately creates uninitialized memory
    LSTL_FLATTEN iterator_base()
    {
    }

    LSTL_FLATTEN iterator_base(QualifiedVector &vec, int i) : i_(i), vec_(&vec)
    {
    }

    LSTL_FLATTEN iterator_base(const iterator_base &b) : i_(b.i_), vec_(b.vec_)
    {
    }

    LSTL_FLATTEN iterator_base(iterator_base &&b) : i_(b.i_), vec_(b.vec_)
    {
      b.vec_ = nullptr;
    }

    iterator_base &operator=(const iterator_base &b)
    {
      i_ = b.i_;
      vec_ = b.vec_;
      return *this;
    }
    iterator_base &operator=(iterator_base &&b)
    {
      i_ = b.i_;
      vec_ = b.vec_;
      b.vec_ = nullptr;
      return *this;
    }

    LSTL_FLATTEN bool operator==(const iterator_base &b) const
    {
      return b.i_ == i_;
    }
    LSTL_FLATTEN bool operator!=(const iterator_base &b) const
    {
      return b.i_ != i_;
    }

    LSTL_FLATTEN QualT &operator*() const
    {
      return vec_->data_[i_];
    }
    // preincrement
    LSTL_FLATTEN iterator_base &operator++()
    {
      iterator_base a = 5 - *this;
      i_++;
      return *this;
    }
    // postincrement
    LSTL_FLATTEN iterator_base operator++(int arg)
    {
      i_++;
      return iterator_base(vec_, i_ - 1);
    }
    // preincrement
    LSTL_FLATTEN iterator_base &operator--()
    {
      i_--;
      return *this;
    }
    // postincrement
    LSTL_FLATTEN iterator_base operator--(int arg)
    {
      i_--;
      return iterator_base(vec_, i_ + 1);
    }

    LSTL_FLATTEN auto operator<=>(const iterator_base &b) const
    {
      return i_ <=> b.i_;
    }

    LSTL_FLATTEN iterator_base &operator+=(difference_type b)
    {
      i_ += b;
      return *this;
    }
    LSTL_FLATTEN iterator_base &operator-=(difference_type b)
    {
      i_ -= b;
      return *this;
    }

    LSTL_FLATTEN QualT &operator[](int i) const
    {
      return vec_->data_[i];
    }

    friend difference_type operator-(const iterator_base &a, const iterator_base &b)
    {
      return a.i_ - b.i_;
    }
    friend iterator_base operator+(int n, const iterator_base &b)
    {
      return iterator_base(*b.vec_, n + b.i_);
    }
    friend iterator_base operator+(const iterator_base &b, int n)
    {
      return iterator_base(*b.vec_, b.i_ + n);
    }
    friend iterator_base operator-(int n, const iterator_base &b)
    {
      return iterator_base(*b.vec_, n - b.i_);
    }
    friend iterator_base operator-(const iterator_base &b, int n)
    {
      return iterator_base(*b.vec_, b.i_ - n);
    }

  private:
    int i_;
    QualifiedVector *vec_;
  };

  using iterator = iterator_base<Vector, T>;
  using const_iterator = iterator_base<const Vector, const T>;
  using span = std::span<T>;
  using const_span = const std::span<const T>;

  LSTL_FLATTEN Vector(std::initializer_list<T> list)
  {
    if (list.size() > static_size) {
      data_ = static_cast<T *>(alloc::alloc("Vector data", sizeof(T) * list.size()));
      capacity_ = size_ = list.size();
    } else {
      data_ = reinterpret_cast<T *>(static_storage_);
      capacity_ = size_ = static_size;
    }

    size_ = list.size();
    int i = 0;
    for (auto &&item : list) {
      new (static_cast<void *>(data_ + i)) T(std::move(item));
      i++;
    }
  }

  /**
   * Initialize from an existing array of items.
   * Items in `items` will be moved into newly
   * allocated memory (or the local static
   * storage if `itemCount < static_size`).
   */
  Vector(T *items, int itemCount)
  {
    if (itemCount <= static_size) {
      capacity_ = static_size;
      size_ = 0;
      data_ = reinterpret_cast<T *>(static_storage_);
      for (int i = 0; i < itemCount; i++) {
        this->append(std::move(items[i]));
      }
    } else {
      data_ = static_cast<T *>(alloc::alloc("Vector data", sizeof(T) * itemCount));
      capacity_ = size_ = itemCount;

      if constexpr (!is_simple<T>()) {
        for (int i = 0; i < itemCount; i++) {
          new (static_cast<void *>(data_ + i)) T(std::move(items[i]));
        }
      } else {
        memcpy(static_cast<void *>(data_),
               static_cast<void *>(items),
               sizeof(T) * itemCount);
      }
    }
  }

  Vector() : capacity_(static_size)
  {
    data_ = static_storage();
  }

  operator span()
  {
    return std::span<T>(data_, size_);
  }

  operator span() const
  {
    return std::span<const T>(data_, size_);
  }

  ~Vector()
  {
    if (data_ != nullptr) {
      release_data(data_, size_);
    }
  }

  Vector(const Vector &b)
  {
    size_ = b.size_;

    /* capacity_ must describe the storage data_ points at; copying b's heap
     * capacity while using inline storage lets later appends overflow it. */
    if (size_ > static_size) {
      capacity_ = b.capacity_;
      data_ = static_cast<T *>(alloc::alloc("Vector", sizeof(T) * b.capacity_));
    } else {
      capacity_ = static_size;
      data_ = static_storage();
    }

    for (int i = 0; i < size_; i++) {
      // use copy constructor
      new (static_cast<void *>(data_ + i)) T(std::forward<T &>(b.data_[i]));
    }
  }

  void clear()
  {
    resize<true, true>(0);
  }

  /** Clears all elements and releases heap memory, contracting back to static storage. */
  void clear_and_contract()
  {
    deconstruct_all();
    size_ = 0;
    contract();
  }

  /** Sorts the vector using a comparator that returns negative for a < b. */
  template <VectorSortComparator<T> CB> void sort(CB cb)
  {
    std::ranges::sort(
        iterator(*this, 0), iterator(*this, size_), detail::Comparator<T, CB>(cb));
  }
  void sort()
  {
    std::ranges::sort(iterator(*this, 0), iterator(*this, size_), std::ranges::less());
  }

  bool hasStaticStorage() const
  {
    return data_ == reinterpret_cast<const T *>(static_storage_);
  }

  /** Relinquishes the heap buffer to the caller — who becomes responsible for
   * alloc::release'ing it — and resets to empty. Returns nullptr when the
   * elements are in inline static storage, in which case there is nothing to
   * hand over and the caller must copy them out. */
  T *steal_data()
  {
    if (hasStaticStorage()) {
      return nullptr;
    }
    T *out = data_;
    data_ = static_storage();
    size_ = 0;
    capacity_ = static_size;
    return out;
  }

  /** Reallocates vector to have no spare capacity. */
  void contract()
  {
    if (size_ == capacity_) {
      return;
    }

    if (size_ == 0) {
      if (data_ && data_ != static_storage()) {
        alloc::release(static_cast<void *>(data_));
      }

      capacity_ = static_size;
      data_ = static_storage();
    }

    T *newdata;

    if (size_ < static_size) {
      capacity_ = static_size;

      if (data_ == static_storage()) {
        /* We're already inside the static storage, do nothing. */
        return;
      }

      newdata = static_storage();
    } else {
      capacity_ = size_;
      newdata = static_cast<T *>(alloc::alloc("Vector", sizeof(T) * size_));
    }

    /* newdata holds no objects yet: move-construct into it, never assign. */
    relocate(data_, newdata, size_);
    deconstruct_all();

    if (data_ != static_storage()) {
      alloc::release(static_cast<void *>(data_));
    }

    data_ = newdata;
  }

  Vector &operator=(const Vector &b)
  {
    if (&b == this) {
      return *this;
    }

    /* With size_ left as it was, a growing resize would move from (and then
     * destroy again) the elements just destroyed. */
    deconstruct_all();
    size_ = 0;

    resize<false>(b.size());

    for (int i = 0; i < size_; i++) {
      new (static_cast<void *>(data_ + i)) T(b.data_[i]);
    }

    return *this;
  }

  Vector(Vector &&b)
  {
    size_ = b.size_;

    /* Branch on where b's data actually lives, not on size_: a heap-backed
     * vector can have size_ <= static_size, and copying its capacity_ while
     * pointing data_ at inline storage lets later appends overflow it. */
    if (b.data_ == b.static_storage() || b.data_ == nullptr) {
      capacity_ = static_size;
      data_ = static_storage();

      for (int i = 0; i < size_; i++) {
        if constexpr (!is_simple<T>()) {
          new (static_cast<void *>(data_ + i)) T(std::move(b.data_[i]));
          b.data_[i].~T();
        } else {
          data_[i] = std::move(b.data_[i]);
        }
      }
    } else {
      capacity_ = b.capacity_;
      data_ = b.data_;
    }

    b.capacity_ = 0;
    b.data_ = nullptr;
    b.size_ = 0;
  }

  Vector &operator=(Vector &&b) noexcept
  {
    if (this == &b) {
      return *this;
    }
    this->~Vector();
    new (static_cast<void *>(this)) Vector(std::move(b));
    return *this;
  }

public:
  const_iterator begin() const
  {
    return const_iterator(*this, 0);
  }
  const_iterator end() const
  {
    return const_iterator(*this, size_);
  }

  iterator begin()
  {
    return iterator(*this, 0);
  }
  iterator end()
  {
    return iterator(*this, size_);
  }

  bool contains(const T &value) const
  {
    return index_of(value) != -1;
  }

  bool contains(std::function<bool(const T &)> predicate) const
  {
    for (int i = 0; i < size_; i++) {
      if (predicate(data_[i])) {
        return true;
      }
    }
    return false;
  }

  T pop_back()
  {
    size_--;

    T ret = std::move(data_[size_]);
    if constexpr (!is_simple<T>()) {
      data_[size_].~T();
    }

    return ret;
  }

  /** Removes and returns the first element, shifting remaining elements left. O(n). */
  T pop_front()
  {
    T ret = std::move(data_[0]);
    for (int i = 0; i < size_ - 1; i++) {
      data_[i] = std::move(data_[i + 1]);
    }
    size_--;
    return ret;
  }

  /**
   * Removes the first occurrence of @p value.
   * If @p swap_end_only is true, fills the gap by moving the last element into
   * the removed slot (O(1) but does not preserve order). Otherwise shifts
   * subsequent elements left (O(n), preserves order).
   */
  bool remove(const T &value, bool swap_end_only = false)
  {
    return remove_intern<const T &>(value, swap_end_only);
  }

  template <typename TArg> bool remove_intern(TArg value, bool swap_end_only = false)
  {
    int i = index_of(value);
    if (i < 0) {
      fprintf(stderr, "Item not in list\n");
    }
    return remove_at(i, swap_end_only);
  }

  /** Removes the element at index @p i. See remove() for @p swap_end_only semantics. */
  bool remove_at(int i, bool swap_end_only = false)
  {
    /* Move-assignment releases the removed element's old value; only the
     * vacated last slot is destroyed. (Destroying data_[i] first and then
     * assigning into it was UB and double-freed owning element types.) */
    if (swap_end_only) {
      if (i != size_ - 1) {
        data_[i] = std::move(data_[size_ - 1]);
      }
    } else {
      while (i < size_ - 1) {
        data_[i] = std::move(data_[i + 1]);
        i++;
      }
    }

    /* Run end's destructor even though we moved its contents. */
    if constexpr (!is_simple<T>()) {
      data_[size_ - 1].~T();
    }

    size_--;
    return true;
  }

  int index_of(const T &value) const
  {
    for (int i = 0; i < size_; i++) {
      if (data_[i] == value) {
        return i;
      }
    }

    return -1;
  }

  /** Appends @p value only if it is not already present (linear search). Returns true if
   * appended. */
  bool append_once(T &&value)
  {
    if (index_of(value) == -1) {
      append(value);
      return true;
    }

    return false;
  }

  /** Appends @p value only if it is not already present (linear search). Returns true if
   * appended. */
  bool append_once(const T &value)
  {
    if (index_of(value) == -1) {
      append(value);
      return true;
    }

    return false;
  }

  /** Grows the vector by one element, placement-constructing it with @p args. Returns a
   * reference to the new element. */
  template <typename... Args> T &grow_one(Args... args)
  {
    T &result = append_intern();
    if constexpr (!is_simple<T>()) {
      new (static_cast<void *>(&result)) T(std::forward<Args>(args)...);
    }
    return result;
  }

  bool isEmpty() const
  {
    return size_ == 0;
  }

  /* append and prepend accept a reference to an element of this vector, as
   * std::vector does: v.append(v[0]) is safe even when it reallocates. */
  void append(const T &value)
  {
    if (size_ < capacity_) {
      new (static_cast<void *>(data_ + size_)) T(value);
      size_++;
    } else {
      grow_insert(size_, value);
    }
  }

  void append(T &&value)
  {
    if (size_ < capacity_) {
      new (static_cast<void *>(data_ + size_)) T(std::move(value));
      size_++;
    } else {
      grow_insert(size_, std::move(value));
    }
  }

  /** Inserts @p value at the front, shifting all existing elements right. O(n). */
  void prepend(const T &value)
  {
    prepend_intern(value);
  }

  /** Inserts @p value at the front, shifting all existing elements right. O(n). */
  void prepend(T &&value)
  {
    prepend_intern(std::move(value));
  }

  /** Pre-allocates memory for at least @p size elements without changing the current
   * size. */
  void ensure_capacity(size_t size)
  {
    ensure_size(size);
  }

  /** Like ensure_capacity, but allocates exactly @p size elements (ensure_capacity
   * rounds up by about 1.5x for amortized appends). For large buffers of known size. */
  void reserve_exact(size_t size)
  {
    if (size > capacity_) {
      grow_to(size);
    }
  }

  /**
   * Resizes the vector to @p newsize elements.
   * @tparam construct_destruct When true (default), runs constructors for new elements
   *         and destructors for removed elements.
   * @tparam shrink_only When true, skips constructing new elements on growth (useful for
   *         caller-managed initialization).
   */
  template <bool construct_destruct = true, bool shrink_only = false>
  void resize(size_t newsize)
  {
    size_t remain = 0;
    if (newsize > size_) {
      remain = newsize - size_;
    } else if (newsize < size_) {
      if constexpr (construct_destruct && !is_simple<T>()) {
        for (int i = newsize; i < size_; i++) {
          data_[i].~T();
        }
      }
    }

    ensure_size(newsize);
    size_ = newsize;

    /* Construct new elements. */
    if constexpr (construct_destruct && !shrink_only) {
      for (int i = 0; i < remain; i++) {
        if constexpr (!is_simple<T>()) {
          new (&data_[size_ - i - 1]) T;
        } else {
          data_[size_ - i - 1] = T();
        }
      }
    }
  }

  T &operator[](int idx)
  {
    return data_[idx];
  }

  const T &operator[](int idx) const
  {
    return data_[idx];
  }

  size_t size() const
  {
    return size_;
  }

  T &last()
  {
    return data_[size_ - 1];
  }

  T *data()
  {
    return data_;
  }
  const T *data() const
  {
    return data_;
  }

  /** Reverses the vector in-place. Returns a reference to *this. */
  Vector<T, static_size> &reverse()
  {
    int size = size_ >> 1;
    for (int i = 0; i < size; i++) {
      std::swap(data_[i], data_[size_ - i - 1]);
    }
    return *this;
  }

  /** Useful with strings, e.g. ["a", "b", "c"].join(", ") -> "a, b, c" */
  T join(T middle)
  {
    T sum = {};
    for (int i = 0; i < this->size(); i++) {
      if (i > 0) {
        sum += middle;
      }
      sum += data_[i];
    }
    return sum;
  }

  Vector slice(int start)
  {
    return slice(start, size());
  }

  /** End is relative when negative, e.g. slice(0, -1) will copy everything except the
   * last item. */
  Vector slice(int start, int end)
  {
    if (end < 0) {
      end += int(size_);
    }
    end = (std::min)((std::max)(end, 0), int(size_));

    Vector result;
    for (int i = start; i < end; i++) {
      result.append(data_[i]);
    }
    return result;
  }

  /* concat accepts this vector, or a span of its own elements. */
  Vector &concat(const Vector &other)
  {
    return concat_intern<false>(other.data_, other.size_);
  }
  Vector &concat(Vector &&other)
  {
    return concat_intern<true>(other.data_, other.size_);
  }
  Vector &concat(std::span<T> other)
  {
    return concat_intern<false>(other.data(), other.size());
  }
  Vector &concat(std::span<const T> other)
  {
    return concat_intern<false>(other.data(), other.size());
  }
  Vector &concat(std::span<T> &&other)
  {
    return concat_intern<true>(other.data(), other.size());
  }

  Vector filter(const std::function<bool(const T &)> &func)
  {
    Vector result;
    for (int i = 0; i < size(); i++) {
      if (func(data_[i])) {
        result.append(data_[i]);
      }
    }
    return result;
  }

  bool using_heap() const
  {
    return static_cast<const void *>(data_) != static_cast<const void *>(static_storage_);
  }

private:
  LSTL_FLATTEN void deconstruct_all()
  {
    if constexpr (!is_simple<T>()) {
      for (int i = 0; i < size_; i++) {
        data_[i].~T();
      }
    }
  }

  /** True when @p p points at one of the live elements. */
  bool points_into(const T *p) const
  {
    return uintptr_t(p) - uintptr_t(data_) < size_ * sizeof(T);
  }

  template <typename Arg> void prepend_intern(Arg &&value)
  {
    if (size_ >= capacity_) {
      grow_insert(0, std::forward<Arg>(value));
      return;
    }
    if (size_ == 0) {
      new (static_cast<void *>(data_)) T(std::forward<Arg>(value));
      size_ = 1;
      return;
    }

    /* The shift moves an aliased element up one slot; follow it there. */
    std::remove_reference_t<Arg> *src = std::addressof(value);
    if (points_into(src)) {
      src++;
    }

    if constexpr (is_simple<T>()) {
      memmove(
          static_cast<void *>(data_ + 1), static_cast<void *>(data_), sizeof(T) * size_);
      data_[0] = std::forward<Arg>(*src);
    } else {
      new (static_cast<void *>(data_ + size_)) T(std::move(data_[size_ - 1]));
      for (size_t i = size_ - 1; i > 0; i--) {
        data_[i] = std::move(data_[i - 1]);
      }
      data_[0].~T();
      new (static_cast<void *>(data_)) T(std::forward<Arg>(*src));
    }

    size_++;
  }

  /** Grows the buffer and constructs @p value at @p index, shifting [index, size_)
   * up one slot. The new element is constructed before the old buffer is released,
   * so @p value may refer to an element of this vector. */
  template <typename Arg> void grow_insert(size_t index, Arg &&value)
  {
    const size_t new_capacity = grown_capacity(size_ + 1);
    T *old = data_;
    T *newdata = static_cast<T *>(
        static_cast<void *>(alloc::alloc("Vector data", new_capacity * sizeof(T))));

    new (static_cast<void *>(newdata + index)) T(std::forward<Arg>(value));
    relocate(old, newdata, index);
    relocate(old + index, newdata + index + 1, size_ - index);
    release_data(old, size_);

    data_ = newdata;
    capacity_ = new_capacity;
    size_++;
  }

  template <bool move, typename U> Vector &concat_intern(U *src, size_t n)
  {
    /* Reserving reallocates, so rebase a span of our own elements first. */
    if (n && points_into(src)) {
      const size_t offset = size_t(src - data_);
      ensure_size(size_ + n);
      src = data_ + offset;
    } else {
      ensure_size(size_ + n);
    }

    for (size_t i = 0; i < n; i++) {
      if constexpr (move) {
        append(std::move(src[i]));
      } else {
        append(src[i]);
      }
    }
    return *this;
  }

  T &append_intern()
  {
    ensure_size(size_ + 1);
    size_++;
    return data_[size_ - 1];
  }

  void ensure_size(size_t newsize)
  {
    if (newsize <= capacity_) {
      return;
    }

    grow_to(grown_capacity(newsize));
  }

  static size_t grown_capacity(size_t newsize)
  {
    size_t new_capacity = (newsize + 1) << 1;
    new_capacity -= newsize >> 1;
    return new_capacity;
  }

  void grow_to(size_t new_capacity)
  {
    capacity_ = new_capacity;
    T *old = data_;

    data_ = static_cast<T *>(
        static_cast<void *>(alloc::alloc("Vector data", new_capacity * sizeof(T))));
    relocate(old, data_, size_);
    release_data(old, size_);
  }

  /** Move-constructs @p n elements from @p src into raw storage at @p dst. The
   * sources stay alive; release_data destroys them. */
  static void relocate(T *src, T *dst, size_t n)
  {
    if constexpr (is_simple<T>()) {
      if (n) {
        memcpy(static_cast<void *>(dst), static_cast<void *>(src), sizeof(T) * n);
      }
    } else {
      for (size_t i = 0; i < n; i++) {
        new (static_cast<void *>(dst + i)) T(std::move(src[i]));
      }
    }
  }

  void release_data(T *old, int size)
  {
    if constexpr (!is_simple<T>()) {
      /* Run destructors. */
      for (int i = 0; i < size; i++) {
        old[i].~T();
      }
    }

    if (old && old != static_storage()) {
      alloc::release(static_cast<void *>(old));
    }
  }

  LSTL_FLATTEN T *static_storage()
  {
    return reinterpret_cast<T *>(static_storage_);
  }

  T *data_ = nullptr;
  size_t size_ = 0;
  size_t capacity_ = 0;
#ifdef WASM
  // pad to eight bytes
  // since pointer size is 4 on WASM.
  int _pad;
#endif
  uint8_t static_storage_[static_size * sizeof(T)];
};

/**
 * A Vector of pointers whose elements may be null. Same type as
 * `Vector<T, static_size, true>`; the flag only changes how the element type
 * is described to bindings, which otherwise assume vector pointers are set.
 */
template <typename T, int static_size = VectorDefaultStaticSize>
using NullablePtrVector = Vector<T, static_size, true>;

} // namespace litestl::util