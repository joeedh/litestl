#include "../io/png.h"
#include "../util/hash128.h"

#include "splitmix64.h"
#include "test_harness.h"

#include <cinttypes>
#include <climits>
#include <cstdio>
#include <cstring>

test_init;

using namespace litestl;
namespace png = io::png;
using util::Vector;

/* Independent of png.h's table and deferred modulo. */
static uint32_t crc32_bitwise(const uint8_t *p, size_t n)
{
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    for (int k = 0; k < 8; k++) {
      c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
  }
  return ~c;
}

static uint32_t adler32_naive(const uint8_t *p, size_t n)
{
  uint32_t a = 1, b = 0;
  for (size_t i = 0; i < n; i++) {
    a = (a + p[i]) % 65521;
    b = (b + a) % 65521;
  }
  return (b << 16) | a;
}

static uint32_t get32be(const uint8_t *p)
{
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

struct DecodedPng {
  int width = 0, height = 0, channels = 0;
  int idats = 0, blocks = 0;
  Vector<uint8_t> pixels;
};

static bool quiet_rejects = false;

static bool reject(const char *why)
{
  if (!quiet_rejects) {
    fprintf(stderr, "decode: %s\n", why);
  }
  return false;
}

/* Accepts only what png.h should produce: 8-bit, non-interlaced, stored
 * deflate blocks, filter type 0. Every CRC and the Adler-32 are checked. */
static bool decode(const uint8_t *png, size_t n, DecodedPng &d)
{
  static const uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
  if (n < 8 || memcmp(png, kSig, 8) != 0) {
    return reject("signature");
  }
  size_t pos = 8;
  Vector<uint8_t> zlib;
  bool haveHeader = false, haveEnd = false;
  while (pos < n) {
    if (haveEnd) {
      return reject("data after IEND");
    }
    if (n - pos < 12) {
      return reject("truncated chunk");
    }
    const uint32_t len = get32be(png + pos);
    if (len > n - pos - 12) {
      return reject("chunk length past end");
    }
    const uint8_t *type = png + pos + 4;
    const uint8_t *data = type + 4;
    if (get32be(data + len) != crc32_bitwise(type, len + 4)) {
      return reject("chunk CRC");
    }
    if (memcmp(type, "IHDR", 4) == 0) {
      if (haveHeader || pos != 8 || len != 13) {
        return reject("IHDR");
      }
      haveHeader = true;
      d.width = int(get32be(data));
      d.height = int(get32be(data + 4));
      static const int kChannels[7] = {1, 0, 3, 0, 2, 0, 4};
      if (data[8] != 8 || data[9] > 6 || !kChannels[data[9]] || data[10] || data[11] ||
          data[12] || d.width <= 0 || d.height <= 0)
      {
        return reject("IHDR fields");
      }
      d.channels = kChannels[data[9]];
    }
    else if (memcmp(type, "IDAT", 4) == 0) {
      if (!haveHeader || len == 0) {
        return reject("IDAT");
      }
      const size_t start = zlib.size();
      zlib.resize<false>(start + len);
      memcpy(zlib.data() + start, data, len);
      d.idats++;
    }
    else if (memcmp(type, "IEND", 4) == 0) {
      if (len != 0) {
        return reject("IEND length");
      }
      haveEnd = true;
    }
    else {
      return reject("unexpected chunk");
    }
    pos += 12 + len;
  }
  if (!haveHeader || !haveEnd || d.idats == 0) {
    return reject("missing chunk");
  }

  const uint8_t *z = zlib.data();
  const size_t zn = zlib.size();
  if (zn < 6 || (z[0] & 0x0F) != 8 || (z[0] >> 4) > 7 || (z[1] & 0x20) ||
      ((uint32_t(z[0]) << 8) | z[1]) % 31 != 0)
  {
    return reject("zlib header");
  }
  size_t zp = 2;
  Vector<uint8_t> raw;
  for (bool final = false; !final;) {
    if (zn - zp < 5) {
      return reject("truncated block header");
    }
    final = z[zp] & 1;
    /* Only stored blocks, each starting on a byte boundary, so the header's
     * other five bits are padding. */
    if (z[zp] != (final ? 1 : 0)) {
      return reject("not a stored block");
    }
    const uint32_t len = z[zp + 1] | (uint32_t(z[zp + 2]) << 8);
    const uint32_t nlen = z[zp + 3] | (uint32_t(z[zp + 4]) << 8);
    if ((len ^ 0xFFFFu) != nlen) {
      return reject("LEN/NLEN");
    }
    zp += 5;
    if (zn - zp < len) {
      return reject("truncated block");
    }
    const size_t start = raw.size();
    raw.resize<false>(start + len);
    memcpy(raw.data() + start, z + zp, len);
    zp += len;
    d.blocks++;
  }
  if (zn - zp != 4) {
    return reject("zlib trailer");
  }
  if (get32be(z + zp) != adler32_naive(raw.data(), raw.size())) {
    return reject("Adler-32");
  }

  const size_t rowBytes = size_t(d.width) * size_t(d.channels);
  if (raw.size() != (rowBytes + 1) * size_t(d.height)) {
    return reject("raw size");
  }
  d.pixels.resize<false>(rowBytes * size_t(d.height));
  for (int y = 0; y < d.height; y++) {
    const uint8_t *row = raw.data() + size_t(y) * (rowBytes + 1);
    if (row[0] != 0) {
      return reject("filter type");
    }
    memcpy(d.pixels.data() + size_t(y) * rowBytes, row + 1, rowBytes);
  }
  return true;
}

static bool bytes_equal(const uint8_t *a, size_t an, const uint8_t *b, size_t bn)
{
  return an == bn && (an == 0 || memcmp(a, b, an) == 0);
}

static void fill_random(Vector<uint8_t> &pixels, size_t n, uint64_t seed)
{
  test::SplitMix64 rng(seed);
  pixels.resize<false>(n);
  for (size_t i = 0; i < n; i++) {
    pixels[int(i)] = uint8_t(rng.next() >> 56);
  }
}

static void test_checksums()
{
  test_assert(png::crc32("123456789", 9) == 0xCBF43926u);
  test_assert(png::crc32("", 0) == 0);
  test_assert(png::crc32("IEND", 4) == 0xAE426082u);
  test_assert(png::adler32("Wikipedia", 9) == 0x11E60398u);
  test_assert(png::adler32("", 0) == 1);

  /* All-0xFF runs maximise the sums the deferred modulo must not overflow. */
  Vector<uint8_t> buf;
  buf.resize<false>(200000);
  memset(buf.data(), 0xFF, buf.size());
  test_assert(png::adler32(buf.data(), buf.size()) == adler32_naive(buf.data(), buf.size()));
  fill_random(buf, 200000, 7);
  test_assert(png::adler32(buf.data(), buf.size()) == adler32_naive(buf.data(), buf.size()));
  test_assert(png::crc32(buf.data(), buf.size()) == crc32_bitwise(buf.data(), buf.size()));

  /* Continuation over split input equals one pass. */
  const size_t splits[] = {0, 1, 5551, 5552, 5553, 100000, 199999, 200000};
  for (size_t s : splits) {
    const uint32_t a = png::adler32(buf.data() + s, buf.size() - s, png::adler32(buf.data(), s));
    const uint32_t c = png::crc32(buf.data() + s, buf.size() - s, png::crc32(buf.data(), s));
    test_assert(a == png::adler32(buf.data(), buf.size()));
    test_assert(c == png::crc32(buf.data(), buf.size()));
  }
}

static void test_round_trips()
{
  struct Size {
    int w, h;
  };
  /* Per channel count: 1x1, small, rows that straddle stored blocks, a raw
   * stream of exactly 65535 and 65536 bytes (w * c + 1 per row, one row), a
   * wide single row and a tall single column that cross block boundaries. */
  const Size sizes[] = {{1, 1}, {3, 2}, {17, 9}, {300, 200}, {1, 70000}, {70000, 1}};
  int cases = 0;
  for (int c = 1; c <= 4; c++) {
    Size all[16];
    int count = 0;
    for (const Size &s : sizes) {
      all[count++] = s;
    }
    if ((65534 % c) == 0) {
      all[count++] = {65534 / c, 1};
      all[count++] = {65534 / c + 1, 1}; /* 65535 + c bytes */
    }
    for (int i = 0; i < count; i++) {
      const int w = all[i].w, h = all[i].h;
      Vector<uint8_t> pixels;
      fill_random(pixels, size_t(w) * h * c, uint64_t(c) * 1000 + i);
      Vector<uint8_t> out;
      test_assert(png::encode(pixels.data(), w, h, c, out));

      const uint64_t raw = (uint64_t(w) * c + 1) * h;
      const uint64_t blocks = (raw + 65534) / 65535;
      const uint64_t zbytes = 2 + 5 * blocks + raw + 4;
      const uint64_t idats = (zbytes + png::kMaxIdatBytes - 1) / png::kMaxIdatBytes;
      test_assert(out.size() == 8 + 25 + 12 * idats + zbytes + 12);

      DecodedPng d;
      const bool ok = decode(out.data(), out.size(), d);
      if (!ok) {
        fprintf(stderr, "  %dx%d c=%d\n", w, h, c);
      }
      test_assert(ok);
      test_assert(d.width == w && d.height == h && d.channels == c);
      test_assert(uint64_t(d.blocks) == blocks && uint64_t(d.idats) == idats);
      test_assert(bytes_equal(d.pixels.data(), d.pixels.size(), pixels.data(), pixels.size()));
      cases++;
    }
  }
  printf("round trips: %d ok\n", cases);
}

/* Crosses the 1 MiB IDAT boundary, so the zlib stream spans two chunks. */
static void test_multi_idat()
{
  const int w = 700, h = 400, c = 4;
  Vector<uint8_t> pixels;
  fill_random(pixels, size_t(w) * h * c, 99);
  Vector<uint8_t> out;
  test_assert(png::encode(pixels.data(), w, h, c, out));
  DecodedPng d;
  test_assert(decode(out.data(), out.size(), d));
  test_assert(d.idats == 2);
  test_assert(bytes_equal(d.pixels.data(), d.pixels.size(), pixels.data(), pixels.size()));

  /* The decoder must notice a single flipped bit anywhere. */
  const size_t flips[] = {20, 40, out.size() / 2, out.size() - 20, out.size() - 1};
  quiet_rejects = true;
  for (size_t at : flips) {
    out[int(at)] ^= 0x10;
    DecodedPng bad;
    test_assert(!decode(out.data(), out.size(), bad));
    out[int(at)] ^= 0x10;
  }
  quiet_rejects = false;
}

static void golden_image(uint8_t *pixels, int w, int h)
{
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      uint8_t *p = pixels + (y * w + x) * 4;
      p[0] = uint8_t(x * 64);
      p[1] = uint8_t(y * 100);
      p[2] = uint8_t((x + y) * 30);
      p[3] = uint8_t(255 - x * y * 20);
    }
  }
}

/* Pinned output bytes. Changing them is a format change: do it deliberately.
 * LITESTL_PRINT_GOLDENS=1 prints the current values. */
static void test_goldens()
{
  const bool print = getenv("LITESTL_PRINT_GOLDENS") != nullptr;

  uint8_t small[4 * 3 * 4];
  golden_image(small, 4, 3);
  Vector<uint8_t> out;
  test_assert(png::encode(small, 4, 3, 4, out));
  /* Checked against Python's zlib when pinned. */
  static const uint8_t kSmall[] = {
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
      0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x03,
      0x08, 0x06, 0x00, 0x00, 0x00, 0xb4, 0xf4, 0xae, 0xc6, 0x00, 0x00, 0x00,
      0x3e, 0x49, 0x44, 0x41, 0x54, 0x78, 0x01, 0x01, 0x33, 0x00, 0xcc, 0xff,
      0x00, 0x00, 0x00, 0x00, 0xff, 0x40, 0x00, 0x1e, 0xff, 0x80, 0x00, 0x3c,
      0xff, 0xc0, 0x00, 0x5a, 0xff, 0x00, 0x00, 0x64, 0x1e, 0xff, 0x40, 0x64,
      0x3c, 0xeb, 0x80, 0x64, 0x5a, 0xd7, 0xc0, 0x64, 0x78, 0xc3, 0x00, 0x00,
      0xc8, 0x3c, 0xff, 0x40, 0xc8, 0x5a, 0xd7, 0x80, 0xc8, 0x78, 0xaf, 0xc0,
      0xc8, 0x96, 0x87, 0x02, 0x3d, 0x17, 0x41, 0x14, 0xc4, 0x3c, 0xd6, 0x00,
      0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
  };
  if (print) {
    printf("small (%d bytes):", int(out.size()));
    for (size_t i = 0; i < out.size(); i++) {
      printf("%s0x%02x,", i % 12 ? " " : "\n      ", out[int(i)]);
    }
    printf("\n");
  }
  test_assert(bytes_equal(out.data(), out.size(), kSmall, sizeof(kSmall)));

  Vector<uint8_t> pixels;
  fill_random(pixels, 700 * 400 * 4, 12345);
  test_assert(png::encode(pixels.data(), 700, 400, 4, out));
  const hash::Hash128 h = hash::hash128(out.data(), out.size());
  const hash::Hash128 expected = {0xb83b60bacf3ce356ull, 0x7cd8654e6d5bc5aeull};
  if (print) {
    printf("large: {0x%016" PRIx64 "ull, 0x%016" PRIx64 "ull}\n", h.lo, h.hi);
  }
  test_assert(h == expected);

  /* Identical input, identical bytes, whatever the output vector's inline size. */
  Vector<uint8_t, 256> again;
  test_assert(png::encode(pixels.data(), 700, 400, 4, again));
  test_assert(bytes_equal(again.data(), again.size(), out.data(), out.size()));
}

static void test_invalid()
{
  uint8_t px[16] = {};
  Vector<uint8_t> out;
  auto rejected = [&](const uint8_t *p, int w, int h, int c) {
    out.clear();
    out.append(1); /* must come back empty */
    return !png::encode(p, w, h, c, out) && out.size() == 0;
  };
  test_assert(rejected(nullptr, 1, 1, 4));
  test_assert(rejected(px, 0, 1, 4));
  test_assert(rejected(px, 1, 0, 4));
  test_assert(rejected(px, -1, 1, 4));
  test_assert(rejected(px, 1, -1, 4));
  test_assert(rejected(px, 1, 1, 0));
  test_assert(rejected(px, 1, 1, 5));
  test_assert(rejected(px, 1, 1, -3));
  /* Too large to encode: rejected before the pixels are read. */
  test_assert(rejected(px, INT_MAX, INT_MAX, 4));
  test_assert(rejected(px, INT_MAX, 1, 1));
  test_assert(rejected(px, 1, INT_MAX, 1));
  test_assert(rejected(px, 40000, 40000, 4));

  const char *path = "test_png_invalid.png";
  remove(path);
  test_assert(!png::write(path, nullptr, 1, 1, 4));
  test_assert(!png::write(path, px, 1, 1, 7));
  if (FILE *f = fopen(path, "rb")) {
    fclose(f);
    test_assert(!"write created a file for an invalid image");
  }
  test_assert(!png::write(nullptr, px, 1, 1, 4));
  test_assert(!png::write("no_such_dir_for_test_png/x.png", px, 1, 1, 4));
}

static void test_write_file()
{
  const int w = 123, h = 45, c = 3;
  Vector<uint8_t> pixels;
  fill_random(pixels, size_t(w) * h * c, 5);
  Vector<uint8_t> expected;
  test_assert(png::encode(pixels.data(), w, h, c, expected));

  const char *path = "test_png_out.png";
  test_assert(png::write(path, pixels.data(), w, h, c));
  FILE *f = fopen(path, "rb");
  test_assert(f != nullptr);
  if (!f) {
    return;
  }
  Vector<uint8_t> got;
  uint8_t buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
    const size_t start = got.size();
    got.resize<false>(start + n);
    memcpy(got.data() + start, buf, n);
  }
  fclose(f);
  remove(path);
  test_assert(bytes_equal(got.data(), got.size(), expected.data(), expected.size()));
}

int main()
{
  test_checksums();
  test_round_trips();
  test_multi_idat();
  test_goldens();
  test_invalid();
  test_write_file();
  return test_end();
}
