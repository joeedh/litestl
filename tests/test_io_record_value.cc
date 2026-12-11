#include "../io/record_value.h"

#include "splitmix64.h"
#include "test_harness.h"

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
  v.items[1].setInt(FieldKind::I8, -300); /* kept as the field keeps it: -300 as an int8 is -44 */
  test_assert(v.items[1].asInt() == -44);
  v.items[2].setInt(FieldKind::I64, INT64_MIN);
  v.items[3].setUInt(FieldKind::U16, 65535);
  v.items[4].setUInt(FieldKind::U64, ~uint64_t(0));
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
  list.items[0].setInt(FieldKind::I32, 10);
  list.items[3].setInt(FieldKind::I32, 40); /* items 1 and 2 absent */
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
  c.items[12].items[0].setInt(FieldKind::I32, 11);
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
  /* remove the list's middle item, move "z" in front of it, add one with handle 100 */
  Value edited;
  test_assert(back.clone(edited));
  Value l;
  test_assert(l.setArray(3));
  test_assert(edited.items[1].items[0].clone(l.items[0]));
  test_assert(l.items[1].setStruct(1));
  l.items[1].items[0].setRef(4);
  test_assert(l.items[2].setStruct(1));
  l.items[2].items[0].setRef(100);
  edited.items[1] = std::move(l);
  util::Vector<const char *, 8> table;
  const Bytes rec = write(t, edited, [&](uint64_t first, uint64_t count) {
    for (uint64_t i = first; i < first + count; i++) {
      table.append(i == 100 ? "NEW" : rows[i]);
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
  v.items[0].setInt(FieldKind::I32, 1);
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
  a.items[0].items[0].setUInt(FieldKind::U8, 1);
  Bytes out;
  VectorSink s(out);
  const char *err = nullptr;
  test_assert(!writeValue(at, a, s, {}, &err));
  test_assert(std::string_view(err) == "record: an absent item in an array whose items can't be absent");
}

/* ---- random types and values ---- */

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
    case FieldKind::I64:
      v.setInt(t.kind(), int64_t(x));
      break;
    case FieldKind::U8:
    case FieldKind::U16:
    case FieldKind::U32:
    case FieldKind::U64:
      v.setUInt(t.kind(), x);
      break;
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
    const char *err = nullptr;
    test_assert(!readValue(t, view(rec).first(n), out, {}, &err) && err && !out.present);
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
  test_assert(total >= 17 * sizeof(Value));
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
  at2->setUInt(FieldKind::U8, 7);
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

int main()
{
  test_every_kind();
  test_edited_refs();
  test_write_misuse();
  test_random_round_trip();
  test_hostile();
  test_match();
  return test_end();
}
