#include "app/scratch_store.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <system_error>
#include <thread>
#include <utility>

#include "core/log.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace app {
namespace {

constexpr int kRemoveRetries = 20;
constexpr int kMaxTaskIdLength = 96;

bool isHex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

bool isTaskChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.';
}

bool isDirectory(const std::filesystem::path& path) {
    std::error_code error;
    return std::filesystem::is_directory(path, error) && !error;
}

bool isSymlink(const std::filesystem::path& path) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    return !error && std::filesystem::is_symlink(status);
}

bool isEmptyDirectory(const std::filesystem::path& path) {
    std::error_code error;
    const bool empty = std::filesystem::is_empty(path, error);
    return !error && empty;
}

}  // namespace

ScratchStore::ScratchStore(std::wstring root) : root_(std::move(root)) {
    if (!root_.empty()) return;
    std::error_code error;
    const auto temp = std::filesystem::temp_directory_path(error);
    if (!error) root_ = (temp / L"BenbenAgent").wstring();
}

bool ScratchStore::validSessionId(const std::string& value) {
    if (value.size() != 8) return false;
    return std::all_of(value.begin(), value.end(), isHex);
}

bool ScratchStore::validTaskId(const std::string& value) {
    if (value.empty() || value.size() > kMaxTaskIdLength) return false;
    if (value == "." || value == "..") return false;
    for (const char c : value) {
        if (!isTaskChar(c)) return false;
    }
    return true;
}

std::string ScratchStore::sessionDir(const std::string& sessionId) const {
    if (root_.empty()) return {};
    const std::string id = sessionId.empty() ? "default" : sessionId;
    if (id != "default" && !validSessionId(id)) return {};
    return core::toUtf8(core::joinPath(root_, core::toWide(id)));
}

std::string ScratchStore::scheduledDir(const std::string& taskId) const {
    if (root_.empty() || !validTaskId(taskId)) return {};
    return core::toUtf8(core::joinPath(
        core::joinPath(root_, L"scheduled"), core::toWide(taskId)));
}

bool ScratchStore::removeDirectory(const std::wstring& path, std::string& error) const {
    error.clear();
    if (path.empty()) {
        error = "scratch path is empty";
        return false;
    }
    for (int attempt = 0; attempt < kRemoveRetries; ++attempt) {
        std::error_code removeError;
        std::filesystem::remove_all(std::filesystem::path(path), removeError);
        std::error_code existsError;
        const bool exists = std::filesystem::exists(path, existsError);
        if (!exists || existsError) return true;
        if (removeError && removeError != std::errc::no_such_file_or_directory) {
            error = removeError.message();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (error.empty()) error = "scratch directory is still in use";
    return false;
}

bool ScratchStore::removeSession(const std::string& sessionId,
                                 std::string& error) const {
    const std::string path = sessionDir(sessionId);
    if (path.empty()) {
        error = "invalid session id";
        return false;
    }
    return removeDirectory(core::toWide(path), error);
}

void ScratchStore::removeSessions(const std::vector<std::string>& sessionIds) const {
    for (const auto& id : sessionIds) {
        std::string error;
        if (!removeSession(id, error) && !error.empty()) {
            core::logWarn("scratch remove failed for " + id + ": " + error);
        }
    }
}

void ScratchStore::cleanupOrphanSessions(
    const std::set<std::string>& knownSessionIds) const {
    if (root_.empty() || !isDirectory(root_)) return;
    int removed = 0;
    int failed = 0;
    std::error_code iterateError;
    for (const auto& entry : std::filesystem::directory_iterator(root_, iterateError)) {
        if (iterateError) break;
        if (isSymlink(entry.path()) || !isDirectory(entry.path())) continue;
        const std::string name = core::toUtf8(entry.path().filename().wstring());
        if (name == "scheduled" || !validSessionId(name)) continue;
        const bool known = knownSessionIds.find(name) != knownSessionIds.end();
        if (known && !isEmptyDirectory(entry.path())) continue;
        std::string error;
        if (removeDirectory(entry.path().wstring(), error)) {
            ++removed;
        } else {
            ++failed;
            core::logWarn("scratch cleanup failed for " + name + ": " + error);
        }
    }
    if (removed > 0) {
        core::logInfo("scratch cleanup removed " + std::to_string(removed) +
                      " session directories");
    }
    if (failed > 0) {
        core::logWarn("scratch cleanup failed for " + std::to_string(failed) +
                      " session directories");
    }
}

void ScratchStore::cleanupScheduled(const std::set<std::string>& knownTaskIds,
                                    int maxAgeDays, bool removeUnknown) const {
    if (root_.empty()) return;
    const std::filesystem::path scheduled =
        std::filesystem::path(root_) / L"scheduled";
    if (!isDirectory(scheduled)) return;
    const auto now = std::filesystem::file_time_type::clock::now();
    const auto maxAge = std::chrono::hours(24 * std::max(1, maxAgeDays));
    int removed = 0;
    int failed = 0;
    std::error_code iterateError;
    for (const auto& entry : std::filesystem::directory_iterator(scheduled, iterateError)) {
        if (iterateError) break;
        if (isSymlink(entry.path()) || !isDirectory(entry.path())) continue;
        const std::string name = core::toUtf8(entry.path().filename().wstring());
        if (!validTaskId(name)) continue;
        const bool known = knownTaskIds.find(name) != knownTaskIds.end();
        bool remove = removeUnknown && !known;
        if (!remove && maxAgeDays > 0) {
            std::error_code timeError;
            const auto modified = std::filesystem::last_write_time(entry.path(), timeError);
            if (!timeError && now - modified > maxAge) remove = true;
        }
        if (!remove) continue;
        std::string error;
        if (removeDirectory(entry.path().wstring(), error)) {
            ++removed;
        } else {
            ++failed;
            core::logWarn("scheduled scratch cleanup failed for " + name + ": " + error);
        }
    }
    if (removed > 0) {
        core::logInfo("scratch cleanup removed " + std::to_string(removed) +
                      " scheduled directories");
    }
    if (failed > 0) {
        core::logWarn("scheduled scratch cleanup failed for " + std::to_string(failed) +
                      " directories");
    }
}

}  // namespace app

