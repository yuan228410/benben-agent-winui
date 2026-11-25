#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "agent/ssh.hpp"

namespace agent {

struct RemoteJobSnapshot {
    std::string id;
    std::string hostId;
    std::string command;
    std::string logPath;
    int pid = -1;
    int64_t createdAt = 0;
    bool running = true;
};

std::vector<RemoteJobSnapshot> remoteJobSnapshots();
void setRemoteJobSshManager(SshManager* ssh);
bool killRemoteJob(const std::string& jobId, SshManager& ssh,
                   std::string& error);

class RemoteWorkspace {
public:
    RemoteWorkspace(SshManager& ssh, std::string hostId, std::string root);

    const std::string& hostId() const { return hostId_; }
    const std::string& root() const { return root_; }

    bool resolve(const std::string& relative, std::string& out,
                 std::string& error) const;

    std::string listDir(const std::string& path, std::string& error,
                        const std::atomic<bool>* cancelled = nullptr) const;
    std::string readRaw(const std::string& path, std::string& error,
                       const std::atomic<bool>* cancelled = nullptr) const;
    std::string readFile(const std::string& path, int offset, int limit,
                         std::string& error, const std::atomic<bool>* cancelled = nullptr) const;
    std::string outlineFile(const std::string& path, int maxEntries,
                            std::string& error,
                            const std::atomic<bool>* cancelled = nullptr) const;
    std::string writeFile(const std::string& path, const std::string& content,
                          std::string& error, const std::atomic<bool>* cancelled = nullptr) const;
    std::string editFile(const std::string& path, const std::string& oldText,
                         const std::string& newText, bool replaceAll,
                         std::string& error, const std::atomic<bool>* cancelled = nullptr) const;
    std::string fileInfo(const std::string& path, std::string& error) const;
    std::string startBackground(const std::string& command,
                                const std::string& workdir, std::string& error,
                                const std::atomic<bool>* cancelled = nullptr) const;
    std::string listJobs(std::string& error) const;
    std::string jobOutput(const std::string& jobId, int waitSeconds, int offset,
                          int tailLines, std::string& error,
                          const std::atomic<bool>* cancelled = nullptr) const;
    std::string killJob(const std::string& jobId, std::string& error) const;
    std::string remove(const std::string& path, bool recursive, std::string& error,
                       const std::atomic<bool>* cancelled = nullptr) const;
    std::string move(const std::string& from, const std::string& to, bool overwrite,
                     std::string& error,
                     const std::atomic<bool>* cancelled = nullptr) const;
    std::string copy(const std::string& from, const std::string& to, bool recursive,
                     bool overwrite, std::string& error,
                     const std::atomic<bool>* cancelled = nullptr) const;
    std::string search(const std::string& pattern, const std::string& path,
                       const std::string& include, int maxResults, bool ignoreCase,
                       std::string& error, const std::atomic<bool>* cancelled = nullptr,
                       int contextLines = 0) const;
    std::string glob(const std::string& pattern, const std::string& path,
                     std::string& error, const std::atomic<bool>* cancelled = nullptr) const;
    std::string gitStatus(const std::string& path, std::string& error,
                          const std::atomic<bool>* cancelled = nullptr) const;
    std::string gitDiff(const std::string& path, bool staged, bool stat,
                        std::string& error, const std::atomic<bool>* cancelled = nullptr) const;
    std::string gitLog(int limit, const std::string& path, std::string& error,
                       const std::atomic<bool>* cancelled = nullptr) const;
    std::string gitShow(const std::string& ref, const std::string& path, bool stat,
                        std::string& error, const std::atomic<bool>* cancelled = nullptr) const;
    std::string gitBlame(const std::string& path, int lineStart, int lineEnd,
                         std::string& error, const std::atomic<bool>* cancelled = nullptr) const;
    std::string projectInfo(std::string& error,
                            const std::atomic<bool>* cancelled = nullptr) const;

private:
    std::string run(const std::string& command, int timeout,
                    std::string& error,
                    const std::atomic<bool>* cancelled) const;
    bool resolveChecked(const std::string& relative, std::string& out,
                        std::string& error) const;
    bool canonicalRoot(std::string& out, std::string& error) const;
    bool readContent(const std::string& resolved, std::string& content,
                     std::string& error,
                     const std::atomic<bool>* cancelled) const;
    void clearContentCache() const;

    SshManager& ssh_;
    std::string hostId_;
    std::string root_;
    mutable std::mutex canonicalMutex_;
    mutable std::string canonicalRoot_;
    mutable bool canonicalRootReady_ = false;
    mutable std::mutex contentMutex_;
    mutable std::unordered_map<std::string, std::string> contentCache_;
};

std::string posixQuote(const std::string& value);

}  // namespace agent







