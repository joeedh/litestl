#pragma once

/* Helpers shared by the record tests: byte buffers, type building, and a
 * random type and record generator. Include after test_init. */

#include "../io/record.h"
#include "../util/vector.h"

#include "splitmix64.h"
#include "test_harness.h"

#include <cstring>
#include <string_view>

using namespace litestl;
using namespace litestl::io;

using Bytes = util::Vector<uint8_t, 64>;
using Flags = util::Vector<bool, 8>;

inline util::span<const uint8_t> view(const Bytes &b)
{
  return {b.data(), b.size()};
}

inline util::span<const bool> view(const Flags &b)
{
  return {b.data(), b.size()};
}

inline void putVarint(Bytes &out, uint64_t v)
{
  while (v >= 0x80) {
    out.append(uint8_t(v | 0x80));
    v >>= 7;
  }
  out.append(uint8_t(v));
}

inline bool sameBytes(util::span<const uint8_t> a, util::span<const uint8_t> b)
{
  return a.size() == b.size() && (a.empty() || memcmp(a.data(), b.data(), a.size()) == 0);
}

inline RecordType build(TypeBuilder &b)
{
  RecordType t;
  const char *err = nullptr;
  if (!b.finish(t, &err)) {
    fprintf(stderr, "finish failed: %s\n", err ? err : "?");
    test_assert(false);
  }
  return t;
}

inline bool refused(TypeBuilder &b, const char *expect)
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

inline bool readType(util::span<const uint8_t> bytes, RecordType &out, const char **err = nullptr)
{
  return RecordType::read(bytes, out, nullptr, err);
}

/* ---- random types and records ---- */

inline void randomType(TypeBuilder &b, test::SplitMix64 &rng, int depth, bool asItem)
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

inline void randomPresence(Flags &p, uint64_t n, test::SplitMix64 &rng)
{
  p.clear();
  for (uint64_t i = 0; i < n; i++) {
    p.append(rng.below(4) != 0);
  }
}

inline void randomValue(RecordWriter &w, FieldType t, test::SplitMix64 &rng)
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
