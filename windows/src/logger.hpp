#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace ipadlink::win {

enum class LogLevel {
    Debug,
    Info,
    Warn,
    Error,
};

class Logger {
public:
    static Logger& instance();

    void init();
    void log(LogLevel level, std::string_view tag, std::string_view message);
    [[nodiscard]] std::vector<std::string> recentLines(size_t maxCount = 100) const;
    [[nodiscard]] std::wstring logFilePath() const;

private:
    Logger() = default;
    std::wstring path_;
    mutable void* mutex_ = nullptr;  // Opaque pointer to avoid leaking windows.h
    std::vector<std::string> ring_;
};

#define IL_LOG_DEBUG(tag, msg) ::ipadlink::win::Logger::instance().log(::ipadlink::win::LogLevel::Debug, (tag), (msg))
#define IL_LOG_INFO(tag, msg)  ::ipadlink::win::Logger::instance().log(::ipadlink::win::LogLevel::Info,  (tag), (msg))
#define IL_LOG_WARN(tag, msg)  ::ipadlink::win::Logger::instance().log(::ipadlink::win::LogLevel::Warn,  (tag), (msg))
#define IL_LOG_ERROR(tag, msg) ::ipadlink::win::Logger::instance().log(::ipadlink::win::LogLevel::Error, (tag), (msg))

}  // namespace ipadlink::win
