#include "../io/deflate.h"
#include "../io/png.h"
#include "../util/hash128.h"

#include "splitmix64.h"
#include "test_harness.h"

#include <cinttypes>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>

test_init;

using namespace litestl;
namespace deflate = io::deflate;
namespace png = io::png;
using util::Vector;

/* ---- an independent inflater: stored and fixed-Huffman blocks only ---- */

struct BitReader {
  const uint8_t *p;
  size_t n, pos = 0;
  int bit = 0;
  bool bad = false;

  uint32_t bits(int k) /* least significant first */
  {
    uint32_t v = 0;
    for (int i = 0; i < k; i++) {
      if (pos >= n) {
        bad = true;
        return 0;
      }
      v |= uint32_t((p[pos] >> bit) & 1u) << i;
      if (++bit == 8) {
        bit = 0;
        pos++;
      }
    }
    return v;
  }
  uint32_t code(int k) /* a Huffman code, most significant first */
  {
    uint32_t v = 0;
    for (int i = 0; i < k; i++) {
      v = (v << 1) | bits(1);
    }
    return v;
  }
};

/* RFC 1951 3.2.5, written out separately from deflate.h's tables. */
static const uint16_t kLenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                      2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t kDistBase[30] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                       33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                       1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                       6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

/* RFC 1951 3.2.6: 7-bit codes 0..23 are 256..279, 8-bit 0x30..0xBF are 0..143,
 * 8-bit 0xC0..0xC7 are 280..287, 9-bit 0x190..0x1FF are 144..255. */
static uint32_t fixed_symbol(BitReader &r)
{
  uint32_t c = r.code(7);
  if (c <= 23) {
    return 256 + c;
  }
  c = (c << 1) | r.bits(1);
  if (c >= 0x30 && c <= 0xBF) {
    return c - 0x30;
  }
  if (c >= 0xC0 && c <= 0xC7) {
    return 280 + (c - 0xC0);
  }
  c = (c << 1) | r.bits(1);
  return 144 + (c - 0x190);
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

struct InflateStats {
  int stored = 0, fixed = 0;
  int matches = 0, maxDist = 0, maxLen = 0;
};

static bool inflate(const uint8_t *z, size_t n, Vector<uint8_t> &out, InflateStats *stats = nullptr)
{
  out.clear();
  InflateStats st;
  if (n < 6 || (z[0] & 15) != 8 || (z[0] >> 4) > 7 || ((uint32_t(z[0]) << 8) | z[1]) % 31 != 0 ||
      (z[1] & 0x20))
  {
    return false;
  }
  BitReader r{z + 2, n - 6};
  bool last = false;
  while (!last && !r.bad) {
    last = r.bits(1) != 0;
    const uint32_t type = r.bits(2);
    if (type == 0) {
      if (r.bit) {
        r.bit = 0;
        r.pos++;
      }
      const uint32_t len = r.bits(16), nlen = r.bits(16);
      if ((len ^ 0xFFFFu) != nlen) {
        return false;
      }
      for (uint32_t i = 0; i < len && !r.bad; i++) {
        out.append(uint8_t(r.bits(8)));
      }
      st.stored++;
      continue;
    }
    if (type != 1) {
      return false; /* dynamic codes: zlibCompress never writes them */
    }
    st.fixed++;
    for (;;) {
      const uint32_t s = fixed_symbol(r);
      if (r.bad || s > 285) {
        return false;
      }
      if (s < 256) {
        out.append(uint8_t(s));
        continue;
      }
      if (s == 256) {
        break;
      }
      const uint32_t li = s - 257;
      const uint32_t len = kLenBase[li] + r.bits(kLenExtra[li]);
      const uint32_t di = r.code(5);
      if (di > 29) {
        return false;
      }
      const uint32_t dist = kDistBase[di] + r.bits(kDistExtra[di]);
      if (r.bad || dist > uint32_t(out.size()) || dist > 32768) {
        return false;
      }
      const size_t from = out.size() - dist;
      for (uint32_t i = 0; i < len; i++) {
        const uint8_t v = out[int(from + i)]; /* a copy: append may reallocate */
        out.append(v);
      }
      st.matches++;
      st.maxDist = int(dist) > st.maxDist ? int(dist) : st.maxDist;
      st.maxLen = int(len) > st.maxLen ? int(len) : st.maxLen;
    }
  }
  /* The trailer must follow the last block's final byte exactly. */
  if (r.bad || r.pos + (r.bit ? 1 : 0) != n - 6) {
    return false;
  }
  if (stats) {
    *stats = st;
  }
  return get32be(z + n - 4) == adler32_naive(out.data(), out.size());
}

/* ---- a PNG decoder for what encode() writes: any IDAT split, filters 0-2 ---- */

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

struct Decoded {
  int width = 0, height = 0, channels = 0, idats = 0;
  Vector<uint8_t> pixels;
};

static bool decode_png(const uint8_t *d, size_t n, Decoded &out)
{
  static const uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
  if (n < 8 || memcmp(d, kSig, 8) != 0) {
    return false;
  }
  Vector<uint8_t> idat;
  bool haveEnd = false;
  for (size_t p = 8; p < n;) {
    if (haveEnd || n - p < 12) {
      return false;
    }
    const uint32_t len = get32be(d + p);
    if (len > n - p - 12) {
      return false;
    }
    const uint8_t *type = d + p + 4, *body = d + p + 8;
    if (get32be(body + len) != crc32_bitwise(type, len + 4)) {
      return false;
    }
    if (!memcmp(type, "IHDR", 4)) {
      static const int kChannels[7] = {1, 0, 3, 0, 2, 0, 4};
      if (p != 8 || len != 13 || body[8] != 8 || body[9] > 6 || !kChannels[body[9]] || body[10] ||
          body[11] || body[12])
      {
        return false;
      }
      out.width = int(get32be(body));
      out.height = int(get32be(body + 4));
      out.channels = kChannels[body[9]];
    }
    else if (!memcmp(type, "IDAT", 4)) {
      const size_t start = idat.size();
      idat.resize<false>(start + len);
      memcpy(idat.data() + start, body, len);
      out.idats++;
    }
    else if (!memcmp(type, "IEND", 4)) {
      haveEnd = true;
    }
    else {
      return false;
    }
    p += 12 + len;
  }
  Vector<uint8_t> raw;
  if (!haveEnd || out.width <= 0 || out.height <= 0 || !inflate(idat.data(), idat.size(), raw)) {
    return false;
  }
  const size_t bpp = size_t(out.channels);
  const size_t row = size_t(out.width) * bpp;
  if (raw.size() != (row + 1) * size_t(out.height)) {
    return false;
  }
  out.pixels.resize<false>(row * size_t(out.height));
  for (int y = 0; y < out.height; y++) {
    const uint8_t f = raw[int(size_t(y) * (row + 1))];
    const uint8_t *src = raw.data() + size_t(y) * (row + 1) + 1;
    uint8_t *dst = out.pixels.data() + size_t(y) * row;
    const uint8_t *up = y ? dst - row : nullptr;
    for (size_t x = 0; x < row; x++) {
      const uint8_t a = x >= bpp ? dst[x - bpp] : 0, b = up ? up[x] : 0;
      switch (f) {
        case 0: dst[x] = src[x]; break;
        case 1: dst[x] = uint8_t(src[x] + a); break;
        case 2: dst[x] = uint8_t(src[x] + b); break;
        default: return false; /* the encoder uses None, Sub and Up only */
      }
    }
  }
  return true;
}

static bool bytes_equal(const uint8_t *a, size_t an, const uint8_t *b, size_t bn)
{
  return an == bn && (an == 0 || memcmp(a, b, an) == 0);
}

/* ---- tests ---- */

enum Kind { Flat, Noise, Ramp, FarRepeats, Text, kKinds };

static void fill(Vector<uint8_t> &v, size_t n, int kind, uint64_t seed)
{
  test::SplitMix64 rng(seed);
  v.resize<false>(n);
  static const char kWords[] = "the quick brown fox jumps over the lazy dog; ";
  for (size_t i = 0; i < n; i++) {
    uint8_t b = 0;
    switch (kind) {
      case Flat: b = 0x55; break;
      case Noise: b = uint8_t(rng.next() >> 56); break;
      case Ramp: b = uint8_t((i / 4) % 251 + (i & 3)); break;
      case FarRepeats: b = (i / 40000) % 2 ? uint8_t(rng.next() >> 56) : uint8_t(i % 7); break;
      default: b = uint8_t(kWords[(i * 7 + (rng.next() >> 61)) % (sizeof(kWords) - 1)]); break;
    }
    v[int(i)] = b;
  }
}

static bool zlib_round_trip(const uint8_t *data, size_t n, InflateStats *stats = nullptr, size_t *zsize = nullptr)
{
  Vector<uint8_t> z, back;
  if (!deflate::zlibCompress(data, n, z)) {
    return false;
  }
  InflateStats st;
  const bool ok = inflate(z.data(), z.size(), back, &st) && bytes_equal(back.data(), back.size(), data, n) &&
                  st.stored == 0 && st.fixed == 1 && uint64_t(z.size()) <= deflate::zlibCompressBound(n);
  if (stats) {
    *stats = st;
  }
  if (zsize) {
    *zsize = z.size();
  }
  return ok;
}

static void test_zlib_round_trips()
{
  test_assert(zlib_round_trip(nullptr, 0));
  const uint8_t tiny[4] = {1, 2, 1, 2};
  for (size_t n = 1; n <= 4; n++) {
    test_assert(zlib_round_trip(tiny, n));
  }

  /* Sizes around the shortest and longest match, and many windows long. */
  const size_t sizes[] = {3, 5, 257, 258, 259, 1000, 32767, 32768, 32769, 100000, 300000};
  int cases = 0;
  for (int kind = 0; kind < kKinds; kind++) {
    for (size_t n : sizes) {
      Vector<uint8_t> data;
      fill(data, n, kind, uint64_t(kind) * 100 + n);
      size_t zsize = 0;
      const bool ok = zlib_round_trip(data.data(), n, nullptr, &zsize);
      if (!ok) {
        fprintf(stderr, "  kind %d, n %zu\n", kind, n);
      }
      test_assert(ok);
      if (kind == Flat && n >= 1000) {
        test_assert(zsize * 50 < n);
      }
      cases++;
    }
  }
  printf("zlib round trips: %d ok\n", cases);
}

/* Repeats at exactly the window's distance must be found; one byte further
 * must not be (deflate can't express 32769). */
static void test_window_edge()
{
  for (const size_t dist : {size_t(32768), size_t(32769)}) {
    Vector<uint8_t> data;
    test::SplitMix64 rng(dist);
    for (size_t i = 0; i < 100000; i++) {
      data.append(i < dist ? uint8_t(rng.next() >> 56) : data[int(i - dist)]);
    }
    InflateStats st;
    size_t zsize = 0;
    test_assert(zlib_round_trip(data.data(), data.size(), &st, &zsize));
    if (dist == 32768) {
      test_assert(st.maxDist == 32768 && st.maxLen == 258);
      test_assert(zsize < data.size() / 2);
    }
    else {
      test_assert(zsize > data.size() * 9 / 10); /* the repeats are out of reach */
    }
  }
}

static void test_bound()
{
  test_assert(deflate::zlibCompressBound(0) == 2 + 2 + 4);
  /* Noise is all 8- and 9-bit literals, so it comes close to the bound. */
  Vector<uint8_t> data, z;
  fill(data, 50000, Noise, 3);
  test_assert(deflate::zlibCompress(data.data(), data.size(), z));
  test_assert(uint64_t(z.size()) <= deflate::zlibCompressBound(data.size()));
  test_assert(z.size() > data.size());

  /* Too large for a Vector: rejected before the input is read. */
  z.append(1);
  test_assert(!deflate::zlibCompress(nullptr, size_t(0x7FFFFFFF) / 9 * 8, z) && z.size() == 0);
}

static void test_png_round_trips()
{
  struct Size {
    int w, h;
  };
  const Size sizes[] = {{1, 1}, {3, 2}, {17, 9}, {64, 65}, {200, 201}, {1, 300}, {300, 1}};
  int cases = 0;
  for (int c = 1; c <= 4; c++) {
    for (int kind = 0; kind < kKinds; kind++) {
      for (const Size &s : sizes) {
        Vector<uint8_t> pixels, out;
        fill(pixels, size_t(s.w) * s.h * c, kind, uint64_t(c) * 1000 + kind * 10 + s.w);
        test_assert(png::encode(pixels.data(), s.w, s.h, c, out, png::Compression::Deflate));
        Decoded d;
        const bool ok = decode_png(out.data(), out.size(), d) && d.width == s.w && d.height == s.h &&
                        d.channels == c && d.idats == 1 &&
                        bytes_equal(d.pixels.data(), d.pixels.size(), pixels.data(), pixels.size());
        if (!ok) {
          fprintf(stderr, "  %dx%d c=%d kind %d\n", s.w, s.h, c, kind);
        }
        test_assert(ok);
        cases++;
      }
    }
  }
  printf("png round trips: %d ok\n", cases);

  /* Noise doesn't compress, so this one spans two IDAT chunks. */
  Vector<uint8_t> pixels, out;
  fill(pixels, 700 * 400 * 4, Noise, 99);
  test_assert(png::encode(pixels.data(), 700, 400, 4, out, png::Compression::Deflate));
  Decoded d;
  test_assert(decode_png(out.data(), out.size(), d));
  test_assert(d.idats == 2);
  test_assert(bytes_equal(d.pixels.data(), d.pixels.size(), pixels.data(), pixels.size()));

  /* A flat image shrinks far below the stored encoding. */
  Vector<uint8_t> stored;
  fill(pixels, 256 * 256 * 4, Flat, 0);
  test_assert(png::encode(pixels.data(), 256, 256, 4, stored));
  test_assert(png::encode(pixels.data(), 256, 256, 4, out, png::Compression::Deflate));
  test_assert(out.size() * 100 < stored.size());

  /* write() passes the option through. */
  const char *path = "test_deflate_out.png";
  test_assert(png::write(path, pixels.data(), 256, 256, 4, png::Compression::Deflate));
  FILE *f = fopen(path, "rb");
  test_assert(f != nullptr);
  if (f) {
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
    test_assert(bytes_equal(got.data(), got.size(), out.data(), out.size()));
  }
}

static void test_png_defaults_and_invalid()
{
  /* The default is still Compression::Stored. */
  Vector<uint8_t> pixels, a, b;
  fill(pixels, 30 * 20 * 3, Ramp, 1);
  test_assert(png::encode(pixels.data(), 30, 20, 3, a));
  test_assert(png::encode(pixels.data(), 30, 20, 3, b, png::Compression::Stored));
  test_assert(bytes_equal(a.data(), a.size(), b.data(), b.size()));

  uint8_t px[16] = {};
  auto rejected = [&](const uint8_t *p, int w, int h, int c) {
    a.clear();
    a.append(1); /* must come back empty */
    return !png::encode(p, w, h, c, a, png::Compression::Deflate) && a.size() == 0;
  };
  test_assert(rejected(nullptr, 1, 1, 4));
  test_assert(rejected(px, 0, 1, 4));
  test_assert(rejected(px, 1, -1, 4));
  test_assert(rejected(px, 1, 1, 5));
  test_assert(rejected(px, INT_MAX, INT_MAX, 4));
  test_assert(rejected(px, 40000, 40000, 4));
}

/* Pinned output. Changing it is a format change: do it deliberately.
 * LITESTL_PRINT_GOLDENS=1 prints the current values. */
static void test_goldens()
{
  const bool print = getenv("LITESTL_PRINT_GOLDENS") != nullptr;
  Vector<uint8_t> data, z;

  /* Checked against Python's zlib.decompress when pinned, as were the zlib
   * stream and the PNG (inflated and unfiltered) hashed below. */
  static const char kText[] = "abcabcabcabcabcabc xyz xyz xyz";
  test_assert(deflate::zlibCompress(kText, sizeof(kText) - 1, z));
  static const uint8_t kSmall[] = {
      0x78, 0x01, 0x4b, 0x4c, 0x4a, 0x46, 0x43, 0x0a, 0x15, 0x95, 0x55, 0x30,
      0x0c, 0x00, 0xb0, 0xb8, 0x0b, 0x86,
  };
  if (print) {
    printf("small (%d bytes):", int(z.size()));
    for (size_t i = 0; i < z.size(); i++) {
      printf("%s0x%02x,", i % 12 ? " " : "\n      ", z[int(i)]);
    }
    printf("\n");
  }
  test_assert(bytes_equal(z.data(), z.size(), kSmall, sizeof(kSmall)));

  for (int kind = 0; kind < kKinds; kind++) {
    Vector<uint8_t> part;
    fill(part, 40000, kind, 777);
    const size_t start = data.size();
    data.resize<false>(start + part.size());
    memcpy(data.data() + start, part.data(), part.size());
  }
  test_assert(deflate::zlibCompress(data.data(), data.size(), z));
  const hash::Hash128 hz = hash::hash128(z.data(), z.size());
  const hash::Hash128 expectZ = {0x5a7ee9759cfa5979ull, 0x4e45df7ba4d3d8b8ull};

  Vector<uint8_t> out;
  test_assert(png::encode(data.data(), 200, 250, 4, out, png::Compression::Deflate));
  const hash::Hash128 hp = hash::hash128(out.data(), out.size());
  const hash::Hash128 expectPng = {0x75a53c999eafd362ull, 0x2d178a35df661f7eull};
  if (print) {
    printf("zlib: {0x%016" PRIx64 "ull, 0x%016" PRIx64 "ull}\n", hz.lo, hz.hi);
    printf("png: {0x%016" PRIx64 "ull, 0x%016" PRIx64 "ull}\n", hp.lo, hp.hi);
  }
  test_assert(hz == expectZ);
  test_assert(hp == expectPng);

  /* Identical input, identical bytes, whatever the output vector's inline size. */
  Vector<uint8_t, 256> again;
  test_assert(png::encode(data.data(), 200, 250, 4, again, png::Compression::Deflate));
  test_assert(bytes_equal(again.data(), again.size(), out.data(), out.size()));
}

int main()
{
  test_zlib_round_trips();
  test_window_edge();
  test_bound();
  test_png_round_trips();
  test_png_defaults_and_invalid();
  test_goldens();
  return test_end();
}
