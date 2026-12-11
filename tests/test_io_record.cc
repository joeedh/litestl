#include "../io/record.h"
#include "../util/vector.h"

#include "splitmix64.h"
#include "test_harness.h"

#include <cmath>
#include <cstring>
#include <string_view>

test_init;

using namespace litestl;
using namespace litestl::io;

using Bytes = util::Vector<uint8_t, 64>;
using Flags = util::Vector<bool, 8>;

static util::span<const uint8_t> view(const Bytes &b)
{
  return {b.data(), b.size()};
}

static util::span<const bool> view(const Flags &b)
{
  return {b.data(), b.size()};
}

static void putVarint(Bytes &out, uint64_t v)
{
  while (v >= 0x80) {
    out.append(uint8_t(v | 0x80));
    v >>= 7;
  }
  out.append(uint8_t(v));
}

static bool sameBytes(util::span<const uint8_t> a, util::span<const uint8_t> b)
{
  return a.size() == b.size() && (a.empty() || memcmp(a.data(), b.data(), a.size()) == 0);
}

static RecordType build(TypeBuilder &b)
{
  RecordType t;
  const char *err = nullptr;
  if (!b.finish(t, &err)) {
    fprintf(stderr, "finish failed: %s\n", err ? err : "?");
    test_assert(false);
  }
  return t;
}

static bool refused(TypeBuilder &b, const char *expect)
{
  RecordType t;
  const char *err = nullptr;
  const bool ok = b.finish(t, &err);
  if (ok || !err || std::string_view(err) != expect) {
    fprintf(stderr, "expected \"%s\", got %s\n", expect, ok ? "success" : (err ? err : "no message"));
    return false;
  }
  return true;
}

static bool readType(util::span<const uint8_t> bytes, RecordType &out, const char **err = nullptr)
{
  return RecordType::read(bytes, out, nullptr, err);
}

/* ---- every field type ---- */

static RecordType everyType()
{
  static const uint8_t meta[] = {1, 2, 3};
  TypeBuilder b("Every");
  b.field("b", meta).scalar(FieldKind::Bool);
  b.field("i8").scalar(FieldKind::I8);
  b.field("i16").scalar(FieldKind::I16);
  b.field("i32").scalar(FieldKind::I32);
  b.field("i64").scalar(FieldKind::I64);
  b.field("u8").scalar(FieldKind::U8);
  b.field("u16").scalar(FieldKind::U16);
  b.field("u32").scalar(FieldKind::U32);
  b.field("u64").scalar(FieldKind::U64);
  b.field("f32").scalar(FieldKind::F32);
  b.field("f64").scalar(FieldKind::F64);
  b.field("s").scalar(FieldKind::String);
  b.field("bytes").scalar(FieldKind::Bytes);
  b.field("fixed").fixedArray(3).scalar(FieldKind::F64);
  b.field("list").array(true).scalar(FieldKind::I32);
  b.field("ptr").beginStruct();
  b.field("block").ref();
  b.field("name").scalar(FieldKind::String);
  b.endStruct();
  b.field("r").ref();
  b.field("e").enumOf({"red", "green"});
  b.field("fl").flagsOf({"a", "b", "c"});
  b.field("noItems").flagsOf(util::span<const std::string_view>());
  b.field("absent").scalar(FieldKind::I64);
  b.field("ptrs").array().beginStruct();
  b.field("block").ref();
  b.endStruct();
  b.field("s").scalar(FieldKind::F64); /* a name twice is allowed */
  return build(b);
}

static const int kEveryFields = 23;

static Bytes writeEvery(const RecordType &t, bool enumByValue)
{
  Bytes out;
  VectorSink sink(out);
  bool present[kEveryFields];
  for (bool &p : present) {
    p = true;
  }
  present[20] = false; /* "absent" */
  RecordWriter w(t, sink, util::span<const bool>(present, kEveryFields));
  w.writeBool(true);
  w.writeI8(-5);
  w.writeI16(-300);
  w.writeI32(-70000);
  w.writeI64(-(int64_t(1) << 40));
  w.writeU8(200);
  w.writeU16(60000);
  w.writeU32(4000000000u);
  w.writeU64(~uint64_t(0));
  w.writeF32(1.5f);
  w.writeF64(-0.0);
  w.writeString("hello");
  const uint8_t raw[] = {0, 255};
  w.writeBytes(raw);
  w.beginArray(3);
  w.writeF64(1);
  w.writeF64(2);
  w.writeF64(3);
  w.endArray();
  const bool listPresent[] = {true, false, true, true, false};
  w.beginArray(5, listPresent);
  w.writeI32(10);
  w.writeI32(30);
  w.writeI32(40);
  w.endArray();
  const bool both[] = {true, true};
  w.beginStruct(both);
  w.writeRef();
  w.writeString("cube");
  w.endStruct();
  w.writeRef();
  if (enumByValue) {
    w.writeEnumValue(-77);
  }
  else {
    w.writeEnumItem(1);
  }
  w.writeFlags(5, 0x100);
  w.writeFlags(0, 7);
  w.beginArray(2);
  const bool one[] = {true};
  w.beginStruct(one);
  w.writeRef();
  w.endStruct();
  w.beginStruct(one);
  w.writeRef();
  w.endStruct();
  w.endArray();
  w.writeF64(2.0);
  test_assert(w.finish() && w.refCount() == 4);
  return out;
}

static void test_every_type()
{
  RecordType t = everyType();
  test_assert(t.valid() && t.name() == "Every" && t.fieldCount() == kEveryFields);
  test_assert(t.field(0).meta().size() == 3 && t.field(0).meta()[2] == 3);
  test_assert(t.field(11).name() == "s" && t.field(22).name() == "s");
  test_assert(t.field(13).type().fixedCount() && t.field(13).type().count() == 3);
  test_assert(t.field(14).type().itemsCanBeAbsent() && t.field(14).type().item().kind() == FieldKind::I32);
  test_assert(t.field(15).type().fieldCount() == 2 && t.field(15).type().field(1).name() == "name");
  test_assert(t.field(17).type().itemCount() == 2 && t.field(17).type().itemName(1) == "green");
  test_assert(t.field(19).type().itemCount() == 0);

  /* the type's bytes read back to an equal type; copies are equal */
  RecordType t2;
  test_assert(readType(t.bytes(), t2) && t2 == t);
  RecordType t3 = t2;
  test_assert(t3 == t && t3.field(15).type().field(0).name() == "block");
  RecordType t4 = static_cast<RecordType &&>(t3);
  test_assert(t4 == t && !t3.valid());

  for (int byValue = 0; byValue < 2; byValue++) {
    Bytes rec = writeEvery(t, byValue != 0);
    RecordReader r(t2, view(rec));
    test_assert(r.levelCount() == kEveryFields && r.isPresent(19) && !r.isPresent(20));
    test_assert(r.next() && r.field().name() == "b" && r.readBool());
    test_assert(r.next() && r.readI8() == -5);
    test_assert(r.next() && r.readI16() == -300);
    test_assert(r.next() && r.readI32() == -70000);
    test_assert(r.next() && r.readI64() == -(int64_t(1) << 40));
    test_assert(r.next() && r.readU8() == 200);
    test_assert(r.next() && r.readU16() == 60000);
    test_assert(r.next() && r.readU32() == 4000000000u);
    test_assert(r.next() && r.readU64() == ~uint64_t(0));
    test_assert(r.next() && r.readF32() == 1.5f);
    test_assert(r.next());
    const double nz = r.readF64();
    test_assert(nz == 0.0 && std::signbit(nz));
    test_assert(r.next() && r.readString() == "hello");
    test_assert(r.next());
    util::span<const uint8_t> bs = r.readBytes();
    test_assert(bs.size() == 2 && bs[0] == 0 && bs[1] == 255);
    test_assert(r.next() && r.beginArray() == 3);
    double sum = 0;
    while (r.next()) {
      sum += r.readF64();
    }
    r.endArray();
    test_assert(sum == 6);
    test_assert(r.next() && r.beginArray() == 5);
    test_assert(r.next() && r.index() == 0 && r.readI32() == 10);
    test_assert(r.next() && r.index() == 2 && r.readI32() == 30);
    test_assert(r.next() && r.index() == 3 && r.readI32() == 40);
    test_assert(!r.next());
    r.endArray();
    test_assert(r.next() && r.field().name() == "ptr");
    r.beginStruct();
    test_assert(r.next() && r.readRef() == 0);
    test_assert(r.next() && r.readString() == "cube");
    r.endStruct();
    test_assert(r.next() && r.readRef() == 1);
    test_assert(r.next());
    const EnumValue e = r.readEnum();
    test_assert(byValue ? (!e.named && e.value == -77) : (e.named && e.item == 1));
    test_assert(r.next());
    const FlagsValue fl = r.readFlags();
    test_assert(fl.mask == 5 && fl.unnamed == 0x100);
    test_assert(r.next());
    const FlagsValue none = r.readFlags();
    test_assert(none.mask == 0 && none.unnamed == 7);
    test_assert(r.next() && r.field().name() == "ptrs" && r.index() == 21); /* "absent" isn't visited */
    test_assert(r.beginArray() == 2);
    test_assert(r.next());
    r.beginStruct();
    test_assert(r.next() && r.readRef() == 2);
    r.endStruct();
    test_assert(r.next());
    r.beginStruct();
    test_assert(r.next() && r.readRef() == 3);
    r.endStruct();
    r.endArray();
    test_assert(r.next() && r.readF64() == 2.0);
    test_assert(!r.next());
    test_assert(r.finish() && r.refCount() == 4);
  }

  /* a reader that reads nothing still checks the whole record, and counts its Refs */
  Bytes rec = writeEvery(t, false);
  RecordReader skipAll(t, view(rec));
  test_assert(skipAll.finish() && skipAll.refCount() == 4);
  /* reading the wrong kind fails, stickily */
  RecordReader wrong(t, view(rec));
  test_assert(wrong.next());
  wrong.readI32();
  test_assert(wrong.failed() && std::string_view(wrong.error()) == "record: the wrong kind for the element");
  test_assert(!wrong.next() && !wrong.finish());
  test_assert(wrong.levelCount() == 0 && !wrong.isPresent(0) && wrong.index() == 0 && !wrong.type().valid());
}

/* ---- types that are refused ---- */

static void test_type_limits()
{
  {
    TypeBuilder b("T");
    b.field("x").array().ref();
    test_assert(refused(b, "record: an array item that takes no bytes"));
  }
  {
    TypeBuilder b("T");
    b.field("x").array(true).ref(); /* one bit for an absent item isn't enough */
    test_assert(refused(b, "record: an array item that takes no bytes"));
  }
  {
    TypeBuilder b("T");
    b.field("x").array().beginStruct().endStruct();
    test_assert(refused(b, "record: an array item that takes no bytes"));
  }
  {
    TypeBuilder b("T");
    b.field("x").fixedArray(4).fixedArray(0).scalar(FieldKind::U8);
    test_assert(refused(b, "record: an array item that takes no bytes"));
  }
  {
    /* as fields, not items, they are fine */
    TypeBuilder b("T");
    b.field("a").ref();
    b.field("b").beginStruct().endStruct();
    b.field("c").fixedArray(0).scalar(FieldKind::U8);
    b.field("d").array().beginStruct();
    b.field("r").ref();
    b.endStruct();
    RecordType t = build(b);
    test_assert(t.fieldCount() == 4);
  }
  /* nesting: the top level is depth 1, each Struct or Array one more */
  for (int structs = 30; structs <= 32; structs++) {
    TypeBuilder b("T");
    for (int i = 0; i < structs; i++) {
      b.field("s").beginStruct();
    }
    b.field("x").scalar(FieldKind::U8);
    for (int i = 0; i < structs; i++) {
      b.endStruct();
    }
    if (structs < 32) {
      build(b);
    }
    else {
      test_assert(refused(b, "record: type nested too deep"));
    }
  }
  for (int arrays = 31; arrays <= 32; arrays++) {
    TypeBuilder b("T");
    b.field("a");
    for (int i = 0; i < arrays; i++) {
      b.array();
    }
    b.scalar(FieldKind::U8);
    if (arrays < 32) {
      build(b);
    }
    else {
      test_assert(refused(b, "record: type nested too deep"));
    }
  }
  /* Flags: at most 64 items; none is fine */
  {
    static char names[65][4];
    std::string_view items[65];
    for (int i = 0; i < 65; i++) {
      snprintf(names[i], sizeof(names[i]), "f%d", i);
      items[i] = names[i];
    }
    TypeBuilder ok("T");
    ok.field("f").flagsOf(util::span<const std::string_view>(items, 64));
    RecordType t = build(ok);
    test_assert(t.field(0).type().itemCount() == 64);
    TypeBuilder no("T");
    no.field("f").flagsOf(util::span<const std::string_view>(items, 65));
    test_assert(refused(no, "record: too many Flags items"));
  }
  /* names */
  {
    TypeBuilder b("T");
    b.field("").scalar(FieldKind::U8);
    test_assert(refused(b, "record: bad field name length"));
    TypeBuilder c("");
    test_assert(refused(c, "record: bad type name length"));
    TypeBuilder d("T");
    d.field("e").enumOf({"a", ""});
    test_assert(refused(d, "record: bad item name length"));
    static uint8_t big[kMaxMetaBytes + 1];
    TypeBuilder m("T");
    m.field("m", util::span<const uint8_t>(big, kMaxMetaBytes)).scalar(FieldKind::U8);
    build(m);
    TypeBuilder m2("T");
    m2.field("m", util::span<const uint8_t>(big, kMaxMetaBytes + 1)).scalar(FieldKind::U8);
    test_assert(refused(m2, "record: field meta too long"));
  }
  /* builder misuse */
  {
    TypeBuilder b("T");
    b.field("a");
    b.field("b").scalar(FieldKind::U8);
    test_assert(refused(b, "record: a field without a type"));
    TypeBuilder c("T");
    c.scalar(FieldKind::U8);
    test_assert(refused(c, "record: a field type with no field"));
    TypeBuilder d("T");
    d.field("s").beginStruct();
    test_assert(refused(d, "record: a Struct was not ended"));
    TypeBuilder e("T");
    e.field("a").unknown(3, {});
    test_assert(refused(e, "record: not a tag after this version"));
    TypeBuilder f("T");
    f.field("a").scalar(FieldKind::Array);
    test_assert(refused(f, "record: not a scalar kind"));
  }
  /* byte forms a builder can't make */
  {
    TypeBuilder b("T");
    b.field("x").scalar(FieldKind::U8);
    RecordType t = build(b);
    const util::span<const uint8_t> good = t.bytes();
    /* 01 'T' 01 'x' 00 tag */
    test_assert(good.size() == 8 && good[0] == kRecordTypeFormat && good[7] == uint8_t(FieldKind::U8));
    auto refusedBytes = [&](Bytes bytes, const char *expect) {
      RecordType o = t; /* left unchanged on failure */
      const char *err = nullptr;
      const bool ok = readType(view(bytes), o, &err);
      if (ok || std::string_view(err) != expect) {
        fprintf(stderr, "expected \"%s\", got %s\n", expect, ok ? "success" : err);
        return false;
      }
      return o == t;
    };
    Bytes bad;
    for (uint8_t c : good) {
      bad.append(c);
    }
    bad.append(0);
    test_assert(refusedBytes(bad, "record: bytes after the type"));
    bad.pop_back();
    bad[7] = 0;
    test_assert(refusedBytes(bad, "record: field type tag 0"));
    bad[7] = uint8_t(FieldKind::U8);
    bad[0] = 2;
    test_assert(refusedBytes(bad, "record: unknown type format"));
    bad[0] = kRecordTypeFormat;
    /* a field count of 1 as two bytes */
    Bytes nm;
    nm.append(kRecordTypeFormat);
    putVarint(nm, 1);
    nm.append('T');
    nm.append(0x81);
    nm.append(0x00);
    nm.append(1);
    nm.append('x');
    nm.append(0);
    nm.append(uint8_t(FieldKind::U8));
    test_assert(refusedBytes(nm, "record: varint not minimal"));
    /* an array mode with an unknown bit */
    Bytes am;
    for (int i = 0; i < 7; i++) {
      am.append(good[i]);
    }
    am.append(uint8_t(FieldKind::Array));
    am.append(4);
    am.append(uint8_t(FieldKind::U8));
    test_assert(refusedBytes(am, "record: bad array mode"));
    /* a field count past the bytes */
    Bytes fc;
    for (int i = 0; i < 3; i++) {
      fc.append(good[i]);
    }
    putVarint(fc, 1000);
    test_assert(refusedBytes(fc, "record: field count past the bytes left"));
    /* a varint of 11 bytes */
    Bytes lv;
    for (int i = 0; i < 3; i++) {
      lv.append(good[i]);
    }
    for (int i = 0; i < 10; i++) {
      lv.append(0xff);
    }
    lv.append(1);
    test_assert(refusedBytes(lv, "record: varint too long"));
  }
  /* every truncation of a rich type fails */
  {
    RecordType t = everyType();
    const util::span<const uint8_t> b = t.bytes();
    for (size_t n = 0; n < b.size(); n++) {
      RecordType o;
      test_assert(!readType(b.first(n), o) && !o.valid());
    }
  }
}

/* ---- records that are refused ---- */

static void test_record_limits()
{
  RecordType every = everyType();
  Bytes rec = writeEvery(every, false);
  /* a truncation at every byte fails */
  for (size_t n = 0; n < rec.size(); n++) {
    RecordReader r(every, view(rec).first(n));
    test_assert(!r.finish());
  }
  /* a byte more fails */
  {
    Bytes more = rec;
    more.append(0);
    RecordReader r(every, view(more));
    test_assert(!r.finish() && std::string_view(r.error()) == "record: bytes after the record");
  }

  TypeBuilder lb("L");
  lb.field("list").array().scalar(FieldKind::U8);
  RecordType list = build(lb);
  TypeBuilder ab("A");
  ab.field("list").array(true).scalar(FieldKind::U8);
  RecordType absent = build(ab);

  /* a count past the bytes left */
  {
    Bytes b;
    b.append(1);
    putVarint(b, 1000);
    b.append(1);
    b.append(2);
    b.append(3);
    RecordReader r(list, view(b));
    test_assert(r.next() && r.beginArray() == 0 && r.failed());
    test_assert(std::string_view(r.error()) == "record: array count past the bytes left");
  }
  /* exactly the bytes left, then one more */
  {
    Bytes b;
    b.append(1);
    putVarint(b, 3);
    b.append(1);
    b.append(2);
    b.append(3);
    RecordReader r(list, view(b));
    test_assert(r.next() && r.beginArray() == 3);
    test_assert(r.finish());
    b[1] = 4;
    RecordReader r2(list, view(b));
    test_assert(!r2.finish());
  }
  /* absent items: eight times the bytes left, all absent, and one more */
  {
    const int left = 4;
    Bytes b;
    b.append(1);
    putVarint(b, 8 * left);
    for (int i = 0; i < left; i++) {
      b.append(0);
    }
    RecordReader r(absent, view(b));
    test_assert(r.next() && r.beginArray() == 8 * left && !r.next());
    r.endArray();
    test_assert(r.finish());
    Bytes c;
    c.append(1);
    putVarint(c, 8 * left + 1);
    for (int i = 0; i < left; i++) {
      c.append(0);
    }
    RecordReader r2(absent, view(c));
    test_assert(!r2.finish() && std::string_view(r2.error()) == "record: array count past the bytes left");
  }
  /* a var count past the limit */
  {
    Bytes b;
    b.append(1);
    putVarint(b, kMaxArrayCount + 1);
    RecordReader r(absent, view(b));
    test_assert(!r.finish() && std::string_view(r.error()) == "record: array count past the limit");
  }
  /* presence bits past the field count, a Bool of 2, an Enum past its items, a Flags bit past its items */
  {
    TypeBuilder b("P");
    b.field("a").scalar(FieldKind::Bool);
    b.field("e").enumOf({"x"});
    b.field("f").flagsOf({"x", "y"});
    RecordType t = build(b);
    auto fails = [&](std::initializer_list<uint8_t> bytes, const char *expect) {
      Bytes v;
      for (uint8_t c : bytes) {
        v.append(c);
      }
      RecordReader r(t, view(v));
      const bool ok = r.finish();
      if (ok || std::string_view(r.error()) != expect) {
        fprintf(stderr, "expected \"%s\", got %s\n", expect, ok ? "success" : r.error());
        return false;
      }
      return true;
    };
    test_assert(fails({0x08}, "record: presence bits past the count"));
    test_assert(fails({0x01, 2}, "record: a Bool other than 0 or 1"));
    test_assert(fails({0x02, 2}, "record: an Enum item past its items"));
    test_assert(fails({0x04, 4, 0}, "record: a Flags bit past its items"));
    Bytes ok;
    ok.append(0x07);
    ok.append(1);
    ok.append(1);
    ok.append(3);
    ok.append(0x80);
    ok.append(0x01);
    RecordReader r(t, view(ok));
    test_assert(r.finish());
  }
}

/* ---- the sink ---- */

static void test_sink_refuses()
{
  RecordType t = everyType();
  const Bytes full = writeEvery(t, false);
  for (size_t limit = 0; limit <= full.size(); limit++) {
    Bytes out;
    VectorSink sink(out, limit);
    bool present[kEveryFields];
    for (bool &p : present) {
      p = true;
    }
    present[20] = false;
    /* the same calls as writeEvery, through a sink with a limit */
    RecordWriter w(t, sink, util::span<const bool>(present, kEveryFields));
    w.writeBool(true);
    w.writeI8(-5);
    w.writeI16(-300);
    w.writeI32(-70000);
    w.writeI64(-(int64_t(1) << 40));
    w.writeU8(200);
    w.writeU16(60000);
    w.writeU32(4000000000u);
    w.writeU64(~uint64_t(0));
    w.writeF32(1.5f);
    w.writeF64(-0.0);
    w.writeString("hello");
    const uint8_t raw[] = {0, 255};
    w.writeBytes(raw);
    w.beginArray(3);
    for (int i = 1; i <= 3; i++) {
      w.writeF64(i);
    }
    w.endArray();
    const bool listPresent[] = {true, false, true, true, false};
    w.beginArray(5, listPresent);
    w.writeI32(10);
    w.writeI32(30);
    w.writeI32(40);
    w.endArray();
    const bool both[] = {true, true};
    w.beginStruct(both);
    w.writeRef();
    w.writeString("cube");
    w.endStruct();
    w.writeRef();
    w.writeEnumItem(1);
    w.writeFlags(5, 0x100);
    w.writeFlags(0, 7);
    w.beginArray(2);
    const bool one[] = {true};
    for (int i = 0; i < 2; i++) {
      w.beginStruct(one);
      w.writeRef();
      w.endStruct();
    }
    w.endArray();
    w.writeF64(2.0);
    const bool ok = w.finish();
    if (limit < full.size()) {
      test_assert(!ok && std::string_view(w.error()) == "record: the sink refused a write" && out.size() <= limit);
    }
    else {
      test_assert(ok && sameBytes(view(out), view(full)));
    }
  }
}

/* ---- writer misuse ---- */

static void test_writer_misuse()
{
  TypeBuilder b("W");
  b.field("a").scalar(FieldKind::I32);
  b.field("fixed").fixedArray(2).scalar(FieldKind::U8);
  b.field("e").enumOf({"x"});
  b.field("f").flagsOf({"x"});
  b.field("r").ref();
  RecordType t = build(b);
  const bool all[] = {true, true, true, true, true};
  auto expect = [](RecordWriter &w, const char *msg) {
    const bool ok = w.finish();
    if (ok || std::string_view(w.error()) != msg) {
      fprintf(stderr, "expected \"%s\", got %s\n", msg, ok ? "success" : w.error());
      return false;
    }
    return true;
  };
  Bytes out;
  {
    VectorSink s(out);
    RecordWriter w(t, s, util::span<const bool>(all, 4));
    test_assert(expect(w, "record: presence doesn't match the count"));
  }
  {
    VectorSink s(out);
    RecordWriter w(t, s, all);
    w.writeI64(1);
    test_assert(expect(w, "record: the wrong kind for the element"));
  }
  {
    VectorSink s(out);
    RecordWriter w(t, s, all);
    w.writeI32(1);
    test_assert(expect(w, "record: a present element was not written"));
  }
  {
    VectorSink s(out);
    RecordWriter w(t, s, all);
    w.writeI32(1);
    w.beginArray(3);
    test_assert(expect(w, "record: an array count other than its fixed count"));
  }
  {
    VectorSink s(out);
    RecordWriter w(t, s, all);
    w.writeI32(1);
    w.beginArray(2);
    w.writeU8(1);
    w.endArray();
    /* a level closed early fails at once, though the rest is written in full */
    test_assert(w.failed());
    w.writeEnumItem(0);
    w.writeFlags(1, 0);
    w.writeRef();
    test_assert(expect(w, "record: a present element was not written"));
    const bool one[] = {true};
    TypeBuilder sb("S");
    sb.field("s").beginStruct();
    sb.field("x").scalar(FieldKind::U8);
    sb.endStruct();
    RecordType st = build(sb);
    VectorSink s2(out);
    RecordWriter w2(st, s2, one);
    w2.beginStruct(one);
    w2.endStruct();
    test_assert(expect(w2, "record: a present element was not written"));
  }
  {
    VectorSink s(out);
    RecordWriter w(t, s, all);
    w.writeI32(1);
    w.beginArray(2);
    w.writeU8(1);
    w.writeU8(2);
    w.writeU8(3);
    test_assert(expect(w, "record: no present element left to write"));
  }
  {
    VectorSink s(out);
    RecordWriter w(t, s, all);
    w.writeI32(1);
    w.beginArray(2);
    w.writeU8(1);
    w.writeU8(2);
    w.endArray();
    w.writeEnumItem(1);
    test_assert(expect(w, "record: an Enum item past its items"));
  }
  {
    VectorSink s(out);
    RecordWriter w(t, s, all);
    w.writeI32(1);
    w.beginArray(2);
    w.writeU8(1);
    w.writeU8(2);
    w.endArray();
    w.writeEnumItem(0);
    w.writeFlags(2, 0);
    test_assert(expect(w, "record: a Flags bit past its items"));
  }
  {
    /* raw: the bytes must be one value of the element's type, with its Ref count */
    VectorSink s(out);
    RecordWriter w(t, s, all);
    const uint8_t four[] = {1, 2, 3, 4};
    w.raw(four, 0);
    w.beginArray(2);
    w.writeU8(1);
    w.writeU8(2);
    w.endArray();
    const uint8_t item[] = {1};
    w.raw(item, 0);
    w.writeFlags(1, 0);
    w.raw({}, 1);
    test_assert(w.finish() && w.refCount() == 1);
    VectorSink s2(out);
    RecordWriter w2(t, s2, all);
    w2.raw(util::span<const uint8_t>(four, 3), 0);
    test_assert(expect(w2, "record: raw bytes don't fit the element"));
    VectorSink s3(out);
    RecordWriter w3(t, s3, all);
    w3.raw(four, 1);
    test_assert(expect(w3, "record: raw bytes don't fit the element"));
  }
  {
    VectorSink s(out);
    const bool none[] = {false, false, false, false, false};
    RecordWriter w(t, s, none);
    w.endStruct();
    test_assert(expect(w, "record: endStruct outside a Struct"));
  }
}

/* ---- types of a later version ---- */

static void test_unknown_types()
{
  const uint8_t body[] = {9, 9};
  const uint8_t one[] = {1};
  TypeBuilder b("U");
  b.field("a").ref();
  b.field("u").unknown(200, body);
  b.field("list").array().unknown(201, {});
  b.field("st").beginStruct();
  b.field("x").ref();
  b.field("u2").unknown(202, one);
  b.endStruct();
  b.field("opt").array(true).unknown(255, {});
  b.field("z").ref();
  RecordType t = build(b);
  test_assert(t.field(1).type().kind() == FieldKind::Unknown && t.field(1).type().tag() == 200);
  test_assert(!t.field(1).type().known() && sameBytes(t.field(1).type().body(), body));
  test_assert(t.field(2).type().item().tag() == 201);

  /* "a later writer": each unknown value is its length, its Ref count and its bytes */
  auto value = [](uint64_t len, uint64_t refs, uint8_t fill) {
    Bytes v;
    putVarint(v, len);
    putVarint(v, refs);
    for (uint64_t i = 0; i < len; i++) {
      v.append(fill);
    }
    return v;
  };
  Bytes rec;
  {
    VectorSink s(rec);
    const bool all[] = {true, true, true, true, true, true};
    RecordWriter w(t, s, all);
    w.writeRef();                 /* 0 */
    w.raw(view(value(3, 2, 7)), 2); /* 1, 2 */
    w.beginArray(2);
    w.raw(view(value(1, 1, 5)), 1); /* 3 */
    w.raw(view(value(1, 1, 6)), 1); /* 4 */
    w.endArray();
    const bool both[] = {true, true};
    w.beginStruct(both);
    w.writeRef();                   /* 5 */
    w.raw(view(value(0, 0, 0)), 0);
    w.endStruct();
    const bool some[] = {true, false, true};
    w.beginArray(3, some);
    w.raw(view(value(2, 0, 1)), 0);
    w.raw(view(value(0, 3, 0)), 3); /* 6, 7, 8 */
    w.endArray();
    w.writeRef(); /* 9 */
    test_assert(w.finish() && w.refCount() == 10);
  }

  /* this version reads around them, keeps them and writes them back */
  Skipped kept[7];
  RecordReader r(t, view(rec));
  test_assert(r.next() && r.readRef() == 0);
  test_assert(r.next() && r.type().kind() == FieldKind::Unknown);
  r.readI32(); /* only skip reads an unknown value */
  test_assert(r.failed());
  RecordReader r2(t, view(rec));
  test_assert(r2.next() && r2.readRef() == 0);
  test_assert(r2.next());
  kept[0] = r2.skip();
  test_assert(kept[0].refs == 2 && sameBytes(kept[0].bytes, view(value(3, 2, 7))));
  test_assert(r2.next() && r2.beginArray() == 2);
  test_assert(r2.next());
  kept[1] = r2.skip();
  test_assert(r2.next());
  kept[2] = r2.skip();
  test_assert(!r2.next() && kept[1].refs == 1 && kept[2].refs == 1);
  r2.endArray();
  test_assert(r2.next());
  r2.beginStruct();
  test_assert(r2.next() && r2.readRef() == 5);
  test_assert(r2.next());
  kept[3] = r2.skip();
  r2.endStruct();
  test_assert(r2.next() && r2.beginArray() == 3);
  test_assert(r2.isPresent(0) && !r2.isPresent(1) && r2.isPresent(2));
  test_assert(r2.next() && r2.index() == 0);
  kept[4] = r2.skip();
  test_assert(r2.next() && r2.index() == 2);
  kept[5] = r2.skip();
  test_assert(kept[5].refs == 3);
  test_assert(kept[0].firstRef == 1 && kept[1].firstRef == 3 && kept[2].firstRef == 4 && kept[3].firstRef == 6 &&
              kept[3].refs == 0 && kept[5].firstRef == 6);
  r2.endArray();
  test_assert(r2.next() && r2.readRef() == 9);
  test_assert(r2.finish() && r2.refCount() == 10);

  /* the type is kept as its bytes: copied field by field it is the same type */
  TypeBuilder copy("U");
  for (int i = 0; i < t.fieldCount(); i++) {
    copy.field(t.field(i).name(), t.field(i).meta()).type(t.field(i).type());
  }
  RecordType t2 = build(copy);
  test_assert(t2 == t);

  /* written back from what was kept, the record is the same bytes */
  Bytes back;
  {
    VectorSink s(back);
    const bool all[] = {true, true, true, true, true, true};
    RecordWriter w(t2, s, all);
    w.writeRef();
    w.raw(kept[0].bytes, kept[0].refs);
    w.beginArray(2);
    w.raw(kept[1].bytes, kept[1].refs);
    w.raw(kept[2].bytes, kept[2].refs);
    w.endArray();
    const bool both[] = {true, true};
    w.beginStruct(both);
    w.writeRef();
    w.raw(kept[3].bytes, kept[3].refs);
    w.endStruct();
    const bool some[] = {true, false, true};
    w.beginArray(3, some);
    w.raw(kept[4].bytes, kept[4].refs);
    w.raw(kept[5].bytes, kept[5].refs);
    w.endArray();
    w.writeRef();
    test_assert(w.finish() && w.refCount() == 10);
  }
  test_assert(sameBytes(view(back), view(rec)));

  /* a whole known field, skipped and written back, keeps its Refs too */
  {
    RecordType every = everyType();
    Bytes e = writeEvery(every, false);
    RecordReader er(every, view(e));
    Skipped s;
    for (int i = 0; i < 16; i++) {
      test_assert(er.next());
      s = er.skip(); /* the last is "ptr": a Ref and a String */
    }
    test_assert(s.refs == 1 && er.refCount() == 1);
  }

  /* an unknown value whose length passes the bytes, or whose Ref count passes the limit */
  {
    Bytes bad;
    bad.append(0x02);
    putVarint(bad, 100);
    putVarint(bad, 0);
    RecordReader rb(t, view(bad));
    test_assert(!rb.finish() && std::string_view(rb.error()) == "record: truncated");
    Bytes many;
    many.append(0x02);
    putVarint(many, 0);
    putVarint(many, kMaxRecordRefs + 1);
    RecordReader rm(t, view(many));
    test_assert(!rm.finish() && std::string_view(rm.error()) == "record: too many Refs");
  }
}

/* ---- the budget ---- */

/* ---- views, sharing, and the cursor ---- */

static void test_views_and_sharing()
{
  RecordType a = everyType();
  const FieldType ptr = a.field(15).type();
  const Field name = ptr.field(1);
  RecordType b = static_cast<RecordType &&>(a); /* a view follows the block, not the object */
  test_assert(!a.valid() && ptr.fieldCount() == 2 && name.name() == "name");
  const size_t before = alloc::getMemorySize();
  RecordType c = b; /* a copy shares the block and allocates nothing */
  test_assert(alloc::getMemorySize() == before && c.bytes().data() == b.bytes().data() && c == b);
  b = RecordType();
  test_assert(name.name() == "name" && ptr.field(0).name() == "block");
  {
    util::Vector<RecordType, 1> v;
    v.append(c);
    const FieldType inVector = v[0].field(15).type();
    for (int i = 0; i < 40; i++) {
      v.append(c);
    }
    test_assert(inVector.field(0).name() == "block" && inVector.fieldCount() == 2);
  }
  /* a smaller type read over c: views of the old block stay valid while a copy holds it */
  RecordType keep = c;
  TypeBuilder sb("Small");
  sb.field("x").scalar(FieldKind::U8);
  RecordType small = build(sb);
  test_assert(RecordType::read(small.bytes(), c) && c.fieldCount() == 1);
  test_assert(ptr.fieldCount() == 2 && name.name() == "name" && keep.fieldCount() == kEveryFields);
  /* a reader or writer holds its own share, so a temporary type is fine */
  const Bytes rec = writeEvery(keep, false);
  RecordReader r(everyType(), view(rec));
  test_assert(r.finish() && r.refCount() == 4);
}

static void test_cursor_after_read()
{
  RecordType t = everyType();
  const Bytes rec = writeEvery(t, false);
  RecordReader r(t, view(rec));
  test_assert(r.next() && r.readBool());
  test_assert(r.index() == 0 && r.field().name() == "b" && r.type().kind() == FieldKind::Bool);
  for (int i = 1; i <= 11; i++) {
    test_assert(r.next());
  }
  const Skipped s = r.skip(); /* the String "s" */
  test_assert(s.bytes.size() == 6 && r.index() == 11 && r.field().name() == "s");
  test_assert(r.type().kind() == FieldKind::String);
  test_assert(r.next() && r.next() && r.next() && r.field().name() == "list");
  test_assert(r.beginArray() == 5);
  test_assert(!r.type().valid() && r.index() == 0); /* nothing under the cursor yet */
  test_assert(r.next() && r.readI32() == 10);
  test_assert(r.index() == 0 && r.type().kind() == FieldKind::I32 && !r.field().valid());
  test_assert(r.next());
  r.skip();
  test_assert(r.index() == 2 && r.type().kind() == FieldKind::I32);
  test_assert(r.next() && r.index() == 3);
  test_assert(!r.next() && !r.type().valid());
  r.endArray();
  test_assert(r.index() == 14 && r.field().name() == "list" && r.type().kind() == FieldKind::Array);
  test_assert(r.finish());
}

static void test_budget()
{
  RecordType t = everyType();
  uint64_t charged = 0;
  ChargeFn count = [&](uint64_t n) {
    charged += n;
    return true;
  };
  RecordType a;
  const size_t before = alloc::getMemorySize();
  test_assert(RecordType::read(t.bytes(), a, &count) && charged >= t.bytes().size());
  /* the charge is what the read allocates (the allocator adds its own header) */
  const size_t grew = alloc::getMemorySize() - before;
  test_assert(grew >= charged && grew - charged <= 64);
  const uint64_t need = charged;
  uint64_t left = need - 1;
  ChargeFn tight = [&](uint64_t n) {
    if (n > left) {
      return false;
    }
    left -= n;
    return true;
  };
  RecordType b = t;
  const char *err = nullptr;
  test_assert(!RecordType::read(t.bytes(), b, &tight, &err) && b == t);
  test_assert(std::string_view(err) == "record: over the read budget");

  Bytes rec = writeEvery(t, false);
  RecordReader r(t, view(rec), [](uint64_t n) { return n <= 100; });
  test_assert(r.charge(100) && !r.failed());
  test_assert(!r.charge(101) && r.failed() && std::string_view(r.error()) == "record: over the read budget");
  test_assert(!r.finish());
}

/* ---- random types and records ---- */

static void randomType(TypeBuilder &b, test::SplitMix64 &rng, int depth, bool asItem)
{
  static const FieldKind scalars[] = {FieldKind::Bool,
                                      FieldKind::I8,
                                      FieldKind::I16,
                                      FieldKind::I32,
                                      FieldKind::I64,
                                      FieldKind::U8,
                                      FieldKind::U16,
                                      FieldKind::U32,
                                      FieldKind::U64,
                                      FieldKind::F32,
                                      FieldKind::F64,
                                      FieldKind::String,
                                      FieldKind::Bytes};
  static const std::string_view names[] = {"a", "b", "c", "d", "e", "f"};
  const int choice = int(rng.below(depth >= 4 ? 17 : 20));
  if (choice < 13) {
    b.scalar(scalars[choice]);
  }
  else if (choice == 13) {
    if (asItem) {
      b.scalar(FieldKind::U8);
    }
    else {
      b.ref();
    }
  }
  else if (choice == 14) {
    b.enumOf(util::span<const std::string_view>(names, size_t(rng.below(4))));
  }
  else if (choice == 15) {
    b.flagsOf(util::span<const std::string_view>(names, size_t(rng.below(5))));
  }
  else if (choice == 16) {
    uint8_t body[3] = {uint8_t(rng.next()), uint8_t(rng.next()), uint8_t(rng.next())};
    b.unknown(uint8_t(kLastBaseTag + 1 + rng.below(255 - kLastBaseTag)), util::span<const uint8_t>(body, size_t(rng.below(4))));
  }
  else if (choice == 17) {
    b.array(rng.coin());
    randomType(b, rng, depth + 1, true);
  }
  else if (choice == 18) {
    b.fixedArray(1 + rng.below(4), rng.coin());
    randomType(b, rng, depth + 1, true);
  }
  else {
    b.beginStruct();
    const int n = int(rng.below(4)) + (asItem ? 1 : 0);
    for (int i = 0; i < n; i++) {
      b.field(names[rng.below(6)]);
      randomType(b, rng, depth + 1, false);
    }
    b.endStruct();
  }
}

static void randomPresence(Flags &p, uint64_t n, test::SplitMix64 &rng)
{
  p.clear();
  for (uint64_t i = 0; i < n; i++) {
    p.append(rng.below(4) != 0);
  }
}

static void randomValue(RecordWriter &w, FieldType t, test::SplitMix64 &rng)
{
  const uint64_t x = rng.next();
  switch (t.kind()) {
    case FieldKind::Bool:
      w.writeBool(x & 1);
      break;
    case FieldKind::I8:
      w.writeI8(int8_t(x));
      break;
    case FieldKind::I16:
      w.writeI16(int16_t(x));
      break;
    case FieldKind::I32:
      w.writeI32(int32_t(x));
      break;
    case FieldKind::I64:
      w.writeI64(int64_t(x));
      break;
    case FieldKind::U8:
      w.writeU8(uint8_t(x));
      break;
    case FieldKind::U16:
      w.writeU16(uint16_t(x));
      break;
    case FieldKind::U32:
      w.writeU32(uint32_t(x));
      break;
    case FieldKind::U64:
      w.writeU64(x);
      break;
    case FieldKind::F32: {
      float f;
      const uint32_t bits = uint32_t(x);
      memcpy(&f, &bits, 4);
      w.writeF32(f);
      break;
    }
    case FieldKind::F64: {
      double d;
      memcpy(&d, &x, 8);
      w.writeF64(d);
      break;
    }
    case FieldKind::String:
      w.writeString(std::string_view("abcdef", size_t(x % 7)));
      break;
    case FieldKind::Bytes: {
      const uint8_t b[] = {0, 1, 2, 255};
      w.writeBytes(util::span<const uint8_t>(b, size_t(x % 5)));
      break;
    }
    case FieldKind::Ref:
      w.writeRef();
      break;
    case FieldKind::Enum:
      if (t.itemCount() && (x & 1)) {
        w.writeEnumItem(uint32_t((x >> 1) % uint64_t(t.itemCount())));
      }
      else {
        w.writeEnumValue(int64_t(x) >> 3);
      }
      break;
    case FieldKind::Flags: {
      const int n = t.itemCount();
      const uint64_t mask = n >= 64 ? x : (x & ((uint64_t(1) << n) - 1));
      w.writeFlags(mask, rng.next() >> rng.below(64));
      break;
    }
    case FieldKind::Array: {
      const uint64_t n = t.fixedCount() ? t.count() : rng.below(5);
      Flags p;
      if (t.itemsCanBeAbsent()) {
        randomPresence(p, n, rng);
      }
      w.beginArray(n, view(p));
      for (uint64_t i = 0; i < n; i++) {
        if (!t.itemsCanBeAbsent() || p[int(i)]) {
          randomValue(w, t.item(), rng);
        }
      }
      w.endArray();
      break;
    }
    case FieldKind::Struct: {
      Flags p;
      randomPresence(p, uint64_t(t.fieldCount()), rng);
      w.beginStruct(view(p));
      for (int i = 0; i < t.fieldCount(); i++) {
        if (p[i]) {
          randomValue(w, t.field(i).type(), rng);
        }
      }
      w.endStruct();
      break;
    }
    case FieldKind::Unknown: {
      Bytes v;
      const uint64_t len = x % 4, refs = (x >> 8) % 3;
      putVarint(v, len);
      putVarint(v, refs);
      for (uint64_t i = 0; i < len; i++) {
        v.append(uint8_t(x >> (16 + i)));
      }
      w.raw(view(v), refs);
      break;
    }
  }
}

/* Reads the current level and writes it again, each element either by its
 * kind or as a skip and a raw. */
static void copyLevel(RecordReader &r, RecordWriter &w, test::SplitMix64 &rng)
{
  while (r.next()) {
    const FieldType t = r.type();
    if (!t.known() || rng.below(3) == 0) {
      const Skipped s = r.skip();
      w.raw(s.bytes, s.refs);
      continue;
    }
    switch (t.kind()) {
      case FieldKind::Bool:
        w.writeBool(r.readBool());
        break;
      case FieldKind::I8:
        w.writeI8(r.readI8());
        break;
      case FieldKind::I16:
        w.writeI16(r.readI16());
        break;
      case FieldKind::I32:
        w.writeI32(r.readI32());
        break;
      case FieldKind::I64:
        w.writeI64(r.readI64());
        break;
      case FieldKind::U8:
        w.writeU8(r.readU8());
        break;
      case FieldKind::U16:
        w.writeU16(r.readU16());
        break;
      case FieldKind::U32:
        w.writeU32(r.readU32());
        break;
      case FieldKind::U64:
        w.writeU64(r.readU64());
        break;
      case FieldKind::F32:
        w.writeF32(r.readF32());
        break;
      case FieldKind::F64:
        w.writeF64(r.readF64());
        break;
      case FieldKind::String:
        w.writeString(r.readString());
        break;
      case FieldKind::Bytes:
        w.writeBytes(r.readBytes());
        break;
      case FieldKind::Ref: {
        const uint64_t ordinal = r.readRef();
        test_assert(ordinal == w.refCount());
        w.writeRef();
        break;
      }
      case FieldKind::Enum: {
        const EnumValue e = r.readEnum();
        if (e.named) {
          w.writeEnumItem(e.item);
        }
        else {
          w.writeEnumValue(e.value);
        }
        break;
      }
      case FieldKind::Flags: {
        const FlagsValue f = r.readFlags();
        w.writeFlags(f.mask, f.unnamed);
        break;
      }
      case FieldKind::Array: {
        const uint64_t n = r.beginArray();
        Flags p;
        if (t.itemsCanBeAbsent()) {
          for (uint64_t i = 0; i < n; i++) {
            p.append(r.isPresent(i));
          }
        }
        w.beginArray(n, view(p));
        copyLevel(r, w, rng);
        r.endArray();
        w.endArray();
        break;
      }
      case FieldKind::Struct: {
        r.beginStruct();
        Flags p;
        for (uint64_t i = 0; i < r.levelCount(); i++) {
          p.append(r.isPresent(i));
        }
        w.beginStruct(view(p));
        copyLevel(r, w, rng);
        r.endStruct();
        w.endStruct();
        break;
      }
      case FieldKind::Unknown:
        break;
    }
  }
}

/* Bytes a reader takes or refuses: refused with a message, or taken whole,
 * so that read and written again they are the same bytes (every form is
 * canonical). */
static bool takenWholeOrRefused(const RecordType &t, util::span<const uint8_t> bytes, test::SplitMix64 &rng)
{
  RecordReader check(t, bytes);
  if (!check.finish()) {
    return check.failed() && check.error() && std::string_view(check.error()).substr(0, 8) == "record: " &&
           check.levelCount() == 0 && !check.isPresent(0);
  }
  RecordReader r(t, bytes);
  Bytes again;
  VectorSink s(again);
  Flags p;
  for (uint64_t i = 0; i < r.levelCount(); i++) {
    p.append(r.isPresent(i));
  }
  RecordWriter w(t, s, view(p));
  copyLevel(r, w, rng);
  return r.finish() && w.finish() && sameBytes(view(again), bytes);
}

static void test_random()
{
  test::SplitMix64 rng(7);
  test::FailureLog log("random record");
  const int64_t cases = test::cases(3000);
  for (int64_t c = 0; c < cases; c++) {
    log.count_case();
    TypeBuilder b("R");
    const int fields = 1 + int(rng.below(6));
    for (int i = 0; i < fields; i++) {
      b.field("f");
      randomType(b, rng, 1, false);
    }
    RecordType t = build(b);

    Bytes rec;
    {
      VectorSink s(rec);
      Flags p;
      randomPresence(p, uint64_t(fields), rng);
      RecordWriter w(t, s, view(p));
      for (int i = 0; i < fields; i++) {
        if (p[i]) {
          randomValue(w, t.field(i).type(), rng);
        }
      }
      test_assert(w.finish());
    }
    /* read and written again, by kind or as raw: the same bytes */
    {
      RecordReader r(t, view(rec));
      Bytes again;
      VectorSink s(again);
      Flags p;
      for (uint64_t i = 0; i < r.levelCount(); i++) {
        p.append(r.isPresent(i));
      }
      RecordWriter w(t, s, view(p));
      copyLevel(r, w, rng);
      const bool ok = r.finish() && w.finish() && sameBytes(view(again), view(rec)) &&
                      r.refCount() == w.refCount();
      log.check(ok, [&] { fprintf(stderr, "case %lld: copy differs", (long long)c); });
    }
    /* a truncation fails; a flipped bit fails or reads as some record, and never crashes */
    if (rec.size()) {
      RecordReader r(t, view(rec).first(size_t(rng.below(rec.size()))));
      log.check(!r.finish(), [&] { fprintf(stderr, "case %lld: a truncation read", (long long)c); });
      Bytes flipped = rec;
      flipped[int(rng.below(rec.size()))] ^= uint8_t(1u << rng.below(8));
      log.check(takenWholeOrRefused(t, view(flipped), rng),
                [&] { fprintf(stderr, "case %lld: a flipped record", (long long)c); });
    }
    /* random bytes as a record of this type */
    {
      Bytes junk;
      const uint64_t n = rng.below(40);
      for (uint64_t i = 0; i < n; i++) {
        junk.append(uint8_t(rng.next()));
      }
      log.check(takenWholeOrRefused(t, view(junk), rng),
                [&] { fprintf(stderr, "case %lld: random bytes", (long long)c); });
    }
    /* the type's bytes, flipped or truncated or random: refused or read, within a budget */
    {
      Bytes tb;
      for (uint8_t x : t.bytes()) {
        tb.append(x);
      }
      if (rng.coin()) {
        tb[int(rng.below(tb.size()))] ^= uint8_t(1u << rng.below(8));
      }
      else if (rng.coin()) {
        tb.resize(size_t(rng.below(tb.size())));
      }
      else {
        for (size_t i = 1; i < tb.size(); i++) {
          tb[int(i)] = uint8_t(rng.next());
        }
      }
      uint64_t charged = 0;
      ChargeFn charge = [&](uint64_t bytes) {
        charged += bytes;
        return true;
      };
      RecordType o;
      if (RecordType::read(view(tb), o, &charge)) {
        RecordReader r(o, view(rec));
        r.finish();
      }
      /* a field (4 bytes at least) and its node take 48 table bytes, an
       * array or unknown node (2 bytes) 28, plus the bytes and the header */
      log.check(charged <= 17 * tb.size() + 64, [&] {
        fprintf(stderr, "case %lld: charged %llu for %d bytes", (long long)c, (unsigned long long)charged,
                int(tb.size()));
      });
    }
  }
  log.finish();
}

int main()
{
  test_every_type();
  test_type_limits();
  test_record_limits();
  test_sink_refuses();
  test_writer_misuse();
  test_unknown_types();
  test_views_and_sharing();
  test_cursor_after_read();
  test_budget();
  test_random();
  return test_end();
}
