#include "agent/memory.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>

#include "core/strings.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace agent {
namespace {

constexpr size_t kMaxMemoryBytes = 1024u * 1024u;
constexpr size_t kMaxEntryBytes = 8u * 1024u;
constexpr size_t kMaxPromptBytes = 32u * 1024u;
constexpr size_t kMaxInstructionBytes = 32u * 1024u;
constexpr int kMaxSearchResults = 50;

std::mutex& fileMutex() {
    static std::mutex mutex;
    return mutex;
}

std::string truncateUtf8(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    size_t end = limit;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) --end;
    return text.substr(0, end);
}

bool readFile(const std::wstring& path, std::string& out, bool missingIsEmpty = true) {
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (!input) {
        if (missingIsEmpty) {
            out.clear();
            return true;
        }
        return false;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    out = buffer.str();
    if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
        static_cast<unsigned char>(out[1]) == 0xBB &&
        static_cast<unsigned char>(out[2]) == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

bool writeFileAtomic(const std::wstring& path, const std::string& content) {
    const std::wstring directory = path.substr(0, path.find_last_of(L"\\/"));
    if (!directory.empty()) core::ensureDir(directory);
    const std::wstring temp = path + L".tmp";
    {
        std::ofstream out(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) return false;
    }
    if (!::MoveFileExW(temp.c_str(), path.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

std::string timestamp() {
    SYSTEMTIME time{};
    ::GetLocalTime(&time);
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u %02u:%02u", time.wYear,
                  time.wMonth, time.wDay, time.wHour, time.wMinute);
    return buffer;
}

}  // namespace

MemoryStore::MemoryStore(std::wstring appDataDirectory) {
    directory_ = appDataDirectory.empty() ? core::appDataDir() : std::move(appDataDirectory);
    memoryPath_ = core::joinPath(directory_, L"memory\\MEMORY.md");
}

void MemoryStore::reload(const std::wstring& workspaceRoot) {
    std::lock_guard<std::mutex> lock(fileMutex());
    readFile(memoryPath_, memory_);

    instructions_.clear();
    instructionFiles_.clear();
    if (!workspaceRoot.empty()) {
        std::vector<std::pair<std::wstring, const char*>> candidates;
        candidates.emplace_back(core::joinPath(workspaceRoot, L"AGENTS.md"), "AGENTS.md");
        candidates.emplace_back(core::joinPath(workspaceRoot, L"CLAUDE.md"), "CLAUDE.md");
        for (const auto& candidate : candidates) {
            std::string text;
            if (!readFile(candidate.first, text) || text.empty()) continue;
            if (text.size() > kMaxInstructionBytes) {
                text = truncateUtf8(text, kMaxInstructionBytes);
            }
            if (!instructions_.empty()) instructions_ += "\n\n";
            instructions_ += "## ";
            instructions_ += candidate.second;
            instructions_ += "\n";
            instructions_ += text;
            instructionFiles_.push_back(candidate.second);
        }
    }
    refreshStatsLocked();
}

void MemoryStore::refreshStatsLocked() {
    memorySize_ = memory_.size();
    entryCount_ = 0;
    std::istringstream stream(memory_);
    std::string line;
    while (std::getline(stream, line)) {
        if (line.rfind("## ", 0) == 0) ++entryCount_;
    }
}

std::string MemoryStore::prompt() const {
    std::lock_guard<std::mutex> lock(fileMutex());
    std::string out;
    if (!instructions_.empty()) {
        out = "Project instructions:\n" + instructions_;
    }
    if (!memory_.empty()) {
        if (!out.empty()) out += "\n\n";
        const size_t remaining = out.size() < kMaxPromptBytes
                                     ? kMaxPromptBytes - out.size()
                                     : 0;
        out += "Long-term memory:\n";
        out += truncateUtf8(memory_, remaining);
    }
    return truncateUtf8(out, kMaxPromptBytes);
}

bool MemoryStore::append(const std::string& content, std::string& error) {
    error.clear();
    std::string entry = core::trimAscii(content);
    if (entry.empty()) {
        error = "memory content is empty";
        return false;
    }
    entry = truncateUtf8(entry, kMaxEntryBytes);

    std::lock_guard<std::mutex> lock(fileMutex());
    std::string current;
    readFile(memoryPath_, current);
    if (!current.empty() && current.back() != '\n') current.push_back('\n');
    if (!current.empty()) current.push_back('\n');
    current += "## ";
    current += timestamp();
    current += "\n\n";
    current += entry;
    current.push_back('\n');
    if (current.size() > kMaxMemoryBytes) {
        error = "memory file exceeds 1MB";
        return false;
    }
    if (!writeFileAtomic(memoryPath_, current)) {
        error = "cannot write MEMORY.md";
        return false;
    }
    memory_ = std::move(current);
    refreshStatsLocked();
    return true;
}

bool MemoryStore::saveAll(const std::string& content, std::string& error) {
    error.clear();
    if (content.size() > kMaxMemoryBytes) {
        error = "memory file exceeds 1MB";
        return false;
    }
    std::lock_guard<std::mutex> lock(fileMutex());
    if (!writeFileAtomic(memoryPath_, content)) {
        error = "cannot write MEMORY.md";
        return false;
    }
    memory_ = content;
    refreshStatsLocked();
    return true;
}

std::vector<std::string> MemoryStore::search(const std::string& query,
                                             int maxResults) const {
    std::vector<std::string> results;
    if (query.empty()) return results;
    const std::string needle = core::lowerAscii(query);
    const int limit = std::max(1, std::min(maxResults <= 0 ? 20 : maxResults,
                                            kMaxSearchResults));
    std::lock_guard<std::mutex> lock(fileMutex());
    std::istringstream stream(memory_);
    std::string line;
    while (std::getline(stream, line) && static_cast<int>(results.size()) < limit) {
        if (line.empty()) continue;
        if (core::lowerAscii(line).find(needle) != std::string::npos) {
            results.push_back(core::trimAscii(line));
        }
    }
    return results;
}

}  // namespace agent
