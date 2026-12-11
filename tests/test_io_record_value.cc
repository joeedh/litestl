#include "../io/record_value.h"

#include "splitmix64.h"
#include "test_harness.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string_view>

test_init;

#include "record_test_util.h"

static Bytes write(const RecordType &t, const Value &v, const RefFn &onRef = {})
{
  Bytes out;
  VectorSink sink(out);
  const char *err = nullptr;
  if (!writeValue(t, v, sink, onRef, &err)) {
    fprintf(stderr, "writeValue: %s\n", err ? err : "?");
    test_assert(false);
  }
  return out;
}

static Value read(const RecordType &t, util::span<const uint8_t> bytes)
{
  Value v;
  const char *err = nullptr;
  if (!readValue(t, bytes, v, {}, &err)) {
    fprintf(stderr, "readValue: %s\n", err ? err : "?");
    test_assert(false);
  }
  return v;
}

/* ---- every kind through the tree ---- */

static RecordType kindsType()
{
  TypeBuilder b("Kinds");
  b.field("b").scalar(FieldKind::Bool);
  b.field("i8").scalar(FieldKind::I8);
  b.field("i64").scalar(FieldKind::I64);
  b.field("u16").scalar(FieldKind::U16);
  b.field("u64").scalar(FieldKind::U64);
  b.field("f32").scalar(FieldKind::F32);
  b.field("f64").scalar(FieldKind::F64);
  b.field("s").scalar(FieldKind::String);
  b.field("bytes").scalar(FieldKind::Bytes);
  b.field("e").enumOf({"red", "green"});
  b.field("noItem").enumOf({"red"});
  b.field("fl").flagsOf({"a", "b"});
  b.field("list").array(true).scalar(FieldKind::I32);
  b.field("ptr").beginStruct();
  b.field("block").ref();
  b.field("key").scalar(FieldKind::String);
  b.endStruct();
  b.field("later").unknown(200, {});
  b.field("absent").scalar(FieldKind::I32);
  b.field("r").ref();
  return build(b);
}

static Value kindsValue()
{
  Value v;
  test_assert(v.setStruct(17));
  v.items[0].setBool(true);
  test_assert(!v.items[1].setInt(FieldKind::I8, -300) && !v.items[1].present); /* doesn't fit */
  test_assert(v.items[1].setInt(FieldKind::I8, -128) && v.items[1].asInt() == -128);
  test_assert(v.items[2].setInt(FieldKind::I64, INT64_MIN));
  test_assert(v.items[3].setUInt(FieldKind::U16, 65535));
  test_assert(v.items[4].setUInt(FieldKind::U64, ~uint64_t(0)));
  float snan;
  const uint32_t snanBits = 0x7f800001u; /* a signalling NaN with a payload */
  memcpy(&snan, &snanBits, 4);
  v.items[5].setF32(snan);
  test_assert(uint32_t(v.items[5].bits) == snanBits);
  double nan;
  const uint64_t nanBits = 0xfff0000000000123ull;
  memcpy(&nan, &nanBits, 8);
  v.items[6].setF64(nan);
  test_assert(v.items[7].setString("h\xc3\xa9llo"));
  const uint8_t raw[] = {0, 255, 7};
  test_assert(v.items[8].setBytes(raw));
  v.items[9].setEnumItem(1);
  v.items[10].setEnumValue(-77); /* a value with no item */
  v.items[11].setFlags(2, 0xf00); /* unnamed bits kept */
  Value &list = v.items[12];
  test_assert(list.setArray(4));
  test_assert(list.items[0].setInt(FieldKind::I32, 10));
  test_assert(list.items[3].setInt(FieldKind::I32, 40)); /* items 1 and 2 absent */
  Value &ptr = v.items[13];
  test_assert(ptr.setStruct(2));
  ptr.items[0].setRef(0);
  test_assert(ptr.items[1].setString("cube"));
  /* a later type's value: length 2, 3 Refs, 2 bytes */
  const uint8_t later[] = {2, 3, 9, 9};
  test_assert(v.items[14].setKept(later, 3, 1));
  v.items[16].setRef(4); /* items[15] absent */
  return v;
}

static void test_every_kind()
{
  RecordType t = kindsType();
  Value v = kindsValue();
  util::Vector<uint64_t, 8> calls;
  const RefFn onRef = [&](uint64_t first, uint64_t count) {
    calls.append(first);
    calls.append(count);
  };
  const Bytes rec = write(t, v, onRef);
  /* Refs in record order: ptr.block (0), later's three (1..3), r (4) */
  test_assert(calls.size() == 6 && calls[0] == 0 && calls[1] == 1 && calls[2] == 1 && calls[3] == 3 &&
              calls[4] == 4 && calls[5] == 1);
  Value back = read(t, view(rec));
  test_assert(back == v);
  test_assert(!back.items[15].present && !back.items[12].items[1].present);
  test_assert(uint32_t(back.items[5].bits) == 0x7f800001u && back.items[6].bits == 0xfff0000000000123ull);
  test_assert(!back.items[10].named && int64_t(back.items[10].extra) == -77);
  test_assert(back.items[11].extra == 0xf00);
  test_assert(back.items[14].kind == FieldKind::Unknown && back.items[14].extra == 3 && back.items[14].bits == 1);
  test_assert(back.items[16].bits == 4 && back.items[13].items[0].bits == 0);
  /* and the bytes again */
  const Bytes again = write(t, back);
  test_assert(sameBytes(view(again), view(rec)));
  /* clone */
  Value c;
  test_assert(back.clone(c) && c == back);
  test_assert(c.items[12].items[0].setInt(FieldKind::I32, 11));
  test_assert(c != back);
}

/* An edited tree: the client's table is rebuilt from onRef. */
static void test_edited_refs()
{
  TypeBuilder b("R");
  b.field("a").ref();
  b.field("list").array().beginStruct();
  b.field("p").ref();
  b.endStruct();
  b.field("z").ref();
  RecordType t = build(b);
  const char *rows[] = {"A", "L0", "L1", "L2", "Z"};
  Value v;
  test_assert(v.setStruct(3));
  v.items[0].setRef(0);
  test_assert(v.items[1].setArray(3));
  for (int i = 0; i < 3; i++) {
    test_assert(v.items[1].items[size_t(i)].setStruct(1));
    v.items[1].items[size_t(i)].items[0].setRef(uint64_t(1 + i));
  }
  v.items[2].setRef(4);
  Value back = read(t, view(write(t, v)));
  test_assert(back == v);
  /* remove the list's middle item, move "z" in front of it, add a new Ref */
  Value edited;
  test_assert(back.clone(edited));
  Value l;
  test_assert(l.setArray(3));
  test_assert(edited.items[1].items[0].clone(l.items[0]));
  test_assert(l.items[1].setStruct(1));
  l.items[1].items[0].setRef(4);
  test_assert(l.items[2].setStruct(1));
  l.items[2].items[0].setRef(kNewRefHandle);
  edited.items[1] = std::move(l);
  util::Vector<const char *, 8> table;
  const Bytes rec = write(t, edited, [&](uint64_t first, uint64_t count) {
    for (uint64_t i = first; i < first + count; i++) {
      table.append(i >= kNewRefHandle ? "NEW" : rows[i]);
    }
  });
  test_assert(table.size() == 5);
  test_assert(std::string_view(table[0]) == "A" && std::string_view(table[1]) == "L0" &&
              std::string_view(table[2]) == "Z" && std::string_view(table[3]) == "NEW" &&
              std::string_view(table[4]) == "Z");
  /* read again, the ordinals are the new table's rows */
  Value fresh = read(t, view(rec));
  test_assert(fresh.items[1].items[1].items[0].bits == 2 && fresh.items[2].bits == 4);
}

static void test_write_misuse()
{
  RecordType t = kindsType();
  auto fails = [&](Value &v, const char *expect) {
    Bytes out;
    VectorSink s(out);
    const char *err = nullptr;
    const bool ok = writeValue(t, v, s, {}, &err);
    if (ok || std::string_view(err) != expect) {
      fprintf(stderr, "expected \"%s\", got %s\n", expect, ok ? "success" : err);
      return false;
    }
    return true;
  };
  Value v = kindsValue();
  test_assert(v.items[0].setInt(FieldKind::I32, 1));
  test_assert(fails(v, "record: a value of the wrong kind for its type"));
  Value w = kindsValue();
  test_assert(w.items[13].setStruct(3));
  test_assert(fails(w, "record: a Struct value with the wrong number of fields"));
  Value x = kindsValue();
  x.items.resize(16);
  test_assert(fails(x, "record: the record's value isn't a Struct of the type's fields"));
  /* a kept value is checked against its type */
  Value y = kindsValue();
  const uint8_t one[] = {1};
  test_assert(y.items[0].setKept(one, 1, 0));
  test_assert(fails(y, "record: raw bytes don't fit the element"));
  /* a kept value of a known type is fine when its bytes fit */
  Value z = kindsValue();
  test_assert(z.items[0].setKept(one, 0, 0));
  write(t, z);
  /* an absent item where items can't be absent */
  TypeBuilder b("A");
  b.field("l").array().scalar(FieldKind::U8);
  RecordType at = build(b);
  Value a;
  test_assert(a.setStruct(1) && a.items[0].setArray(2));
  test_assert(a.items[0].items[0].setUInt(FieldKind::U8, 1));
  Bytes out;
  VectorSink s(out);
  const char *err = nullptr;
  test_assert(!writeValue(at, a, s, {}, &err));
  test_assert(std::string_view(err) == "record: an absent item in an array whose items can't be absent");
}

/* ---- values the tree refuses, and moves and clones within one tree ---- */

static void test_refused_values()
{
  using K = FieldKind;
  Value v;
  /* a setter refuses a kind outside its family, and a value that doesn't fit */
  test_assert(!v.setUInt(K::I8, 200) && !v.present);
  test_assert(!v.setInt(K::U32, -1) && !v.present);
  test_assert(!v.setInt(K::Bool, 2) && !v.setInt(K::Enum, 5) && !v.setInt(K::String, 5) && !v.present);
  test_assert(!v.setUInt(K::F32, 1) && !v.setUInt(K::Unknown, 1) && !v.present);
  test_assert(!v.setInt(K::I8, 128) && !v.setInt(K::I16, -32769) && !v.setInt(K::I32, int64_t(1) << 31));
  test_assert(!v.setUInt(K::U8, 256) && !v.setUInt(K::U16, 65536) && !v.setUInt(K::U32, uint64_t(1) << 32));
  test_assert(v.setInt(K::I32, INT32_MIN) && v.setUInt(K::U32, 0xffffffffu) && v.present);

  /* writeValue refuses what a read couldn't make, through the public members */
  TypeBuilder b("Range");
  b.field("b").scalar(K::Bool);
  b.field("i8").scalar(K::I8);
  b.field("i32").scalar(K::I32);
  b.field("u16").scalar(K::U16);
  b.field("f32").scalar(K::F32);
  b.field("e").enumOf({"red", "green"});
  b.field("fl").flagsOf({"a", "b"});
  b.field("fixed").fixedArray(3).scalar(K::U8);
  RecordType t = build(b);
  auto good = [&] {
    Value r;
    test_assert(r.setStruct(8));
    r.items[0].setBool(true);
    test_assert(r.items[1].setInt(K::I8, -1));
    test_assert(r.items[2].setInt(K::I32, -1));
    test_assert(r.items[3].setUInt(K::U16, 1));
    r.items[4].setF32(1.5f);
    r.items[5].setEnumItem(1);
    r.items[6].setFlags(3, 0);
    test_assert(r.items[7].setArray(3));
    for (Value &item : r.items[7].items) {
      test_assert(item.setUInt(K::U8, 9));
    }
    return r;
  };
  {
    Value r = good();
    test_assert(read(t, view(write(t, r))) == r);
  }
  struct Bad {
    int field;
    uint64_t bits;
    const char *err;
  };
  const Bad bad[] = {
      {0, 2, "record: a value out of range for its kind"},
      {1, 511, "record: a value out of range for its kind"},
      {1, 0x80, "record: a value out of range for its kind"}, /* 128, not sign-extended */
      {2, 0x80000000u, "record: a value out of range for its kind"},
      {3, 65536, "record: a value out of range for its kind"},
      {4, uint64_t(1) << 40, "record: a value out of range for its kind"},
      {5, 2, "record: an Enum item past its items"},
      {6, 4, "record: a Flags bit past its items"},
  };
  for (const Bad &x : bad) {
    Value r = good();
    r.items[size_t(x.field)].bits = x.bits;
    Bytes out;
    VectorSink sink(out);
    const char *err = nullptr;
    const bool ok = writeValue(t, r, sink, {}, &err);
    if (ok || std::string_view(err) != x.err) {
      fprintf(stderr, "field %d bits %llu: expected \"%s\", got %s\n", x.field, (unsigned long long)x.bits, x.err,
              ok ? "success" : err);
      test_assert(false);
    }
  }
  for (size_t n : {size_t(2), size_t(4)}) {
    Value r = good();
    test_assert(r.items[7].setArray(n));
    for (Value &item : r.items[7].items) {
      test_assert(item.setUInt(K::U8, 9));
    }
    Bytes out;
    VectorSink sink(out);
    const char *err = nullptr;
    test_assert(!writeValue(t, r, sink, {}, &err));
    test_assert(std::string_view(err) == "record: an array count other than its fixed count");
  }
}

static void test_moves_within_a_tree()
{
  /* a value moved from inside itself */
  Value v;
  test_assert(v.setStruct(1) && v.items[0].setStruct(2));
  test_assert(v.items[0].items[0].setString("left") && v.items[0].items[1].setArray(2));
  const uint8_t three[] = {1, 2, 3};
  test_assert(v.items[0].items[1].items[1].setBytes(three));
  Value child;
  test_assert(v.items[0].clone(child));
  v = std::move(v.items[0]);
  test_assert(v == child && v.items.size() == 2 && v.items[0].str() == "left");
  /* and a list moved from inside itself */
  Value w;
  test_assert(child.clone(w));
  w.items = std::move(w.items[1].items);
  test_assert(w.items.size() == 2 && !w.items[0].present && w.items[1].bytes.size() == 3);

  /* a clone into itself, and into a value inside itself */
  Value c;
  test_assert(child.clone(c));
  test_assert(c.clone(c) && c == child);
  test_assert(c.clone(c.items[1]));
  test_assert(c.items[0] == child.items[0] && c.items[1] == child);
}

/* The client's own reads and writes, mixed with readElement and writeElement. */
static void test_elements_mixed()
{
  TypeBuilder b("M");
  b.field("a").scalar(FieldKind::I32);
  b.field("p").beginStruct();
  b.field("x").scalar(FieldKind::F64);
  b.field("r").ref();
  b.endStruct();
  b.field("l").array().scalar(FieldKind::String);
  b.field("z").scalar(FieldKind::String);
  RecordType t = build(b);
  Value p, l;
  test_assert(p.setStruct(2));
  p.items[0].setF64(2.5);
  p.items[1].setRef(0);
  test_assert(l.setArray(2) && l.items[0].setString("one") && l.items[1].setString("two"));

  Bytes rec;
  VectorSink sink(rec);
  const bool all[] = {true, true, true, true};
  RecordWriter w(t, sink, all);
  w.writeI32(-5);
  uint64_t refs = 0;
  test_assert(writeElement(w, t.field(1).type(), p, [&](uint64_t, uint64_t n) { refs += n; }));
  test_assert(writeElement(w, t.field(2).type(), l));
  w.writeString("end");
  test_assert(w.finish() && refs == 1 && w.refCount() == 1);

  RecordReader r(t, view(rec));
  Value p2, l2;
  test_assert(r.next() && r.readI32() == -5);
  test_assert(r.next() && readElement(r, p2) && p2 == p);
  test_assert(r.next() && readElement(r, l2) && l2 == l);
  test_assert(r.next() && r.readString() == "end");
  test_assert(!r.next() && r.finish());

  /* an element written in the wrong place fails the writer */
  Bytes rec2;
  VectorSink sink2(rec2);
  RecordWriter w2(t, sink2, all);
  test_assert(!writeElement(w2, t.field(1).type(), p) && w2.failed());

  /* fail(nullptr) still fails, with a message */
  RecordReader r3(t, view(rec));
  r3.fail(nullptr);
  test_assert(r3.failed() && r3.error() && !r3.finish());
  Bytes rec3;
  VectorSink sink3(rec3);
  RecordWriter w3(t, sink3, all);
  w3.fail(nullptr);
  test_assert(w3.failed() && w3.error() && !w3.finish());
}

/* onRef's order with kept elements inside arrays and structs. */
static void test_ref_order()
{
  TypeBuilder b("O");
  b.field("first").ref();
  b.field("list").array().beginStruct();
  b.field("k").unknown(200, {});
  b.field("r").ref();
  b.endStruct();
  b.field("s").beginStruct();
  b.field("k").unknown(201, {});
  b.endStruct();
  b.field("last").ref();
  RecordType t = build(b);
  const uint8_t kept2[] = {1, 2, 7}, kept1[] = {0, 1};
  Value v;
  test_assert(v.setStruct(4));
  v.items[0].setRef(1);
  test_assert(v.items[1].setArray(2));
  for (size_t i = 0; i < 2; i++) {
    Value &item = v.items[1].items[i];
    test_assert(item.setStruct(2));
    test_assert(item.items[0].setKept(kept2, 2, 10 + 10 * i));
    item.items[1].setRef(15 + 10 * i);
  }
  test_assert(v.items[2].setStruct(1) && v.items[2].items[0].setKept(kept1, 1, 40));
  v.items[3].setRef(50);
  util::Vector<uint64_t, 16> calls;
  write(t, v, [&](uint64_t first, uint64_t count) {
    calls.append(first);
    calls.append(count);
  });
  const uint64_t expect[] = {1, 1, 10, 2, 15, 1, 20, 2, 25, 1, 40, 1, 50, 1};
  test_assert(calls.size() == 14);
  for (size_t i = 0; i < 14; i++) {
    test_assert(calls[int(i)] == expect[i]);
  }
}

/* ---- random types and values ---- */

static size_t scalarSize(FieldKind k)
{
  switch (k) {
    case FieldKind::I8:
    case FieldKind::U8:
      return 1;
    case FieldKind::I16:
    case FieldKind::U16:
      return 2;
    case FieldKind::I32:
    case FieldKind::U32:
      return 4;
    default:
      return 8;
  }
}

static void randomTree(Value &v, FieldType t, test::SplitMix64 &rng)
{
  const uint64_t x = rng.next();
  switch (t.kind()) {
    case FieldKind::Bool:
      v.setBool(x & 1);
      break;
    case FieldKind::I8:
    case FieldKind::I16:
    case FieldKind::I32:
    case FieldKind::I64: {
      const int shift = 64 - 8 * int(scalarSize(t.kind()));
      test_assert(v.setInt(t.kind(), int64_t(x << shift) >> shift));
      break;
    }
    case FieldKind::U8:
    case FieldKind::U16:
    case FieldKind::U32:
    case FieldKind::U64: {
      const int shift = 64 - 8 * int(scalarSize(t.kind()));
      test_assert(v.setUInt(t.kind(), (x << shift) >> shift));
      break;
    }
    case FieldKind::F32: {
      float f;
      const uint32_t b = uint32_t(x);
      memcpy(&f, &b, 4);
      v.setF32(f);
      break;
    }
    case FieldKind::F64: {
      double d;
      memcpy(&d, &x, 8);
      v.setF64(d);
      break;
    }
    case FieldKind::String:
      test_assert(v.setString(std::string_view("abcdef", size_t(x % 7))));
      break;
    case FieldKind::Bytes: {
      const uint8_t b[] = {0, 1, 2, 255};
      test_assert(v.setBytes(util::span<const uint8_t>(b, size_t(x % 5))));
      break;
    }
    case FieldKind::Ref:
      v.setRef(x % 1000);
      break;
    case FieldKind::Enum:
      if (t.itemCount() && (x & 1)) {
        v.setEnumItem(uint32_t((x >> 1) % uint64_t(t.itemCount())));
      }
      else {
        v.setEnumValue(int64_t(x) >> 3);
      }
      break;
    case FieldKind::Flags: {
      const int n = t.itemCount();
      v.setFlags(n >= 64 ? x : (x & ((uint64_t(1) << n) - 1)), rng.next() >> rng.below(64));
      break;
    }
    case FieldKind::Array: {
      const uint64_t n = t.fixedCount() ? t.count() : rng.below(5);
      test_assert(v.setArray(size_t(n)));
      for (uint64_t i = 0; i < n; i++) {
        if (!t.itemsCanBeAbsent() || rng.below(4)) {
          randomTree(v.items[size_t(i)], t.item(), rng);
        }
      }
      break;
    }
    case FieldKind::Struct:
      test_assert(v.setStruct(size_t(t.fieldCount())));
      for (int i = 0; i < t.fieldCount(); i++) {
        if (rng.below(4)) {
          randomTree(v.items[size_t(i)], t.field(i).type(), rng);
        }
      }
      break;
    case FieldKind::Unknown: {
      Bytes e;
      const uint64_t len = x % 4, refs = (x >> 8) % 3;
      putVarint(e, len);
      putVarint(e, refs);
      for (uint64_t i = 0; i < len; i++) {
        e.append(uint8_t(x >> (16 + i)));
      }
      test_assert(v.setKept(view(e), refs, 0));
      break;
    }
  }
}

/* Ordinals as a read would give them: the record's Refs counted in order. */
static void numberRefs(Value &v, uint64_t &next)
{
  if (!v.present) {
    return;
  }
  if (v.kind == FieldKind::Ref) {
    v.bits = next++;
  }
  else if (v.kind == FieldKind::Unknown) {
    v.bits = next;
    next += v.extra;
  }
  for (Value &item : v.items) {
    numberRefs(item, next);
  }
}

static void test_random_round_trip()
{
  test::SplitMix64 rng(11);
  test::FailureLog log("random tree");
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
    /* bytes from the writer -> tree -> the same bytes */
    {
      Bytes rec;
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
      Value v;
      bool ok = readValue(t, view(rec), v);
      Bytes again;
      VectorSink s2(again);
      ok = ok && writeValue(t, v, s2) && sameBytes(view(again), view(rec));
      log.check(ok, [&] { fprintf(stderr, "case %lld: bytes -> tree -> bytes", (long long)c); });
    }
    /* a random tree -> bytes -> the same tree */
    {
      Value v;
      randomTree(v, t.root(), rng);
      uint64_t next = 0;
      numberRefs(v, next);
      Bytes rec;
      VectorSink s(rec);
      Value back;
      const bool ok = writeValue(t, v, s) && readValue(t, view(rec), back) && back == v;
      log.check(ok, [&] { fprintf(stderr, "case %lld: tree -> bytes -> tree", (long long)c); });
    }
  }
  log.finish();
}

/* ---- hostile input ---- */

/* Refused with a message and `out` unchanged, or read into a tree that
 * writes back to the same bytes. */
static bool refusedOrExact(const RecordType &t, util::span<const uint8_t> bytes)
{
  Value out;
  test_assert(out.setString("before"));
  const char *err = nullptr;
  if (!readValue(t, bytes, out, {}, &err)) {
    return err && std::string_view(err).substr(0, 8) == "record: " && out.str() == "before";
  }
  Bytes again;
  VectorSink s(again);
  return writeValue(t, out, s) && sameBytes(view(again), bytes);
}

static void test_hostile()
{
  RecordType t = kindsType();
  const Bytes rec = write(t, kindsValue());
  for (size_t n = 0; n < rec.size(); n++) {
    Value out;
    test_assert(out.setString("before"));
    const char *err = nullptr;
    test_assert(!readValue(t, view(rec).first(n), out, {}, &err) && err && out.str() == "before");
  }
  test::SplitMix64 rng(5);
  test::FailureLog log("hostile tree");
  for (int64_t c = 0; c < test::cases(4000); c++) {
    log.count_case();
    Bytes b = rec;
    if (rng.coin()) {
      for (int k = 0; k < 1 + int(rng.below(3)); k++) {
        b[int(rng.below(b.size()))] ^= uint8_t(1u << rng.below(8));
      }
    }
    else {
      b.resize(size_t(rng.below(64)));
      for (size_t i = 0; i < b.size(); i++) {
        b[int(i)] = uint8_t(rng.next());
      }
    }
    log.check(refusedOrExact(t, view(b)), [&] { fprintf(stderr, "case %lld", (long long)c); });
  }
  log.finish();

  /* the charge: what a read takes, and a budget one byte short */
  uint64_t total = 0;
  Value v;
  test_assert(readValue(t, view(rec), v, [&](uint64_t n) {
    total += n;
    return true;
  }));
  /* the record's 17 fields, the list's 4 items and ptr's 2 fields; "h\xc3\xa9llo",
   * the 3 bytes, "cube" and the kept element's 4 bytes */
  test_assert(total == 23 * sizeof(Value) + 6 + 3 + 4 + 4);
  uint64_t left = total - 1;
  Value keep;
  test_assert(keep.setString("keep"));
  const char *err = nullptr;
  test_assert(!readValue(
      t, view(rec), keep,
      [&](uint64_t n) {
        if (n > left) {
          return false;
        }
        left -= n;
        return true;
      },
      &err));
  test_assert(std::string_view(err) == "record: over the read budget" && keep.str() == "keep");

  /* a count of absent items at eight times the bytes left is charged before
   * anything is made, and refused by a budget */
  TypeBuilder ab("A");
  ab.field("l").array(true).scalar(FieldKind::U8);
  RecordType at = build(ab);
  Bytes many;
  many.append(1);
  putVarint(many, 8 * 4096);
  for (int i = 0; i < 4096; i++) {
    many.append(0);
  }
  uint64_t asked = 0;
  Value mv;
  test_assert(!readValue(
      at, view(many), mv,
      [&](uint64_t n) {
        asked += n;
        return n < 1024;
      },
      &err));
  test_assert(asked == sizeof(Value) + uint64_t(8 * 4096) * sizeof(Value) && !mv.present);

  /* a long String and Bytes are charged at their length before they are copied */
  for (FieldKind k : {FieldKind::String, FieldKind::Bytes}) {
    TypeBuilder sb("S");
    sb.field("s").scalar(k);
    RecordType st = build(sb);
    Bytes srec;
    srec.append(1);
    putVarint(srec, 10000);
    for (int i = 0; i < 10000; i++) {
      srec.append('x');
    }
    uint64_t biggest = 0;
    Value sv;
    test_assert(!readValue(
        st, view(srec), sv,
        [&](uint64_t n) {
          biggest = n > biggest ? n : biggest;
          return n < 10000;
        },
        &err));
    test_assert(biggest == 10000 && std::string_view(err) == "record: over the read budget");
  }

  /* depth: a record of a type nested to the limit reads and writes back */
  TypeBuilder db("D");
  for (int i = 0; i < kMaxTypeDepth - 1; i++) {
    db.field("s").beginStruct();
  }
  db.field("x").scalar(FieldKind::U8);
  for (int i = 0; i < kMaxTypeDepth - 1; i++) {
    db.endStruct();
  }
  RecordType dt = build(db);
  Value deep;
  Value *at2 = &deep;
  FieldType ft = dt.root();
  while (ft.kind() == FieldKind::Struct) {
    test_assert(at2->setStruct(1));
    at2 = &at2->items[0];
    ft = ft.field(0).type();
  }
  test_assert(at2->setUInt(FieldKind::U8, 7));
  const Bytes drec = write(dt, deep);
  test_assert(read(dt, view(drec)) == deep && refusedOrExact(dt, view(drec)));
}

/* ---- matchFields ---- */

static RecordType fieldsType(const char *name, std::initializer_list<std::pair<const char *, FieldKind>> fields)
{
  TypeBuilder b(name);
  for (const auto &f : fields) {
    b.field(f.first).scalar(f.second);
  }
  return build(b);
}

static void test_match()
{
  using K = FieldKind;
  FieldMatch out[8];
  auto match = [&](const RecordType &file, const RecordType &program, util::span<const FieldAlias> aliases) {
    return matchFields(file, program, aliases, util::span<FieldMatch>(out, size_t(file.fieldCount())));
  };
  /* the same type */
  {
    RecordType a = fieldsType("T", {{"x", K::F64}, {"y", K::I32}});
    RecordType b = fieldsType("T", {{"x", K::F64}, {"y", K::I32}});
    test_assert(a == b && match(a, b, {}));
    test_assert(out[0].field == 0 && out[0].sameType && out[0].sameMeta && !out[0].byAlias);
    test_assert(out[1].field == 1 && out[1].sameType);
    RecordType copy = a;
    test_assert(copy == a && copy.bytes().data() == a.bytes().data());
  }
  /* same name, other type; added and removed fields */
  {
    RecordType file = fieldsType("T", {{"x", K::F32}, {"gone", K::I32}, {"y", K::I32}});
    RecordType program = fieldsType("T", {{"y", K::I32}, {"new", K::String}, {"x", K::F64}});
    test_assert(match(file, program, {}));
    test_assert(out[0].field == 2 && !out[0].sameType);
    test_assert(out[1].field == -1 && !out[1].sameType && !out[1].byAlias);
    test_assert(out[2].field == 0 && out[2].sameType);
  }
  /* renamed, by an alias with several former names */
  {
    RecordType file = fieldsType("T", {{"rough", K::F64}, {"r2", K::F64}, {"other", K::F64}});
    RecordType program = fieldsType("T", {{"roughness", K::F64}, {"other", K::F64}});
    const std::string_view formerly[] = {"r1", "rough", "r2"};
    const FieldAlias aliases[] = {{"roughness", formerly}};
    test_assert(match(file, program, aliases));
    test_assert(out[0].field == 0 && out[0].byAlias && out[0].sameType);
    test_assert(out[1].field == 0 && out[1].byAlias);
    test_assert(out[2].field == 1 && !out[2].byAlias);
  }
  /* a name in the file twice gets one answer; a name in the program twice answers its last */
  {
    RecordType file = fieldsType("T", {{"a", K::F64}, {"a", K::Bytes}, {"b", K::I8}});
    RecordType program = fieldsType("T", {{"b", K::I8}, {"a", K::Bytes}, {"b", K::I16}});
    test_assert(match(file, program, {}));
    test_assert(out[0].field == 1 && !out[0].sameType && out[1].field == 1 && out[1].sameType);
    test_assert(out[2].field == 2 && !out[2].sameType);
  }
  /* a name that is a current name and another field's former name: the current name wins */
  {
    RecordType file = fieldsType("T", {{"color", K::F64}, {"tint", K::F64}});
    RecordType program = fieldsType("T", {{"color", K::F64}, {"tint2", K::F64}});
    const std::string_view formerly[] = {"color", "tint"};
    const FieldAlias aliases[] = {{"tint2", formerly}};
    test_assert(match(file, program, aliases));
    test_assert(out[0].field == 0 && !out[0].byAlias);
    test_assert(out[1].field == 1 && out[1].byAlias);
  }
  /* two aliases claim a name: the first given wins; an alias of a missing field is ignored */
  {
    RecordType file = fieldsType("T", {{"old", K::F64}});
    RecordType program = fieldsType("T", {{"one", K::F64}, {"two", K::F64}});
    const std::string_view formerly[] = {"old"};
    const FieldAlias missingFirst[] = {{"absent", formerly}, {"two", formerly}, {"one", formerly}};
    test_assert(match(file, program, missingFirst));
    test_assert(out[0].field == 1 && out[0].byAlias);
  }
  /* meta */
  {
    const uint8_t m1[] = {1}, m2[] = {2};
    TypeBuilder fb("T");
    fb.field("x", m1).scalar(K::F64);
    TypeBuilder pb("T");
    pb.field("x", m2).scalar(K::F64);
    RecordType file = build(fb), program = build(pb);
    test_assert(!(file == program) && match(file, program, {}));
    test_assert(out[0].field == 0 && out[0].sameType && !out[0].sameMeta);
  }
  /* empty types, and an out of the wrong size */
  {
    RecordType empty = fieldsType("E", {});
    RecordType some = fieldsType("T", {{"x", K::F64}});
    test_assert(match(empty, some, {}) && match(empty, empty, {}));
    out[0] = FieldMatch{};
    test_assert(match(some, empty, {}) && out[0].field == -1);
    test_assert(!matchFields(some, some, {}, util::span<FieldMatch>(out, 2)));
  }
  /* nested Structs: matched by calling matchFields on the two field types */
  {
    TypeBuilder fb("T");
    fb.field("p").beginStruct();
    fb.field("a").scalar(K::F64);
    fb.field("b").scalar(K::F64);
    fb.endStruct();
    TypeBuilder pb("T");
    pb.field("p").beginStruct();
    pb.field("b").scalar(K::F64);
    pb.endStruct();
    RecordType file = build(fb), program = build(pb);
    test_assert(match(file, program, {}) && out[0].field == 0 && !out[0].sameType);
    test_assert(matchFields(file.field(0).type(), program.field(0).type(), {}, util::span<FieldMatch>(out, 2)));
    test_assert(out[0].field == -1 && out[1].field == 0 && out[1].sameType);
    test_assert(!matchFields(file.field(0).type().field(0).type(), program.root(), {}, util::span<FieldMatch>(out, 0)));
  }
  test_assert(sameType(kindsType().field(13).type(), kindsType().field(13).type()));
  test_assert(!sameType(kindsType().field(13).type(), FieldType()));
}

/* matchFields by the rules, one field at a time: the reference for the index. */
static FieldMatch matchOne(FieldType program, util::span<const FieldAlias> aliases, Field f)
{
  auto byName = [&](std::string_view name) {
    for (int i = program.fieldCount() - 1; i >= 0; i--) {
      if (program.field(i).name() == name) {
        return i;
      }
    }
    return -1;
  };
  FieldMatch m;
  m.field = byName(f.name());
  for (size_t a = 0; m.field < 0 && a < aliases.size(); a++) {
    for (const std::string_view &former : aliases[a].formerly) {
      if (former == f.name()) {
        m.field = byName(aliases[a].field);
        m.byAlias = m.field >= 0;
        break;
      }
    }
  }
  if (m.field >= 0) {
    m.sameType = sameType(f.type(), program.field(m.field).type());
  }
  return m;
}

static void test_match_random()
{
  test::SplitMix64 rng(23);
  test::FailureLog log("random match");
  static const std::string_view names[] = {"a", "b", "c", "d", "e", "f", "g", "h"};
  static const FieldKind kinds[] = {FieldKind::F64, FieldKind::I32};
  for (int64_t c = 0; c < test::cases(2000); c++) {
    log.count_case();
    TypeBuilder fb("F"), pb("P");
    const int nf = int(rng.below(7)), np = int(rng.below(7));
    for (int i = 0; i < nf; i++) {
      fb.field(names[rng.below(8)]).scalar(kinds[rng.below(2)]);
    }
    for (int i = 0; i < np; i++) {
      pb.field(names[rng.below(8)]).scalar(kinds[rng.below(2)]);
    }
    RecordType file = build(fb), program = build(pb);
    std::string_view formers[4][3];
    FieldAlias aliases[4];
    const size_t na = size_t(rng.below(5));
    for (size_t a = 0; a < na; a++) {
      const size_t n = size_t(rng.below(4));
      for (size_t j = 0; j < n; j++) {
        formers[a][j] = names[rng.below(8)];
      }
      aliases[a] = {names[rng.below(8)], util::span<const std::string_view>(formers[a], n)};
    }
    const util::span<const FieldAlias> al(aliases, na);
    FieldMatch out[8];
    bool ok = matchFields(file, program, al, util::span<FieldMatch>(out, size_t(nf)));
    for (int i = 0; ok && i < nf; i++) {
      const FieldMatch e = matchOne(program.root(), al, file.field(i));
      ok = e.field == out[i].field && e.byAlias == out[i].byAlias && e.sameType == out[i].sameType;
    }
    log.check(ok, [&] { fprintf(stderr, "case %lld", (long long)c); });
  }
  log.finish();
}

/* A hostile file type of many long names costs time linear in its fields. A
 * search of every program field for each file field would compare 180 GB. */
static void test_match_cost()
{
  const int fileFields = 30000, programFields = 6000;
  auto name = [](char *buf, int i) {
    memset(buf, 'n', 1024);
    snprintf(buf + 1016, 8, "%07d", i);
    return std::string_view(buf, 1023);
  };
  char buf[1024];
  TypeBuilder fb("F"), pb("P");
  for (int i = 0; i < fileFields; i++) {
    fb.field(name(buf, 2 * i)).scalar(FieldKind::U8);
  }
  for (int i = 0; i < programFields; i++) {
    pb.field(name(buf, 3 * i)).scalar(FieldKind::U8);
  }
  RecordType file = build(fb), program = build(pb);
  util::Vector<FieldMatch> out;
  out.resize(size_t(fileFields));
  const auto start = std::chrono::steady_clock::now();
  test_assert(matchFields(file, program, {}, util::span<FieldMatch>(out.data(), out.size())));
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  int matched = 0;
  for (int i = 0; i < fileFields; i++) {
    const bool shared = (2 * i) % 3 == 0 && 2 * i < 3 * programFields;
    test_assert(out[i].field == (shared ? 2 * i / 3 : -1));
    matched += shared;
  }
  printf("[match cost] %d file fields, %d matched, %.3f s\n", fileFields, matched, seconds);
  test_assert(seconds < 2.0);
}

int main()
{
  test_every_kind();
  test_edited_refs();
  test_write_misuse();
  test_refused_values();
  test_moves_within_a_tree();
  test_elements_mixed();
  test_ref_order();
  test_random_round_trip();
  test_hostile();
  test_match();
  test_match_random();
  test_match_cost();
  return test_end();
}
