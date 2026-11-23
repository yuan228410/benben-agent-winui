#pragma once

#include <cstdint>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "domain/ssh.hpp"

namespace agent {

struct SshHostConfig {
    domain::SshHost host;
    std::string password;
    std::string passphrase;
};

struct SftpEntry {
    std::string name;
    bool directory = false;
    bool symlink = false;
    uint64_t size = 0;
    uint32_t permissions = 0;
    int64_t mtime = 0;
};

struct SshTestResult {
    bool connected = false;
    bool authenticated = false;
    bool hostKnown = false;
    bool hostMismatch = false;
    std::string fingerprint;
    std::string error;
};

enum class SshAccessOrigin { Manual, Model };

struct SshConnectionInfo {
    std::string hostId;
    std::string name;
    std::string user;
    std::string host;
    int port = 22;
    int64_t createdAt = 0;
    int64_t lastUsedAt = 0;
    bool connected = false;
    bool busy = false;
    bool shellActive = false;
    bool manualUsed = false;
    bool modelUsed = false;
};

struct SshPortForwardInfo {
    std::string id;
    std::string hostId;
    std::string remoteHost;
    int remotePort = 0;
    int localPort = 0;
    int64_t createdAt = 0;
    bool active = false;
};

using SshStreamCallback = std::function<void(const std::string& chunk, bool stderrStream)>;
using SftpProgressCallback = std::function<void(uint64_t done, uint64_t total)>;
using SshConnectionObserver = std::function<void()>;

enum class SshPromptKind { Password, Passphrase, Keyboard };

struct SshPrompt {
    SshPromptKind kind = SshPromptKind::Password;
    std::string hostId;
    std::string hostName;
    std::string instruction;
    std::vector<std::string> prompts;
    std::vector<bool> echo;
};

using SshPromptHandler =
    std::function<bool(const SshPrompt& prompt, std::vector<std::string>& responses)>;

class SshManager {
public:
    SshManager();
    ~SshManager();
    SshManager(const SshManager&) = delete;
    SshManager& operator=(const SshManager&) = delete;

    void configure(std::vector<SshHostConfig> hosts);
    std::vector<domain::SshHost> hosts() const;
    std::vector<SshConnectionInfo> connections() const;
    std::string startPortForward(const std::string& hostId,
                                 const std::string& remoteHost, int remotePort,
                                 int localPort, std::string& error);
    std::vector<SshPortForwardInfo> portForwards() const;
    bool stopPortForward(const std::string& forwardId, std::string& error);
    void setConnectionObserver(SshConnectionObserver observer);
    void setPromptHandler(SshPromptHandler handler);
    std::vector<std::pair<std::string, std::string>> keyboardCache(
        const std::string& hostId) const;
    void setKeyboardCache(const std::string& hostId,
                          std::vector<std::pair<std::string, std::string>> cache);

    SshTestResult test(const std::string& hostId,
                       const std::atomic<bool>* cancelled = nullptr);
    bool trust(const std::string& hostId, const std::string& expectedFingerprint,
               std::string& error);
    bool forgetHost(const std::string& hostId, std::string& error);

    bool connect(const std::string& hostId, std::string& error,
                 SshAccessOrigin origin = SshAccessOrigin::Manual);
    void disconnect();
    bool disconnectHost(const std::string& hostId, std::string& error);
    bool connected() const;

    bool exec(const std::string& hostId, const std::string& command, int timeoutSeconds,
              std::atomic<bool>& cancelled, const SshStreamCallback& onData,
              std::string& output, int& exitCode, std::string& error,
              SshAccessOrigin origin = SshAccessOrigin::Manual);
    bool shellWorkingDirectory(const std::string& hostId, std::string& path,
                               std::string& error,
                               std::atomic<bool>* cancelled = nullptr);

    bool sftpRealpath(const std::string& hostId, const std::string& path,
                      std::string& output, std::string& error,
                      SshAccessOrigin origin = SshAccessOrigin::Manual);
    bool sftpList(const std::string& hostId, const std::string& path,
                  std::string& output, std::string& error,
                  SshAccessOrigin origin = SshAccessOrigin::Manual);
    bool sftpListEntries(const std::string& hostId, const std::string& path,
                         std::vector<SftpEntry>& entries, std::string& error,
                         SshAccessOrigin origin = SshAccessOrigin::Manual);
    bool sftpStat(const std::string& hostId, const std::string& path,
                  std::string& output, std::string& error,
                  SshAccessOrigin origin = SshAccessOrigin::Manual);
    bool sftpRead(const std::string& hostId, const std::string& path, int offset,
                  int limit, std::string& output, std::string& error,
                  SshAccessOrigin origin = SshAccessOrigin::Manual);
    bool sftpWrite(const std::string& hostId, const std::string& path,
                   const std::string& content, std::string& error,
                   SshAccessOrigin origin = SshAccessOrigin::Manual);
    bool sftpMkdir(const std::string& hostId, const std::string& path,
                   std::string& error,
                   SshAccessOrigin origin = SshAccessOrigin::Manual);
    bool sftpRemove(const std::string& hostId, const std::string& path,
                    std::string& error,
                    SshAccessOrigin origin = SshAccessOrigin::Manual);
    bool sftpRename(const std::string& hostId, const std::string& from,
                    const std::string& to, std::string& error,
                    SshAccessOrigin origin = SshAccessOrigin::Manual);
    bool sftpUpload(const std::string& hostId, const std::string& localPath,
                    const std::string& remotePath, std::string& error,
                    SftpProgressCallback progress = {},
                    SshAccessOrigin origin = SshAccessOrigin::Manual,
                    const std::atomic<bool>* cancelled = nullptr);
    bool sftpDownload(const std::string& hostId, const std::string& remotePath,
                      const std::string& localPath, std::string& error,
                      SftpProgressCallback progress = {},
                      SshAccessOrigin origin = SshAccessOrigin::Manual,
                      const std::atomic<bool>* cancelled = nullptr);
    bool sftpUploadRecursive(const std::string& hostId,
                             const std::string& localDirectory,
                             const std::string& remoteDirectory,
                             std::string& error,
                             SftpProgressCallback progress = {},
                             SshAccessOrigin origin = SshAccessOrigin::Manual,
                             const std::atomic<bool>* cancelled = nullptr,
                             bool skipUnchanged = false);
    bool sftpDownloadRecursive(const std::string& hostId,
                               const std::string& remoteDirectory,
                               const std::string& localDirectory,
                               std::string& error,
                               SftpProgressCallback progress = {},
                               SshAccessOrigin origin = SshAccessOrigin::Manual,
                               const std::atomic<bool>* cancelled = nullptr,
                               bool skipUnchanged = false);

    bool startShell(const std::string& hostId, int columns, int rows,
                    SshStreamCallback onData, std::string& error);
    bool writeShell(const std::string& data, std::string& error);
    bool resizeShell(int columns, int rows, std::string& error);
    void stopShell();
    bool shellActive() const;

    void shutdown();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace agent
