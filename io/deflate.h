#pragma once

/* A small zlib compressor (RFC 1950) that needs no compression library. The
 * stream holds one deflate block with the fixed Huffman codes (RFC 1951,
 * 3.2.6). Matches are greedy, found through a hash of the next three bytes
 * and hash chains of bounded depth over the 32 KiB window. There are no
 * dynamic codes: on images with large flat areas this already compresses 10
 * to 50 times. Output is a pure function of the input. Header-only, like
 * png.h, so consumers don't link the io library.
 *
 * Output is limited to < 2 GB (util::Vector uses int sizes); larger input is
 * rejected. */

#include <cstddef>
#include <cstdint>

#include "../util/vector.h"

namespace litestl::io::deflate {

/** Adler-32 (zlib). Pass a previous result as @p adler to continue it. */
inline uint32_t adler32(const void *data, size_t n, uint32_t adler = 1)
{
  const uint8_t *p = static_cast<const uint8_t *>(data);
  uint32_t a = adler & 0xFFFF, b = adler >> 16;
  /* 5552 is the largest run whose sums can't overflow 32 bits before the modulo. */
  while (n) {
    size_t run = n < 5552 ? n : 5552;
    n -= run;
    for (size_t i = 0; i < run; i++) {
      a += p[i];
      b += a;
    }
    p += run;
    a %= 65521;
    b %= 65521;
  }
  return (b << 16) | a;
}

/** The most bytes zlibCompress() can write for @p n input bytes: every byte a
 * 9-bit literal, plus the header, block header, end code and Adler-32. */
inline constexpr uint64_t zlibCompressBound(uint64_t n)
{
  return 2 + (3 + 9 * n + 7 + 7) / 8 + 4;
}

namespace detail {

inline constexpr int kWindow = 32768;
inline constexpr int kHashBits = 15;
inline constexpr int kMaxChain = 64;
inline constexpr int kMinMatch = 3;
inline constexpr int kMaxMatch = 258;

inline constexpr uint16_t kLenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                          31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
inline constexpr uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                          2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
inline constexpr uint16_t kDistBase[30] = {1,    2,    3,    4,    5,    7,     9,     13,    17,    25,
                                           33,   49,   65,   97,   129,  193,   257,   385,   513,   769,
                                           1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
inline constexpr uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                           6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

template <int static_size> struct BitWriter {
  util::Vector<uint8_t, static_size> &out;
  uint32_t acc = 0;
  int bits = 0;

  /* @p n bits of @p v, least significant first (extra bits, headers) */
  void put(uint32_t v, int n)
  {
    acc |= v << bits;
    bits += n;
    while (bits >= 8) {
      out.append(uint8_t(acc));
      acc >>= 8;
      bits -= 8;
    }
  }
  /* a Huffman code: most significant bit first */
  void code(uint32_t c, int n)
  {
    uint32_t r = 0;
    for (int i = 0; i < n; i++) {
      r = (r << 1) | ((c >> i) & 1u);
    }
    put(r, n);
  }
  void symbol(uint32_t s)
  {
    if (s < 144) {
      code(0x30 + s, 8);
    }
    else if (s < 256) {
      code(0x190 + (s - 144), 9);
    }
    else if (s < 280) {
      code(s - 256, 7);
    }
    else {
      code(0xC0 + (s - 280), 8);
    }
  }
  void match(int len, int dist)
  {
    int l = 28;
    while (kLenBase[l] > len) {
      l--;
    }
    symbol(257 + uint32_t(l));
    put(uint32_t(len - kLenBase[l]), kLenExtra[l]);
    int d = 29;
    while (kDistBase[d] > dist) {
      d--;
    }
    code(uint32_t(d), 5);
    put(uint32_t(dist - kDistBase[d]), kDistExtra[d]);
  }
  void flush()
  {
    if (bits > 0) {
      out.append(uint8_t(acc));
    }
    acc = 0;
    bits = 0;
  }
};

inline uint32_t hash3(const uint8_t *p)
{
  const uint32_t v = uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16);
  return (v * 2654435761u) >> (32 - kHashBits);
}

} // namespace detail

/** Compresses @p n bytes at @p data into a zlib stream in @p out (replaced).
 * @p data may be null when @p n is 0. Returns false and leaves @p out empty
 * when the output could reach 2 GB. */
template <int static_size>
bool zlibCompress(const void *data, size_t n, util::Vector<uint8_t, static_size> &out)
{
  using namespace detail;
  out.clear();
  if (zlibCompressBound(n) > 0x7FFFFFFF) {
    return false;
  }
  const uint8_t *src = static_cast<const uint8_t *>(data);
  out.append(0x78); /* CMF: deflate, 32 KiB window */
  out.append(0x01); /* FLG: fastest level, no dictionary, check bits */
  BitWriter<static_size> w{out};
  w.put(1, 1); /* BFINAL */
  w.put(1, 2); /* BTYPE 01: fixed Huffman codes */

  util::Vector<int32_t> head, prev;
  head.resize(size_t(1) << kHashBits);
  for (size_t i = 0; i < head.size(); i++) {
    head[int(i)] = -1;
  }
  prev.resize(kWindow);
  auto insert = [&](size_t i) {
    if (i + 2 < n) {
      const uint32_t h = hash3(src + i);
      prev[int(i & (kWindow - 1))] = head[int(h)];
      head[int(h)] = int32_t(i);
    }
  };

  size_t i = 0;
  while (i < n) {
    int best = 0, bestDist = 0;
    if (i + 2 < n) {
      const size_t limit = n - i < size_t(kMaxMatch) ? n - i : size_t(kMaxMatch);
      int32_t j = head[int(hash3(src + i))];
      for (int chain = 0; chain < kMaxChain && j >= 0 && i - size_t(j) <= size_t(kWindow); chain++) {
        const uint8_t *a = src + i, *b = src + j;
        int len = 0;
        while (size_t(len) < limit && a[len] == b[len]) {
          len++;
        }
        if (len > best) {
          best = len;
          bestDist = int(i - size_t(j));
          if (size_t(len) == limit) {
            break;
          }
        }
        const int32_t nj = prev[int(size_t(j) & (kWindow - 1))];
        if (nj >= j) {
          break; /* the slot was overwritten by a newer position: the chain ends */
        }
        j = nj;
      }
    }
    if (best >= kMinMatch) {
      w.match(best, bestDist);
      for (int k = 0; k < best; k++) {
        insert(i + size_t(k));
      }
      i += size_t(best);
    }
    else {
      w.symbol(src[i]);
      insert(i);
      i++;
    }
  }
  w.symbol(256); /* end of block */
  w.flush();
  const uint32_t adler = adler32(src, n);
  out.append(uint8_t(adler >> 24));
  out.append(uint8_t(adler >> 16));
  out.append(uint8_t(adler >> 8));
  out.append(uint8_t(adler));
  return true;
}

} // namespace litestl::io::deflate
