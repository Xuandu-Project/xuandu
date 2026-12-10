#pragma once

#include <QString>

namespace xuandu {

enum class LogLevel {
  Debug = 0,
  Info = 1,
  Warn = 2,
  Error = 3,
};

// Lightweight thread-safe structured logger (zero external dependencies; optional file sink).
class Logger {
 public:
  static void setMinLevel(LogLevel level);
  static LogLevel minLevel();
  static void setLogFile(const QString& filePath);
  static void log(LogLevel level, const char* category, const QString& message);
};

inline void logDebug(const char* category, const QString& message) {
  Logger::log(LogLevel::Debug, category, message);
}
inline void logInfo(const char* category, const QString& message) {
  Logger::log(LogLevel::Info, category, message);
}
inline void logWarn(const char* category, const QString& message) {
  Logger::log(LogLevel::Warn, category, message);
}
inline void logError(const char* category, const QString& message) {
  Logger::log(LogLevel::Error, category, message);
}

}  // namespace xuandu
