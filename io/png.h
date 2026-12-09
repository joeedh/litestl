#pragma once

/* Minimal PNG writer for 8-bit grey, grey+alpha, RGB and RGBA images. Needs
 * no compression library. By default the zlib stream holds stored
 * (uncompressed) deflate blocks, so files are about the size of the raw
 * pixels; Compression::Deflate compresses them with deflate.h. Output is a pure
 * function of the input. Header-only, like bytes.h, so consumers don't link
 * the io library.
 *
 * Output is limited to < 2 GB (util::Vector uses int sizes); larger images
 * are rejected. */

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../util/array.h"
#include "../util/vector.h"
#include "deflate.h"

namespace litestl::io::png {

/** Stored deflate blocks hold at most this many bytes. */
inline constexpr size_t kMaxStoredBlock = 65535;
/** The zlib stream is split into IDAT chunks of at most this many bytes. */
inline constexpr size_t kMaxIdatBytes = size_t(1) << 20;

namespace detail {
inline constexpr util::Array<uint32_t, 256> kCrcTable = [] {
  util::Array<uint32_t, 256> t{};
  for (uint32_t n = 0; n < 256; n++) {
    uint32_t c = n;
    for (int k = 0; k < 8; k++) {
      c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    t[n] = c;
  }
  return t;
}();

inline uint8_t *put32be(uint8_t *p, uint32_t v)
{
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
  return p + 4;
}
} // namespace detail

/** CRC-32 (ISO-HDLC, as in PNG and zlib). Pass a previous result as @p crc to
 * continue it over more data. */
inline uint32_t crc32(const void *data, size_t n, uint32_t crc = 0)
{
  const uint8_t *p = static_cast<const uint8_t *>(data);
  uint32_t c = crc ^ 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c = detail::kCrcTable[(c ^ p[i]) & 0xFF] ^ (c >> 8);
  }
  return c ^ 0xFFFFFFFFu;
}

/** Adler-32 (zlib), which ends every PNG's zlib stream. */
using deflate::adler32;

/** How encode() compresses the image data. */
enum class Compression {
  /** Stored deflate blocks and no row filters: fast, and about the size of
   * the raw pixels. */
  Stored,
  /** Each row takes the filter (None, Sub or Up) with the smallest sum of
   * absolute filtered bytes, the usual heuristic; then deflate::zlibCompress()
   * (fixed Huffman codes). Much smaller on images with flat areas. */
  Deflate,
};

namespace detail {
/* The signature and the IHDR chunk: 33 bytes. */
inline uint8_t *putHeader(uint8_t *p, int width, int height, int channels)
{
  static constexpr uint8_t kSignature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
  memcpy(p, kSignature, 8);
  p += 8;

  static constexpr uint8_t kColorType[5] = {0, 0, 4, 2, 6};
  uint8_t *chunk = p;
  p = put32be(p, 13);
  memcpy(p, "IHDR", 4);
  p = put32be(p + 4, uint32_t(width));
  p = put32be(p, uint32_t(height));
  *p++ = 8;                    /* bit depth */
  *p++ = kColorType[channels]; /* colour type */
  *p++ = 0;                    /* compression: deflate */
  *p++ = 0;                    /* filter method */
  *p++ = 0;                    /* no interlace */
  return put32be(p, crc32(chunk + 4, 17));
}

/* encode() with Compression::Deflate, for an already validated image. */
template <int static_size>
bool encodeDeflate(const uint8_t *pixels,
                   int width,
                   int height,
                   int channels,
                   util::Vector<uint8_t, static_size> &out)
{
  const size_t rowBytes = size_t(width) * size_t(channels);
  util::Vector<uint8_t> filtered, candidate;
  filtered.template resize<false>((rowBytes + 1) * size_t(height));
  candidate.template resize<false>(rowBytes);
  for (int y = 0; y < height; y++) {
    const uint8_t *cur = pixels + size_t(y) * rowBytes;
    const uint8_t *up = y > 0 ? cur - rowBytes : nullptr;
    uint8_t *dst = filtered.data() + size_t(y) * (rowBytes + 1);
    uint64_t bestCost = ~uint64_t(0);
    for (uint8_t f = 0; f < 3; f++) {
      if (f == 2 && !up) {
        continue;
      }
      uint64_t cost = 0;
      for (size_t x = 0; x < rowBytes; x++) {
        const uint8_t a = x >= size_t(channels) ? cur[x - size_t(channels)] : 0;
        const uint8_t b = up ? up[x] : 0;
        const uint8_t v = uint8_t(cur[x] - (f == 1 ? a : f == 2 ? b : 0));
        candidate.data()[x] = v;
        cost += v < 128 ? v : 256 - v;
      }
      if (cost < bestCost) {
        bestCost = cost;
        dst[0] = f;
        memcpy(dst + 1, candidate.data(), rowBytes);
      }
    }
  }

  util::Vector<uint8_t> z;
  if (!deflate::zlibCompress(filtered.data(), filtered.size(), z)) {
    return false;
  }
  const uint64_t zlibBytes = z.size();
  const uint64_t idats = (zlibBytes + kMaxIdatBytes - 1) / kMaxIdatBytes;
  const uint64_t total = 8 + (12 + 13) + idats * 12 + zlibBytes + 12;
  if (total > 0x7FFFFFFF) {
    return false;
  }

  out.template resize<false>(size_t(total));
  uint8_t *p = putHeader(out.data(), width, height, channels);
  for (size_t at = 0; at < z.size(); at += kMaxIdatBytes) {
    const size_t n = z.size() - at < kMaxIdatBytes ? z.size() - at : kMaxIdatBytes;
    uint8_t *chunk = p;
    p = put32be(p, uint32_t(n));
    memcpy(p, "IDAT", 4);
    memcpy(p + 4, z.data() + at, n);
    p = put32be(p + 4 + n, crc32(chunk + 4, n + 4));
  }
  p = put32be(p, 0);
  memcpy(p, "IEND", 4);
  put32be(p + 4, crc32(p, 4));
  return true;
}
} // namespace detail

/** Encodes a tightly packed, top-to-bottom image into @p out. @p channels is
 * 1 (grey), 2 (grey+alpha), 3 (RGB) or 4 (RGBA), 8 bits each. Returns false
 * and leaves @p out empty for a null pointer, a non-positive size, another
 * channel count, or an image too large to encode. @p compression picks how
 * the pixels are stored; the default keeps the stored-block output. */
template <int static_size>
bool encode(const uint8_t *pixels,
            int width,
            int height,
            int channels,
            util::Vector<uint8_t, static_size> &out,
            Compression compression = Compression::Stored)
{
  out.clear();
  if (!pixels || width <= 0 || height <= 0 || channels < 1 || channels > 4) {
    return false;
  }
  constexpr uint64_t kMaxOut = 0x7FFFFFFF;
  const uint64_t rowBytes = uint64_t(width) * uint64_t(channels);
  const uint64_t filteredRow = rowBytes + 1;
  if (filteredRow > kMaxOut / uint64_t(height)) {
    return false;
  }
  if (compression == Compression::Deflate) {
    if (!detail::encodeDeflate(pixels, width, height, channels, out)) {
      out.clear();
      return false;
    }
    return true;
  }
  const uint64_t raw = filteredRow * uint64_t(height);
  const uint64_t blocks = (raw + kMaxStoredBlock - 1) / kMaxStoredBlock;
  const uint64_t zlibBytes = 2 + blocks * 5 + raw + 4;
  const uint64_t idats = (zlibBytes + kMaxIdatBytes - 1) / kMaxIdatBytes;
  const uint64_t total = 8 + (12 + 13) + idats * 12 + zlibBytes + 12;
  if (total > kMaxOut) {
    return false;
  }

  out.template resize<false>(size_t(total));
  uint8_t *p = out.data();

  p = detail::putHeader(p, width, height, channels);

  /* Writes the zlib stream into consecutive IDAT chunks. */
  uint64_t zlibLeft = zlibBytes;
  size_t chunkLeft = 0;
  uint32_t chunkCrc = 0;
  auto openIdat = [&]() {
    const size_t n = size_t(zlibLeft < kMaxIdatBytes ? zlibLeft : kMaxIdatBytes);
    p = detail::put32be(p, uint32_t(n));
    memcpy(p, "IDAT", 4);
    chunkCrc = crc32(p, 4);
    p += 4;
    chunkLeft = n;
    zlibLeft -= n;
  };
  auto putZlib = [&](const uint8_t *src, size_t n) {
    while (n) {
      if (!chunkLeft) {
        p = detail::put32be(p, chunkCrc);
        openIdat();
      }
      const size_t k = n < chunkLeft ? n : chunkLeft;
      memcpy(p, src, k);
      chunkCrc = crc32(p, k, chunkCrc);
      p += k;
      src += k;
      n -= k;
      chunkLeft -= k;
    }
  };

  openIdat();
  /* CMF: deflate, 32K window; FLG: fastest level, no dictionary, check bits. */
  static constexpr uint8_t kZlibHeader[2] = {0x78, 0x01};
  putZlib(kZlibHeader, 2);

  uint64_t rawLeft = raw;
  size_t blockLeft = 0;
  uint32_t adler = 1;
  auto putRaw = [&](const uint8_t *src, size_t n) {
    adler = adler32(src, n, adler);
    while (n) {
      if (!blockLeft) {
        const size_t len = size_t(rawLeft < kMaxStoredBlock ? rawLeft : kMaxStoredBlock);
        const uint8_t header[5] = {uint8_t(len == rawLeft ? 1 : 0), /* BFINAL, BTYPE 00 */
                                   uint8_t(len),
                                   uint8_t(len >> 8),
                                   uint8_t(~len),
                                   uint8_t(~len >> 8)};
        putZlib(header, 5);
        blockLeft = len;
      }
      const size_t k = n < blockLeft ? n : blockLeft;
      putZlib(src, k);
      src += k;
      n -= k;
      blockLeft -= k;
      rawLeft -= k;
    }
  };

  const uint8_t filterNone = 0;
  for (int y = 0; y < height; y++) {
    putRaw(&filterNone, 1);
    putRaw(pixels + size_t(y) * size_t(rowBytes), size_t(rowBytes));
  }

  uint8_t trailer[4];
  detail::put32be(trailer, adler);
  putZlib(trailer, 4);
  p = detail::put32be(p, chunkCrc);

  p = detail::put32be(p, 0);
  memcpy(p, "IEND", 4);
  p = detail::put32be(p + 4, crc32(p, 4));
  return true;
}

/** Encodes as encode() does and writes the bytes to @p path, replacing any
 * existing file. Returns false if encoding fails or the file can't be fully
 * written; a partly written file is removed. */
inline bool write(const char *path,
                  const uint8_t *pixels,
                  int width,
                  int height,
                  int channels,
                  Compression compression = Compression::Stored)
{
  util::Vector<uint8_t> bytes;
  if (!path || !encode(pixels, width, height, channels, bytes, compression)) {
    return false;
  }
  FILE *file = nullptr;
#ifdef _MSC_VER
  /* The MSVC CRT deprecates fopen; a header warning would land in every consumer. */
  if (fopen_s(&file, path, "wb") != 0) {
    file = nullptr;
  }
#else
  file = fopen(path, "wb");
#endif
  if (!file) {
    return false;
  }
  const bool ok = fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
  if (fclose(file) != 0 || !ok) {
    remove(path);
    return false;
  }
  return true;
}

} // namespace litestl::io::png
