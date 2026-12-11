#include "../record.h"

#include <cstring>

#include "../../util/alloc.h"
#include "encoding.h"

namespace litestl::io {

using namespace detail;

/* ---- Scanner ---- */

namespace detail {

const TypeNode &Scanner::node(uint32_t i) const
{
  return type->nodes_[i];
}

bool Scanner::fail(const char *msg)
{
  if (!err) {
    err = msg;
  }
  return false;
}

bool Scanner::take(size_t n, const uint8_t *&out)
{
  if (err) {
    return false;
  }
  if (size_t(end - p) < n) {
    return fail("record: truncated");
  }
  out = p;
  p += n;
  return true;
}

bool Scanner::varint(uint64_t &v)
{
  if (err) {
    return false;
  }
  const char *e = readVarint(p, end, v);
  return e ? fail(e) : true;
}

bool Scanner::count(uint64_t c, bool absent)
{
  if (c > kMaxArrayCount) {
    return fail("record: array count past the limit");
  }
  const uint64_t left = uint64_t(end - p);
  if (absent ? (c + 7) / 8 > left : c > left) {
    return fail("record: array count past the bytes left");
  }
  return true;
}

bool Scanner::presence(uint64_t n, const uint8_t *&bits)
{
  const size_t bytes = size_t((n + 7) / 8);
  if (!take(bytes, bits)) {
    return false;
  }
  if ((n & 7) && (bits[bytes - 1] >> (n & 7))) {
    return fail("record: presence bits past the count");
  }
  return true;
}

bool Scanner::addRefs(uint64_t n)
{
  if (n > kMaxRecordRefs - refs) {
    return fail("record: too many Refs");
  }
  refs += n;
  return true;
}

bool Scanner::fields(uint32_t ni)
{
  const TypeNode &n = node(ni);
  const uint8_t *bits;
  if (!presence(n.count, bits)) {
    return false;
  }
  for (uint32_t i = 0; i < n.count; i++) {
    if (bitAt(bits, i) && !value(type->fields_[n.first + i].node)) {
      return false;
    }
  }
  return true;
}

bool Scanner::value(uint32_t ni)
{
  if (err) {
    return false;
  }
  const TypeNode &n = node(ni);
  const uint8_t *b;
  uint64_t v;
  if (!isBaseTag(n.tag)) {
    uint64_t r;
    if (!varint(v) || !varint(r)) {
      return false;
    }
    if (v > uint64_t(end - p)) {
      return fail("record: truncated");
    }
    return take(size_t(v), b) && addRefs(r);
  }
  switch (FieldKind(n.tag)) {
    case FieldKind::Bool:
      if (!take(1, b)) {
        return false;
      }
      return *b <= 1 ? true : fail("record: a Bool other than 0 or 1");
    case FieldKind::String:
    case FieldKind::Bytes:
      if (!varint(v)) {
        return false;
      }
      if (v > uint64_t(end - p)) {
        return fail("record: truncated");
      }
      return take(size_t(v), b);
    case FieldKind::Array: {
      uint64_t c = n.fixedCount;
      if (!(n.mode & kArrayFixed) && !varint(c)) {
        return false;
      }
      const bool absent = n.mode & kArrayAbsent;
      if (!count(c, absent)) {
        return false;
      }
      const uint8_t *bits = nullptr;
      if (absent && !presence(c, bits)) {
        return false;
      }
      for (uint64_t i = 0; i < c; i++) {
        if ((!absent || bitAt(bits, i)) && !value(n.first)) {
          return false;
        }
      }
      return true;
    }
    case FieldKind::Struct:
      return fields(ni);
    case FieldKind::Ref:
      return addRefs(1);
    case FieldKind::Enum:
      if (!varint(v)) {
        return false;
      }
      if (v > n.count) {
        return fail("record: an Enum item past its items");
      }
      return v != 0 || varint(v);
    case FieldKind::Flags:
      if (!varint(v)) {
        return false;
      }
      if (n.count < 64 && (v >> n.count)) {
        return fail("record: a Flags bit past its items");
      }
      return varint(v);
    default:
      return take(scalarSize(n.tag), b);
  }
}

} // namespace detail

/* ---- VectorSink ---- */

bool VectorSink::write(const uint8_t *data, size_t size)
{
  if (size > limit_ || out_.size() > limit_ - size) {
    return false;
  }
  appendBytes(out_, data, size);
  return true;
}

/* ---- RecordWriter ---- */

RecordWriter::RecordWriter(const RecordType &type, RecordSink &sink, util::span<const bool> present)
    : type_(type), t_(type.block_), sink_(sink)
{
  if (!type.valid()) {
    failWith("record: no type");
    return;
  }
  push(0, false, t_->nodes_[0].count, present);
}

bool RecordWriter::failWith(const char *msg)
{
  if (!err_) {
    err_ = msg;
  }
  return false;
}

bool RecordWriter::put(const void *data, size_t size)
{
  if (err_) {
    return false;
  }
  if (size && !sink_.write(static_cast<const uint8_t *>(data), size)) {
    return failWith("record: the sink refused a write");
  }
  return true;
}

bool RecordWriter::putVarint(uint64_t v)
{
  uint8_t buf[10];
  return put(buf, size_t(encodeVarint(v, buf)));
}

bool RecordWriter::isPresent(const Frame &f, uint64_t i) const
{
  return !f.absent || bitAt(bits_.data() + f.bitsBegin, i);
}

bool RecordWriter::push(uint32_t node, bool isArray, uint64_t count, util::span<const bool> present)
{
  if (depth_ > kMaxTypeDepth) {
    return failWith("record: nested too deep"); /* the type's limit keeps this from happening */
  }
  const TypeNode &n = t_->nodes_[node];
  const bool absent = !isArray || (n.mode & kArrayAbsent);
  if (absent ? present.size() != count : !present.empty()) {
    return failWith("record: presence doesn't match the count");
  }
  Frame &f = frames_[depth_];
  f = Frame{node, isArray, absent, count, 0, uint32_t(bits_.size())};
  if (absent) {
    const size_t nbytes = size_t((count + 7) / 8);
    const size_t start = bits_.size();
    bits_.resize(start + nbytes);
    uint8_t *bits = bits_.data() + start;
    memset(bits, 0, nbytes);
    for (uint64_t i = 0; i < count; i++) {
      if (present[i]) {
        bits[i >> 3] |= uint8_t(1u << (i & 7));
      }
    }
    if (!put(bits, nbytes)) {
      return false;
    }
  }
  depth_++;
  return true;
}

void RecordWriter::pop(bool isArray)
{
  if (err_) {
    return;
  }
  if (depth_ == 0 || frames_[depth_ - 1].isArray != isArray || (!isArray && depth_ == 1)) {
    failWith(isArray ? "record: endArray outside an Array" : "record: endStruct outside a Struct");
    return;
  }
  const Frame &f = frames_[depth_ - 1];
  for (uint64_t i = f.next; i < f.count; i++) {
    if (isPresent(f, i)) {
      failWith("record: a present element was not written");
      return;
    }
  }
  bits_.resize(f.bitsBegin);
  depth_--;
}

const TypeNode *RecordWriter::slot(FieldKind kind, bool any, uint32_t *index)
{
  if (err_) {
    return nullptr;
  }
  if (depth_ == 0) {
    failWith("record: written after finish");
    return nullptr;
  }
  Frame &f = frames_[depth_ - 1];
  uint64_t i = f.next;
  while (i < f.count && !isPresent(f, i)) {
    i++;
  }
  if (i >= f.count) {
    failWith("record: no present element left to write");
    return nullptr;
  }
  const TypeNode &parent = t_->nodes_[f.node];
  const uint32_t ni = f.isArray ? parent.first : t_->fields_[parent.first + uint32_t(i)].node;
  const TypeNode &n = t_->nodes_[ni];
  if (!any && n.tag != tagOf(kind)) {
    failWith("record: the wrong kind for the element");
    return nullptr;
  }
  f.next = i + 1;
  if (index) {
    *index = ni;
  }
  return &n;
}

void RecordWriter::scalar(FieldKind kind, const void *v, size_t size)
{
  if (slot(kind)) {
    put(v, size);
  }
}

void RecordWriter::writeBool(bool v)
{
  const uint8_t b = v ? 1 : 0;
  scalar(FieldKind::Bool, &b, 1);
}
void RecordWriter::writeI8(int8_t v)
{
  scalar(FieldKind::I8, &v, 1);
}
void RecordWriter::writeI16(int16_t v)
{
  scalar(FieldKind::I16, &v, 2);
}
void RecordWriter::writeI32(int32_t v)
{
  scalar(FieldKind::I32, &v, 4);
}
void RecordWriter::writeI64(int64_t v)
{
  scalar(FieldKind::I64, &v, 8);
}
void RecordWriter::writeU8(uint8_t v)
{
  scalar(FieldKind::U8, &v, 1);
}
void RecordWriter::writeU16(uint16_t v)
{
  scalar(FieldKind::U16, &v, 2);
}
void RecordWriter::writeU32(uint32_t v)
{
  scalar(FieldKind::U32, &v, 4);
}
void RecordWriter::writeU64(uint64_t v)
{
  scalar(FieldKind::U64, &v, 8);
}
void RecordWriter::writeF32(float v)
{
  scalar(FieldKind::F32, &v, 4);
}
void RecordWriter::writeF64(double v)
{
  scalar(FieldKind::F64, &v, 8);
}

void RecordWriter::writeString(std::string_view v)
{
  if (slot(FieldKind::String) && putVarint(v.size())) {
    put(v.data(), v.size());
  }
}

void RecordWriter::writeBytes(util::span<const uint8_t> v)
{
  if (slot(FieldKind::Bytes) && putVarint(v.size())) {
    put(v.data(), v.size());
  }
}

void RecordWriter::writeRef()
{
  if (!slot(FieldKind::Ref)) {
    return;
  }
  if (refs_ >= kMaxRecordRefs) {
    failWith("record: too many Refs");
    return;
  }
  refs_++;
}

void RecordWriter::writeEnumItem(uint32_t item)
{
  const TypeNode *n = slot(FieldKind::Enum);
  if (!n) {
    return;
  }
  if (item >= n->count) {
    failWith("record: an Enum item past its items");
    return;
  }
  putVarint(uint64_t(item) + 1);
}

void RecordWriter::writeEnumValue(int64_t value)
{
  if (slot(FieldKind::Enum) && putVarint(0)) {
    putVarint(zigzag(value));
  }
}

void RecordWriter::writeFlags(uint64_t mask, uint64_t unnamed)
{
  const TypeNode *n = slot(FieldKind::Flags);
  if (!n) {
    return;
  }
  if (n->count < 64 && (mask >> n->count)) {
    failWith("record: a Flags bit past its items");
    return;
  }
  if (putVarint(mask)) {
    putVarint(unnamed);
  }
}

void RecordWriter::beginArray(uint64_t count, util::span<const bool> present)
{
  uint32_t ni;
  const TypeNode *n = slot(FieldKind::Array, false, &ni);
  if (!n) {
    return;
  }
  if (n->mode & kArrayFixed) {
    if (count != n->fixedCount) {
      failWith("record: an array count other than its fixed count");
      return;
    }
  }
  else {
    if (count > kMaxArrayCount) {
      failWith("record: array count past the limit");
      return;
    }
    if (!putVarint(count)) {
      return;
    }
  }
  push(ni, true, count, present);
}

void RecordWriter::endArray()
{
  pop(true);
}

void RecordWriter::beginStruct(util::span<const bool> present)
{
  uint32_t ni;
  const TypeNode *n = slot(FieldKind::Struct, false, &ni);
  if (n) {
    push(ni, false, n->count, present);
  }
}

void RecordWriter::endStruct()
{
  pop(false);
}

void RecordWriter::raw(util::span<const uint8_t> bytes, uint64_t refs)
{
  uint32_t ni;
  if (!slot(FieldKind::Unknown, true, &ni)) {
    return;
  }
  Scanner sc;
  sc.type = t_;
  sc.p = bytes.data();
  sc.end = bytes.data() + bytes.size();
  if (!sc.value(ni) || sc.p != sc.end || sc.refs != refs) {
    failWith("record: raw bytes don't fit the element");
    return;
  }
  if (refs > kMaxRecordRefs - refs_) {
    failWith("record: too many Refs");
    return;
  }
  if (put(bytes.data(), bytes.size())) {
    refs_ += refs;
  }
}

bool RecordWriter::finish()
{
  if (!err_ && depth_ != 1) {
    failWith(depth_ == 0 ? "record: finished twice" : "record: a Struct or Array was not ended");
  }
  if (!err_) {
    const Frame &f = frames_[0];
    for (uint64_t i = f.next; i < f.count; i++) {
      if (isPresent(f, i)) {
        return failWith("record: a present element was not written");
      }
    }
    depth_ = 0;
  }
  return !err_;
}

/* ---- RecordReader ---- */

RecordReader::RecordReader(const RecordType &type, util::span<const uint8_t> bytes, ChargeFn charge)
    : type_(type), t_(type.block_), charge_(static_cast<ChargeFn &&>(charge))
{
  sc_.type = t_;
  sc_.p = bytes.data();
  sc_.end = bytes.data() + bytes.size();
  if (!type.valid()) {
    sc_.fail("record: no type");
    return;
  }
  enter(0, false, t_->nodes_[0].count, true);
}

bool RecordReader::charge(uint64_t bytes)
{
  if (sc_.err) {
    return false;
  }
  if (charge_ && !charge_(bytes)) {
    return sc_.fail("record: over the read budget");
  }
  return true;
}

bool RecordReader::enter(uint32_t node, bool isArray, uint64_t count, bool absent)
{
  if (depth_ > kMaxTypeDepth) {
    return sc_.fail("record: nested too deep"); /* the type's limit keeps this from happening */
  }
  const uint8_t *bits = nullptr;
  if (absent && !sc_.presence(count, bits)) {
    return false;
  }
  frames_[depth_++] = Frame{node, isArray, count, 0, ~uint64_t(0), absent ? bits : nullptr};
  pending_ = false;
  return true;
}

uint32_t RecordReader::elementNode(const Frame &f, uint64_t i) const
{
  const TypeNode &parent = t_->nodes_[f.node];
  return f.isArray ? parent.first : t_->fields_[parent.first + uint32_t(i)].node;
}

bool RecordReader::next()
{
  if (sc_.err || depth_ == 0) {
    return false;
  }
  Frame &f = frames_[depth_ - 1];
  if (pending_) {
    pending_ = false;
    if (!sc_.value(elementNode(f, f.current))) {
      return false;
    }
  }
  uint64_t i = f.next;
  while (i < f.count && f.presence && !bitAt(f.presence, i)) {
    i++;
  }
  if (i >= f.count) {
    f.next = f.count;
    f.current = ~uint64_t(0);
    return false;
  }
  f.current = i;
  f.next = i + 1;
  pending_ = true;
  return true;
}

/* The cursor keeps its element after a read or a skip, until next(). */
bool RecordReader::hasCursor() const
{
  return !sc_.err && depth_ && frames_[depth_ - 1].current != ~uint64_t(0);
}

uint64_t RecordReader::index() const
{
  return hasCursor() ? frames_[depth_ - 1].current : 0;
}

uint64_t RecordReader::levelCount() const
{
  return !sc_.err && depth_ ? frames_[depth_ - 1].count : 0;
}

bool RecordReader::isPresent(uint64_t i) const
{
  if (sc_.err || !depth_ || i >= frames_[depth_ - 1].count) {
    return false;
  }
  const Frame &f = frames_[depth_ - 1];
  return !f.presence || bitAt(f.presence, i);
}

FieldType RecordReader::type() const
{
  if (!hasCursor()) {
    return FieldType();
  }
  const Frame &f = frames_[depth_ - 1];
  return FieldType(t_, elementNode(f, f.current));
}

Field RecordReader::field() const
{
  if (!hasCursor() || frames_[depth_ - 1].isArray) {
    return Field();
  }
  const Frame &f = frames_[depth_ - 1];
  return Field(t_, t_->nodes_[f.node].first + uint32_t(f.current));
}

const TypeNode *RecordReader::take(FieldKind kind, bool any)
{
  if (sc_.err) {
    return nullptr;
  }
  if (!pending_) {
    sc_.fail("record: no element under the cursor");
    return nullptr;
  }
  const Frame &f = frames_[depth_ - 1];
  const TypeNode &n = t_->nodes_[elementNode(f, f.current)];
  if (!any && n.tag != tagOf(kind)) {
    sc_.fail("record: the wrong kind for the element");
    return nullptr;
  }
  pending_ = false;
  return &n;
}

void RecordReader::scalar(FieldKind kind, void *out, size_t size)
{
  const uint8_t *b;
  if (take(kind) && sc_.take(size, b)) {
    memcpy(out, b, size);
  }
  else {
    memset(out, 0, size);
  }
}

bool RecordReader::readBool()
{
  uint8_t v;
  scalar(FieldKind::Bool, &v, 1);
  if (v > 1) {
    sc_.fail("record: a Bool other than 0 or 1");
    return false;
  }
  return v != 0;
}

#define LT_RECORD_READ(Name, T, Kind) \
  T RecordReader::Name() \
  { \
    T v; \
    scalar(FieldKind::Kind, &v, sizeof(T)); \
    return v; \
  }
LT_RECORD_READ(readI8, int8_t, I8)
LT_RECORD_READ(readI16, int16_t, I16)
LT_RECORD_READ(readI32, int32_t, I32)
LT_RECORD_READ(readI64, int64_t, I64)
LT_RECORD_READ(readU8, uint8_t, U8)
LT_RECORD_READ(readU16, uint16_t, U16)
LT_RECORD_READ(readU32, uint32_t, U32)
LT_RECORD_READ(readU64, uint64_t, U64)
LT_RECORD_READ(readF32, float, F32)
LT_RECORD_READ(readF64, double, F64)
#undef LT_RECORD_READ

util::span<const uint8_t> RecordReader::lengthPrefixed(FieldKind kind)
{
  uint64_t n;
  const uint8_t *p;
  if (!take(kind) || !sc_.varint(n)) {
    return {};
  }
  if (n > uint64_t(sc_.end - sc_.p)) {
    sc_.fail("record: truncated");
    return {};
  }
  if (!sc_.take(size_t(n), p)) {
    return {};
  }
  return {p, size_t(n)};
}

std::string_view RecordReader::readString()
{
  const util::span<const uint8_t> b = lengthPrefixed(FieldKind::String);
  return std::string_view(reinterpret_cast<const char *>(b.data()), b.size());
}

util::span<const uint8_t> RecordReader::readBytes()
{
  return lengthPrefixed(FieldKind::Bytes);
}

uint64_t RecordReader::readRef()
{
  if (!take(FieldKind::Ref)) {
    return 0;
  }
  const uint64_t ordinal = sc_.refs;
  return sc_.addRefs(1) ? ordinal : 0;
}

EnumValue RecordReader::readEnum()
{
  EnumValue e;
  const TypeNode *n = take(FieldKind::Enum);
  uint64_t k;
  if (!n || !sc_.varint(k)) {
    return e;
  }
  if (k > n->count) {
    sc_.fail("record: an Enum item past its items");
    return e;
  }
  if (k == 0) {
    uint64_t z;
    if (sc_.varint(z)) {
      e.value = unzigzag(z);
    }
    return e;
  }
  e.named = true;
  e.item = uint32_t(k - 1);
  return e;
}

FlagsValue RecordReader::readFlags()
{
  FlagsValue fl;
  const TypeNode *n = take(FieldKind::Flags);
  uint64_t mask, unnamed;
  if (!n || !sc_.varint(mask)) {
    return fl;
  }
  if (n->count < 64 && (mask >> n->count)) {
    sc_.fail("record: a Flags bit past its items");
    return fl;
  }
  if (!sc_.varint(unnamed)) {
    return fl;
  }
  fl.mask = mask;
  fl.unnamed = unnamed;
  return fl;
}

uint64_t RecordReader::beginArray()
{
  const Frame &f = frames_[depth_ ? depth_ - 1 : 0];
  const uint32_t ni = depth_ && pending_ ? elementNode(f, f.current) : 0;
  const TypeNode *n = take(FieldKind::Array);
  if (!n) {
    return 0;
  }
  uint64_t c = n->fixedCount;
  if (!(n->mode & kArrayFixed) && !sc_.varint(c)) {
    return 0;
  }
  const bool absent = n->mode & kArrayAbsent;
  if (!sc_.count(c, absent) || !enter(ni, true, c, absent)) {
    return 0;
  }
  return c;
}

void RecordReader::beginStruct()
{
  const Frame &f = frames_[depth_ ? depth_ - 1 : 0];
  const uint32_t ni = depth_ && pending_ ? elementNode(f, f.current) : 0;
  const TypeNode *n = take(FieldKind::Struct);
  if (n) {
    enter(ni, false, n->count, true);
  }
}

void RecordReader::leave(bool isArray)
{
  if (sc_.err) {
    return;
  }
  if (depth_ < 2 || frames_[depth_ - 1].isArray != isArray) {
    sc_.fail(isArray ? "record: endArray outside an Array" : "record: endStruct outside a Struct");
    return;
  }
  while (next()) {
  }
  if (!sc_.err) {
    depth_--;
    pending_ = false;
  }
}

void RecordReader::endArray()
{
  leave(true);
}

void RecordReader::endStruct()
{
  leave(false);
}

Skipped RecordReader::skip()
{
  const uint8_t *start = sc_.p;
  const uint64_t refs = sc_.refs;
  const Frame &f = frames_[depth_ ? depth_ - 1 : 0];
  const uint32_t ni = depth_ && pending_ ? elementNode(f, f.current) : 0;
  if (!take(FieldKind::Unknown, true) || !sc_.value(ni)) {
    return {};
  }
  return Skipped{{start, size_t(sc_.p - start)}, sc_.refs - refs, refs};
}

bool RecordReader::finish()
{
  while (!sc_.err && depth_ > 0) {
    while (next()) {
    }
    if (!sc_.err) {
      depth_--;
      pending_ = false;
    }
  }
  if (!sc_.err && sc_.p != sc_.end) {
    sc_.fail("record: bytes after the record");
  }
  return !sc_.err;
}

} // namespace litestl::io
