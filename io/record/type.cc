#include "../record.h"

#include <cstdint>
#include <cstring>
#include <new>

#include "../../util/alloc.h"
#include "encoding.h"

namespace litestl::io {

using namespace detail;

/* ---- Reading a type ----
 *
 * Two passes over the same parser: the first validates and counts nodes,
 * fields and items without allocating; the second, over the copied bytes,
 * fills the tables. Each pass charges nothing: read() charges once, between. */
namespace detail {

struct TypeParser {
  const uint8_t *begin, *p, *end;
  const char *err = nullptr;
  TypeNode *nodes = nullptr;
  FieldEntry *fields = nullptr;
  ItemEntry *items = nullptr;
  uint32_t nNodes = 0, nFields = 0, nItems = 0;
  uint32_t nameBegin = 0, nameLen = 0;

  bool fail(const char *msg)
  {
    if (!err) {
      err = msg;
    }
    return false;
  }
  size_t left() const
  {
    return size_t(end - p);
  }
  uint32_t pos() const
  {
    return uint32_t(p - begin);
  }
  bool u8(uint8_t &v)
  {
    if (p == end) {
      return fail("record: truncated type");
    }
    v = *p++;
    return true;
  }
  bool varint(uint64_t &v)
  {
    const char *e = readVarint(p, end, v);
    return e ? fail(e) : true;
  }
  bool str(uint32_t &at, uint32_t &len, uint64_t minLen, uint64_t maxLen, const char *what)
  {
    uint64_t n;
    if (!varint(n)) {
      return false;
    }
    if (n < minLen || n > maxLen) {
      return fail(what);
    }
    if (n > left()) {
      return fail("record: truncated type");
    }
    at = pos();
    len = uint32_t(n);
    p += n;
    return true;
  }

  bool type()
  {
    uint8_t format;
    if (!u8(format)) {
      return false;
    }
    if (format != kRecordTypeFormat) {
      return fail("record: unknown type format");
    }
    if (!str(nameBegin, nameLen, 1, kMaxNameBytes, "record: bad type name length")) {
      return false;
    }
    const uint32_t root = nNodes++;
    uint32_t first, count;
    if (!fieldList(1, first, count)) {
      return false;
    }
    if (p != end) {
      return fail("record: bytes after the type");
    }
    if (nodes) {
      TypeNode &n = nodes[root];
      n = TypeNode{};
      n.begin = 0;
      n.end = pos();
      n.first = first;
      n.count = count;
      n.tag = tagOf(FieldKind::Struct);
    }
    return true;
  }

  bool fieldList(int depth, uint32_t &first, uint32_t &count)
  {
    uint64_t n;
    if (!varint(n)) {
      return false;
    }
    /* a field is at least a name length, a meta length and a tag */
    if (n > left() / 3) {
      return fail("record: field count past the bytes left");
    }
    first = nFields;
    count = uint32_t(n);
    nFields += count;
    for (uint32_t i = 0; i < count; i++) {
      FieldEntry f{};
      if (!str(f.nameBegin, f.nameLen, 1, kMaxNameBytes, "record: bad field name length") ||
          !str(f.metaBegin, f.metaLen, 0, kMaxMetaBytes, "record: field meta too long"))
      {
        return false;
      }
      uint64_t minBytes;
      if (!ftype(depth, f.node, minBytes)) {
        return false;
      }
      if (fields) {
        fields[first + i] = f;
      }
    }
    return true;
  }

  bool itemList(bool flags, uint32_t &first, uint32_t &count)
  {
    uint64_t n;
    if (!varint(n)) {
      return false;
    }
    if (flags && n > kMaxFlagsItems) {
      return fail("record: too many Flags items");
    }
    if (n > left()) { /* an item is at least its name's length */
      return fail("record: item count past the bytes left");
    }
    first = nItems;
    count = uint32_t(n);
    nItems += count;
    for (uint32_t i = 0; i < count; i++) {
      ItemEntry it{};
      if (!str(it.begin, it.len, 1, kMaxNameBytes, "record: bad item name length")) {
        return false;
      }
      if (items) {
        items[first + i] = it;
      }
    }
    return true;
  }

  /* minBytes: the fewest bytes a present value of the type takes. */
  bool ftype(int depth, uint32_t &index, uint64_t &minBytes)
  {
    index = nNodes++;
    TypeNode n{};
    n.begin = pos();
    if (!u8(n.tag)) {
      return false;
    }
    minBytes = 1;
    if (n.tag == 0) {
      return fail("record: field type tag 0");
    }
    if (!isBaseTag(n.tag)) {
      uint64_t len;
      if (!varint(len)) {
        return false;
      }
      if (len > left()) {
        return fail("record: truncated type");
      }
      n.bodyBegin = pos();
      p += len;
      minBytes = 2; /* its length and its Ref count */
    }
    else {
      switch (FieldKind(n.tag)) {
        case FieldKind::Array: {
          if (!u8(n.mode)) {
            return false;
          }
          if (n.mode & ~(kArrayFixed | kArrayAbsent)) {
            return fail("record: bad array mode");
          }
          uint64_t fixed = 0;
          if ((n.mode & kArrayFixed) && !varint(fixed)) {
            return false;
          }
          if (fixed > kMaxArrayCount) {
            return fail("record: array count past the limit");
          }
          n.fixedCount = uint32_t(fixed);
          if (depth + 1 > kMaxTypeDepth) {
            return fail("record: type nested too deep");
          }
          uint64_t itemMin;
          if (!ftype(depth + 1, n.first, itemMin)) {
            return false;
          }
          if (itemMin == 0) {
            return fail("record: an array item that takes no bytes");
          }
          const bool absent = n.mode & kArrayAbsent;
          if (!(n.mode & kArrayFixed)) {
            minBytes = 1;
          }
          else if (absent) {
            minBytes = (fixed + 7) / 8;
          }
          else {
            minBytes = fixed; /* itemMin >= 1; a lower bound is all that's needed */
          }
          break;
        }
        case FieldKind::Struct:
          if (depth + 1 > kMaxTypeDepth) {
            return fail("record: type nested too deep");
          }
          if (!fieldList(depth + 1, n.first, n.count)) {
            return false;
          }
          minBytes = (uint64_t(n.count) + 7) / 8;
          break;
        case FieldKind::Ref:
          minBytes = 0;
          break;
        case FieldKind::Enum:
        case FieldKind::Flags:
          if (!itemList(FieldKind(n.tag) == FieldKind::Flags, n.first, n.count)) {
            return false;
          }
          minBytes = FieldKind(n.tag) == FieldKind::Flags ? 2 : 1;
          break;
        default:
          minBytes = scalarSize(n.tag) ? scalarSize(n.tag) : 1; /* String, Bytes: a length */
          break;
      }
    }
    n.end = pos();
    if (nodes) {
      nodes[index] = n;
    }
    return true;
  }
};

} // namespace detail

RecordType::RecordType(const RecordType &b) noexcept : block_(b.block_)
{
  if (block_) {
    block_->refs.fetch_add(1, std::memory_order_relaxed);
  }
}

RecordType::RecordType(RecordType &&b) noexcept : block_(b.block_)
{
  b.block_ = nullptr;
}

RecordType &RecordType::operator=(const RecordType &b) noexcept
{
  if (b.block_) {
    b.block_->refs.fetch_add(1, std::memory_order_relaxed);
  }
  release();
  block_ = b.block_;
  return *this;
}

RecordType &RecordType::operator=(RecordType &&b) noexcept
{
  if (this != &b) {
    release();
    block_ = b.block_;
    b.block_ = nullptr;
  }
  return *this;
}

RecordType::~RecordType()
{
  release();
}

void RecordType::release()
{
  if (block_ && block_->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
    block_->~TypeBlock();
    alloc::release(block_);
  }
  block_ = nullptr;
}

bool RecordType::read(util::span<const uint8_t> bytes, RecordType &out, const ChargeFn *charge, const char **err)
{
  auto failWith = [&](const char *msg) {
    if (err) {
      *err = msg;
    }
    return false;
  };
  if (bytes.size() > kMaxTypeBytes) {
    return failWith("record: type too large");
  }
  TypeParser count{bytes.data(), bytes.data(), bytes.data() + bytes.size()};
  if (!count.type()) {
    return failWith(count.err);
  }
  static_assert(sizeof(TypeNode) % 4 == 0 && sizeof(FieldEntry) % 4 == 0 && sizeof(ItemEntry) % 4 == 0);
  /* in 64 bits, so a larger TypeNode can't wrap a 32-bit size_t */
  constexpr uint64_t head = (sizeof(TypeBlock) + 15) & ~uint64_t(15);
  const uint64_t blockSize = head + uint64_t(sizeof(TypeNode)) * count.nNodes +
                             uint64_t(sizeof(FieldEntry)) * count.nFields +
                             uint64_t(sizeof(ItemEntry)) * count.nItems + uint64_t(bytes.size());
  if (blockSize > uint64_t(SIZE_MAX)) {
    return failWith("record: type too large");
  }
  if (charge && *charge && !(*charge)(blockSize)) {
    return failWith("record: over the read budget");
  }
  uint8_t *mem = static_cast<uint8_t *>(alloc::tryAlloc("RecordType", size_t(blockSize)));
  if (!mem) {
    return failWith("record: out of memory");
  }
  TypeBlock *blk = new (mem) TypeBlock();
  uint8_t *at = mem + head;
  TypeNode *nodes = reinterpret_cast<TypeNode *>(at);
  at += sizeof(TypeNode) * count.nNodes;
  FieldEntry *fields = reinterpret_cast<FieldEntry *>(at);
  at += sizeof(FieldEntry) * count.nFields;
  ItemEntry *items = reinterpret_cast<ItemEntry *>(at);
  at += sizeof(ItemEntry) * count.nItems;
  if (bytes.size()) {
    memcpy(at, bytes.data(), bytes.size());
  }
  TypeParser fill{at, at, at + bytes.size()};
  fill.nodes = nodes;
  fill.fields = fields;
  fill.items = items;
  const bool same = fill.type() && fill.nNodes == count.nNodes;
  blk->nodes_ = nodes;
  blk->fields_ = fields;
  blk->items_ = items;
  blk->bytes_ = at;
  blk->size_ = bytes.size();
  blk->nameBegin_ = fill.nameBegin;
  blk->nameLen_ = fill.nameLen;
  RecordType t;
  t.block_ = blk; /* refs is 1 */
  if (!same) {
    return failWith("record: type changed while read"); /* not reachable: same bytes, same parse */
  }
  out = static_cast<RecordType &&>(t);
  return true;
}

std::string_view RecordType::name() const
{
  return block_ ? std::string_view(reinterpret_cast<const char *>(block_->bytes_ + block_->nameBegin_),
                                   block_->nameLen_)
                : std::string_view();
}

int RecordType::fieldCount() const
{
  return root().fieldCount();
}

Field RecordType::field(int i) const
{
  return root().field(i);
}

util::span<const uint8_t> RecordType::bytes() const
{
  return block_ ? util::span<const uint8_t>(block_->bytes_, block_->size_) : util::span<const uint8_t>();
}

bool RecordType::operator==(const RecordType &b) const
{
  if (block_ == b.block_) {
    return true; /* copies of one type, or two empty ones */
  }
  const util::span<const uint8_t> x = bytes(), y = b.bytes();
  return x.size() == y.size() && (x.empty() || memcmp(x.data(), y.data(), x.size()) == 0);
}

/* ---- FieldType, Field ---- */

const TypeNode &FieldType::node() const
{
  return type_->nodes_[node_];
}

FieldKind FieldType::kind() const
{
  return valid() && isBaseTag(node().tag) ? FieldKind(node().tag) : FieldKind::Unknown;
}

uint8_t FieldType::tag() const
{
  return valid() ? node().tag : 0;
}

bool FieldType::fixedCount() const
{
  return kind() == FieldKind::Array && (node().mode & kArrayFixed);
}

uint32_t FieldType::count() const
{
  return fixedCount() ? node().fixedCount : 0;
}

bool FieldType::itemsCanBeAbsent() const
{
  return kind() == FieldKind::Array && (node().mode & kArrayAbsent);
}

FieldType FieldType::item() const
{
  return kind() == FieldKind::Array ? FieldType(type_, node().first) : FieldType();
}

int FieldType::fieldCount() const
{
  return kind() == FieldKind::Struct ? int(node().count) : 0;
}

Field FieldType::field(int i) const
{
  if (i < 0 || i >= fieldCount()) {
    return Field();
  }
  return Field(type_, node().first + uint32_t(i));
}

int FieldType::itemCount() const
{
  const FieldKind k = kind();
  return k == FieldKind::Enum || k == FieldKind::Flags ? int(node().count) : 0;
}

std::string_view FieldType::itemName(int i) const
{
  if (i < 0 || i >= itemCount()) {
    return {};
  }
  const ItemEntry &it = type_->items_[node().first + uint32_t(i)];
  return std::string_view(reinterpret_cast<const char *>(type_->bytes_ + it.begin), it.len);
}

util::span<const uint8_t> FieldType::body() const
{
  if (!valid() || isBaseTag(node().tag)) {
    return {};
  }
  return {type_->bytes_ + node().bodyBegin, size_t(node().end - node().bodyBegin)};
}

util::span<const uint8_t> FieldType::bytes() const
{
  if (!valid()) {
    return {};
  }
  return {type_->bytes_ + node().begin, size_t(node().end - node().begin)};
}

std::string_view Field::name() const
{
  if (!valid()) {
    return {};
  }
  const FieldEntry &f = type_->fields_[index_];
  return std::string_view(reinterpret_cast<const char *>(type_->bytes_ + f.nameBegin), f.nameLen);
}

util::span<const uint8_t> Field::meta() const
{
  if (!valid()) {
    return {};
  }
  const FieldEntry &f = type_->fields_[index_];
  return {type_->bytes_ + f.metaBegin, f.metaLen};
}

FieldType Field::type() const
{
  return valid() ? FieldType(type_, type_->fields_[index_].node) : FieldType();
}

/* ---- TypeBuilder ---- */

TypeBuilder::TypeBuilder(std::string_view name)
{
  head_.append(kRecordTypeFormat);
  appendStr(head_, name.data(), name.size());
  levels_.append(Level{});
}

bool TypeBuilder::takeSlot()
{
  if (err_) {
    return false;
  }
  if (pending_ == 0) {
    err_ = "record: a field type with no field";
    return false;
  }
  pending_--;
  return true;
}

TypeBuilder &TypeBuilder::field(std::string_view name, util::span<const uint8_t> meta)
{
  if (err_) {
    return *this;
  }
  if (pending_ != 0) {
    err_ = "record: a field without a type";
    return *this;
  }
  Level &l = levels_.last();
  appendStr(l.bytes, name.data(), name.size());
  appendStr(l.bytes, meta.data(), meta.size());
  l.fields++;
  pending_ = 1;
  return *this;
}

TypeBuilder &TypeBuilder::scalar(FieldKind kind)
{
  if (!(scalarSize(tagOf(kind)) || kind == FieldKind::String || kind == FieldKind::Bytes ||
        kind == FieldKind::Ref))
  {
    if (!err_) {
      err_ = "record: not a scalar kind";
    }
    return *this;
  }
  if (takeSlot()) {
    levels_.last().bytes.append(tagOf(kind));
  }
  return *this;
}

TypeBuilder &TypeBuilder::array(bool itemsCanBeAbsent)
{
  if (takeSlot()) {
    Level &l = levels_.last();
    l.bytes.append(tagOf(FieldKind::Array));
    l.bytes.append(itemsCanBeAbsent ? kArrayAbsent : 0);
    pending_++;
  }
  return *this;
}

TypeBuilder &TypeBuilder::fixedArray(uint64_t count, bool itemsCanBeAbsent)
{
  if (takeSlot()) {
    Level &l = levels_.last();
    l.bytes.append(tagOf(FieldKind::Array));
    l.bytes.append(uint8_t(kArrayFixed | (itemsCanBeAbsent ? kArrayAbsent : 0)));
    appendVarint(l.bytes, count);
    pending_++;
  }
  return *this;
}

TypeBuilder &TypeBuilder::beginStruct()
{
  if (takeSlot()) {
    levels_.last().bytes.append(tagOf(FieldKind::Struct));
    levels_.append(Level{});
    /* pending_ is 0 here: field() needs it 0, and an array's slot is taken */
  }
  return *this;
}

TypeBuilder &TypeBuilder::endStruct()
{
  if (err_) {
    return *this;
  }
  if (levels_.size() < 2) {
    err_ = "record: endStruct without beginStruct";
    return *this;
  }
  if (pending_ != 0) {
    err_ = "record: a field without a type";
    return *this;
  }
  Level child = levels_.pop_back();
  Level &parent = levels_.last();
  appendVarint(parent.bytes, child.fields);
  appendBytes(parent.bytes, child.bytes.data(), child.bytes.size());
  return *this;
}

void TypeBuilder::items(FieldKind kind, util::span<const std::string_view> names)
{
  if (!takeSlot()) {
    return;
  }
  Level &l = levels_.last();
  l.bytes.append(tagOf(kind));
  appendVarint(l.bytes, names.size());
  for (const std::string_view &s : names) {
    appendStr(l.bytes, s.data(), s.size());
  }
}

TypeBuilder &TypeBuilder::enumOf(util::span<const std::string_view> names)
{
  items(FieldKind::Enum, names);
  return *this;
}

TypeBuilder &TypeBuilder::flagsOf(util::span<const std::string_view> names)
{
  items(FieldKind::Flags, names);
  return *this;
}

TypeBuilder &TypeBuilder::unknown(uint8_t tag, util::span<const uint8_t> body)
{
  if (isBaseTag(tag) || tag == 0) {
    if (!err_) {
      err_ = "record: not a tag after this version";
    }
    return *this;
  }
  if (takeSlot()) {
    Level &l = levels_.last();
    l.bytes.append(tag);
    appendStr(l.bytes, body.data(), body.size());
  }
  return *this;
}

TypeBuilder &TypeBuilder::type(FieldType t)
{
  if (!t.valid() || t.node_ == 0) {
    if (!err_) {
      err_ = "record: not a field type";
    }
    return *this;
  }
  if (takeSlot()) {
    const util::span<const uint8_t> b = t.bytes();
    appendBytes(levels_.last().bytes, b.data(), b.size());
  }
  return *this;
}

bool TypeBuilder::finish(RecordType &out, const char **err)
{
  if (!err_ && levels_.size() != 1) {
    err_ = "record: a Struct was not ended";
  }
  if (!err_ && pending_ != 0) {
    err_ = "record: a field without a type";
  }
  if (err_) {
    if (err) {
      *err = err_;
    }
    return false;
  }
  util::Vector<uint8_t, 64> all;
  appendBytes(all, head_.data(), head_.size());
  appendVarint(all, levels_[0].fields);
  appendBytes(all, levels_[0].bytes.data(), levels_[0].bytes.size());
  return RecordType::read(util::span<const uint8_t>(all.data(), all.size()), out, nullptr, err);
}

} // namespace litestl::io
