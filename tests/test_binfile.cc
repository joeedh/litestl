#include "../io/binfile.h"
#include "test_util.h"

#include <cstdio>
#include <cstring>
#include <sstream>

test_init;

using namespace litestl;
using namespace sculptcore::io;

static void test_numeric_roundtrip(bool flipEndian)
{
  std::stringstream ss;
  BinFile bf(ss);
  if (flipEndian) {
    bf.littleEndian = !sculptcore::io::hostLittleEndian;
  }

  bf.writeUint8(0xAB);
  bf.writeInt8(-7);
  bf.writeUint16(0xBEEF);
  bf.writeInt16(-12345);
  bf.writeUint32(0xDEADBEEFu);
  bf.writeInt32(-987654321);
  bf.writeUint64(0x0123456789ABCDEFull);
  bf.writeInt64(-1234567890123456789ll);
  bf.writeFloat(3.5f);
  bf.writeDouble(-2.71828);

  test_assert(bf.readUint8() == 0xAB);
  test_assert(bf.readInt8() == -7);
  test_assert(bf.readUint16() == 0xBEEF);
  test_assert(bf.readInt16() == -12345);
  test_assert(bf.readUint32() == 0xDEADBEEFu);
  test_assert(bf.readInt32() == -987654321);
  test_assert(bf.readUint64() == 0x0123456789ABCDEFull);
  test_assert(bf.readInt64() == -1234567890123456789ll);
  test_assert(bf.readFloat() == 3.5f);
  test_assert(bf.readDouble() == -2.71828);
}

static void test_string_roundtrip()
{
  std::stringstream ss;
  BinFile bf(ss);

  util::string small = "hello, world";
  util::string empty = "";
  util::string large;
  for (int i = 0; i < 1024; i++) {
    large += char('a' + (i % 26));
  }

  bf.writeString(small);
  bf.writeString(empty);
  bf.writeString(large);

  util::string s1 = bf.readString();
  util::string s2 = bf.readString();
  util::string s3 = bf.readString();

  test_assert(s1 == small);
  test_assert(s2 == empty);
  test_assert(s3 == large);
}

static void test_header_roundtrip()
{
  std::stringstream ss;
  BinFile bf(ss);
  bf.version[0] = 4;
  bf.version[1] = 2;
  bf.version[2] = 9;
  bf.writeHeader();

  std::stringstream ss2(ss.str());
  BinFile bf2(ss2);
  test_assert(bf2.readHeader());
  test_assert(bf2.version[0] == 4);
  test_assert(bf2.version[1] == 2);
  test_assert(bf2.version[2] == 9);
  test_assert(bf2.littleEndian == bf.littleEndian);
}

static bool bytesEqual(const std::string &got, const unsigned char *want, size_t n)
{
  return got.size() == n && std::memcmp(got.data(), want, n) == 0;
}

/* Pins the bytes files already hold: sculptcore's saved meshes, grids and
 * VDM stores are this header followed by these primitives. */
static void test_bytes_pinned(bool little)
{
  std::stringstream ss;
  BinFile bf(ss);
  bf.littleEndian = little;
  bf.compressed = true;
  bf.version[0] = 1;
  bf.version[1] = 2;
  bf.version[2] = 3;
  bf.writeHeader();
  bf.writeUint16(0x0102);
  bf.writeUint32(0x01020304u);
  const uint32_t arr[2] = {0x0A0B0C0Du, 0x11223344u};
  bf.writeUint32Array(arr, 2);
  bf.writeString("ab");

  const unsigned char le[] = {'S',  'C',  'U',  'L',  'P',  'T',  '0',  '0',  0x03, 1,
                              2,    3,    0x02, 0x01, 0x04, 0x03, 0x02, 0x01, 0x0D, 0x0C,
                              0x0B, 0x0A, 0x44, 0x33, 0x22, 0x11, 2,    0,    0,    0,
                              'a',  'b'};
  const unsigned char be[] = {'S',  'C',  'U',  'L',  'P',  'T',  '0',  '0',  0x02, 1,
                              2,    3,    0x01, 0x02, 0x01, 0x02, 0x03, 0x04, 0x0A, 0x0B,
                              0x0C, 0x0D, 0x11, 0x22, 0x33, 0x44, 0,    0,    0,    2,
                              'a',  'b'};
  test_assert(little ? bytesEqual(ss.str(), le, sizeof(le)) : bytesEqual(ss.str(), be, sizeof(be)));

  std::stringstream in(ss.str());
  BinFile rd(in);
  test_assert(rd.readHeader());
  test_assert(rd.littleEndian == little);
  test_assert(rd.compressed);
  test_assert(rd.readUint16() == 0x0102);
  test_assert(rd.readUint32() == 0x01020304u);
  test_assert(rd.readUint32() == 0x0A0B0C0Du);
  test_assert(rd.readUint32() == 0x11223344u);
  test_assert(rd.readString() == util::string("ab"));
}

static void test_bad_magic()
{
  std::stringstream ss("SCULPT01abcd");
  BinFile bf(ss);
  test_assert(!bf.readHeader());
}

int main()
{
  test_numeric_roundtrip(false);
  test_numeric_roundtrip(true);
  test_string_roundtrip();
  test_header_roundtrip();
  test_bytes_pinned(true);
  test_bytes_pinned(false);
  test_bad_magic();

  return test_end();
}
