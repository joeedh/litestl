#pragma once

/* The integer and bit encodings of io/record.h, shared by its two sources.
 * Internal: include record.h instead. */

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../../util/vector.h"
#include "../record.h"

namespace litestl::io::detail {

inline uint8_t tagOf(FieldKind k)
{
  return uint8_t(k);
}

inline bool isBaseTag(uint8_t tag)
{
  return tag >= 1 && tag <= kLastBaseTag;
}

/* The bytes of a fixed-size value, or 0. */
inline size_t scalarSize(uint8_t tag)
{
  switch (FieldKind(tag)) {
    case FieldKind::Bool:
    case FieldKind::I8:
    case FieldKind::U8:
      return 1;
    case FieldKind::I16:
    case FieldKind::U16:
      return 2;
    case FieldKind::I32:
    case FieldKind::U32:
    case FieldKind::F32:
      return 4;
    case FieldKind::I64:
    case FieldKind::U64:
    case FieldKind::F64:
      return 8;
    default:
      return 0;
  }
}

inline int encodeVarint(uint64_t v, uint8_t out[10])
{
  int n = 0;
  while (v >= 0x80) {
    out[n++] = uint8_t(v | 0x80);
    v >>= 7;
  }
  out[n++] = uint8_t(v);
  return n;
}

inline void appendBytes(util::Vector<uint8_t, 64> &out, const void *data, size_t size)
{
  const size_t start = out.size();
  out.resize<false>(start + size);
  if (size) {
    memcpy(out.data() + start, data, size);
  }
}

inline void appendVarint(util::Vector<uint8_t, 64> &out, uint64_t v)
{
  uint8_t buf[10];
  appendBytes(out, buf, size_t(encodeVarint(v, buf)));
}

inline void appendStr(util::Vector<uint8_t, 64> &out, const void *data, size_t size)
{
  appendVarint(out, size);
  appendBytes(out, data, size);
}

inline uint64_t zigzag(int64_t v)
{
  return (uint64_t(v) << 1) ^ uint64_t(v >> 63);
}

inline int64_t unzigzag(uint64_t v)
{
  return int64_t(v >> 1) ^ -int64_t(v & 1);
}

inline bool bitAt(const uint8_t *bits, uint64_t i)
{
  return (bits[i >> 3] >> (i & 7)) & 1;
}

/* Reads a varint at p; shared by the type parser and the scanner. */
inline const char *readVarint(const uint8_t *&p, const uint8_t *end, uint64_t &out)
{
  uint64_t v = 0;
  for (int i = 0; i < 10; i++) {
    if (p == end) {
      return "record: truncated";
    }
    const uint8_t b = *p++;
    if (i == 9 && b > 1) {
      return "record: varint too long";
    }
    v |= uint64_t(b & 0x7f) << (7 * i);
    if (!(b & 0x80)) {
      if (i > 0 && b == 0) {
        return "record: varint not minimal";
      }
      out = v;
      return nullptr;
    }
  }
  return "record: varint too long";
}

} // namespace litestl::io::detail
