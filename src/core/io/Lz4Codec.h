#pragma once

#include <QByteArray>

#include <cstddef>
#include <cstdint>

namespace xuandu {

// IEEE 802.3 CRC-32 checksum.
std::uint32_t computeCrc32(const void* data, std::size_t size) noexcept;

// Standard LZ4 block compressor / safe decompressor (zero external dependencies).
// Returns empty QByteArray on failure or if input is empty.
QByteArray lz4CompressBlock(const void* src, std::size_t srcSize);
bool lz4DecompressBlock(
    const void* src,
    std::size_t srcSize,
    void* dst,
    std::size_t dstSize) noexcept;

// High-speed lossless tile codec for 32-bit premultiplied BGRA (QImage::Format_ARGB32_Premultiplied)
// pixel buffers: splits 4 channels into separate planes with horizontal delta prediction, then
// compresses with LZ4. Ideal for continuous-tone calligraphy/painting tiles with solid/smooth alpha.
QByteArray compressBgraDeltaLz4(
    const std::uint8_t* bgraPixels,
    int width,
    int height,
    int bytesPerLine);

bool decompressBgraDeltaLz4(
    const void* compressed,
    std::size_t compressedSize,
    std::uint8_t* outBgraPixels,
    int width,
    int height,
    int outBytesPerLine) noexcept;

}  // namespace xuandu
