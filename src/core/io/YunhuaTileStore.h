#pragma once

#include <QByteArray>
#include <QMutex>
#include <QString>

#include <cstdint>
#include <vector>

namespace xuandu {

inline constexpr std::uint32_t kYunhuaStoreFormatVersion = 2;
inline constexpr std::uint64_t kYunhuaSuperblockSlotSize = 4096u;
inline constexpr std::uint64_t kYunhuaArenaStartOffset = kYunhuaSuperblockSlotSize * 2u;

enum class YunhuaCodec : std::uint8_t {
  Raw = 0,
  Lz4 = 1,
  Lz4BgraDelta = 2,
};

struct YunhuaChunkRef {
  std::uint64_t offset = 0;
  std::uint32_t storedSize = 0;
  std::uint32_t rawSize = 0;
  std::uint32_t crc32 = 0;  // CRC-32 of storedSize bytes on disk
  YunhuaCodec codec = YunhuaCodec::Raw;
  std::uint16_t width = 0;
  std::uint16_t height = 0;

  bool isValid() const noexcept { return offset >= kYunhuaArenaStartOffset && rawSize > 0; }
};

struct YunhuaTileIndexEntry {
  std::uint32_t tx = 0;
  std::uint32_t ty = 0;
  YunhuaChunkRef chunk;
};

struct YunhuaSuperblock {
  std::uint32_t version = kYunhuaStoreFormatVersion;
  std::uint64_t generation = 0;
  YunhuaChunkRef manifestChunk;
  std::uint64_t liveDataBytes = 0;
  std::uint64_t arenaEndOffset = kYunhuaArenaStartOffset;
  int activeSlot = 0;
};

// Compact binary serialization for sparse 2D tile tables (36 bytes/entry, >4GB native).
QByteArray encodeTileIndexTable(const std::vector<YunhuaTileIndexEntry>& entries);
bool decodeTileIndexTable(
    const QByteArray& bytes,
    std::vector<YunhuaTileIndexEntry>& outEntries,
    QString* outError = nullptr);

// Thread-safe random-access reader for .yunhua v2 tiled container files.
// Keeps the file open with shared read/write access so foreground tile streaming and
// background append-only incremental saves operate concurrently without blocking each other.
class YunhuaTileStoreReader {
 public:
  YunhuaTileStoreReader() = default;
  ~YunhuaTileStoreReader();

  YunhuaTileStoreReader(const YunhuaTileStoreReader&) = delete;
  YunhuaTileStoreReader& operator=(const YunhuaTileStoreReader&) = delete;

  bool open(const QString& filePath, QString* outError = nullptr);
  void close();
  bool isOpen() const noexcept;

  const QString& filePath() const noexcept { return filePath_; }
  const YunhuaSuperblock& superblock() const noexcept { return superblock_; }

  // Reads and validates raw stored (compressed) bytes directly from disk without decompressing.
  bool readChunkStoredBytes(
      const YunhuaChunkRef& ref,
      QByteArray& outStored,
      QString* outError = nullptr) const;

  // Reads, verifies CRC-32, and decodes a Raw or Lz4 chunk into raw bytes.
  bool readChunkBytes(
      const YunhuaChunkRef& ref,
      QByteArray& outRaw,
      QString* outError = nullptr) const;

  // Reads, verifies CRC-32, and decodes a 32-bit premultiplied BGRA tile directly into outPixels.
  bool readBgraTile(
      const YunhuaChunkRef& ref,
      std::uint8_t* outBgraPixels,
      int outBytesPerLine,
      QString* outError = nullptr) const;

  bool readManifestJson(QByteArray& outJsonBytes, QString* outError = nullptr) const;

 private:
  bool readExactAt(
      std::uint64_t offset,
      void* dst,
      std::size_t size,
      QString* outError) const;

  QString filePath_;
  YunhuaSuperblock superblock_;
  mutable QMutex ioMutex_;
#ifdef Q_OS_WIN
  void* nativeHandle_ = nullptr;  // HANDLE (nullptr when closed)
#else
  int nativeFd_ = -1;
#endif
};

// Crash-safe writer for .yunhua v2 tiled container files.
// Supports two modes:
//   1) openCreateNew()  : writes a compact sibling temp file and atomically replaces the target.
//   2) openForAppend()  : appends ONLY modified chunks after arenaEndOffset, flushes, and flips
//                         the alternating dual-slot superblock for instant incremental saves.
class YunhuaTileStoreWriter {
 public:
  YunhuaTileStoreWriter() = default;
  ~YunhuaTileStoreWriter();

  YunhuaTileStoreWriter(const YunhuaTileStoreWriter&) = delete;
  YunhuaTileStoreWriter& operator=(const YunhuaTileStoreWriter&) = delete;

  bool openCreateNew(const QString& targetFilePath, QString* outError = nullptr);
  bool openForAppend(const QString& targetFilePath, QString* outError = nullptr);

  bool isAppendMode() const noexcept { return appendMode_; }
  const YunhuaSuperblock& baseSuperblock() const noexcept { return baseSuperblock_; }
  std::uint64_t currentArenaOffset() const noexcept { return writeCursor_; }

  // Appends pre-compressed payload bytes (ideal for multi-threaded parallel compression).
  bool appendPrecompressedChunk(
      const void* storedData,
      std::uint32_t storedSize,
      std::uint32_t rawSize,
      YunhuaCodec codec,
      std::uint16_t width,
      std::uint16_t height,
      YunhuaChunkRef& outRef,
      QString* outError = nullptr);

  // Compresses generic metadata / index blobs with LZ4 (falling back to Raw if incompressible).
  bool appendBlobAutoCompress(
      const QByteArray& rawBytes,
      YunhuaChunkRef& outRef,
      QString* outError = nullptr);

  // Writes manifest chunk, flushes all arena data, updates the inactive superblock slot, flushes
  // again, and (in CreateNew mode) atomically replaces targetFilePath.
  bool commit(
      const QByteArray& manifestJsonBytes,
      std::uint64_t liveDataBytes,
      YunhuaSuperblock* outCommitted = nullptr,
      QString* outError = nullptr);

  void abort();

 private:
  bool writeAt(std::uint64_t offset, const void* data, std::size_t size, QString* outError);
  bool flushNative(QString* outError);
  void closeHandle();

  QString targetPath_;
  QString tempPath_;
  bool appendMode_ = false;
  bool committed_ = false;
  YunhuaSuperblock baseSuperblock_;
  std::uint64_t writeCursor_ = kYunhuaArenaStartOffset;
#ifdef Q_OS_WIN
  void* nativeHandle_ = nullptr;
#else
  int nativeFd_ = -1;
#endif
};

}  // namespace xuandu
