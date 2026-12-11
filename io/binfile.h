/**
 * `BinFile`: primitive values on an `iostream`, and an optional file header.
 *
 * - The primitives (`writeUint32`, `readString`, ...) write each value
 *   packed, in the file's byte order: `littleEndian`, which defaults to the
 *   host's. A string is a uint32 byte count and the bytes, with no terminator.
 * - The header is 12 bytes:
 *
 *       magic   : 8 bytes ("SCULPT00")
 *       flags   : 1 byte, bit 0: little endian, bit 1: compressed
 *       version : 3 bytes (major minor micro)
 *
 * Nothing here describes what the bytes mean: the caller reads them back in
 * the order it wrote them. A format that must carry its own description, so
 * that other builds and tools can read it, uses `record.h` instead
 * (documentation/serialization.md). This header used to have a schema layer
 * of its own; it was removed unused.
 */

#pragma once

// Most of these served the removed schema layer. They stay so that a user
// who got a header through this one still compiles; sculptcore's
// mesh_serialize.cc, grids.cc and vdm_store.cc include this header.
#include "../binding/binding_base.h"
#include "../binding/binding.h"
#include "../util/map.h"
#include "../util/string.h"
#include "../util/vector.h"

#include <bit>
#include <cfloat>
#include <concepts>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <istream>
#include <ostream>
#include <sstream>
#include <type_traits>

// glibc's <endian.h> defines LITTLE_ENDIAN/BIG_ENDIAN as preprocessor
// macros, which clobbers our FileFlags::LITTLE_ENDIAN enumerator. The
// macros aren't used anywhere in this header; drop them so the enum
// parses on Linux. Anything that needs the runtime endianness uses
// std::endian above instead.
#ifdef LITTLE_ENDIAN
#undef LITTLE_ENDIAN
#endif
#ifdef BIG_ENDIAN
#undef BIG_ENDIAN
#endif

namespace sculptcore::io {
using litestl::util::Map;
using litestl::util::string;
using litestl::util::stringref;
using litestl::util::Vector;
using std::iostream;

static constexpr bool hostLittleEndian = std::endian::native == std::endian::little;

enum class FileFlags {
  NONE = 0,
  LITTLE_ENDIAN = 1 << 0,
  COMPRESSED = 1 << 1,
};

struct FileHeader {
  char magic[8];
  uint8_t flags;
  uint8_t version_major;
  uint8_t version_minor;
  uint8_t version_micro;
};

static constexpr char kMagic[8] = {'S', 'C', 'U', 'L', 'P', 'T', '0', '0'};

struct BinFile {
  bool littleEndian;
  bool compressed = false;
  uint8_t version[3];
  iostream &stream;

  BinFile(iostream &stream)
      : littleEndian(hostLittleEndian), version{0, 0, 1}, stream(stream)
  {
  }

  template <typename T> inline constexpr void byteSwap(T &value)
  {
    if (littleEndian != hostLittleEndian) {
      char *c = reinterpret_cast<char *>(&value);
      int count = sizeof(T);
      for (int i = 0; i < (count >> 1); i++) {
        std::swap(c[i], c[count - i - 1]);
      }
    }
  }

  // ---------------- primitive read ----------------

  uint8_t readUint8()
  {
    uint8_t c = 0;
    stream.read(reinterpret_cast<char *>(&c), 1);
    return c;
  }
  int8_t readInt8()
  {
    int8_t c = 0;
    stream.read(reinterpret_cast<char *>(&c), 1);
    return c;
  }
  uint16_t readUint16()
  {
    uint16_t c = 0;
    stream.read(reinterpret_cast<char *>(&c), 2);
    byteSwap(c);
    return c;
  }
  int16_t readInt16()
  {
    int16_t c = 0;
    stream.read(reinterpret_cast<char *>(&c), 2);
    byteSwap(c);
    return c;
  }
  uint32_t readUint32()
  {
    uint32_t c = 0;
    stream.read(reinterpret_cast<char *>(&c), 4);
    byteSwap(c);
    return c;
  }
  int32_t readInt32()
  {
    int32_t c = 0;
    stream.read(reinterpret_cast<char *>(&c), 4);
    byteSwap(c);
    return c;
  }
  uint64_t readUint64()
  {
    uint64_t c = 0;
    stream.read(reinterpret_cast<char *>(&c), 8);
    byteSwap(c);
    return c;
  }
  int64_t readInt64()
  {
    int64_t c = 0;
    stream.read(reinterpret_cast<char *>(&c), 8);
    byteSwap(c);
    return c;
  }
  float readFloat()
  {
    float c = 0;
    stream.read(reinterpret_cast<char *>(&c), 4);
    byteSwap(c);
    return c;
  }
  double readDouble()
  {
    double c = 0;
    stream.read(reinterpret_cast<char *>(&c), 8);
    byteSwap(c);
    return c;
  }

  string readString()
  {
    uint32_t size = readUint32();
    if (size == 0) {
      return string("");
    }

    bool onHeap = size >= 512;
    char *buf = onHeap ? new char[size + 1] : static_cast<char *>(alloca(size + 1));
    stream.read(buf, size);
    buf[size] = '\0';

    string s(buf);
    if (onHeap) {
      delete[] buf;
    }
    return s;
  }

  // ---------------- primitive write ----------------

  BinFile &writeUint8(uint8_t value)
  {
    stream.write(reinterpret_cast<const char *>(&value), 1);
    return *this;
  }
  BinFile &writeInt8(int8_t value)
  {
    stream.write(reinterpret_cast<const char *>(&value), 1);
    return *this;
  }
  BinFile &writeUint16(uint16_t value)
  {
    byteSwap(value);
    stream.write(reinterpret_cast<const char *>(&value), 2);
    return *this;
  }
  BinFile &writeInt16(int16_t value)
  {
    byteSwap(value);
    stream.write(reinterpret_cast<const char *>(&value), 2);
    return *this;
  }
  BinFile &writeUint32(uint32_t value)
  {
    byteSwap(value);
    stream.write(reinterpret_cast<const char *>(&value), 4);
    return *this;
  }
  BinFile &writeInt32(int32_t value)
  {
    byteSwap(value);
    stream.write(reinterpret_cast<const char *>(&value), 4);
    return *this;
  }
  BinFile &writeUint64(uint64_t value)
  {
    byteSwap(value);
    stream.write(reinterpret_cast<const char *>(&value), 8);
    return *this;
  }
  BinFile &writeInt64(int64_t value)
  {
    byteSwap(value);
    stream.write(reinterpret_cast<const char *>(&value), 8);
    return *this;
  }
  BinFile &writeFloat(float value)
  {
    byteSwap(value);
    stream.write(reinterpret_cast<const char *>(&value), 4);
    return *this;
  }
  BinFile &writeDouble(double value)
  {
    byteSwap(value);
    stream.write(reinterpret_cast<const char *>(&value), 8);
    return *this;
  }
  /** Writes @p count 32-bit words in one stream call. Each writeUint32 costs a
   * stream sentry, which dominates for tables of tens of thousands of entries;
   * the blit is only valid when no byte swap is needed. */
  BinFile &writeUint32Array(const uint32_t *values, size_t count)
  {
    if (littleEndian == hostLittleEndian) {
      stream.write(reinterpret_cast<const char *>(values), std::streamsize(count * 4));
      return *this;
    }
    for (size_t i = 0; i < count; i++) {
      writeUint32(values[i]);
    }
    return *this;
  }

  BinFile &writeString(const string &value)
  {
    writeUint32(uint32_t(value.size()));
    if (value.size() > 0) {
      stream.write(value.c_str(), value.size());
    }
    return *this;
  }
  BinFile &writeString(const char *value)
  {
    return writeString(string(value));
  }

  // ---------------- header ----------------

  void writeHeader()
  {
    stream.write(kMagic, 8);
    uint8_t flags = 0;
    if (littleEndian) {
      flags |= uint8_t(FileFlags::LITTLE_ENDIAN);
    }
    if (compressed) {
      flags |= uint8_t(FileFlags::COMPRESSED);
    }
    stream.write(reinterpret_cast<const char *>(&flags), 1);
    stream.write(reinterpret_cast<const char *>(&version[0]), 1);
    stream.write(reinterpret_cast<const char *>(&version[1]), 1);
    stream.write(reinterpret_cast<const char *>(&version[2]), 1);
  }

  bool readHeader()
  {
    char magic[8] = {0};
    stream.read(magic, 8);
    for (int i = 0; i < 8; i++) {
      if (magic[i] != kMagic[i]) {
        return false;
      }
    }
    uint8_t flags = 0;
    stream.read(reinterpret_cast<char *>(&flags), 1);
    littleEndian = (flags & uint8_t(FileFlags::LITTLE_ENDIAN)) != 0;
    compressed = (flags & uint8_t(FileFlags::COMPRESSED)) != 0;
    stream.read(reinterpret_cast<char *>(&version[0]), 1);
    stream.read(reinterpret_cast<char *>(&version[1]), 1);
    stream.read(reinterpret_cast<char *>(&version[2]), 1);
    return true;
  }
};

} // namespace sculptcore::io
