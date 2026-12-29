#include "logger.hpp"

#include <windows.h>
#include <shlobj.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <mutex>

namespace ipadlink::win {

namespace {

std::mutex gLogMutex;
std::vector<std::string> gRing;
std::wstring gLogPath;
std::ofstream gFile;

const char* levelName(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DBG";
        case LogLevel::Info:  return "INF";
        case LogLevel::Warn:  return "WRN";
        case LogLevel::Error: return "ERR";
    }
    return "INF";
}

std::wstring appDataDir() {
    PWSTR base = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &base)) && base) {
        dir = std::wstring(base) + L"\\iPadLink";
        CoTaskMemFree(base);
    } else {
        dir = L".\\iPadLinkData";
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

}  // namespace

Logger& Logger::instance() {
    static Logger inst;
    return inst;
}

void Logger::init() {
    std::lock_guard<std::mutex> lock(gLogMutex);
    if (!gLogPath.empty()) {
        return;
    }
    const std::wstring dir = appDataDir();
    gLogPath = dir + L"\\ipadlink.log";
    path_ = gLogPath;
    gFile.open(gLogPath, std::ios::out | std::ios::app);
}

void Logger::log(LogLevel level, std::string_view tag, std::string_view message) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char prefix[64];
    std::snprintf(prefix, sizeof(prefix), "[%02d:%02d:%02d.%03d][%s][%.*s] ",
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                  levelName(level), static_cast<int>(tag.size()), tag.data());

    std::string line(prefix);
    line.append(message.data(), message.size());

    std::lock_guard<std::mutex> lock(gLogMutex);
    if (gRing.size() >= 256) {
        gRing.erase(gRing.begin());
    }
    gRing.push_back(line);
    if (gFile.is_open()) {
        gFile << line << '\n';
        gFile.flush();
    }
    OutputDebugStringA((line + "\n").c_str());
}

std::vector<std::string> Logger::recentLines(size_t maxCount) const {
    std::lock_guard<std::mutex> lock(gLogMutex);
    if (gRing.size() <= maxCount) {
        return gRing;
    }
    return std::vector<std::string>(gRing.end() - static_cast<std::ptrdiff_t>(maxCount), gRing.end());
}

std::wstring Logger::logFilePath() const {
    std::lock_guard<std::mutex> lock(gLogMutex);
    return gLogPath;
}

}  // namespace ipadlink::win
