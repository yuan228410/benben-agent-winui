#pragma once

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace agent {

struct Progress {
    std::atomic<bool>* cancelled = nullptr;
    std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::time_point::max();

    bool expired() const {
        if (cancelled != nullptr && cancelled->load()) return true;
        return std::chrono::steady_clock::now() >= deadline;
    }
};

std::shared_ptr<std::mutex> workspaceMutexFor(const std::wstring& root);

class Workspace {
public:
    explicit Workspace(std::wstring root);

    const std::wstring& root() const { return canonicalRoot_; }
    std::string rootUtf8() const;

    bool resolve(const std::string& relative, bool forWrite, std::filesystem::path& out,
                 std::string& error) const;

    std::string listDir(const std::string& path, std::string& error,
                        const Progress& progress = {}) const;
    std::string readFile(const std::string& path, int offset, int limit,
                         std::string& error, const Progress& progress = {}) const;
    std::string outlineFile(const std::string& path, int maxEntries,
                            std::string& error, const Progress& progress = {}) const;
    std::string writeFile(const std::string& path, const std::string& content,
                          std::string& error, const Progress& progress = {}) const;
    std::string editFile(const std::string& path, const std::string& oldText,
                         const std::string& newText, bool replaceAll,
                         std::string& error, const Progress& progress = {}) const;
    std::string search(const std::string& pattern, const std::string& path,
                       const std::string& include, int maxResults, bool ignoreCase,
                       std::string& error, const Progress& progress = {},
                       const std::vector<std::string>* files = nullptr,
                       int contextLines = 0) const;
    std::string glob(const std::string& pattern, const std::string& path,
                     std::string& error, const Progress& progress = {},
                     const std::vector<std::string>* files = nullptr) const;

private:
    std::wstring canonicalRoot_;
};

}  // namespace agent
