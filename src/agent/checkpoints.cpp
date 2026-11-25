#include "agent/checkpoints.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <system_error>

#include "agent/remote_workspace.hpp"
#include "agent/workspace.hpp"
#include "core/json.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace agent {
namespace {

namespace fs = std::filesystem;

constexpr int kMaxCheckpointsPerSession = 80;
constexpr size_t kMaxCheckpointFiles = 200;

std::string lowerAscii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string stableHash(const std::string& text) {
    uint64_t hash = 1469598103934665603ull;
    for (const unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    std::ostringstream out;
    out << std::hex << hash;
    return out.str();
}

std::string pathToUtf8(const fs::path& path) {
    std::string text = core::toUtf8(path.wstring());
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

std::string normalizeRelative(const std::string& path) {
    fs::path normalized = fs::path(core::toWide(path)).lexically_normal();
    std::string text = core::toUtf8(normalized.wstring());
    std::replace(text.begin(), text.end(), '\\', '/');
    while (!text.empty() && text.front() == '/') text.erase(text.begin());
    return text;
}

bool isMissingError(const std::string& error) {
    return error.find("not found") != std::string::npos ||
           error.find("No such file") != std::string::npos ||
           error.find("cannot open") != std::string::npos ||
           error.find("does not exist") != std::string::npos;
}

int64_t nowMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool readFile(const fs::path& path, std::string& out) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::ostringstream buffer;
    buffer << input.rdbuf();
    out = buffer.str();
    return true;
}

bool writeFile(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) return false;
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    output.flush();
    return static_cast<bool>(output);
}

bool copyPath(const fs::path& source, const fs::path& destination,
              bool directory, std::string& error) {
    std::error_code ec;
    fs::create_directories(destination.parent_path(), ec);
    if (ec) {
        error = "cannot create checkpoint directory";
        return false;
    }
    const auto status = fs::symlink_status(source, ec);
    if (ec) {
        error = "cannot inspect source path";
        return false;
    }
    if (fs::is_symlink(status)) {
        fs::copy_symlink(source, destination, ec);
    } else if (directory) {
        fs::copy(source, destination,
                 fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
    } else {
        fs::copy_file(source, destination, fs::copy_options::overwrite_existing, ec);
    }
    if (ec) {
        error = "cannot copy checkpoint data";
        return false;
    }
    return true;
}

bool removePath(const fs::path& path, std::string& error) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec || !fs::exists(status)) return true;
    if (fs::is_directory(status) && !fs::is_symlink(status)) {
        fs::remove_all(path, ec);
    } else {
        fs::remove(path, ec);
    }
    if (ec) {
        error = "cannot remove current path";
        return false;
    }
    return true;
}

bool restorePath(const fs::path& source, const fs::path& destination,
                 bool directory, std::string& error) {
    std::error_code ec;
    const auto status = fs::symlink_status(source, ec);
    if (ec) {
        error = "checkpoint data is missing";
        return false;
    }
    fs::create_directories(destination.parent_path(), ec);
    if (ec) {
        error = "cannot create parent directory";
        return false;
    }
    if (fs::is_symlink(status)) {
        fs::copy_symlink(source, destination, ec);
    } else if (directory) {
        fs::copy(source, destination,
                 fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
    } else {
        fs::copy_file(source, destination, fs::copy_options::overwrite_existing, ec);
    }
    if (ec) {
        error = "cannot restore checkpoint data";
        return false;
    }
    return true;
}

bool ensureRemoteParent(SshManager& ssh, const std::string& hostId,
                        const std::string& absolutePath, SshAccessOrigin origin,
                        std::string& error) {
    const size_t slash = absolutePath.find_last_of('/');
    if (slash == std::string::npos || slash == 0) return true;
    const std::string parent = absolutePath.substr(0, slash);
    std::string current;
    size_t position = 0;
    while (position <= parent.size()) {
        const size_t next = parent.find('/', position);
        current = parent.substr(0, next == std::string::npos ? parent.size() : next);
        if (!current.empty() && current != "/") {
            std::string mkdirError;
            if (!ssh.sftpMkdir(hostId, current, mkdirError, origin)) {
                std::string stat;
                std::string statError;
                if (!ssh.sftpStat(hostId, current, stat, statError, origin) ||
                    stat.find("type: directory") == std::string::npos) {
                    error = mkdirError.empty() ? "cannot create remote directory"
                                               : mkdirError;
                    return false;
                }
            }
        }
        if (next == std::string::npos) break;
        position = next + 1;
    }
    return true;
}

}

EditCheckpointStore::EditCheckpointStore(std::string sessionId,
                                         std::string workspaceKey,
                                         SshManager* ssh, SshAccessOrigin origin,
                                         std::wstring root)
    : root_(root.empty() ? defaultRoot() : std::move(root)),
      sessionId_(sessionId.empty() ? "default" : std::move(sessionId)),
      workspaceKey_(std::move(workspaceKey)),
      ssh_(ssh),
      origin_(origin) {}

std::wstring EditCheckpointStore::defaultRoot() {
    return core::joinPath(core::appDataDir(), L"checkpoints");
}

std::string EditCheckpointStore::localWorkspaceKey(const std::string& path) {
    std::error_code ec;
    fs::path normalized = fs::weakly_canonical(fs::path(core::toWide(path)), ec);
    if (ec || normalized.empty()) normalized = fs::path(core::toWide(path));
    return lowerAscii(pathToUtf8(normalized));
}

std::string EditCheckpointStore::remoteWorkspaceKey(const std::string& hostId,
                                                    const std::string& root) {
    std::string normalized = root.empty() ? "/" : root;
    while (normalized.size() > 1 && normalized.back() == '/') normalized.pop_back();
    return "ssh://" + hostId + normalized;
}

void EditCheckpointStore::begin(const std::string& label) {
    pendingLabel_ = label;
    pendingId_.clear();
}

bool EditCheckpointStore::ensureCheckpoint(std::string& error) {
    if (!pendingId_.empty()) return true;
    const fs::path sessionDir =
        fs::path(root_) / ("session-" + stableHash(sessionId_));
    std::error_code ec;
    fs::create_directories(sessionDir, ec);
    if (ec) {
        error = "cannot create checkpoint directory";
        return false;
    }
    static std::atomic<uint64_t> sequence{0};
    const std::string id =
        std::to_string(nowMillis()) + "-" + std::to_string(sequence.fetch_add(1));
    const fs::path dir = sessionDir / id;
    fs::create_directories(dir / "files", ec);
    if (ec) {
        error = "cannot create checkpoint";
        return false;
    }
    pendingId_ = id;
    Checkpoint checkpoint;
    checkpoint.id = id;
    checkpoint.label = pendingLabel_.empty() ? "edit" : pendingLabel_;
    checkpoint.workspaceKey = workspaceKey_;
    checkpoint.remote = ssh_ != nullptr;
    checkpoint.createdAt = nowMillis();
    return saveCheckpoint(checkpoint, error);
}

bool EditCheckpointStore::saveCheckpoint(const Checkpoint& checkpoint,
                                         std::string& error) const {
    const fs::path sessionDir =
        fs::path(root_) / ("session-" + stableHash(sessionId_));
    const fs::path dir = sessionDir / checkpoint.id;
    core::Json root = core::Json::makeObject();
    root.set("version", core::Json(1));
    root.set("id", core::Json(checkpoint.id));
    root.set("label", core::Json(checkpoint.label));
    root.set("workspace", core::Json(checkpoint.workspaceKey));
    root.set("remote", core::Json(checkpoint.remote));
    root.set("host", core::Json(checkpoint.hostId));
    root.set("root", core::Json(checkpoint.remoteRoot));
    root.set("created_at", core::Json(checkpoint.createdAt));
    core::Json entries = core::Json::makeArray();
    for (const auto& entry : checkpoint.entries) {
        core::Json item = core::Json::makeObject();
        item.set("path", core::Json(entry.path));
        item.set("existed", core::Json(entry.existed));
        item.set("directory", core::Json(entry.directory));
        item.set("backup", core::Json(entry.backup));
        entries.push(std::move(item));
    }
    root.set("entries", std::move(entries));
    if (!writeFile(dir / "meta.json", root.dump(2))) {
        error = "cannot save checkpoint metadata";
        return false;
    }
    return true;
}

bool EditCheckpointStore::loadCheckpoint(const std::string& id,
                                         Checkpoint& checkpoint,
                                         std::string& error) const {
    const fs::path sessionDir =
        fs::path(root_) / ("session-" + stableHash(sessionId_));
    std::string text;
    if (!readFile(sessionDir / id / "meta.json", text)) {
        error = "checkpoint does not exist";
        return false;
    }
    std::string parseError;
    const core::Json root = core::Json::parse(text, &parseError);
    if (!parseError.empty() || !root.isObject()) {
        error = "invalid checkpoint metadata";
        return false;
    }
    checkpoint = {};
    if (const core::Json* value = root.find("id"); value != nullptr) {
        checkpoint.id = value->string();
    }
    if (const core::Json* value = root.find("label"); value != nullptr) {
        checkpoint.label = value->string();
    }
    if (const core::Json* value = root.find("workspace"); value != nullptr) {
        checkpoint.workspaceKey = value->string();
    }
    if (const core::Json* value = root.find("remote"); value != nullptr) {
        checkpoint.remote = value->boolean();
    }
    if (const core::Json* value = root.find("host"); value != nullptr) {
        checkpoint.hostId = value->string();
    }
    if (const core::Json* value = root.find("root"); value != nullptr) {
        checkpoint.remoteRoot = value->string();
    }
    if (const core::Json* value = root.find("created_at"); value != nullptr) {
        checkpoint.createdAt = value->integer();
    }
    if (const core::Json* entries = root.find("entries");
        entries != nullptr && entries->isArray()) {
        for (const auto& item : entries->array()) {
            if (!item.isObject()) continue;
            Entry entry;
            if (const core::Json* value = item.find("path"); value != nullptr) {
                entry.path = value->string();
            }
            if (const core::Json* value = item.find("existed"); value != nullptr) {
                entry.existed = value->boolean();
            }
            if (const core::Json* value = item.find("directory"); value != nullptr) {
                entry.directory = value->boolean();
            }
            if (const core::Json* value = item.find("backup"); value != nullptr) {
                entry.backup = value->string();
            }
            if (!entry.path.empty()) checkpoint.entries.push_back(std::move(entry));
        }
    }
    return true;
}

std::vector<CheckpointInfo> EditCheckpointStore::listCheckpoints() const {
    std::vector<CheckpointInfo> result;
    const fs::path sessionDir =
        fs::path(root_) / ("session-" + stableHash(sessionId_));
    std::error_code ec;
    if (!fs::is_directory(sessionDir, ec)) return result;
    for (fs::directory_iterator it(sessionDir, ec), end; it != end && !ec;
         it.increment(ec)) {
        if (!it->is_directory(ec)) continue;
        Checkpoint checkpoint;
        std::string error;
        if (!loadCheckpoint(it->path().filename().string(), checkpoint, error)) {
            continue;
        }
        if (checkpoint.workspaceKey != workspaceKey_) continue;
        CheckpointInfo info;
        info.id = checkpoint.id;
        info.label = checkpoint.label;
        info.workspaceKey = checkpoint.workspaceKey;
        info.createdAt = checkpoint.createdAt;
        info.files = static_cast<int>(checkpoint.entries.size());
        info.remote = checkpoint.remote;
        result.push_back(std::move(info));
    }
    std::sort(result.begin(), result.end(),
              [](const CheckpointInfo& left, const CheckpointInfo& right) {
                  if (left.createdAt != right.createdAt) {
                      return left.createdAt > right.createdAt;
                  }
                  return left.id > right.id;
              });
    return result;
}

std::string EditCheckpointStore::latestCheckpointId() const {
    const auto checkpoints = listCheckpoints();
    for (const auto& checkpoint : checkpoints) {
        if (checkpoint.files > 0) return checkpoint.id;
    }
    return {};
}

bool EditCheckpointStore::hasUndo() const { return !latestCheckpointId().empty(); }

bool EditCheckpointStore::removeCheckpoint(const std::string& id) const {
    const fs::path sessionDir =
        fs::path(root_) / ("session-" + stableHash(sessionId_));
    std::error_code ec;
    fs::remove_all(sessionDir / id, ec);
    return !ec;
}

void EditCheckpointStore::prune() const {
    const fs::path sessionDir =
        fs::path(root_) / ("session-" + stableHash(sessionId_));
    std::error_code ec;
    if (!fs::is_directory(sessionDir, ec)) return;
    std::vector<fs::path> dirs;
    for (fs::directory_iterator it(sessionDir, ec), end; it != end && !ec;
         it.increment(ec)) {
        if (it->is_directory(ec)) dirs.push_back(it->path());
    }
    std::sort(dirs.begin(), dirs.end());
    while (dirs.size() > static_cast<size_t>(kMaxCheckpointsPerSession)) {
        fs::remove_all(dirs.front(), ec);
        dirs.erase(dirs.begin());
    }
}

bool EditCheckpointStore::snapshotLocal(const Workspace& workspace,
                                        const std::string& path, bool forWrite,
                                        std::string& error) {
    const std::string relative = normalizeRelative(path);
    if (relative.empty() || relative == ".") {
        error = "cannot checkpoint the workspace root";
        return false;
    }
    if (!ensureCheckpoint(error)) return false;
    Checkpoint checkpoint;
    if (!loadCheckpoint(pendingId_, checkpoint, error)) return false;
    for (const auto& entry : checkpoint.entries) {
        if (entry.path == relative) return true;
    }
    if (checkpoint.entries.size() >= kMaxCheckpointFiles) {
        error = "too many files in one checkpoint";
        return false;
    }
    fs::path target;
    if (!workspace.resolve(relative, false, target, error)) {
        error.clear();
        if (!workspace.resolve(relative, true, target, error)) return false;
    }
    std::error_code ec;
    const auto status = fs::symlink_status(target, ec);
    const bool existed = !ec && fs::exists(status);
    Entry entry;
    entry.path = relative;
    entry.existed = existed;
    entry.directory = existed && fs::is_directory(status);
    if (existed) {
        entry.backup = std::to_string(checkpoint.entries.size());
        const fs::path backup =
            fs::path(root_) / ("session-" + stableHash(sessionId_)) / pendingId_ /
            "files" / entry.backup;
        if (!copyPath(target, backup, entry.directory, error)) return false;
    }
    checkpoint.remote = false;
    checkpoint.hostId.clear();
    checkpoint.remoteRoot.clear();
    checkpoint.entries.push_back(entry);
    if (!saveCheckpoint(checkpoint, error)) return false;
    prune();
    (void)forWrite;
    return true;
}

bool EditCheckpointStore::snapshotRemote(RemoteWorkspace& workspace,
                                         const std::string& path, bool forWrite,
                                         std::string& error,
                                         const std::atomic<bool>* cancelled) {
    if (ssh_ == nullptr) {
        error = "SSH is not available for checkpoint";
        return false;
    }
    const std::string relative = normalizeRelative(path);
    if (relative.empty() || relative == ".") {
        error = "cannot checkpoint the remote workspace root";
        return false;
    }
    if (!ensureCheckpoint(error)) return false;
    Checkpoint checkpoint;
    if (!loadCheckpoint(pendingId_, checkpoint, error)) return false;
    for (const auto& entry : checkpoint.entries) {
        if (entry.path == relative) return true;
    }
    if (checkpoint.entries.size() >= kMaxCheckpointFiles) {
        error = "too many files in one checkpoint";
        return false;
    }
    std::string absolute;
    if (!workspace.resolve(relative, absolute, error)) return false;
    std::string stat;
    std::string statError;
    const bool existed = ssh_->sftpStat(workspace.hostId(), absolute, stat,
                                        statError, origin_);
    if (!existed && !isMissingError(statError)) {
        error = statError.empty() ? "cannot inspect remote path" : statError;
        return false;
    }
    Entry entry;
    entry.path = relative;
    entry.existed = existed;
    entry.directory = existed && stat.find("type: directory") != std::string::npos;
    if (existed) {
        entry.backup = std::to_string(checkpoint.entries.size());
        const fs::path backup =
            fs::path(root_) / ("session-" + stableHash(sessionId_)) / pendingId_ /
            "files" / entry.backup;
        std::error_code ec;
        fs::create_directories(backup.parent_path(), ec);
        if (ec) {
            error = "cannot create checkpoint directory";
            return false;
        }
        const std::string backupUtf8 = pathToUtf8(backup);
        if (entry.directory) {
            if (!ssh_->sftpDownloadRecursive(
                    workspace.hostId(), absolute, backupUtf8, error, {}, origin_,
                    cancelled)) {
                return false;
            }
        } else if (!ssh_->sftpDownload(workspace.hostId(), absolute, backupUtf8,
                                       error, {}, origin_, cancelled)) {
            return false;
        }
    }
    checkpoint.remote = true;
    checkpoint.hostId = workspace.hostId();
    checkpoint.remoteRoot = workspace.root();
    checkpoint.entries.push_back(entry);
    if (!saveCheckpoint(checkpoint, error)) return false;
    prune();
    (void)forWrite;
    return true;
}

bool EditCheckpointStore::undoLatestLocal(const Workspace& workspace,
                                          std::string& summary,
                                          std::string& error,
                                          const std::atomic<bool>* cancelled) {
    const std::string id = latestCheckpointId();
    if (id.empty()) {
        error = "no checkpoint is available";
        return false;
    }
    Checkpoint checkpoint;
    if (!loadCheckpoint(id, checkpoint, error)) return false;
    if (checkpoint.workspaceKey != workspaceKey_) {
        error = "checkpoint belongs to another workspace";
        return false;
    }
    for (auto it = checkpoint.entries.rbegin(); it != checkpoint.entries.rend();
         ++it) {
        if (cancelled != nullptr && cancelled->load()) {
            error = "cancelled";
            return false;
        }
        fs::path target;
        if (!workspace.resolve(it->path, true, target, error)) return false;
        if (!removePath(target, error)) return false;
        if (!it->existed) continue;
        const fs::path backup =
            fs::path(root_) / ("session-" + stableHash(sessionId_)) / id /
            "files" / it->backup;
        if (!restorePath(backup, target, it->directory, error)) return false;
    }
    removeCheckpoint(id);
    summary = "undid " + checkpoint.label + " (" +
              std::to_string(checkpoint.entries.size()) + " path(s))";
    return true;
}

bool EditCheckpointStore::restorePathsLocal(const Workspace& workspace,
                                           const std::vector<std::string>& paths,
                                           std::string& error) {
    if (pendingId_.empty()) {
        error = "no pending checkpoint";
        return false;
    }
    Checkpoint checkpoint;
    if (!loadCheckpoint(pendingId_, checkpoint, error)) return false;
    for (const auto& wanted : paths) {
        const Entry* entry = nullptr;
        for (const auto& candidate : checkpoint.entries) {
            if (candidate.path == wanted) {
                entry = &candidate;
                break;
            }
        }
        if (entry == nullptr) continue;
        fs::path target;
        if (!workspace.resolve(entry->path, true, target, error)) return false;
        if (!removePath(target, error)) return false;
        if (!entry->existed) continue;
        const fs::path backup =
            fs::path(root_) / ("session-" + stableHash(sessionId_)) / pendingId_ /
            "files" / entry->backup;
        if (!restorePath(backup, target, entry->directory, error)) return false;
    }
    return true;
}

bool EditCheckpointStore::restorePathsRemote(
    RemoteWorkspace& workspace, const std::vector<std::string>& paths,
    std::string& error, const std::atomic<bool>* cancelled) {
    if (ssh_ == nullptr) {
        error = "SSH is not available for checkpoint";
        return false;
    }
    if (pendingId_.empty()) {
        error = "no pending checkpoint";
        return false;
    }
    Checkpoint checkpoint;
    if (!loadCheckpoint(pendingId_, checkpoint, error)) return false;
    for (const auto& wanted : paths) {
        const Entry* entry = nullptr;
        for (const auto& candidate : checkpoint.entries) {
            if (candidate.path == wanted) {
                entry = &candidate;
                break;
            }
        }
        if (entry == nullptr) continue;
        std::string target;
        if (!workspace.resolve(entry->path, target, error)) return false;
        std::string currentStat;
        std::string statError;
        if (ssh_->sftpStat(workspace.hostId(), target, currentStat, statError,
                           origin_)) {
            const std::string removed =
                workspace.remove(entry->path, true, error, cancelled);
            (void)removed;
            if (!error.empty()) return false;
        } else if (!isMissingError(statError)) {
            error = statError.empty() ? "cannot inspect remote path" : statError;
            return false;
        }
        if (!entry->existed) continue;
        const fs::path backup =
            fs::path(root_) / ("session-" + stableHash(sessionId_)) / pendingId_ /
            "files" / entry->backup;
        const std::string backupUtf8 = pathToUtf8(backup);
        if (entry->directory) {
            if (!ssh_->sftpUploadRecursive(workspace.hostId(), backupUtf8, target,
                                           error, {}, origin_, cancelled)) {
                return false;
            }
        } else {
            if (!ensureRemoteParent(*ssh_, workspace.hostId(), target, origin_,
                                    error)) {
                return false;
            }
            if (!ssh_->sftpUpload(workspace.hostId(), backupUtf8, target, error,
                                  {}, origin_, cancelled)) {
                return false;
            }
        }
    }
    return true;
}

bool EditCheckpointStore::undoLatestRemote(RemoteWorkspace& workspace,
                                           std::string& summary,
                                           std::string& error,
                                           const std::atomic<bool>* cancelled) {
    if (ssh_ == nullptr) {
        error = "SSH is not available for checkpoint";
        return false;
    }
    const std::string id = latestCheckpointId();
    if (id.empty()) {
        error = "no checkpoint is available";
        return false;
    }
    Checkpoint checkpoint;
    if (!loadCheckpoint(id, checkpoint, error)) return false;
    if (checkpoint.workspaceKey != workspaceKey_ ||
        checkpoint.hostId != workspace.hostId() ||
        checkpoint.remoteRoot != workspace.root()) {
        error = "checkpoint belongs to another remote workspace";
        return false;
    }
    for (auto it = checkpoint.entries.rbegin(); it != checkpoint.entries.rend();
         ++it) {
        if (cancelled != nullptr && cancelled->load()) {
            error = "cancelled";
            return false;
        }
        std::string target;
        if (!workspace.resolve(it->path, target, error)) return false;
        std::string currentStat;
        std::string statError;
        if (ssh_->sftpStat(workspace.hostId(), target, currentStat, statError,
                           origin_)) {
            const std::string removed =
                workspace.remove(it->path, true, error, cancelled);
            (void)removed;
            if (!error.empty()) return false;
        } else if (!isMissingError(statError)) {
            error = statError.empty() ? "cannot inspect remote path" : statError;
            return false;
        }
        if (!it->existed) continue;
        const fs::path backup =
            fs::path(root_) / ("session-" + stableHash(sessionId_)) / id /
            "files" / it->backup;
        const std::string backupUtf8 = pathToUtf8(backup);
        if (it->directory) {
            if (!ssh_->sftpUploadRecursive(workspace.hostId(), backupUtf8, target,
                                           error, {}, origin_, cancelled)) {
                return false;
            }
        } else {
            if (!ensureRemoteParent(*ssh_, workspace.hostId(), target, origin_,
                                    error)) {
                return false;
            }
            if (!ssh_->sftpUpload(workspace.hostId(), backupUtf8, target, error,
                                  {}, origin_, cancelled)) {
                return false;
            }
        }
    }
    removeCheckpoint(id);
    summary = "undid " + checkpoint.label + " (" +
              std::to_string(checkpoint.entries.size()) + " path(s))";
    return true;
}

}
