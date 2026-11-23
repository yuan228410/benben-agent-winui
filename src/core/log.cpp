#include "core/log.hpp"

#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <system_error>

#include "core/path.hpp"

namespace core {
namespace {

std::mutex g_mutex;
std::wstring g_path;
std::ofstream g_stream;
bool g_ready = false;

constexpr unsigned long long kMaxBytes = 2ull * 1024ull * 1024ull;

std::string timestamp() {
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u %02u:%02u:%02u.%03u", st.wYear,
                  st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buffer;
}

void write(const char* level, const std::string& message) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_ready) return;
    const std::string line = timestamp() + " [" + level + "] " + message + "\r\n";
    g_stream.write(line.data(), static_cast<std::streamsize>(line.size()));
    g_stream.flush();
    ::OutputDebugStringA(line.c_str());
}

}  // namespace

void logInit(const std::wstring& logDir) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_stream.is_open()) g_stream.close();
    ensureDir(logDir);
    g_path = joinPath(logDir, L"app.log");
    std::error_code ec;
    const auto size = std::filesystem::file_size(std::filesystem::path(g_path), ec);
    if (!ec && size > kMaxBytes) {
        const std::wstring oldPath = joinPath(logDir, L"app.old.log");
        std::filesystem::remove(std::filesystem::path(oldPath), ec);
        std::filesystem::rename(std::filesystem::path(g_path),
                                std::filesystem::path(oldPath), ec);
    }
    g_stream.open(std::filesystem::path(g_path), std::ios::binary | std::ios::app);
    g_ready = g_stream.is_open();
}

void logInfo(const std::string& message) { write("info", message); }
void logWarn(const std::string& message) { write("warn", message); }
void logError(const std::string& message) { write("error", message); }

const std::wstring& logFilePath() { return g_path; }

}  // namespace core
