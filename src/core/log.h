// Minimal leveled logger writing to stderr.
#pragma once

#include <string>
#include <string_view>

namespace ttsdb::core {

enum class LogLevel { Debug = 0, Info = 1, Warn = 2, Error = 3, Off = 4 };

void setLogLevel(LogLevel level);
LogLevel logLevel();
bool parseLogLevel(std::string_view name, LogLevel& out);
void logMessage(LogLevel level, std::string_view component, std::string_view message);

inline void logDebug(std::string_view c, std::string_view m) { logMessage(LogLevel::Debug, c, m); }
inline void logInfo(std::string_view c, std::string_view m) { logMessage(LogLevel::Info, c, m); }
inline void logWarn(std::string_view c, std::string_view m) { logMessage(LogLevel::Warn, c, m); }
inline void logError(std::string_view c, std::string_view m) { logMessage(LogLevel::Error, c, m); }

}  // namespace ttsdb::core
