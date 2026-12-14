#include "core/io/Lz4Codec.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace xuandu {

namespace {

constexpr int kHashLog = 14;
constexpr std::size_t kHashTableSize = 1u << kHashLog;
constexpr int kMinMatch = 4;
constexpr int kLastLiterals = 5;
constexpr int kMfLimit = 12;
constexpr int kMaxDistance = 65535;
constexpr std::uint32_t kHashPrime = 2654435761u;

const std::array<std::uint32_t, 256>& crc32Table() noexcept {
  static const std::array<std::uint32_t, 256> kTable = []() {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t c = i;
      for (int bit = 0; bit < 8; ++bit) {
        c = (c & 1u) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
      }
      t[i] = c;
    }
    return t;
  }();
  return kTable;
}

inline std::uint32_t loadU32(const std::uint8_t* p) noexcept {
  std::uint32_t v = 0;
  std::memcpy(&v, p, sizeof(v));
  return v;
}

inline std::uint16_t loadU16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

inline std::uint32_t hash4(std::uint32_t val) noexcept {
  return (val * kHashPrime) >> (32 - kHashLog);
}

inline void writeLengthTail(std::uint8_t*& op, std::size_t len) noexcept {
  while (len >= 255) {
    *op++ = 255u;
    len -= 255;
  }
  *op++ = static_cast<std::uint8_t>(len);
}

}  // namespace

std::uint32_t computeCrc32(const void* data, std::size_t size) noexcept {
  if (!data || size == 0) {
    return 0u;
  }
  const auto& table = crc32Table();
  const auto* p = static_cast<const std::uint8_t*>(data);
  std::uint32_t crc = 0xffffffffu;
  for (std::size_t i = 0; i < size; ++i) {
    crc = table[(crc ^ p[i]) & 0xffu] ^ (crc >> 8);
  }
  return crc ^ 0xffffffffu;
}

QByteArray lz4CompressBlock(const void* src, std::size_t srcSize) {
  if (!src || srcSize == 0) {
    return {};
  }

  // Worst-case LZ4 block bound: srcSize + (srcSize / 255) + 16
  const std::size_t maxDstSize = srcSize + (srcSize / 255u) + 32u;
  QByteArray out(static_cast<qsizetype>(maxDstSize), Qt::Uninitialized);

  const auto* const base = static_cast<const std::uint8_t*>(src);
  const auto* const iend = base + srcSize;
  const auto* const mflimit = (srcSize >= static_cast<std::size_t>(kMfLimit))
                                  ? (iend - kMfLimit)
                                  : base;
  const auto* const matchlimit = (srcSize >= static_cast<std::size_t>(kLastLiterals))
                                     ? (iend - kLastLiterals)
                                     : base;

  auto* const obase = reinterpret_cast<std::uint8_t*>(out.data());
  auto* op = obase;

  const auto* ip = base;
  const auto* anchor = base;

  if (srcSize >= static_cast<std::size_t>(kMfLimit)) {
    std::array<std::uint32_t, kHashTableSize> hashTable{};
    hashTable[hash4(loadU32(ip))] = 0u;
    ++ip;

    while (ip < mflimit) {
      const std::uint8_t* ref = nullptr;
      std::size_t step = 1;
      std::size_t searchMatchNb = 1u << 6;  // acceleration = 1

      // Search for a 4-byte match
      while (true) {
        const std::uint32_t curVal = loadU32(ip);
        const std::uint32_t h = hash4(curVal);
        const std::uint32_t refOff = hashTable[h];
        const std::uint32_t curOff = static_cast<std::uint32_t>(ip - base);
        hashTable[h] = curOff;

        if (curOff > refOff && (curOff - refOff) <= static_cast<std::uint32_t>(kMaxDistance) &&
            loadU32(base + refOff) == curVal) {
          ref = base + refOff;
          break;
        }

        ip += step;
        step = (searchMatchNb++ >> 6);
        if (ip >= mflimit) {
          goto emit_last_literals;
        }
      }

      // Catch up backwards if preceding bytes also match
      while (ip > anchor && ref > base && ip[-1] == ref[-1]) {
        --ip;
        --ref;
      }

      // Emit literals
      const std::size_t litLen = static_cast<std::size_t>(ip - anchor);
      auto* token = op++;
      if (litLen >= 15u) {
        *token = 15u << 4;
        writeLengthTail(op, litLen - 15u);
      } else {
        *token = static_cast<std::uint8_t>(litLen << 4);
      }
      if (litLen > 0) {
        std::memcpy(op, anchor, litLen);
        op += litLen;
      }

      // Encode match & loop for consecutive matches
      while (true) {
        const std::uint16_t offset = static_cast<std::uint16_t>(ip - ref);
        *op++ = static_cast<std::uint8_t>(offset & 0xffu);
        *op++ = static_cast<std::uint8_t>((offset >> 8) & 0xffu);

        ip += kMinMatch;
        ref += kMinMatch;
        const auto* matchStart = ip;
        while (ip < matchlimit && *ip == *ref) {
          ++ip;
          ++ref;
        }
        const std::size_t matchLen = static_cast<std::size_t>(ip - matchStart);
        if (matchLen >= 15u) {
          *token |= 15u;
          writeLengthTail(op, matchLen - 15u);
        } else {
          *token |= static_cast<std::uint8_t>(matchLen);
        }

        anchor = ip;
        if (ip >= mflimit) {
          goto emit_last_literals;
        }

        // Fill table for ip - 2
        hashTable[hash4(loadU32(ip - 2))] = static_cast<std::uint32_t>((ip - 2) - base);

        // Test immediate next position for another match
        const std::uint32_t curVal = loadU32(ip);
        const std::uint32_t h = hash4(curVal);
        const std::uint32_t refOff = hashTable[h];
        const std::uint32_t curOff = static_cast<std::uint32_t>(ip - base);
        hashTable[h] = curOff;
        if (curOff > refOff && (curOff - refOff) <= static_cast<std::uint32_t>(kMaxDistance) &&
            loadU32(base + refOff) == curVal) {
          ref = base + refOff;
          token = op++;
          *token = 0u;
          continue;
        }

        ++ip;
        break;
      }
    }
  }

emit_last_literals:
  {
    const std::size_t lastRun = static_cast<std::size_t>(iend - anchor);
    if (lastRun >= 15u) {
      *op++ = 15u << 4;
      writeLengthTail(op, lastRun - 15u);
    } else {
      *op++ = static_cast<std::uint8_t>(lastRun << 4);
    }
    if (lastRun > 0) {
      std::memcpy(op, anchor, lastRun);
      op += lastRun;
    }
  }

  out.resize(static_cast<qsizetype>(op - obase));
  return out;
}

bool lz4DecompressBlock(
    const void* src,
    std::size_t srcSize,
    void* dst,
    std::size_t dstSize) noexcept {
  if (dstSize == 0) {
    return srcSize == 0;
  }
  if (!src || !dst || srcSize == 0) {
    return false;
  }

  const auto* ip = static_cast<const std::uint8_t*>(src);
  const auto* const iend = ip + srcSize;
  auto* op = static_cast<std::uint8_t*>(dst);
  auto* const obase = op;
  auto* const oend = op + dstSize;

  while (ip < iend) {
    const std::uint8_t token = *ip++;
    std::size_t litLen = static_cast<std::size_t>(token >> 4);
    if (litLen == 15u) {
      while (true) {
        if (ip >= iend) {
          return false;
        }
        const std::uint8_t s = *ip++;
        litLen += s;
        if (s != 255u) {
          break;
        }
      }
    }

    if (static_cast<std::size_t>(iend - ip) < litLen ||
        static_cast<std::size_t>(oend - op) < litLen) {
      return false;
    }
    if (litLen > 0) {
      std::memcpy(op, ip, litLen);
      ip += litLen;
      op += litLen;
    }

    if (ip == iend) {
      break;
    }

    if (static_cast<std::size_t>(iend - ip) < 2u) {
      return false;
    }
    const std::uint16_t offset = loadU16(ip);
    ip += 2;
    if (offset == 0u || static_cast<std::size_t>(op - obase) < offset) {
      return false;
    }

    std::size_t matchLen = static_cast<std::size_t>(token & 0x0fu) + kMinMatch;
    if ((token & 0x0fu) == 15u) {
      while (true) {
        if (ip >= iend) {
          return false;
        }
        const std::uint8_t s = *ip++;
        matchLen += s;
        if (s != 255u) {
          break;
        }
      }
    }

    if (static_cast<std::size_t>(oend - op) < matchLen) {
      return false;
    }

    const auto* ref = op - offset;
    if (offset >= matchLen) {
      std::memcpy(op, ref, matchLen);
      op += matchLen;
    } else {
      for (std::size_t i = 0; i < matchLen; ++i) {
        *op++ = *ref++;
      }
    }
  }

  return op == oend;
}

QByteArray compressBgraDeltaLz4(
    const std::uint8_t* bgraPixels,
    int width,
    int height,
    int bytesPerLine) {
  if (!bgraPixels || width <= 0 || height <= 0 || bytesPerLine < width * 4) {
    return {};
  }

  const std::size_t pixelCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  std::vector<std::uint8_t> planar(pixelCount * 4u);
  auto* const p0 = planar.data();
  auto* const p1 = p0 + pixelCount;
  auto* const p2 = p1 + pixelCount;
  auto* const p3 = p2 + pixelCount;

  std::size_t dstIdx = 0;
  for (int y = 0; y < height; ++y) {
    const std::uint8_t* row = bgraPixels + static_cast<std::size_t>(y) * bytesPerLine;
    std::uint8_t prev0 = 0;
    std::uint8_t prev1 = 0;
    std::uint8_t prev2 = 0;
    std::uint8_t prev3 = 0;
    for (int x = 0; x < width; ++x) {
      const std::uint8_t c0 = row[x * 4 + 0];
      const std::uint8_t c1 = row[x * 4 + 1];
      const std::uint8_t c2 = row[x * 4 + 2];
      const std::uint8_t c3 = row[x * 4 + 3];
      p0[dstIdx] = static_cast<std::uint8_t>(c0 - prev0);
      p1[dstIdx] = static_cast<std::uint8_t>(c1 - prev1);
      p2[dstIdx] = static_cast<std::uint8_t>(c2 - prev2);
      p3[dstIdx] = static_cast<std::uint8_t>(c3 - prev3);
      prev0 = c0;
      prev1 = c1;
      prev2 = c2;
      prev3 = c3;
      ++dstIdx;
    }
  }

  return lz4CompressBlock(planar.data(), planar.size());
}

bool decompressBgraDeltaLz4(
    const void* compressed,
    std::size_t compressedSize,
    std::uint8_t* outBgraPixels,
    int width,
    int height,
    int outBytesPerLine) noexcept {
  if (!compressed || !outBgraPixels || width <= 0 || height <= 0 || outBytesPerLine < width * 4) {
    return false;
  }

  const std::size_t pixelCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  std::vector<std::uint8_t> planar(pixelCount * 4u);
  if (!lz4DecompressBlock(compressed, compressedSize, planar.data(), planar.size())) {
    return false;
  }

  const auto* const p0 = planar.data();
  const auto* const p1 = p0 + pixelCount;
  const auto* const p2 = p1 + pixelCount;
  const auto* const p3 = p2 + pixelCount;

  std::size_t srcIdx = 0;
  for (int y = 0; y < height; ++y) {
    std::uint8_t* row = outBgraPixels + static_cast<std::size_t>(y) * outBytesPerLine;
    std::uint8_t acc0 = 0;
    std::uint8_t acc1 = 0;
    std::uint8_t acc2 = 0;
    std::uint8_t acc3 = 0;
    for (int x = 0; x < width; ++x) {
      acc0 = static_cast<std::uint8_t>(acc0 + p0[srcIdx]);
      acc1 = static_cast<std::uint8_t>(acc1 + p1[srcIdx]);
      acc2 = static_cast<std::uint8_t>(acc2 + p2[srcIdx]);
      acc3 = static_cast<std::uint8_t>(acc3 + p3[srcIdx]);
      row[x * 4 + 0] = acc0;
      row[x * 4 + 1] = acc1;
      row[x * 4 + 2] = acc2;
      row[x * 4 + 3] = acc3;
      ++srcIdx;
    }
  }

  return true;
}

}  // namespace xuandu
