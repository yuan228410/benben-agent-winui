#include <windows.h>

#include <algorithm>
#include <chrono>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
#include <string>

#include "agent/ssh.hpp"

namespace {

std::string env(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? value : "";
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    const std::string host = env("BENBEN_SSH_HOST");
    const std::string user = env("BENBEN_SSH_USER");
    const std::string password = env("BENBEN_SSH_PASSWORD");
    const std::string portText = env("BENBEN_SSH_PORT");
    if (host.empty() || user.empty() || password.empty()) {
        std::cerr << "set BENBEN_SSH_HOST / BENBEN_SSH_USER / BENBEN_SSH_PASSWORD\n";
        return 1;
    }

    agent::SshHostConfig config;
    config.host.id = "live";
    config.host.name = "Live";
    config.host.host = host;
    config.host.port = portText.empty() ? 22 : std::stoi(portText);
    config.host.user = user;
    config.host.auth = "password";
    config.host.strictHostKey = false;
    config.password = password;

    agent::SshManager manager;
    manager.configure({config});
    const agent::SshTestResult test = manager.test("live");
    std::cout << "connected: " << (test.connected ? "yes" : "no") << "\n";
    std::cout << "authenticated: " << (test.authenticated ? "yes" : "no") << "\n";
    std::cout << "host known: " << (test.hostKnown ? "yes" : "no") << "\n";
    std::cout << "fingerprint: " << test.fingerprint << "\n";
    if (!test.error.empty()) std::cout << "test error: " << test.error << "\n";
    if (!test.connected || !test.authenticated) return 2;

    std::atomic<bool> cancelled{false};
    std::string output;
    std::string error;
    int exitCode = -1;
    const bool ok = manager.exec("live", "pwd; whoami; echo SSH_OK", 30, cancelled,
                                 [](const std::string& chunk, bool stderrStream) {
                                     std::cout << (stderrStream ? "[stderr] " : "")
                                               << chunk;
                                 },
                                 output, exitCode, error);
    std::cout << "\nexec ok: " << (ok ? "yes" : "no") << "\n";
    std::cout << "exit code: " << exitCode << "\n";
    if (!error.empty()) std::cout << "exec error: " << error << "\n";
    if (output.find("SSH_OK") == std::string::npos) return 3;

    std::string reuseOutput;
    int reuseExit = -1;
    error.clear();
    const bool reuseOk = manager.exec("live", "echo REUSE_OK", 15, cancelled,
                                      {}, reuseOutput, reuseExit, error);
    if (!reuseOk || reuseOutput.find("REUSE_OK") == std::string::npos) {
        std::cerr << "session reuse failed: " << error << "\n";
        return 14;
    }
    std::cout << "session reuse: yes\n";

    if (!test.hostKnown) {
        std::string trustError;
        if (!manager.trust("live", test.fingerprint, trustError)) {
            std::cerr << "trust failed: " << trustError << "\n";
            return 4;
        }
        config.host.strictHostKey = true;
        manager.configure({config});
        const agent::SshTestResult verified = manager.test("live");
        std::cout << "verified: " << (verified.authenticated && verified.hostKnown ? "yes"
                                                                                 : "no")
                  << "\n";
        if (!verified.authenticated || !verified.hostKnown) {
            std::cerr << "verified test failed: " << verified.error << "\n";
            return 5;
        }
    }

    std::string sftpOutput;
    std::string sftpError;
    if (!manager.sftpList("live", "/home/yzx", sftpOutput, sftpError)) {
        std::cerr << "sftp list failed: " << sftpError << "\n";
        return 6;
    }
    std::cout << "sftp list lines: "
              << std::count(sftpOutput.begin(), sftpOutput.end(), '\n') << "\n";

    const std::string remoteFile = "/home/yzx/benben_sftp_probe.txt";
    const std::string remoteDir = "/home/yzx/benben_sftp_probe_dir";
    const std::string movedFile = remoteDir + "/moved.txt";
    if (!manager.sftpWrite("live", remoteFile, "hello-sftp", sftpError)) {
        std::cerr << "sftp write failed: " << sftpError << "\n";
        return 7;
    }
    if (!manager.sftpStat("live", remoteFile, sftpOutput, sftpError) ||
        !manager.sftpRead("live", remoteFile, 0, 1024, sftpOutput, sftpError) ||
        sftpOutput.find("hello-sftp") == std::string::npos) {
        std::cerr << "sftp read/stat failed: " << sftpError << "\n";
        return 8;
    }
    manager.sftpMkdir("live", remoteDir, sftpError);
    if (!manager.sftpRename("live", remoteFile, movedFile, sftpError)) {
        std::cerr << "sftp rename failed: " << sftpError << "\n";
        return 9;
    }

    const auto localDir = std::filesystem::temp_directory_path();
    const auto localFile = localDir / "benben_sftp_upload.txt";
    const auto localCopy = localDir / "benben_sftp_download.txt";
    {
        std::ofstream out(localFile, std::ios::binary | std::ios::trunc);
        out << "upload-content";
    }
    bool uploadProgress = false;
    bool downloadProgress = false;
    if (!manager.sftpUpload("live", localFile.string(),
                            remoteDir + "/upload.txt", sftpError,
                            [&](uint64_t done, uint64_t total) {
                                uploadProgress = uploadProgress || (total > 0 && done > 0);
                            })) {
        std::cerr << "sftp upload failed: " << sftpError << "\n";
        return 10;
    }
    if (!manager.sftpDownload("live", remoteDir + "/upload.txt", localCopy.string(),
                              sftpError,
                              [&](uint64_t done, uint64_t total) {
                                  downloadProgress =
                                      downloadProgress || (total > 0 && done > 0);
                              })) {
        std::cerr << "sftp download failed: " << sftpError << "\n";
        return 11;
    }
    if (!uploadProgress || !downloadProgress) {
        std::cerr << "sftp progress callback missing\n";
        return 15;
    }
    manager.sftpRemove("live", movedFile, sftpError);
    manager.sftpRemove("live", remoteDir + "/upload.txt", sftpError);
    manager.sftpRemove("live", remoteDir, sftpError);
    std::filesystem::remove(localFile);
    std::filesystem::remove(localCopy);

    std::mutex shellMutex;
    std::string shellOutput;
    std::string shellError;
    if (!manager.startShell(
            "live", 80, 24,
            [&](const std::string& chunk, bool) {
                std::lock_guard<std::mutex> lock(shellMutex);
                shellOutput += chunk;
            },
            shellError)) {
        std::cerr << "shell start failed: " << shellError << "\n";
        return 12;
    }
    manager.writeShell("cd /tmp\n", shellError);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    std::cout << "shell active after cd: " << (manager.shellActive() ? "yes" : "no")
              << "\n";
    manager.writeShell("echo SHELL_OK; pwd\n", shellError);
    bool shellOk = false;
    for (int i = 0; i < 30; ++i) {
        {
            std::lock_guard<std::mutex> lock(shellMutex);
            if (shellOutput.find("SHELL_OK") != std::string::npos &&
                shellOutput.find("/tmp") != std::string::npos) {
                shellOk = true;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!shellOk) {
        std::cerr << "shell output missing; got: " << shellOutput << "\n";
        manager.stopShell();
        return 13;
    }
    manager.stopShell();

    manager.shutdown();
    std::cout << "live ssh test passed\n";
    return 0;
}
