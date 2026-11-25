#pragma once

#include <atomic>
#include <string>

namespace agent {

class Workspace;
class SshManager;

// Declaration skeleton (classes, functions, methods) of one file, one "line: text"
// per declaration. Works on text already read into memory.
std::string buildOutlineFromText(const std::string& content, int maxEntries = 200);

std::string buildLocalRepoMap(const Workspace& workspace, int maxEntries = 80);
std::string buildRemoteRepoMap(SshManager& ssh, const std::string& hostId,
                               const std::string& root, int maxEntries = 80,
                               const std::atomic<bool>* cancelled = nullptr);

}
