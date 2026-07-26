#include "footie/core/log.h"

#include <cstdio>

namespace fb {
namespace {

LogLevel g_level = LogLevel::Info;
void (*g_sink)(LogLevel, std::string_view) = nullptr;

constexpr std::string_view levelTag(LogLevel level) {
    switch (level) {
        case LogLevel::Trace: return "TRACE";
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
    }
    return "?????";
}

}  // namespace

void setLogLevel(LogLevel level) { g_level = level; }
LogLevel logLevel() { return g_level; }

void setLogSink(void (*sink)(LogLevel, std::string_view)) { g_sink = sink; }

void logMessage(LogLevel level, std::string_view message) {
    if (level < g_level) return;
    if (g_sink) {
        g_sink(level, message);
        return;
    }
    std::FILE* out = (level >= LogLevel::Warn) ? stderr : stdout;
    std::fprintf(out, "[%.*s] %.*s\n",
                 static_cast<int>(levelTag(level).size()), levelTag(level).data(),
                 static_cast<int>(message.size()), message.data());
}

}  // namespace fb
