#pragma once

/** \file
 * Record types and records: a self-describing serializer for clients that
 * keep a type beside their data (a schema) and must read data written by
 * other versions of themselves, or by programs that don't know the type.
 *
 * A **record type** is a name and an ordered list of fields. A field is a
 * name, a field type and `meta`: bytes of the client's that litestl keeps and
 * never reads. A type is self-contained: a `Struct` field holds its fields
 * inline and names no other type, so a type's bytes can be copied between
 * files unchanged. Two types are the same type when their bytes are equal.
 * A type may hold a field name more than once.
 *
 * A **record** is one value of a type: a presence bit per field, then the
 * present fields in order. It holds no names, tags or lengths of its own.
 * A `Ref` field takes no bytes: the n-th `Ref` of a record (counted in the
 * order the fields are written, depth first) is the n-th row of a table that
 * the client keeps beside the record.
 *
 * ## Encodings
 *
 * - `varint`: unsigned LEB128, at most 10 bytes, and minimal: a value takes
 *   as few bytes as it can (a last byte of 0 after the first is refused, and
 *   so is a tenth byte above 1). Every byte form here is canonical (but for
 *   Flags' unnamed bits, below): one value has one byte form.
 * - `zigzag`: a signed value v as the varint `(v << 1) ^ (v >> 63)`.
 * - `str`: a varint length, then that many bytes.
 * - `bits(n)`: `ceil(n / 8)` bytes; bit i is bit `i % 8` of byte `i / 8`.
 *   The bits past n in the last byte are 0.
 *
 * ## A type's bytes
 *
 *     type      := u8 format (= kRecordTypeFormat), str name, fields
 *     fields    := varint count, field * count
 *     field     := str name, str meta, ftype
 *     ftype     := u8 tag, then by tag:
 *       Bool .. F64, String, Bytes, Ref:  nothing
 *       Array:    u8 mode, [varint count if mode & kArrayFixed], ftype item
 *       Struct:   fields
 *       Enum:     varint n, str item * n
 *       Flags:    varint n (at most kMaxFlagsItems), str item * n
 *       any tag above kLastBaseTag (a type added after this version):
 *                 varint length, then that many bytes
 *
 * Tags kFirstClientTag (0xF0) to kLastClientTag (0xFF) are the clients': litestl never
 * defines one, and reads one as a type added after this version.
 *
 * The tags are FieldKind's values. Tag 0 is refused. `mode` holds
 * kArrayFixed and kArrayAbsent and nothing else. Names (the type's, a
 * field's, an item's) are 1 to kMaxNameBytes bytes; they aren't checked for
 * UTF-8, nor for repeats. A meta is at most kMaxMetaBytes.
 *
 * A type is refused when it nests deeper than kMaxTypeDepth (the top-level
 * fields are at depth 1; a Struct's fields and an Array's item one deeper),
 * when bytes follow it, or when an array's item could take no bytes: a
 * `Ref`, a `Struct` without fields, or an `Array` of fixed count 0. Every
 * other item takes at least one byte (an absent item one bit), so no count in
 * a record exceeds the bytes that remain after it (eight times them when the
 * items can be absent).
 *
 * ## A record's bytes
 *
 *     record    := struct of the type's fields
 *     struct    := bits(field count) presence, then each present field's value
 *     value by the field's type:
 *       Bool:       u8, 0 or 1
 *       I8 .. U64:  1, 2, 4 or 8 bytes, little-endian two's complement
 *       F32, F64:   the IEEE bits, little-endian (NaN payloads are kept)
 *       String, Bytes: str
 *       Array:      [varint count, unless fixed], [bits(count) presence if
 *                   the items can be absent], then each present item's value
 *       Struct:     struct of its fields
 *       Ref:        nothing
 *       Enum:       varint k: 0 then zigzag v, a value with no item;
 *                   or k = item index + 1
 *       Flags:      varint mask, then varint unnamed. `mask` is over the
 *                   type's items by index: bit i is item i, and no bit at or
 *                   above the item count is set. `unnamed` is bits of the
 *                   client's own value that correspond to no item, in the
 *                   client's bit space, which litestl can't relate to item
 *                   indices: it isn't checked against the items, and keeping
 *                   it canonical (say, never repeating a bit an item names)
 *                   is the client's duty.
 *       a type added after this version:
 *                   varint length, varint Ref count, then that many bytes
 *
 * So a reader of this version skips, keeps and writes back a value of a
 * type it doesn't know, with its Refs. Array counts are at most
 * kMaxArrayCount, and a record holds at most kMaxRecordRefs Refs.
 *
 * ## Hostile input
 *
 * Nothing here aborts, asserts or throws on input. A failed read keeps its
 * first message, and every later call on the reader is a no-op that answers
 * zero. No count is trusted beyond the bytes that remain. RecordType::read
 * charges what it is about to allocate to the client's callback, then
 * allocates with alloc::tryAlloc. RecordReader allocates nothing; its
 * charge() lets a client charge its own allocations to the same callback.
 *
 * The sources are io/record/type.cc (types, TypeBuilder) and
 * io/record/read_write.cc (RecordWriter, RecordReader).
 */

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>

#include "../util/function.h"
#include "../util/span.h"
#include "../util/vector.h"

namespace litestl::io {

/** A field type's tag in a type's bytes. Unknown is never written: a type
 * whose tag is above kLastBaseTag reads as Unknown. */
enum class FieldKind : uint8_t {
  Unknown = 0,
  Bool = 1,
  I8,
  I16,
  I32,
  I64,
  U8,
  U16,
  U32,
  U64,
  F32,
  F64,
  String,
  Bytes,
  Array,
  Struct,
  Ref,
  Enum,
  Flags,
};

/** The byte form of types, which RecordType::read accepts. */
inline constexpr uint8_t kRecordTypeFormat = 1;
/** The last tag of this version. Every later tag carries its lengths. */
inline constexpr uint8_t kLastBaseTag = uint8_t(FieldKind::Flags);
/**
 * Tags reserved for clients, kFirstClientTag to kLastClientTag. litestl never gives a
 * field type one of them, in this version or a later one. A client writes a type of its
 * own under one with TypeBuilder::unknown, and every litestl reader, of any version, reads
 * it as it reads a later type: FieldKind::Unknown, whose value it skips by its length and
 * keeps with its bytes and Ref count (RecordReader::skip, RecordWriter::raw). What the
 * body and the value hold is the client's.
 */
inline constexpr uint8_t kFirstClientTag = 0xf0;
inline constexpr uint8_t kLastClientTag = 0xff;
/** Array mode bits. */
inline constexpr uint8_t kArrayFixed = 1;
inline constexpr uint8_t kArrayAbsent = 2;

inline constexpr int kMaxTypeDepth = 32;
inline constexpr uint32_t kMaxNameBytes = 1024;
inline constexpr uint32_t kMaxMetaBytes = 64 * 1024;
inline constexpr uint32_t kMaxFlagsItems = 64;
/** A type's bytes, as read. Offsets into them fit in 32 bits. */
inline constexpr size_t kMaxTypeBytes = size_t(1) << 28;
/** An array's count, fixed or in a record. */
inline constexpr uint64_t kMaxArrayCount = (uint64_t(1) << 31) - 1;
inline constexpr uint64_t kMaxRecordRefs = 0xffffffffull;

/** Asked before an allocation of this many bytes; false fails the read.
 * An empty function accepts everything. */
using ChargeFn = util::function<bool(uint64_t bytes)>;

class RecordType;

namespace detail {
struct TypeNode {
  uint32_t begin, end;   /* this ftype's bytes, from its tag */
  uint32_t first, count; /* Struct: fields; Enum, Flags: items; Array: item node in first */
  uint32_t fixedCount;   /* Array */
  uint32_t bodyBegin;    /* Unknown: body begin; its length is end - bodyBegin */
  uint8_t tag;
  uint8_t mode; /* Array */
};
struct FieldEntry {
  uint32_t nameBegin, nameLen, metaBegin, metaLen;
  uint32_t node;
};
struct ItemEntry {
  uint32_t begin, len;
};
struct TypeParser;
/** A type's one allocation: this header, its tables and its bytes. Shared by
 * every RecordType copy and every view; freed with the last RecordType. */
struct TypeBlock {
  std::atomic<uint32_t> refs{1};
  uint32_t nameBegin_ = 0, nameLen_ = 0;
  size_t size_ = 0;
  const TypeNode *nodes_ = nullptr;
  const FieldEntry *fields_ = nullptr;
  const ItemEntry *items_ = nullptr;
  const uint8_t *bytes_ = nullptr;
};
/** Walks values of a type over a byte range, checking each; shared by the
 * reader and RecordWriter::raw. */
struct Scanner {
  const TypeBlock *type = nullptr;
  const uint8_t *p = nullptr, *end = nullptr;
  const char *err = nullptr;
  uint64_t refs = 0;

  bool fail(const char *msg);
  bool take(size_t n, const uint8_t *&out);
  bool varint(uint64_t &v);
  /** Checks an array's count against the limit and the bytes left. */
  bool count(uint64_t c, bool absent);
  bool presence(uint64_t n, const uint8_t *&bits);
  bool addRefs(uint64_t n);
  bool value(uint32_t node);
  bool fields(uint32_t node);
  const TypeNode &node(uint32_t i) const;
};
} // namespace detail

class Field;

/** A field type inside a RecordType. A view points at the type's shared
 * block, not at a RecordType object: moving, copying or growing a container
 * of RecordTypes leaves it valid. It is invalid once every RecordType that
 * shares the block (and every reader or writer of it) is destroyed or
 * reassigned. */
class FieldType {
public:
  FieldType() = default;

  bool valid() const
  {
    return type_ != nullptr;
  }
  /** Unknown for a type added after this version. */
  FieldKind kind() const;
  /** The tag as written, also for an Unknown type. */
  uint8_t tag() const;
  /** True for every kind but Unknown. */
  bool known() const
  {
    return kind() != FieldKind::Unknown;
  }

  /** Array: whether its count is part of the type. */
  bool fixedCount() const;
  /** Array: the fixed count, or 0 when the count is in the record. */
  uint32_t count() const;
  /** Array: whether an item can be absent. */
  bool itemsCanBeAbsent() const;
  /** Array: the item's type. */
  FieldType item() const;

  /** Struct: its fields. */
  int fieldCount() const;
  Field field(int i) const;

  /** Enum, Flags: their items' names. */
  int itemCount() const;
  std::string_view itemName(int i) const;

  /** Unknown: what follows its tag and length in the type's bytes. */
  util::span<const uint8_t> body() const;

  /** Its whole byte form (from the tag), as TypeBuilder::type takes it.
   * For RecordType::root(), the whole type's bytes. */
  util::span<const uint8_t> bytes() const;

private:
  friend class RecordType;
  friend class Field;
  friend class RecordReader;
  friend class RecordWriter;
  friend class TypeBuilder;
  FieldType(const detail::TypeBlock *type, uint32_t node) : type_(type), node_(node) {}
  const detail::TypeNode &node() const;

  const detail::TypeBlock *type_ = nullptr;
  uint32_t node_ = 0;
};

/** A field of a RecordType or of a Struct inside it. Valid as FieldType is. */
class Field {
public:
  Field() = default;

  bool valid() const
  {
    return type_ != nullptr;
  }
  std::string_view name() const;
  util::span<const uint8_t> meta() const;
  FieldType type() const;

private:
  friend class RecordType;
  friend class FieldType;
  friend class RecordReader;
  Field(const detail::TypeBlock *type, uint32_t index) : type_(type), index_(index) {}

  const detail::TypeBlock *type_ = nullptr;
  uint32_t index_ = 0;
};

/** A validated record type: its bytes and an index over them, in one
 * immutable block that copies share (a copy allocates nothing). Build one
 * with TypeBuilder, or read one with read(). */
class RecordType {
public:
  RecordType() = default;
  RecordType(const RecordType &b) noexcept;
  RecordType(RecordType &&b) noexcept;
  RecordType &operator=(const RecordType &b) noexcept;
  RecordType &operator=(RecordType &&b) noexcept;
  ~RecordType();

  /** Reads and validates a type from exactly these bytes. Charges the
   * allocation to `charge` first (when given). On failure returns false,
   * sets *err (when err isn't null) and leaves `out` unchanged. */
  static bool read(util::span<const uint8_t> bytes,
                   RecordType &out,
                   const ChargeFn *charge = nullptr,
                   const char **err = nullptr);

  /** False for a default-constructed type. */
  bool valid() const
  {
    return block_ != nullptr;
  }
  std::string_view name() const;
  int fieldCount() const;
  Field field(int i) const;
  /** The top level, as a Struct. */
  FieldType root() const
  {
    return valid() ? FieldType(block_, 0) : FieldType();
  }
  util::span<const uint8_t> bytes() const;
  /** Types are equal when their bytes are. Two copies of one type answer
   * at once, without comparing bytes. */
  bool operator==(const RecordType &b) const;

private:
  friend class FieldType;
  friend class Field;
  friend class RecordReader;
  friend class RecordWriter;
  friend struct detail::Scanner;
  void release();

  detail::TypeBlock *block_ = nullptr;
};

/** Builds a type's bytes, then reads them back with full validation.
 *
 *     TypeBuilder b("Material");
 *     b.field("roughness").scalar(FieldKind::F64);
 *     b.field("color").fixedArray(3).scalar(FieldKind::F64);
 *     b.field("target").beginStruct();
 *     b.field("block").ref();
 *     b.endStruct();
 *     RecordType t;
 *     bool ok = b.finish(t, &err);
 *
 * Each field() takes exactly one field type; array() and fixedArray() take
 * one more for their item. A misuse fails finish(). */
class TypeBuilder {
public:
  explicit TypeBuilder(std::string_view name);

  TypeBuilder &field(std::string_view name, util::span<const uint8_t> meta = {});

  /** Bool, the integers, F32, F64, String, Bytes and Ref. */
  TypeBuilder &scalar(FieldKind kind);
  TypeBuilder &ref()
  {
    return scalar(FieldKind::Ref);
  }
  TypeBuilder &array(bool itemsCanBeAbsent = false);
  TypeBuilder &fixedArray(uint64_t count, bool itemsCanBeAbsent = false);
  TypeBuilder &beginStruct();
  TypeBuilder &endStruct();
  TypeBuilder &enumOf(util::span<const std::string_view> items);
  TypeBuilder &enumOf(std::initializer_list<std::string_view> items)
  {
    return enumOf(util::span<const std::string_view>(items.begin(), items.size()));
  }
  TypeBuilder &flagsOf(util::span<const std::string_view> items);
  TypeBuilder &flagsOf(std::initializer_list<std::string_view> items)
  {
    return flagsOf(util::span<const std::string_view>(items.begin(), items.size()));
  }
  /** A type this version doesn't know: a tag above kLastBaseTag and its body. */
  TypeBuilder &unknown(uint8_t tag, util::span<const uint8_t> body);
  /** A field type from another RecordType, copied as its bytes. */
  TypeBuilder &type(FieldType t);

  bool finish(RecordType &out, const char **err = nullptr);

private:
  struct Level {
    util::Vector<uint8_t, 64> bytes;
    uint64_t fields = 0;
  };
  bool takeSlot();
  void items(FieldKind kind, util::span<const std::string_view> items);

  util::Vector<uint8_t, 64> head_;
  util::Vector<Level, 4> levels_;
  int pending_ = 0; /* field types the current level still needs */
  const char *err_ = nullptr;
};

/** Where a RecordWriter's bytes go. A refusal fails the writer. */
class RecordSink {
public:
  virtual bool write(const uint8_t *data, size_t size) = 0;

protected:
  ~RecordSink() = default;
};

/** A sink that appends to a Vector, and refuses past a size. */
class VectorSink final : public RecordSink {
public:
  explicit VectorSink(util::Vector<uint8_t, 64> &out, size_t limit = ~size_t(0)) : out_(out), limit_(limit) {}
  bool write(const uint8_t *data, size_t size) override;

private:
  util::Vector<uint8_t, 64> &out_;
  size_t limit_;
};

struct EnumValue {
  /** True for an item; false for a value with no item. */
  bool named = false;
  uint32_t item = 0;
  int64_t value = 0;
};

struct FlagsValue {
  uint64_t mask = 0;    /* bit i: item i */
  uint64_t unnamed = 0; /* the value's bits that have no item */
};

/** One element as it is in the record's bytes, and the Refs it holds: rows
 * firstRef to firstRef + refs - 1 of the client's table. */
struct Skipped {
  util::span<const uint8_t> bytes;
  uint64_t refs = 0;
  uint64_t firstRef = 0;
};

/** Writes one record of a type, field by field, into a sink.
 *
 * The present fields are given up front (presence comes first in the
 * bytes); then each present field is written in order, with the call of its
 * kind. beginStruct and beginArray enter a Struct or an Array, whose present
 * elements are written the same way, then endStruct or endArray. raw()
 * writes any element from bytes a RecordReader::skip answered. Writing the
 * wrong kind, too many or too few elements fails the writer. */
class RecordWriter {
public:
  /** `present` has one entry per top-level field. */
  RecordWriter(const RecordType &type, RecordSink &sink, util::span<const bool> present);

  void writeBool(bool v);
  void writeI8(int8_t v);
  void writeI16(int16_t v);
  void writeI32(int32_t v);
  void writeI64(int64_t v);
  void writeU8(uint8_t v);
  void writeU16(uint16_t v);
  void writeU32(uint32_t v);
  void writeU64(uint64_t v);
  void writeF32(float v);
  void writeF64(double v);
  void writeString(std::string_view v);
  void writeBytes(util::span<const uint8_t> v);
  void writeRef();
  void writeEnumItem(uint32_t item);
  /** An Enum value that has no item. */
  void writeEnumValue(int64_t value);
  void writeFlags(uint64_t mask, uint64_t unnamed);
  /** `present` is empty unless the items can be absent; then one per item.
   * For a fixed array, count is its fixed count. */
  void beginArray(uint64_t count, util::span<const bool> present = {});
  void endArray();
  void beginStruct(util::span<const bool> present);
  void endStruct();
  /** An element of any type, known or not, as skip() answered it. The bytes
   * are checked against the element's type and the Ref count. */
  void raw(util::span<const uint8_t> bytes, uint64_t refs);

  /** Checks that every level was closed and every present field written. */
  bool finish();
  /** Fails the writer with a client's message (null gives a default one);
   * the first message stays. */
  void fail(const char *msg)
  {
    failWith(msg ? msg : "record: failed by the client");
  }
  bool failed() const
  {
    return err_ != nullptr;
  }
  const char *error() const
  {
    return err_;
  }
  /** The Refs written so far. */
  uint64_t refCount() const
  {
    return refs_;
  }

private:
  struct Frame {
    uint32_t node; /* the Struct or Array */
    bool isArray;
    bool absent; /* the elements have presence bits */
    uint64_t count;
    uint64_t next;      /* the next element to write */
    uint32_t bitsBegin; /* into bits_ */
  };
  bool failWith(const char *msg);
  bool put(const void *data, size_t size);
  bool putVarint(uint64_t v);
  /** The next present element's node, after checking its kind (any, when
   * `any`); null and failed otherwise. */
  const detail::TypeNode *slot(FieldKind kind, bool any = false, uint32_t *index = nullptr);
  bool isPresent(const Frame &f, uint64_t i) const;
  bool push(uint32_t node, bool isArray, uint64_t count, util::span<const bool> present);
  void pop(bool isArray);
  void scalar(FieldKind kind, const void *v, size_t size);

  RecordType type_; /* shares the block: a temporary type may be passed */
  const detail::TypeBlock *t_;
  RecordSink &sink_;
  Frame frames_[kMaxTypeDepth + 1];
  int depth_ = 0;
  util::Vector<uint8_t, 64> bits_;
  uint64_t refs_ = 0;
  const char *err_ = nullptr;
};

/** Reads one record of a type from a span, field by field.
 *
 *     RecordReader r(type, bytes);
 *     while (r.next()) {            // the next present field
 *       switch (r.type().kind()) {
 *         case FieldKind::F64: x = r.readF64(); break;
 *         default: kept = r.skip();  // or nothing: next() skips it
 *       }
 *     }
 *     bool ok = r.finish();
 *
 * beginStruct and beginArray enter the element under the cursor, whose
 * present elements next() then visits; endStruct and endArray skip what is
 * left of it and leave. Reading the wrong kind fails the reader. */
class RecordReader {
public:
  RecordReader(const RecordType &type, util::span<const uint8_t> bytes, ChargeFn charge = {});

  /** Moves to the next present element of the current level, skipping the
   * one under the cursor if it wasn't read. False at the level's end. */
  bool next();
  /** The element under the cursor: its index (a field's in its Struct, or
   * an item's), its type and, in a Struct, its field. They stay valid after
   * the element is read or skipped, until next(); 0 and invalid when there
   * is none, inside a level just entered, and after a failure. */
  uint64_t index() const;
  /** The current level's element count, and whether element i is present:
   * what a writer of the same element needs up front. 0 and false after a
   * failure. */
  uint64_t levelCount() const;
  bool isPresent(uint64_t i) const;
  FieldType type() const;
  /** In a Struct (or at the top), the field under the cursor. */
  Field field() const;

  bool readBool();
  int8_t readI8();
  int16_t readI16();
  int32_t readI32();
  int64_t readI64();
  uint8_t readU8();
  uint16_t readU16();
  uint32_t readU32();
  uint64_t readU64();
  float readF32();
  double readF64();
  /** Views into the record's bytes. */
  std::string_view readString();
  util::span<const uint8_t> readBytes();
  /** The Ref's ordinal in the record: the row of the client's table. */
  uint64_t readRef();
  EnumValue readEnum();
  FlagsValue readFlags();
  /** Enters an Array; answers its count. */
  uint64_t beginArray();
  void endArray();
  void beginStruct();
  void endStruct();
  /** Passes over the element under the cursor, of any type. */
  Skipped skip();

  /** Skips the rest at every level, and checks that the record ends where
   * the bytes do. */
  bool finish();
  bool failed() const
  {
    return sc_.err != nullptr;
  }
  const char *error() const
  {
    return sc_.err;
  }
  /** The Refs passed so far, read or skipped. */
  uint64_t refCount() const
  {
    return sc_.refs;
  }
  /** Charges a client allocation to the callback; false fails the reader. */
  bool charge(uint64_t bytes);
  /** Fails the reader with a client's message (out of memory, say; null
   * gives a default one); the first message stays. */
  void fail(const char *msg)
  {
    sc_.fail(msg ? msg : "record: failed by the client");
  }

private:
  struct Frame {
    uint32_t node;
    bool isArray;
    uint64_t count;
    uint64_t next;           /* the next element to look at */
    uint64_t current;        /* the element under the cursor */
    const uint8_t *presence; /* null: every element is present */
  };
  /** The element under the cursor, unread, of this kind (any, when `any`);
   * null and failed otherwise. */
  const detail::TypeNode *take(FieldKind kind, bool any = false);
  uint32_t elementNode(const Frame &f, uint64_t i) const;
  bool hasCursor() const;
  bool enter(uint32_t node, bool isArray, uint64_t count, bool absent);
  void leave(bool isArray);
  void scalar(FieldKind kind, void *out, size_t size);
  util::span<const uint8_t> lengthPrefixed(FieldKind kind);

  RecordType type_; /* shares the block: a temporary type may be passed */
  const detail::TypeBlock *t_;
  detail::Scanner sc_;
  ChargeFn charge_;
  Frame frames_[kMaxTypeDepth + 1];
  int depth_ = 0;
  bool pending_ = false; /* the element under the cursor is unread */
};

} // namespace litestl::io
