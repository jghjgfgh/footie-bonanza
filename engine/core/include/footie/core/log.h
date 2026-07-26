#pragma once

// Minimal logging. Deliberately not in the tick's hot path: sim code logs only
// on state transitions and errors, never per-entity per-tick.

#include <format>
#include <string_view>

namespace fb {

enum class LogLevel { Trace, Debug, Info, Warn, Error };

void setLogLevel(LogLevel level);
LogLevel logLevel();

// Sink for the raw formatted line. The client installs one that also mirrors to
// the in-game console; tests install one that captures.
void setLogSink(void (*sink)(LogLevel, std::string_view));

void logMessage(LogLevel level, std::string_view message);

template <typename... Args>
void logf(LogLevel level, std::format_string<Args...> fmt, Args&&... args) {
    if (level < logLevel()) return;
    logMessage(level, std::format(fmt, std::forward<Args>(args)...));
}

template <typename... Args>
void logTrace(std::format_string<Args...> fmt, Args&&... args) {
    logf(LogLevel::Trace, fmt, std::forward<Args>(args)...);
}

template <typename... Args>
void logDebug(std::format_string<Args...> fmt, Args&&... args) {
    logf(LogLevel::Debug, fmt, std::forward<Args>(args)...);
}

template <typename... Args>
void logInfo(std::format_string<Args...> fmt, Args&&... args) {
    logf(LogLevel::Info, fmt, std::forward<Args>(args)...);
}

template <typename... Args>
void logWarn(std::format_string<Args...> fmt, Args&&... args) {
    logf(LogLevel::Warn, fmt, std::forward<Args>(args)...);
}

template <typename... Args>
void logError(std::format_string<Args...> fmt, Args&&... args) {
    logf(LogLevel::Error, fmt, std::forward<Args>(args)...);
}

}  // namespace fb
