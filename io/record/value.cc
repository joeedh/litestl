#include "../record_value.h"

#include <cstring>


namespace litestl::io {

namespace {

const char *const kOutOfMemory = "record: out of memory";
const char *const kWrongKind = "record: a value of the wrong kind for its type";

const char *const kOutOfRange = "record: a value out of range for its kind";

/* Whether v is a value of the signed kind k; false for a kind that isn't signed. */
bool fitsSigned(FieldKind k, int64_t v)
{
  switch (k) {
    case FieldKind::I8:
      return v == int8_t(v);
    case FieldKind::I16:
      return v == int16_t(v);
    case FieldKind::I32:
      return v == int32_t(v);
    case FieldKind::I64:
      return true;
    default:
      return false;
  }
}

bool fitsUnsigned(FieldKind k, uint64_t v)
{
  switch (k) {
    case FieldKind::U8:
      return v <= 0xffu;
    case FieldKind::U16:
      return v <= 0xffffu;
    case FieldKind::U32:
      return v <= 0xffffffffu;
    case FieldKind::U64:
      return true;
    default:
      return false;
  }
}

/* Whether a scalar's bits are a value a read of its kind could give. */
bool bitsInRange(const Value &v)
{
  switch (v.kind) {
    case FieldKind::Bool:
      return v.bits <= 1;
    case FieldKind::I8:
    case FieldKind::I16:
    case FieldKind::I32:
    case FieldKind::I64:
      return fitsSigned(v.kind, int64_t(v.bits));
    case FieldKind::U8:
    case FieldKind::U16:
    case FieldKind::U32:
    case FieldKind::U64:
      return fitsUnsigned(v.kind, v.bits);
    case FieldKind::F32:
      return v.bits <= 0xffffffffu;
    default:
      return true;
  }
}

bool copyBytes(ValueList<uint8_t> &to, const uint8_t *data, size_t size)
{
  if (!to.resize(size)) {
    return false;
  }
  if (size) {
    memcpy(to.data(), data, size);
  }
  return true;
}

} // namespace

/* ---- Value ---- */

void Value::setAbsent()
{
  kind = FieldKind::Unknown;
  present = false;
  named = false;
  bits = extra = 0;
  bytes.clear();
  items.clear();
}

void Value::setBool(bool v)
{
  setAbsent();
  kind = FieldKind::Bool;
  present = true;
  bits = v ? 1 : 0;
}

bool Value::setInt(FieldKind k, int64_t v)
{
  setAbsent();
  if (!fitsSigned(k, v)) {
    return false;
  }
  kind = k;
  present = true;
  bits = uint64_t(v);
  return true;
}

bool Value::setUInt(FieldKind k, uint64_t v)
{
  setAbsent();
  if (!fitsUnsigned(k, v)) {
    return false;
  }
  kind = k;
  present = true;
  bits = v;
  return true;
}

void Value::setF32(float v)
{
  setAbsent();
  kind = FieldKind::F32;
  present = true;
  uint32_t b;
  memcpy(&b, &v, 4);
  bits = b;
}

void Value::setF64(double v)
{
  setAbsent();
  kind = FieldKind::F64;
  present = true;
  memcpy(&bits, &v, 8);
}

void Value::setRef(uint64_t ordinal)
{
  setAbsent();
  kind = FieldKind::Ref;
  present = true;
  bits = ordinal;
}

void Value::setEnumItem(uint32_t item)
{
  setAbsent();
  kind = FieldKind::Enum;
  present = true;
  named = true;
  bits = item;
}

void Value::setEnumValue(int64_t value)
{
  setAbsent();
  kind = FieldKind::Enum;
  present = true;
  extra = uint64_t(value);
}

void Value::setFlags(uint64_t mask, uint64_t unnamed)
{
  setAbsent();
  kind = FieldKind::Flags;
  present = true;
  bits = mask;
  extra = unnamed;
}

bool Value::setString(std::string_view v)
{
  setAbsent();
  if (!copyBytes(bytes, reinterpret_cast<const uint8_t *>(v.data()), v.size())) {
    return false;
  }
  kind = FieldKind::String;
  present = true;
  return true;
}

bool Value::setBytes(util::span<const uint8_t> v)
{
  setAbsent();
  if (!copyBytes(bytes, v.data(), v.size())) {
    return false;
  }
  kind = FieldKind::Bytes;
  present = true;
  return true;
}

bool Value::setArray(size_t count)
{
  setAbsent();
  if (!items.resize(count)) {
    return false;
  }
  kind = FieldKind::Array;
  present = true;
  return true;
}

bool Value::setStruct(size_t fieldCount)
{
  setAbsent();
  if (!items.resize(fieldCount)) {
    return false;
  }
  kind = FieldKind::Struct;
  present = true;
  return true;
}

bool Value::setKept(util::span<const uint8_t> element, uint64_t refs, uint64_t firstRef)
{
  setAbsent();
  if (!copyBytes(bytes, element.data(), element.size())) {
    return false;
  }
  kind = FieldKind::Unknown;
  present = true;
  bits = firstRef;
  extra = refs;
  return true;
}

bool Value::clone(Value &out) const
{
  /* Built aside and moved in last, so `out` may be this value or inside it. */
  Value c;
  bool ok = copyBytes(c.bytes, bytes.data(), bytes.size()) && c.items.resize(items.size());
  for (size_t i = 0; ok && i < items.size(); i++) {
    ok = items[i].clone(c.items[i]);
  }
  if (!ok) {
    out.setAbsent();
    return false;
  }
  c.kind = kind;
  c.present = present;
  c.named = named;
  c.bits = bits;
  c.extra = extra;
  out = std::move(c);
  return true;
}

bool Value::operator==(const Value &b) const
{
  if (present != b.present) {
    return false;
  }
  if (!present) {
    return true;
  }
  if (kind != b.kind) {
    return false;
  }
  auto sameBytes = [&] {
    return bytes.size() == b.bytes.size() && (bytes.empty() || memcmp(bytes.data(), b.bytes.data(), bytes.size()) == 0);
  };
  switch (kind) {
    case FieldKind::String:
    case FieldKind::Bytes:
      return sameBytes();
    case FieldKind::Enum:
      return named == b.named && (named ? bits == b.bits : extra == b.extra);
    case FieldKind::Flags:
      return bits == b.bits && extra == b.extra;
    case FieldKind::Array:
    case FieldKind::Struct:
      if (items.size() != b.items.size()) {
        return false;
      }
      for (size_t i = 0; i < items.size(); i++) {
        if (items[i] != b.items[i]) {
          return false;
        }
      }
      return true;
    case FieldKind::Unknown:
      return bits == b.bits && extra == b.extra && sameBytes();
    default:
      return bits == b.bits;
  }
}

/* ---- Reading ---- */

/* Reads the current level's present elements into `items`, sized to the level. */
static bool readLevel(RecordReader &r, ValueList<Value> &items)
{
  while (r.next()) {
    if (!readElement(r, items[size_t(r.index())])) {
      return false;
    }
  }
  return !r.failed();
}

static bool sizeLevel(RecordReader &r, Value &v, bool isArray, uint64_t count)
{
  if (!r.charge(count * sizeof(Value))) {
    return false;
  }
  if (!(isArray ? v.setArray(size_t(count)) : v.setStruct(size_t(count)))) {
    r.fail(kOutOfMemory);
    return false;
  }
  return true;
}

bool readElement(RecordReader &r, Value &out)
{
  const FieldType t = r.type();
  if (r.failed() || !t.valid()) {
    return false;
  }
  Value v;
  bool ok = true;
  switch (t.kind()) {
    case FieldKind::Bool:
      v.setBool(r.readBool());
      break;
    /* a read value always fits its kind */
    case FieldKind::I8:
      (void)v.setInt(FieldKind::I8, r.readI8());
      break;
    case FieldKind::I16:
      (void)v.setInt(FieldKind::I16, r.readI16());
      break;
    case FieldKind::I32:
      (void)v.setInt(FieldKind::I32, r.readI32());
      break;
    case FieldKind::I64:
      (void)v.setInt(FieldKind::I64, r.readI64());
      break;
    case FieldKind::U8:
      (void)v.setUInt(FieldKind::U8, r.readU8());
      break;
    case FieldKind::U16:
      (void)v.setUInt(FieldKind::U16, r.readU16());
      break;
    case FieldKind::U32:
      (void)v.setUInt(FieldKind::U32, r.readU32());
      break;
    case FieldKind::U64:
      (void)v.setUInt(FieldKind::U64, r.readU64());
      break;
    case FieldKind::F32:
      v.setF32(r.readF32());
      break;
    case FieldKind::F64:
      v.setF64(r.readF64());
      break;
    case FieldKind::String: {
      const std::string_view s = r.readString();
      ok = r.charge(s.size()) && v.setString(s);
      break;
    }
    case FieldKind::Bytes: {
      const util::span<const uint8_t> b = r.readBytes();
      ok = r.charge(b.size()) && v.setBytes(b);
      break;
    }
    case FieldKind::Ref:
      v.setRef(r.readRef());
      break;
    case FieldKind::Enum: {
      const EnumValue e = r.readEnum();
      if (e.named) {
        v.setEnumItem(e.item);
      }
      else {
        v.setEnumValue(e.value);
      }
      break;
    }
    case FieldKind::Flags: {
      const FlagsValue f = r.readFlags();
      v.setFlags(f.mask, f.unnamed);
      break;
    }
    case FieldKind::Array: {
      const uint64_t n = r.beginArray();
      ok = !r.failed() && sizeLevel(r, v, true, n) && readLevel(r, v.items);
      r.endArray();
      break;
    }
    case FieldKind::Struct: {
      r.beginStruct();
      ok = !r.failed() && sizeLevel(r, v, false, r.levelCount()) && readLevel(r, v.items);
      r.endStruct();
      break;
    }
    case FieldKind::Unknown: {
      const Skipped s = r.skip();
      ok = r.charge(s.bytes.size()) && v.setKept(s.bytes, s.refs, s.firstRef);
      break;
    }
  }
  if (!ok && !r.failed()) {
    r.fail(kOutOfMemory); /* only an allocation fails without failing the reader */
  }
  if (r.failed()) {
    return false;
  }
  out = std::move(v);
  return true;
}

bool readValue(const RecordType &type, util::span<const uint8_t> record, Value &out, ChargeFn charge, const char **err)
{
  RecordReader r(type, record, std::move(charge));
  Value root;
  if (!r.failed() && sizeLevel(r, root, false, r.levelCount())) {
    readLevel(r, root.items);
  }
  if (!r.finish()) {
    if (err) {
      *err = r.error();
    }
    return false;
  }
  out = std::move(root);
  return true;
}

/* ---- Writing ---- */

/* The presence of a level's elements, into `out`; the error, or null. Uses
 * tryAlloc, so a huge tree fails here instead of aborting. */
static const char *presenceOf(const Value &v, bool absentAllowed, ValueList<bool> &out)
{
  if (!out.resize(v.items.size())) {
    return kOutOfMemory;
  }
  for (size_t i = 0; i < v.items.size(); i++) {
    if (!v.items[i].present && !absentAllowed) {
      return "record: an absent item in an array whose items can't be absent";
    }
    out[i] = v.items[i].present;
  }
  return nullptr;
}

bool writeElement(RecordWriter &w, FieldType t, const Value &v, const RefFn &onRef)
{
  if (w.failed()) {
    return false;
  }
  if (!v.present || !t.valid()) {
    w.fail("record: an absent value written as present");
    return false;
  }
  if (v.kind == FieldKind::Unknown) {
    w.raw(util::span<const uint8_t>(v.bytes.data(), v.bytes.size()), v.extra);
    if (!w.failed() && v.extra && onRef) {
      onRef(v.bits, v.extra);
    }
    return !w.failed();
  }
  if (v.kind != t.kind()) {
    w.fail(kWrongKind);
    return false;
  }
  if (!bitsInRange(v)) {
    w.fail(kOutOfRange);
    return false;
  }
  switch (v.kind) {
    case FieldKind::Bool:
      w.writeBool(v.bits != 0);
      break;
    case FieldKind::I8:
      w.writeI8(int8_t(v.bits));
      break;
    case FieldKind::I16:
      w.writeI16(int16_t(v.bits));
      break;
    case FieldKind::I32:
      w.writeI32(int32_t(v.bits));
      break;
    case FieldKind::I64:
      w.writeI64(int64_t(v.bits));
      break;
    case FieldKind::U8:
      w.writeU8(uint8_t(v.bits));
      break;
    case FieldKind::U16:
      w.writeU16(uint16_t(v.bits));
      break;
    case FieldKind::U32:
      w.writeU32(uint32_t(v.bits));
      break;
    case FieldKind::U64:
      w.writeU64(v.bits);
      break;
    case FieldKind::F32:
      w.writeF32(v.asF32());
      break;
    case FieldKind::F64:
      w.writeF64(v.asF64());
      break;
    case FieldKind::String:
      w.writeString(v.str());
      break;
    case FieldKind::Bytes:
      w.writeBytes(util::span<const uint8_t>(v.bytes.data(), v.bytes.size()));
      break;
    case FieldKind::Ref:
      w.writeRef();
      if (!w.failed() && onRef) {
        onRef(v.bits, 1);
      }
      break;
    case FieldKind::Enum:
      if (!v.named) {
        w.writeEnumValue(int64_t(v.extra));
      }
      else if (v.bits > 0xffffffffull) {
        w.fail("record: an Enum item past its items");
      }
      else {
        w.writeEnumItem(uint32_t(v.bits));
      }
      break;
    case FieldKind::Flags:
      w.writeFlags(v.bits, v.extra);
      break;
    case FieldKind::Array:
    case FieldKind::Struct: {
      const bool isArray = v.kind == FieldKind::Array;
      ValueList<bool> present;
      if (const char *e = presenceOf(v, !isArray || t.itemsCanBeAbsent(), present)) {
        w.fail(e);
        break;
      }
      const util::span<const bool> p(present.data(), present.size());
      if (isArray) {
        w.beginArray(v.items.size(), t.itemsCanBeAbsent() ? p : util::span<const bool>());
      }
      else {
        if (v.items.size() != size_t(t.fieldCount())) {
          w.fail("record: a Struct value with the wrong number of fields");
          break;
        }
        w.beginStruct(p);
      }
      for (size_t i = 0; i < v.items.size() && !w.failed(); i++) {
        if (v.items[i].present) {
          writeElement(w, isArray ? t.item() : t.field(int(i)).type(), v.items[i], onRef);
        }
      }
      if (isArray) {
        w.endArray();
      }
      else {
        w.endStruct();
      }
      break;
    }
    case FieldKind::Unknown:
      break;
  }
  return !w.failed();
}

bool writeValue(const RecordType &type, const Value &record, RecordSink &sink, const RefFn &onRef, const char **err)
{
  ValueList<bool> present;
  const bool shaped = record.present && record.kind == FieldKind::Struct &&
                      record.items.size() == size_t(type.fieldCount());
  const char *e = shaped ? presenceOf(record, true, present)
                         : "record: the record's value isn't a Struct of the type's fields";
  if (e) {
    if (err) {
      *err = e;
    }
    return false;
  }
  RecordWriter w(type, sink, util::span<const bool>(present.data(), present.size()));
  const FieldType root = type.root();
  for (size_t i = 0; i < record.items.size() && !w.failed(); i++) {
    if (record.items[i].present) {
      writeElement(w, root.field(int(i)).type(), record.items[i], onRef);
    }
  }
  if (!w.finish()) {
    if (err) {
      *err = w.error();
    }
    return false;
  }
  return true;
}

} // namespace litestl::io
