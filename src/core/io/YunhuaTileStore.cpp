#include "core/io/YunhuaTileStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>
#include <QUuid>

#include <algorithm>
#include <array>
#include <cstring>

#include "core/io/Lz4Codec.h"

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace xuandu {

namespace {

constexpr char kStoreMagic[8] = {'Y', 'U', 'N', 'H', 'U', 'A', '2', '\0'};
constexpr char kTileIndexMagic[4] = {'Y', 'H', 'T', 'I'};
constexpr std::uint32_t kTileIndexVersion = 1;
constexpr std::size_t kSuperblockEncodedBytes = 80;
constexpr std::size_t kTileIndexHeaderBytes = 16;
constexpr std::size_t kTileIndexEntryBytes = 36;
constexpr std::uint64_t kChunkAlignment = 8u;

inline std::uint64_t alignUp(std::uint64_t v, std::uint64_t alignment) noexcept {
  return (v + (alignment - 1u)) & ~(alignment - 1u);
}

inline void putU16(std::uint8_t* p, std::uint16_t v) noexcept {
  p[0] = static_cast<std::uint8_t>(v & 0xffu);
  p[1] = static_cast<std::uint8_t>((v >> 8) & 0xffu);
}

inline void putU32(std::uint8_t* p, std::uint32_t v) noexcept {
  p[0] = static_cast<std::uint8_t>(v & 0xffu);
  p[1] = static_cast<std::uint8_t>((v >> 8) & 0xffu);
  p[2] = static_cast<std::uint8_t>((v >> 16) & 0xffu);
  p[3] = static_cast<std::uint8_t>((v >> 24) & 0xffu);
}

inline void putU64(std::uint8_t* p, std::uint64_t v) noexcept {
  putU32(p, static_cast<std::uint32_t>(v & 0xffffffffu));
  putU32(p + 4, static_cast<std::uint32_t>((v >> 32) & 0xffffffffu));
}

inline std::uint16_t getU16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

inline std::uint32_t getU32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t getU64(const std::uint8_t* p) noexcept {
  return static_cast<std::uint64_t>(getU32(p)) |
         (static_cast<std::uint64_t>(getU32(p + 4)) << 32);
}

std::array<std::uint8_t, kYunhuaSuperblockSlotSize> serializeSuperblock(
    const YunhuaSuperblock& sb) noexcept {
  std::array<std::uint8_t, kYunhuaSuperblockSlotSize> buf{};
  std::memcpy(buf.data(), kStoreMagic, 8);
  putU32(buf.data() + 8, sb.version);
  putU32(buf.data() + 12, 0u);  // flags
  putU64(buf.data() + 16, sb.generation);
  putU64(buf.data() + 24, sb.manifestChunk.offset);
  putU32(buf.data() + 32, sb.manifestChunk.storedSize);
  putU32(buf.data() + 36, sb.manifestChunk.rawSize);
  putU32(buf.data() + 40, sb.manifestChunk.crc32);
  buf[44] = static_cast<std::uint8_t>(sb.manifestChunk.codec);
  // bytes 45..55 reserved = 0
  putU64(buf.data() + 56, sb.liveDataBytes);
  putU64(buf.data() + 64, sb.arenaEndOffset);
  const std::uint32_t sbCrc = computeCrc32(buf.data(), 72);
  putU32(buf.data() + 72, sbCrc);
  putU32(buf.data() + 76, 0u);
  return buf;
}

bool deserializeSuperblock(
    const std::uint8_t* raw,
    std::size_t size,
    int slotIndex,
    YunhuaSuperblock& outSb) noexcept {
  if (!raw || size < kSuperblockEncodedBytes) {
    return false;
  }
  if (std::memcmp(raw, kStoreMagic, 8) != 0) {
    return false;
  }
  const std::uint32_t expectedCrc = getU32(raw + 72);
  const std::uint32_t actualCrc = computeCrc32(raw, 72);
  if (expectedCrc != actualCrc) {
    return false;
  }

  const std::uint32_t version = getU32(raw + 8);
  if (version != kYunhuaStoreFormatVersion) {
    return false;
  }

  YunhuaSuperblock sb;
  sb.version = version;
  sb.generation = getU64(raw + 16);
  sb.manifestChunk.offset = getU64(raw + 24);
  sb.manifestChunk.storedSize = getU32(raw + 32);
  sb.manifestChunk.rawSize = getU32(raw + 36);
  sb.manifestChunk.crc32 = getU32(raw + 40);
  sb.manifestChunk.codec = static_cast<YunhuaCodec>(raw[44]);
  sb.liveDataBytes = getU64(raw + 56);
  sb.arenaEndOffset = getU64(raw + 64);
  sb.activeSlot = slotIndex;

  if (sb.generation == 0 || sb.arenaEndOffset < kYunhuaArenaStartOffset ||
      !sb.manifestChunk.isValid()) {
    return false;
  }
  outSb = sb;
  return true;
}

bool readRawFromNative(
#ifdef Q_OS_WIN
    void* handle,
#else
    int fd,
#endif
    std::uint64_t offset,
    void* dst,
    std::size_t size,
    QString* outError) {
  auto* out = static_cast<std::uint8_t*>(dst);
  std::size_t remaining = size;
  std::uint64_t pos = offset;

  while (remaining > 0) {
#ifdef Q_OS_WIN
    const DWORD toRead = static_cast<DWORD>(std::min<std::size_t>(remaining, 32u * 1024u * 1024u));
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(pos & 0xffffffffu);
    ov.OffsetHigh = static_cast<DWORD>((pos >> 32) & 0xffffffffu);
    DWORD bytesRead = 0;
    if (!ReadFile(static_cast<HANDLE>(handle), out, toRead, &bytesRead, &ov) || bytesRead == 0) {
      if (outError) {
        *outError = QStringLiteral("读取 .yunhua 项目数据块失败（Windows 错误码 %1）。")
                        .arg(static_cast<unsigned long>(GetLastError()));
      }
      return false;
    }
    out += bytesRead;
    pos += bytesRead;
    remaining -= bytesRead;
#else
    const ssize_t n = ::pread(fd, out, remaining, static_cast<off_t>(pos));
    if (n <= 0) {
      if (n < 0 && errno == EINTR) {
        continue;
      }
      if (outError) {
        *outError = QStringLiteral("读取 .yunhua 项目数据块失败。");
      }
      return false;
    }
    out += static_cast<std::size_t>(n);
    pos += static_cast<std::uint64_t>(n);
    remaining -= static_cast<std::size_t>(n);
#endif
  }
  return true;
}

bool selectLatestSuperblockFromHandle(
#ifdef Q_OS_WIN
    void* handle,
#else
    int fd,
#endif
    YunhuaSuperblock& outSb,
    QString* outError) {
  std::array<std::uint8_t, kYunhuaArenaStartOffset> headerBuf{};
  if (!readRawFromNative(
#ifdef Q_OS_WIN
          handle,
#else
          fd,
#endif
          0,
          headerBuf.data(),
          headerBuf.size(),
          outError)) {
    if (outError) {
      *outError = QStringLiteral("该文件不是有效的云画（.yunhua v2）项目文件或文件已截断。");
    }
    return false;
  }

  YunhuaSuperblock sb0;
  YunhuaSuperblock sb1;
  const bool valid0 = deserializeSuperblock(headerBuf.data(), kYunhuaSuperblockSlotSize, 0, sb0);
  const bool valid1 = deserializeSuperblock(
      headerBuf.data() + kYunhuaSuperblockSlotSize, kYunhuaSuperblockSlotSize, 1, sb1);

  if (!valid0 && !valid1) {
    if (outError) {
      *outError = QStringLiteral("项目文件头校验失败，不是有效的 .yunhua v2 文件。");
    }
    return false;
  }
  if (valid0 && (!valid1 || sb0.generation >= sb1.generation)) {
    outSb = sb0;
  } else {
    outSb = sb1;
  }
  return true;
}

bool atomicReplaceFile(const QString& tempPath, const QString& targetPath, QString* outError) {
#ifdef Q_OS_WIN
  const std::wstring src = tempPath.toStdWString();
  const std::wstring dst = targetPath.toStdWString();
  if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    return true;
  }
  const DWORD errCode = GetLastError();
  if (outError) {
    *outError = QStringLiteral("无法替换目标项目文件（Windows 错误码 %1），请确认文件未被其他程序占用。")
                    .arg(static_cast<unsigned long>(errCode));
  }
  return false;
#else
  if (QFile::exists(targetPath) && !QFile::remove(targetPath)) {
    if (outError) {
      *outError = QStringLiteral("无法替换已有项目文件。");
    }
    return false;
  }
  if (!QFile::rename(tempPath, targetPath)) {
    if (outError) {
      *outError = QStringLiteral("无法移动临时项目文件到目标位置。");
    }
    return false;
  }
  return true;
#endif
}

}  // namespace

QByteArray encodeTileIndexTable(const std::vector<YunhuaTileIndexEntry>& entries) {
  const std::size_t totalBytes =
      kTileIndexHeaderBytes + entries.size() * kTileIndexEntryBytes;
  QByteArray out(static_cast<qsizetype>(totalBytes), Qt::Uninitialized);
  auto* dst = reinterpret_cast<std::uint8_t*>(out.data());

  std::memcpy(dst, kTileIndexMagic, 4);
  putU32(dst + 4, kTileIndexVersion);
  putU32(dst + 8, static_cast<std::uint32_t>(entries.size()));
  putU32(dst + 12, 0u);
  dst += kTileIndexHeaderBytes;

  for (const auto& e : entries) {
    putU32(dst + 0, e.tx);
    putU32(dst + 4, e.ty);
    putU64(dst + 8, e.chunk.offset);
    putU32(dst + 16, e.chunk.storedSize);
    putU32(dst + 20, e.chunk.rawSize);
    putU32(dst + 24, e.chunk.crc32);
    putU16(dst + 28, e.chunk.width);
    putU16(dst + 30, e.chunk.height);
    dst[32] = static_cast<std::uint8_t>(e.chunk.codec);
    dst[33] = 0u;
    dst[34] = 0u;
    dst[35] = 0u;
    dst += kTileIndexEntryBytes;
  }

  return out;
}

bool decodeTileIndexTable(
    const QByteArray& bytes,
    std::vector<YunhuaTileIndexEntry>& outEntries,
    QString* outError) {
  outEntries.clear();
  if (static_cast<std::size_t>(bytes.size()) < kTileIndexHeaderBytes) {
    if (outError) {
      *outError = QStringLiteral("图层瓦片索引表损坏。");
    }
    return false;
  }
  const auto* src = reinterpret_cast<const std::uint8_t*>(bytes.constData());
  if (std::memcmp(src, kTileIndexMagic, 4) != 0 || getU32(src + 4) != kTileIndexVersion) {
    if (outError) {
      *outError = QStringLiteral("图层瓦片索引表格式版本不匹配。");
    }
    return false;
  }
  const std::uint32_t count = getU32(src + 8);
  const std::size_t expectedBytes =
      kTileIndexHeaderBytes + static_cast<std::size_t>(count) * kTileIndexEntryBytes;
  if (static_cast<std::size_t>(bytes.size()) != expectedBytes) {
    if (outError) {
      *outError = QStringLiteral("图层瓦片索引表长度异常。");
    }
    return false;
  }

  outEntries.reserve(count);
  src += kTileIndexHeaderBytes;
  for (std::uint32_t i = 0; i < count; ++i) {
    YunhuaTileIndexEntry e;
    e.tx = getU32(src + 0);
    e.ty = getU32(src + 4);
    e.chunk.offset = getU64(src + 8);
    e.chunk.storedSize = getU32(src + 16);
    e.chunk.rawSize = getU32(src + 20);
    e.chunk.crc32 = getU32(src + 24);
    e.chunk.width = getU16(src + 28);
    e.chunk.height = getU16(src + 30);
    e.chunk.codec = static_cast<YunhuaCodec>(src[32]);
    outEntries.push_back(e);
    src += kTileIndexEntryBytes;
  }
  return true;
}

YunhuaTileStoreReader::~YunhuaTileStoreReader() {
  close();
}

bool YunhuaTileStoreReader::isOpen() const noexcept {
#ifdef Q_OS_WIN
  return nativeHandle_ != nullptr;
#else
  return nativeFd_ >= 0;
#endif
}

void YunhuaTileStoreReader::close() {
  QMutexLocker lock(&ioMutex_);
#ifdef Q_OS_WIN
  if (nativeHandle_) {
    CloseHandle(static_cast<HANDLE>(nativeHandle_));
    nativeHandle_ = nullptr;
  }
#else
  if (nativeFd_ >= 0) {
    ::close(nativeFd_);
    nativeFd_ = -1;
  }
#endif
  filePath_.clear();
  superblock_ = {};
}

bool YunhuaTileStoreReader::open(const QString& filePath, QString* outError) {
  close();
  if (filePath.trimmed().isEmpty()) {
    if (outError) {
      *outError = QStringLiteral("项目文件路径为空。");
    }
    return false;
  }

  QMutexLocker lock(&ioMutex_);
#ifdef Q_OS_WIN
  const std::wstring wpath = QFileInfo(filePath).absoluteFilePath().toStdWString();
  HANDLE h = CreateFileW(
      wpath.c_str(),
      GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      nullptr,
      OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS,
      nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (outError) {
      *outError = QStringLiteral("无法打开项目文件（Windows 错误码 %1）。")
                      .arg(static_cast<unsigned long>(GetLastError()));
    }
    return false;
  }
  YunhuaSuperblock sb;
  if (!selectLatestSuperblockFromHandle(h, sb, outError)) {
    CloseHandle(h);
    return false;
  }
  nativeHandle_ = static_cast<void*>(h);
#else
  const QByteArray utf8 = QFileInfo(filePath).absoluteFilePath().toUtf8();
  const int fd = ::open(utf8.constData(), O_RDONLY);
  if (fd < 0) {
    if (outError) {
      *outError = QStringLiteral("无法打开项目文件：%1").arg(filePath);
    }
    return false;
  }
  YunhuaSuperblock sb;
  if (!selectLatestSuperblockFromHandle(fd, sb, outError)) {
    ::close(fd);
    return false;
  }
  nativeFd_ = fd;
#endif
  filePath_ = QFileInfo(filePath).absoluteFilePath();
  superblock_ = sb;
  return true;
}

bool YunhuaTileStoreReader::readExactAt(
    std::uint64_t offset,
    void* dst,
    std::size_t size,
    QString* outError) const {
  QMutexLocker lock(&ioMutex_);
  if (!isOpen()) {
    if (outError) {
      *outError = QStringLiteral("项目读取器未打开。");
    }
    return false;
  }
  return readRawFromNative(
#ifdef Q_OS_WIN
      nativeHandle_,
#else
      nativeFd_,
#endif
      offset,
      dst,
      size,
      outError);
}

bool YunhuaTileStoreReader::readChunkStoredBytes(
    const YunhuaChunkRef& ref,
    QByteArray& outStored,
    QString* outError) const {
  if (!ref.isValid() || ref.storedSize == 0) {
    if (outError) {
      *outError = QStringLiteral("无效的数据块描述符。");
    }
    return false;
  }
  outStored.resize(static_cast<qsizetype>(ref.storedSize));
  if (!readExactAt(ref.offset, outStored.data(), ref.storedSize, outError)) {
    outStored.clear();
    return false;
  }
  const std::uint32_t actualCrc = computeCrc32(outStored.constData(), ref.storedSize);
  if (actualCrc != ref.crc32) {
    outStored.clear();
    if (outError) {
      *outError = QStringLiteral("项目数据块校验和损坏（CRC-32 不匹配）。");
    }
    return false;
  }
  return true;
}

bool YunhuaTileStoreReader::readChunkBytes(
    const YunhuaChunkRef& ref,
    QByteArray& outRaw,
    QString* outError) const {
  QByteArray stored;
  if (!readChunkStoredBytes(ref, stored, outError)) {
    return false;
  }
  if (ref.codec == YunhuaCodec::Raw) {
    if (static_cast<std::uint32_t>(stored.size()) != ref.rawSize) {
      if (outError) {
        *outError = QStringLiteral("原始数据块大小不匹配。");
      }
      return false;
    }
    outRaw = std::move(stored);
    return true;
  }
  if (ref.codec == YunhuaCodec::Lz4) {
    outRaw.resize(static_cast<qsizetype>(ref.rawSize));
    if (!lz4DecompressBlock(
            stored.constData(),
            static_cast<std::size_t>(stored.size()),
            outRaw.data(),
            ref.rawSize)) {
      outRaw.clear();
      if (outError) {
        *outError = QStringLiteral("LZ4 解压项目数据块失败。");
      }
      return false;
    }
    return true;
  }
  if (outError) {
    *outError = QStringLiteral("不支持的数据块压缩格式。");
  }
  return false;
}

bool YunhuaTileStoreReader::readBgraTile(
    const YunhuaChunkRef& ref,
    std::uint8_t* outBgraPixels,
    int outBytesPerLine,
    QString* outError) const {
  if (!outBgraPixels || ref.width == 0 || ref.height == 0 ||
      outBytesPerLine < static_cast<int>(ref.width) * 4) {
    if (outError) {
      *outError = QStringLiteral("瓦片输出缓冲区无效。");
    }
    return false;
  }

  QByteArray stored;
  if (!readChunkStoredBytes(ref, stored, outError)) {
    return false;
  }

  const std::size_t rowBytes = static_cast<std::size_t>(ref.width) * 4u;
  const std::size_t expectedRaw = rowBytes * static_cast<std::size_t>(ref.height);
  if (ref.rawSize != expectedRaw) {
    if (outError) {
      *outError = QStringLiteral("瓦片像素大小与尺寸不匹配。");
    }
    return false;
  }

  if (ref.codec == YunhuaCodec::Lz4BgraDelta) {
    if (!decompressBgraDeltaLz4(
            stored.constData(),
            static_cast<std::size_t>(stored.size()),
            outBgraPixels,
            ref.width,
            ref.height,
            outBytesPerLine)) {
      if (outError) {
        *outError = QStringLiteral("解压 BGRA 瓦片失败。");
      }
      return false;
    }
    return true;
  }

  if (ref.codec == YunhuaCodec::Raw || ref.codec == YunhuaCodec::Lz4) {
    QByteArray raw;
    if (ref.codec == YunhuaCodec::Raw) {
      raw = std::move(stored);
    } else {
      raw.resize(static_cast<qsizetype>(expectedRaw));
      if (!lz4DecompressBlock(
              stored.constData(),
              static_cast<std::size_t>(stored.size()),
              raw.data(),
              expectedRaw)) {
        if (outError) {
          *outError = QStringLiteral("解压瓦片失败。");
        }
        return false;
      }
    }
    const auto* src = reinterpret_cast<const std::uint8_t*>(raw.constData());
    for (int y = 0; y < static_cast<int>(ref.height); ++y) {
      std::memcpy(
          outBgraPixels + static_cast<std::size_t>(y) * outBytesPerLine,
          src + static_cast<std::size_t>(y) * rowBytes,
          rowBytes);
    }
    return true;
  }

  if (outError) {
    *outError = QStringLiteral("不支持的瓦片编码方式。");
  }
  return false;
}

bool YunhuaTileStoreReader::readManifestJson(
    QByteArray& outJsonBytes,
    QString* outError) const {
  return readChunkBytes(superblock_.manifestChunk, outJsonBytes, outError);
}

YunhuaTileStoreWriter::~YunhuaTileStoreWriter() {
  if (!committed_) {
    abort();
  }
}

void YunhuaTileStoreWriter::closeHandle() {
#ifdef Q_OS_WIN
  if (nativeHandle_) {
    CloseHandle(static_cast<HANDLE>(nativeHandle_));
    nativeHandle_ = nullptr;
  }
#else
  if (nativeFd_ >= 0) {
    ::close(nativeFd_);
    nativeFd_ = -1;
  }
#endif
}

bool YunhuaTileStoreWriter::openCreateNew(const QString& targetFilePath, QString* outError) {
  abort();
  if (targetFilePath.trimmed().isEmpty()) {
    if (outError) {
      *outError = QStringLiteral("目标文件路径为空。");
    }
    return false;
  }

  const QFileInfo fi(targetFilePath);
  QDir parentDir = fi.dir();
  if (!parentDir.exists() && !parentDir.mkpath(QStringLiteral("."))) {
    if (outError) {
      *outError = QStringLiteral("无法创建目标目录：%1").arg(parentDir.absolutePath());
    }
    return false;
  }

  targetPath_ = fi.absoluteFilePath();
  tempPath_ = QStringLiteral("%1.%2.tmp")
                  .arg(targetPath_, QUuid::createUuid().toString(QUuid::WithoutBraces).left(8));
  appendMode_ = false;
  committed_ = false;
  baseSuperblock_ = {};
  writeCursor_ = kYunhuaArenaStartOffset;

#ifdef Q_OS_WIN
  const std::wstring wtmp = tempPath_.toStdWString();
  HANDLE h = CreateFileW(
      wtmp.c_str(),
      GENERIC_READ | GENERIC_WRITE,
      FILE_SHARE_READ,
      nullptr,
      CREATE_ALWAYS,
      FILE_ATTRIBUTE_NORMAL,
      nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (outError) {
      *outError = QStringLiteral("无法创建临时项目文件（Windows 错误码 %1）。")
                      .arg(static_cast<unsigned long>(GetLastError()));
    }
    tempPath_.clear();
    return false;
  }
  nativeHandle_ = static_cast<void*>(h);
#else
  const QByteArray utf8 = tempPath_.toUtf8();
  const int fd = ::open(utf8.constData(), O_RDWR | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    if (outError) {
      *outError = QStringLiteral("无法创建临时项目文件：%1").arg(tempPath_);
    }
    tempPath_.clear();
    return false;
  }
  nativeFd_ = fd;
#endif

  // Pre-zero the 8 KB dual-superblock header region
  std::array<std::uint8_t, kYunhuaArenaStartOffset> zeros{};
  if (!writeAt(0, zeros.data(), zeros.size(), outError)) {
    abort();
    return false;
  }
  return true;
}

bool YunhuaTileStoreWriter::openForAppend(const QString& targetFilePath, QString* outError) {
  abort();
  if (targetFilePath.trimmed().isEmpty()) {
    if (outError) {
      *outError = QStringLiteral("目标文件路径为空。");
    }
    return false;
  }

  const QString absPath = QFileInfo(targetFilePath).absoluteFilePath();
#ifdef Q_OS_WIN
  const std::wstring wpath = absPath.toStdWString();
  HANDLE h = CreateFileW(
      wpath.c_str(),
      GENERIC_READ | GENERIC_WRITE,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      nullptr,
      OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL,
      nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (outError) {
      *outError = QStringLiteral("无法以增量写入模式打开项目文件（Windows 错误码 %1）。")
                      .arg(static_cast<unsigned long>(GetLastError()));
    }
    return false;
  }
  YunhuaSuperblock sb;
  if (!selectLatestSuperblockFromHandle(h, sb, outError)) {
    CloseHandle(h);
    return false;
  }
  nativeHandle_ = static_cast<void*>(h);
#else
  const QByteArray utf8 = absPath.toUtf8();
  const int fd = ::open(utf8.constData(), O_RDWR);
  if (fd < 0) {
    if (outError) {
      *outError = QStringLiteral("无法以增量写入模式打开项目文件：%1").arg(absPath);
    }
    return false;
  }
  YunhuaSuperblock sb;
  if (!selectLatestSuperblockFromHandle(fd, sb, outError)) {
    ::close(fd);
    return false;
  }
  nativeFd_ = fd;
#endif

  targetPath_ = absPath;
  tempPath_.clear();
  appendMode_ = true;
  committed_ = false;
  baseSuperblock_ = sb;
  writeCursor_ = alignUp(std::max(sb.arenaEndOffset, kYunhuaArenaStartOffset), kChunkAlignment);
  return true;
}

bool YunhuaTileStoreWriter::writeAt(
    std::uint64_t offset,
    const void* data,
    std::size_t size,
    QString* outError) {
  const auto* src = static_cast<const std::uint8_t*>(data);
  std::size_t remaining = size;
  std::uint64_t pos = offset;

  while (remaining > 0) {
#ifdef Q_OS_WIN
    const DWORD toWrite = static_cast<DWORD>(std::min<std::size_t>(remaining, 32u * 1024u * 1024u));
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(pos & 0xffffffffu);
    ov.OffsetHigh = static_cast<DWORD>((pos >> 32) & 0xffffffffu);
    DWORD written = 0;
    if (!WriteFile(static_cast<HANDLE>(nativeHandle_), src, toWrite, &written, &ov) ||
        written == 0) {
      if (outError) {
        *outError = QStringLiteral("写入 .yunhua 项目数据失败（Windows 错误码 %1）。")
                        .arg(static_cast<unsigned long>(GetLastError()));
      }
      return false;
    }
    src += written;
    pos += written;
    remaining -= written;
#else
    const ssize_t n = ::pwrite(nativeFd_, src, remaining, static_cast<off_t>(pos));
    if (n <= 0) {
      if (n < 0 && errno == EINTR) {
        continue;
      }
      if (outError) {
        *outError = QStringLiteral("写入 .yunhua 项目数据失败。");
      }
      return false;
    }
    src += static_cast<std::size_t>(n);
    pos += static_cast<std::uint64_t>(n);
    remaining -= static_cast<std::size_t>(n);
#endif
  }
  return true;
}

bool YunhuaTileStoreWriter::flushNative(QString* outError) {
#ifdef Q_OS_WIN
  if (!FlushFileBuffers(static_cast<HANDLE>(nativeHandle_))) {
    if (outError) {
      *outError = QStringLiteral("刷新项目文件到磁盘失败（Windows 错误码 %1）。")
                      .arg(static_cast<unsigned long>(GetLastError()));
    }
    return false;
  }
  return true;
#else
  if (::fsync(nativeFd_) != 0) {
    if (outError) {
      *outError = QStringLiteral("刷新项目文件到磁盘失败。");
    }
    return false;
  }
  return true;
#endif
}

bool YunhuaTileStoreWriter::appendPrecompressedChunk(
    const void* storedData,
    std::uint32_t storedSize,
    std::uint32_t rawSize,
    YunhuaCodec codec,
    std::uint16_t width,
    std::uint16_t height,
    YunhuaChunkRef& outRef,
    QString* outError) {
  if (!storedData || storedSize == 0 || rawSize == 0) {
    if (outError) {
      *outError = QStringLiteral("尝试写入空数据块。");
    }
    return false;
  }

  const std::uint64_t chunkOffset = alignUp(writeCursor_, kChunkAlignment);
  if (!writeAt(chunkOffset, storedData, storedSize, outError)) {
    return false;
  }

  outRef.offset = chunkOffset;
  outRef.storedSize = storedSize;
  outRef.rawSize = rawSize;
  outRef.crc32 = computeCrc32(storedData, storedSize);
  outRef.codec = codec;
  outRef.width = width;
  outRef.height = height;

  writeCursor_ = alignUp(chunkOffset + storedSize, kChunkAlignment);
  return true;
}

bool YunhuaTileStoreWriter::appendBlobAutoCompress(
    const QByteArray& rawBytes,
    YunhuaChunkRef& outRef,
    QString* outError) {
  if (rawBytes.isEmpty()) {
    if (outError) {
      *outError = QStringLiteral("尝试写入空元数据块。");
    }
    return false;
  }
  const std::uint32_t rawSize = static_cast<std::uint32_t>(rawBytes.size());
  QByteArray compressed = lz4CompressBlock(rawBytes.constData(), rawSize);
  if (!compressed.isEmpty() && static_cast<std::uint32_t>(compressed.size()) < rawSize) {
    return appendPrecompressedChunk(
        compressed.constData(),
        static_cast<std::uint32_t>(compressed.size()),
        rawSize,
        YunhuaCodec::Lz4,
        0,
        0,
        outRef,
        outError);
  }
  return appendPrecompressedChunk(
      rawBytes.constData(),
      rawSize,
      rawSize,
      YunhuaCodec::Raw,
      0,
      0,
      outRef,
      outError);
}

bool YunhuaTileStoreWriter::commit(
    const QByteArray& manifestJsonBytes,
    std::uint64_t liveDataBytes,
    YunhuaSuperblock* outCommitted,
    QString* outError) {
  YunhuaChunkRef manifestRef;
  if (!appendBlobAutoCompress(manifestJsonBytes, manifestRef, outError)) {
    return false;
  }

  // Barrier 1: guarantee every newly appended chunk & manifest is durable on disk
  // BEFORE the superblock flips to point at them!
  if (!flushNative(outError)) {
    return false;
  }

  YunhuaSuperblock nextSb;
  nextSb.version = kYunhuaStoreFormatVersion;
  nextSb.generation = appendMode_ ? (baseSuperblock_.generation + 1u) : 1u;
  nextSb.manifestChunk = manifestRef;
  nextSb.liveDataBytes = liveDataBytes + manifestRef.storedSize;
  nextSb.arenaEndOffset = writeCursor_;
  nextSb.activeSlot = appendMode_ ? (1 - baseSuperblock_.activeSlot) : 0;

  const auto sbBytes = serializeSuperblock(nextSb);
  const std::uint64_t slotOffset =
      static_cast<std::uint64_t>(nextSb.activeSlot) * kYunhuaSuperblockSlotSize;

  if (!writeAt(slotOffset, sbBytes.data(), sbBytes.size(), outError)) {
    return false;
  }
  if (!flushNative(outError)) {
    return false;
  }

  closeHandle();

  if (!appendMode_) {
    if (!atomicReplaceFile(tempPath_, targetPath_, outError)) {
      QFile::remove(tempPath_);
      tempPath_.clear();
      return false;
    }
    tempPath_.clear();
  }

  committed_ = true;
  if (outCommitted) {
    *outCommitted = nextSb;
  }
  return true;
}

void YunhuaTileStoreWriter::abort() {
  closeHandle();
  if (!appendMode_ && !tempPath_.isEmpty()) {
    QFile::remove(tempPath_);
    tempPath_.clear();
  }
  committed_ = false;
  appendMode_ = false;
  writeCursor_ = kYunhuaArenaStartOffset;
}

}  // namespace xuandu
