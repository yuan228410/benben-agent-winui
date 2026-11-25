#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "agent/ssh.hpp"

namespace agent {

class Workspace;
class RemoteWorkspace;

struct CheckpointInfo {
    std::string id;
    std::string label;
    std::string workspaceKey;
    int64_t createdAt = 0;
    int files = 0;
    bool remote = false;
};

class EditCheckpointStore {
public:
    EditCheckpointStore(std::string sessionId, std::string workspaceKey,
                        SshManager* ssh = nullptr,
                        SshAccessOrigin origin = SshAccessOrigin::Manual,
                        std::wstring root = {});

    const std::string& sessionId() const { return sessionId_; }
    const std::string& workspaceKey() const { return workspaceKey_; }

    static std::wstring defaultRoot();
    static std::string localWorkspaceKey(const std::string& path);
    static std::string remoteWorkspaceKey(const std::string& hostId,
                                          const std::string& root);

    void begin(const std::string& label);

    bool snapshotLocal(const Workspace& workspace, const std::string& path,
                       bool forWrite, std::string& error);
    bool snapshotRemote(RemoteWorkspace& workspace, const std::string& path,
                        bool forWrite, std::string& error,
                        const std::atomic<bool>* cancelled = nullptr);

    bool hasUndo() const;
    bool undoLatestLocal(const Workspace& workspace, std::string& summary,
                         std::string& error,
                         const std::atomic<bool>* cancelled = nullptr);
    bool undoLatestRemote(RemoteWorkspace& workspace, std::string& summary,
                          std::string& error,
                          const std::atomic<bool>* cancelled = nullptr);

    // Restores the given paths from the pending checkpoint without consuming
    // it. Used to roll back a partially applied multi-file edit.
    bool restorePathsLocal(const Workspace& workspace,
                           const std::vector<std::string>& paths,
                           std::string& error);
    bool restorePathsRemote(RemoteWorkspace& workspace,
                            const std::vector<std::string>& paths,
                            std::string& error,
                            const std::atomic<bool>* cancelled = nullptr);

private:
    struct Entry {
        std::string path;
        bool existed = false;
        bool directory = false;
        std::string backup;
    };

    struct Checkpoint {
        std::string id;
        std::string label;
        std::string workspaceKey;
        bool remote = false;
        std::string hostId;
        std::string remoteRoot;
        int64_t createdAt = 0;
        std::vector<Entry> entries;
    };

    bool ensureCheckpoint(std::string& error);
    bool saveCheckpoint(const Checkpoint& checkpoint, std::string& error) const;
    bool loadCheckpoint(const std::string& id, Checkpoint& checkpoint,
                        std::string& error) const;
    std::vector<CheckpointInfo> listCheckpoints() const;
    std::string latestCheckpointId() const;
    bool removeCheckpoint(const std::string& id) const;
    void prune() const;

    std::wstring root_;
    std::string sessionId_;
    std::string workspaceKey_;
    SshManager* ssh_ = nullptr;
    SshAccessOrigin origin_ = SshAccessOrigin::Manual;
    std::string pendingLabel_;
    std::string pendingId_;
};

}
