#pragma once

/** \file
 * Over io/record.h: a generic tree of a record's values, read by the record's
 * type alone and written back, and the matching of a file's fields to a
 * program's. documentation/serialization.md shows them in use.
 *
 * ## The tree
 *
 * A Value is one element of a record: a field's value, an array's item, or
 * (at the top) the record itself as a Struct. readValue() reads a whole
 * record into one, and writeValue() writes one back. The round trip is exact
 * for every field kind: absent fields and items, Enum values with no item,
 * Flags' unnamed bits, NaN payloads, and values of a type this version doesn't
 * know, which a Value keeps as the element's bytes and Ref count (`kind` is
 * Unknown) and writes back with RecordWriter::raw.
 *
 * **Refs.** A Ref value holds an ordinal: as read, the row of the client's
 * table (0 for the record's first Ref). A kept value holds its first Ref's
 * ordinal and its count. When a tree is written, writeValue() calls
 * `onRef(first, count)` for each Ref (count 1) and each kept value with Refs,
 * in the order the record will hold them (depth first, as written). A client
 * that edited the tree builds the record's new table from those calls: for
 * each, append the rows its old ordinals first .. first + count - 1 name.
 *
 * So an ordinal is the client's own handle, and writeValue() passes it through
 * unread. A Ref the client adds needs a handle that names no old row: use one
 * at or above kNewRefHandle (2^32). A record holds at most kMaxRecordRefs
 * (2^32 - 1) Refs, so no old row is that high. onRef() is called as each
 * element is written, before the record is finished: when writeValue() fails,
 * the table built so far is partial and must be thrown away.
 *
 * **Hostile input.** readValue() charges every allocation to the client's
 * callback before making it, allocates with alloc::tryAlloc, and recurses only
 * as deep as the type nests (kMaxTypeDepth). It never aborts. What it charges
 * is the payload: a list of n Values as n * sizeof(Value), a String, Bytes or
 * kept element as its length. The allocator's header and malloc's own
 * overhead (some tens of bytes per allocation) aren't charged, so for many
 * small allocations the memory used can approach twice the budget. The most a
 * byte of input can be charged is about 650 bytes on a 64-bit build: an array
 * whose items are Structs of 8 fields, every field absent, takes one byte per
 * item and is charged 9 * sizeof(Value) for it.
 *
 * ## Matching fields
 *
 * matchFields() answers, for each field of a file's Struct, which field of the
 * program's Struct takes it. A field is taken by name: by the program field of
 * the same name, or else by the program field that lists the name among its
 * former names (an alias). Types aren't compared to decide it: the answer also
 * says whether the two field types are the same (equal bytes, so the value's
 * bytes can be copied as they are), and the client coerces otherwise.
 */

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <string_view>
#include <utility>

#include "../util/alloc.h"
#include "../util/function.h"
#include "../util/span.h"
#include "record.h"

namespace litestl::io {

/** A list for the tree: grows only through alloc::tryAlloc, and says so when
 * memory runs out instead of aborting. Move-only. */
/** A Ref's handle that names no row of a record's table as read: a client
 * that adds Refs to a tree gives them handles from here up. */
inline constexpr uint64_t kNewRefHandle = uint64_t(1) << 32;

template <typename T> class ValueList {
public:
  ValueList() = default;
  ValueList(const ValueList &) = delete;
  ValueList &operator=(const ValueList &) = delete;
  ValueList(ValueList &&b) noexcept : data_(b.data_), size_(b.size_), cap_(b.cap_)
  {
    b.data_ = nullptr;
    b.size_ = b.cap_ = 0;
  }
  /** Safe when `b` lives inside this list (`v = std::move(v.items[0])`):
   * b's buffer is taken before this list's elements are destroyed. */
  ValueList &operator=(ValueList &&b) noexcept
  {
    if (this != &b) {
      T *d = b.data_;
      const size_t size = b.size_, cap = b.cap_;
      b.data_ = nullptr;
      b.size_ = b.cap_ = 0;
      clear();
      data_ = d;
      size_ = size;
      cap_ = cap;
    }
    return *this;
  }
  ~ValueList()
  {
    clear();
  }

  size_t size() const
  {
    return size_;
  }
  bool empty() const
  {
    return size_ == 0;
  }
  T *data()
  {
    return data_;
  }
  const T *data() const
  {
    return data_;
  }
  T &operator[](size_t i)
  {
    return data_[i];
  }
  const T &operator[](size_t i) const
  {
    return data_[i];
  }
  T *begin()
  {
    return data_;
  }
  T *end()
  {
    return data_ + size_;
  }
  const T *begin() const
  {
    return data_;
  }
  const T *end() const
  {
    return data_ + size_;
  }

  /** n elements, the first ones kept and the new ones default. False, and
   * unchanged, when memory runs out. */
  bool resize(size_t n)
  {
    if (n > cap_ && !grow(n)) {
      return false;
    }
    for (size_t i = size_; i < n; i++) {
      new (static_cast<void *>(data_ + i)) T();
    }
    for (size_t i = n; i < size_; i++) {
      data_[i].~T();
    }
    size_ = n;
    return true;
  }
  bool append(T &&v)
  {
    if (size_ == cap_ && !grow(cap_ < 4 ? 4 : cap_ + cap_ / 2)) {
      return false;
    }
    new (static_cast<void *>(data_ + size_)) T(std::move(v));
    size_++;
    return true;
  }
  void clear()
  {
    for (size_t i = 0; i < size_; i++) {
      data_[i].~T();
    }
    if (data_) {
      alloc::release(data_);
    }
    data_ = nullptr;
    size_ = cap_ = 0;
  }

private:
  bool grow(size_t cap)
  {
    if (cap > ~size_t(0) / sizeof(T)) {
      return false;
    }
    T *d = static_cast<T *>(alloc::tryAlloc("io::ValueList", cap * sizeof(T)));
    if (!d) {
      return false;
    }
    for (size_t i = 0; i < size_; i++) {
      new (static_cast<void *>(d + i)) T(std::move(data_[i]));
      data_[i].~T();
    }
    if (data_) {
      alloc::release(data_);
    }
    data_ = d;
    cap_ = cap;
    return true;
  }

  T *data_ = nullptr;
  size_t size_ = 0, cap_ = 0;
};

/** One element of a record, or a whole record as a Struct. Move-only; clone()
 * copies. What each member holds, by kind:
 *
 * | kind | bits | extra | named | bytes | items |
 * |---|---|---|---|---|---|
 * | Bool | 0 or 1 | | | | |
 * | I8 .. I64 | the value, sign-extended | | | | |
 * | U8 .. U64 | the value | | | | |
 * | F32, F64 | the IEEE bits | | | | |
 * | String, Bytes | | | | the bytes | |
 * | Ref | the ordinal | | | | |
 * | Enum | the item's index | the value with no item (int64 bits) | an item | | |
 * | Flags | the mask over the items | the unnamed bits | | | |
 * | Array | | | | | the items, absent ones not `present` |
 * | Struct | | | | | one per field, absent ones not `present` |
 * | Unknown (kept) | first Ref's ordinal | Ref count | | the element's bytes | |
 *
 * A kept value may stand for an element of any type, known or not: it is
 * written back with raw(), which checks it against the type.
 *
 * The members are public, but writeElement() refuses a value a read couldn't
 * have made: `bits` out of range for Bool, an integer kind or F32, an Enum
 * item or Flags bit past the type's items, a fixed array of another count. So
 * a tree that writeValue() accepts reads back equal. */
class Value {
public:
  FieldKind kind = FieldKind::Unknown;
  bool present = false;
  bool named = false;
  uint64_t bits = 0;
  uint64_t extra = 0;
  ValueList<uint8_t> bytes;
  ValueList<Value> items;

  Value() = default;
  Value(Value &&) noexcept = default;
  Value &operator=(Value &&) noexcept = default;

  /* Setters for scalars: each makes the value present and of that kind. */
  void setBool(bool v);
  /** kind is I8 .. I64 and v fits it (I8 holds -128 to 127, and so on); else
   * false, and the value absent. */
  [[nodiscard]] bool setInt(FieldKind kind, int64_t v);
  /** kind is U8 .. U64 and v fits it; else false, and the value absent. */
  [[nodiscard]] bool setUInt(FieldKind kind, uint64_t v);
  void setF32(float v);
  void setF64(double v);
  void setRef(uint64_t ordinal);
  void setEnumItem(uint32_t item);
  void setEnumValue(int64_t value);
  void setFlags(uint64_t mask, uint64_t unnamed);
  /* Setters that allocate: false, and the value absent, when memory runs out. */
  bool setString(std::string_view v);
  bool setBytes(util::span<const uint8_t> v);
  /** An Array of count items, all absent. */
  bool setArray(size_t count);
  /** A Struct of fieldCount fields, all absent. */
  bool setStruct(size_t fieldCount);
  /** An element kept as its bytes, as RecordReader::skip answered them. */
  bool setKept(util::span<const uint8_t> element, uint64_t refs, uint64_t firstRef);
  void setAbsent();

  int64_t asInt() const
  {
    return int64_t(bits);
  }
  float asF32() const
  {
    const uint32_t b = uint32_t(bits);
    float f;
    memcpy(&f, &b, 4);
    return f;
  }
  double asF64() const
  {
    double d;
    memcpy(&d, &bits, 8);
    return d;
  }
  std::string_view str() const
  {
    return std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  }

  /** A deep copy; false when memory runs out (out is then absent). `out`
   * may be this value or one inside it. */
  bool clone(Value &out) const;
  /** Deep equality of every member that the kind uses. */
  bool operator==(const Value &b) const;
  bool operator!=(const Value &b) const
  {
    return !(*this == b);
  }
};

/** Called with the ordinals of Refs in the order the record holds them:
 * `count` of them, from `first`. */
using RefFn = util::function<void(uint64_t first, uint64_t count)>;

/** Reads a whole record of `type` into `out` (a Struct). On failure returns
 * false, sets *err and leaves `out` unchanged. */
bool readValue(const RecordType &type,
               util::span<const uint8_t> record,
               Value &out,
               ChargeFn charge = {},
               const char **err = nullptr);

/** Reads the element under the reader's cursor (after next()) into `out`,
 * charging through the reader. False when the reader fails. */
bool readElement(RecordReader &r, Value &out);

/** Writes `record` (a Struct of the type's fields) as a record of `type`.
 * onRef is called as the Refs are written; on failure the calls so far
 * describe a record that was never finished. */
bool writeValue(const RecordType &type,
                const Value &record,
                RecordSink &sink,
                const RefFn &onRef = {},
                const char **err = nullptr);

/** Writes `v` as the writer's next element, whose type is `t`. False when the
 * writer fails (its error says why). */
bool writeElement(RecordWriter &w, FieldType t, const Value &v, const RefFn &onRef = {});

/** A program field's former names. */
struct FieldAlias {
  std::string_view field;
  util::span<const std::string_view> formerly;
};

/** Which program field takes a file field. */
struct FieldMatch {
  /** The program field's index, or -1: no field takes it. */
  int field = -1;
  /** Taken by a former name, not its own. */
  bool byAlias = false;
  /** The two field types have equal bytes: the value can be copied as is. */
  bool sameType = false;
  /** The two fields' meta are equal too. */
  bool sameMeta = false;
};

/** For each field of the `file` Struct (or a type's root()), which field of
 * the `program` Struct takes it, into out[i]. The rules, in order:
 *
 * 1. The program field with the file field's name. When the program holds
 *    the name more than once, the last of them.
 * 2. Else, the program field whose alias lists the name. Aliases are tried
 *    in the order given; an alias whose `field` the program lacks is ignored.
 *    A name that is some program field's own name never goes by an alias.
 * 3. Else none.
 *
 * The answer depends only on the name, so file fields that share a name get
 * the same answer. Two file fields of different names can get one answer
 * too: a file with `rough` and `roughness`, where `roughness` lists `rough`
 * as a former name. The client decides between them (say, by preferring a
 * match that isn't byAlias). Nested Structs aren't matched: call matchFields
 * on the two fields' types, with the aliases that level has (none, as coredcc
 * uses it).
 *
 * The program's names and former names are indexed once, so the cost is
 * linear in the file's fields (times log of the program's). False when out's
 * size isn't the file's field count, either isn't a Struct, or memory for the
 * index runs out. */
bool matchFields(FieldType file,
                 FieldType program,
                 util::span<const FieldAlias> aliases,
                 util::span<FieldMatch> out);
inline bool matchFields(const RecordType &file,
                        const RecordType &program,
                        util::span<const FieldAlias> aliases,
                        util::span<FieldMatch> out)
{
  return matchFields(file.root(), program.root(), aliases, out);
}

/** Two field types are the same type when their bytes are equal. For whole
 * types, RecordType's == compares bytes too, and answers at once for two
 * copies of one type. */
bool sameType(FieldType a, FieldType b);

} // namespace litestl::io
