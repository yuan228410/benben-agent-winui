#pragma once

#include <string>

namespace domain {

enum class WorkspaceKind { Local, Remote };

struct Workspace {
    std::string id;
    std::string name;
    std::string path;
    WorkspaceKind kind = WorkspaceKind::Local;
    std::string hostId;
    std::string remoteRoot;
    std::string lastSessionId;

    bool isRemote() const { return kind == WorkspaceKind::Remote; }
};

inline std::string remoteWorkspaceKey(const std::string& hostId,
                                      const std::string& root) {
    return "ssh://" + hostId + root;
}

}  // namespace domain
