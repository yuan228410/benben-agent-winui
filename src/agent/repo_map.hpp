#pragma once

#include <atomic>
#include <string>

namespace agent {

class Workspace;
class SshManager;

std::string buildLocalRepoMap(const Workspace& workspace, int maxEntries = 80);
std::string buildRemoteRepoMap(SshManager& ssh, const std::string& hostId,
                               const std::string& root, int maxEntries = 80,
                               const std::atomic<bool>* cancelled = nullptr);

}
