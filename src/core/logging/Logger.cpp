#include "core/logging/Logger.h"

#include <QDateTime>
#include <QFile>
#include <QTextStream>

#include <atomic>
#include <iostream>
#include <mutex>

namespace xuandu {

namespace {

std::atomic<int> gMinLevel{static_cast<int>(LogLevel::Info)};
std::mutex gLogMutex;
QString gLogFilePath;

const char* levelTag(LogLevel level) {
  switch (level) {
    case LogLevel::Debug:
      return "DEBUG";
    case LogLevel::Info:
      return "INFO";
    case LogLevel::Warn:
      return "WARN";
    case LogLevel::Error:
      return "ERROR";
  }
  return "INFO";
}

}  // namespace

void Logger::setMinLevel(LogLevel level) {
  gMinLevel.store(static_cast<int>(level), std::memory_order_relaxed);
}

LogLevel Logger::minLevel() {
  return static_cast<LogLevel>(gMinLevel.load(std::memory_order_relaxed));
}

void Logger::setLogFile(const QString& filePath) {
  std::lock_guard<std::mutex> lk(gLogMutex);
  gLogFilePath = filePath;
}

void Logger::log(LogLevel level, const char* category, const QString& message) {
  if (static_cast<int>(level) < gMinLevel.load(std::memory_order_relaxed)) {
    return;
  }

  const QString line = QStringLiteral("[%1] [%2] [%3] %4")
                           .arg(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz")))
                           .arg(QString::fromLatin1(levelTag(level)))
                           .arg(QString::fromLatin1(category ? category : "app"))
                           .arg(message);

  std::lock_guard<std::mutex> lk(gLogMutex);
  if (level >= LogLevel::Warn) {
    std::cerr << line.toStdString() << '\n';
  } else {
    std::cout << line.toStdString() << '\n';
  }

  if (!gLogFilePath.isEmpty()) {
    QFile file(gLogFilePath);
    if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
      QTextStream ts(&file);
      ts << line << '\n';
    }
  }
}

}  // namespace xuandu
