#include <windows.h>
#include <winsock2.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#include "agent/checkpoints.hpp"
#include "agent/remote_workspace.hpp"
#include "agent/ssh.hpp"
#include "core/utf8.hpp"

namespace {

std::string env(const char* name) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

std::wstring tempDirectory(const wchar_t* name) {
    wchar_t buffer[MAX_PATH];
    ::GetTempPathW(MAX_PATH, buffer);
    const std::wstring path =
        std::wstring(buffer) + name + std::to_wstring(::GetCurrentProcessId());
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path, ec);
    return path;
}

bool waitForBanner(int port) {
    SOCKET client = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client == INVALID_SOCKET) return false;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = ::htons(static_cast<unsigned short>(port));
    address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    bool ok = false;
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (::connect(client, reinterpret_cast<sockaddr*>(&address),
                      sizeof(address)) == 0) {
            char buffer[64]{};
            const int count = ::recv(client, buffer, sizeof(buffer) - 1, 0);
            if (count > 0 && std::string(buffer, static_cast<size_t>(count))
                                 .find("SSH-") == 0) {
                ok = true;
            }
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ::closesocket(client);
    return ok;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    const std::string host = env("BENBEN_SSH_HOST");
    const std::string user = env("BENBEN_SSH_USER");
    const std::string key = env("BENBEN_SSH_PRIVATE_KEY");
    const std::string portText = env("BENBEN_SSH_PORT");
    if (host.empty() || user.empty() || key.empty()) {
        std::cerr << "set BENBEN_SSH_HOST / BENBEN_SSH_USER / BENBEN_SSH_PRIVATE_KEY\n";
        return 1;
    }

    agent::SshHostConfig config;
    config.host.id = "live-remote-dev";
    config.host.name = "Live remote dev";
    config.host.host = host;
    config.host.port = portText.empty() ? 22 : std::stoi(portText);
    config.host.user = user;
    config.host.auth = "privatekey";
    config.host.authOrder = {"publickey"};
    config.host.privateKeyPath = key;
    config.host.strictHostKey = true;

    agent::SshHostConfig autoKeyConfig = config;
    autoKeyConfig.host.id = "live-auto-key";
    autoKeyConfig.host.privateKeyPath.clear();
    autoKeyConfig.host.authOrder = {"publickey"};
    agent::SshManager autoKeyManager;
    autoKeyManager.configure({autoKeyConfig});
    const agent::SshTestResult autoKeyTest =
        autoKeyManager.test(autoKeyConfig.host.id);
    std::cout << "auto key connected=" << autoKeyTest.connected
              << " authenticated=" << autoKeyTest.authenticated << "\n";
    if (!autoKeyTest.connected || !autoKeyTest.authenticated) {
        std::cerr << "auto key error: " << autoKeyTest.error << "\n";
        return 23;
    }
    autoKeyManager.shutdown();

    agent::SshManager manager;
    manager.configure({config});
    const agent::SshTestResult test = manager.test(config.host.id);
    std::cout << "test connected=" << test.connected
              << " authenticated=" << test.authenticated
              << " hostKnown=" << test.hostKnown << "\n";
    if (!test.connected || !test.authenticated) {
        std::cerr << "test error: " << test.error << "\n";
        return 2;
    }

    std::string homePath;
    std::string homeError;
    if (!manager.sftpRealpath(config.host.id, ".", homePath, homeError,
                              agent::SshAccessOrigin::Manual) ||
        homePath.empty() || homePath.front() != '/') {
        std::cerr << "home directory resolution failed: " << homeError << "\n";
        return 49;
    }
    std::cout << "home: " << homePath << "\n";

    const std::string root =
        "/tmp/benben-agent-live-" +
        std::to_string(::GetCurrentProcessId());
    std::atomic<bool> cancelled{false};
    std::string output;
    std::string error;
    int exitCode = -1;
    const std::string prepare = "rm -rf -- " + root + " && mkdir -p -- " + root;
    if (!manager.exec(config.host.id, prepare, 30, cancelled, {}, output, exitCode,
                      error)) {
        std::cerr << "prepare error: " << error << "\n";
        return 3;
    }

    agent::RemoteWorkspace remote(manager, config.host.id, root);
    manager.exec(config.host.id, "ln -s /tmp -- " + root + "/escape", 30,
                 cancelled, {}, output, exitCode, error);
    std::string escapeError;
    const std::string escaped =
        remote.readFile("escape/passwd", 1, 5, escapeError, &cancelled);
    if (!escaped.empty() || escapeError.empty()) {
        std::cerr << "symlink escape was not rejected\n";
        return 31;
    }
    if (remote.writeFile("hello.txt", "hello\nworld\n", error, &cancelled).empty()) {
        std::cerr << "write error: " << error << "\n";
        return 4;
    }
    const std::string read = remote.readFile("hello.txt", 1, 20, error, &cancelled);
    if (read.find("1 | hello") == std::string::npos) {
        std::cerr << "read mismatch:\n" << read << "\n";
        return 5;
    }
    const std::string ranged = remote.readFile("hello.txt", 2, 1, error, &cancelled);
    if (ranged.find("2 | world") == std::string::npos ||
        ranged.find("1 | hello") != std::string::npos) {
        std::cerr << "range read mismatch:\n" << ranged << "\n";
        return 47;
    }
    if (remote.editFile("hello.txt", "world", "remote", false, error, &cancelled)
            .empty()) {
        std::cerr << "edit error: " << error << "\n";
        return 6;
    }
    if (remote.search("remote", ".", "", 20, false, error, &cancelled)
            .find("hello.txt") == std::string::npos) {
        std::cerr << "search mismatch: " << error << "\n";
        return 7;
    }
    const std::string contextSearch =
        remote.search("remote", ".", "", 20, false, error, &cancelled, 1);
    if (contextSearch.find("hello.txt") == std::string::npos ||
        contextSearch.find("hello") == std::string::npos ||
        contextSearch.find("remote") == std::string::npos) {
        std::cerr << "context search mismatch:\n" << contextSearch << "\n";
        return 48;
    }
    if (remote.glob("*.txt", ".", error, &cancelled).find("hello.txt") ==
        std::string::npos) {
        std::cerr << "glob mismatch: " << error << "\n";
        return 8;
    }
    if (remote.listDir(".", error, &cancelled).find("hello.txt") ==
        std::string::npos) {
        std::cerr << "list mismatch: " << error << "\n";
        return 9;
    }
    if (remote.fileInfo("hello.txt", error).find("hello.txt") ==
        std::string::npos) {
        std::cerr << "file info mismatch: " << error << "\n";
        return 18;
    }
    if (remote.copy("hello.txt", "copy.txt", false, false, error, &cancelled)
            .empty() ||
        remote.move("copy.txt", "moved.txt", false, error, &cancelled).empty()) {
        std::cerr << "copy/move error: " << error << "\n";
        return 19;
    }
    if (remote.remove("moved.txt", false, error, &cancelled).empty()) {
        std::cerr << "remove error: " << error << "\n";
        return 22;
    }

    const std::string gitInit =
        "cd -- " + root +
        " && git init -q && git config user.email live@example.invalid"
        " && git config user.name live && git add hello.txt"
        " && git commit -qm initial";
    if (!manager.exec(config.host.id, gitInit, 60, cancelled, {}, output, exitCode,
                      error) ||
        exitCode != 0) {
        std::cerr << "git init error: " << error << " exit=" << exitCode << "\n";
        return 10;
    }
    if (remote.gitStatus("", error, &cancelled).find("##") == std::string::npos) {
        std::cerr << "git status mismatch: " << error << "\n";
        return 11;
    }
    (void)remote.writeFile("hello.txt", "hello\nchanged\n", error, &cancelled);
    if (remote.gitDiff("", false, false, error, &cancelled).find("+changed") ==
        std::string::npos) {
        std::cerr << "git diff mismatch: " << error << "\n";
        return 12;
    }
    if (remote.gitLog(5, "", error, &cancelled).find("initial") ==
        std::string::npos) {
        std::cerr << "git log mismatch: " << error << "\n";
        return 13;
    }

    const std::string job = remote.startBackground(
        "echo background-start; sleep 1; echo background-ok", "", error,
        &cancelled);
    if (job.empty()) {
        std::cerr << "background error: " << error << "\n";
        return 14;
    }
    const std::string begin = "remote job started: ";
    const size_t idStart = job.find(begin);
    const size_t idEnd = job.find('\n', idStart);
    if (idStart == std::string::npos || idEnd == std::string::npos) {
        std::cerr << "background id missing: " << job << "\n";
        return 15;
    }
    const std::string jobId =
        job.substr(idStart + begin.size(), idEnd - idStart - begin.size());
    const std::string jobOutput =
        remote.jobOutput(jobId, 5, 0, 0, error, &cancelled);
    if (jobOutput.find("background-ok") == std::string::npos) {
        std::cerr << "background output mismatch: " << jobOutput << "\n";
        return 16;
    }
    if (remote.listJobs(error).find(jobId) == std::string::npos) {
        std::cerr << "job list mismatch: " << error << "\n";
        return 17;
    }
    remote.killJob(jobId, error);

    const std::wstring uploadDir = tempDirectory(L"benben-live-upload-");
    const std::wstring downloadDir = tempDirectory(L"benben-live-download-");
    std::filesystem::create_directories(std::filesystem::path(uploadDir) / L"sub");
    {
        std::ofstream file(std::filesystem::path(uploadDir) / L"a.txt");
        file << "recursive-a\n";
        std::ofstream nested(std::filesystem::path(uploadDir) / L"sub" / L"b.txt");
        nested << "recursive-b\n";
    }
    if (!manager.sftpUploadRecursive(
            config.host.id, core::toUtf8(uploadDir), root + "/tree", error,
            {}, agent::SshAccessOrigin::Manual, &cancelled)) {
        std::cerr << "recursive upload error: " << error << "\n";
        return 24;
    }
    if (remote.readFile("tree/sub/b.txt", 1, 10, error, &cancelled)
            .find("recursive-b") == std::string::npos) {
        std::cerr << "recursive upload content mismatch\n";
        return 25;
    }
    const std::string recursiveGlob =
        remote.glob("**/*.txt", ".", error, &cancelled);
    if (recursiveGlob.find("tree/sub/b.txt") == std::string::npos ||
        recursiveGlob.find("hello.txt") == std::string::npos) {
        std::cerr << "recursive glob mismatch: " << recursiveGlob << "\n";
        return 41;
    }
    const std::string prefixedGlob =
        remote.glob("tree/**/*.txt", ".", error, &cancelled);
    if (prefixedGlob.find("tree/sub/b.txt") == std::string::npos ||
        prefixedGlob.find("hello.txt") != std::string::npos) {
        std::cerr << "prefixed glob mismatch: " << prefixedGlob << "\n";
        return 42;
    }
    if (!manager.sftpDownloadRecursive(
            config.host.id, root + "/tree", core::toUtf8(downloadDir), error,
            {}, agent::SshAccessOrigin::Manual, &cancelled)) {
        std::cerr << "recursive download error: " << error << "\n";
        return 26;
    }
    if (!std::filesystem::exists(std::filesystem::path(downloadDir) / L"sub" /
                                 L"b.txt")) {
        std::cerr << "recursive download missing file\n";
        return 27;
    }
    if (!manager.sftpUploadRecursive(
            config.host.id, core::toUtf8(uploadDir), root + "/tree", error,
            {}, agent::SshAccessOrigin::Manual, &cancelled, true)) {
        std::cerr << "sync upload error: " << error << "\n";
        return 28;
    }
    const std::string forwardId = manager.startPortForward(
        config.host.id, "127.0.0.1", 22, 0, error);
    if (forwardId.empty()) {
        std::cerr << "port forward error: " << error << "\n";
        return 29;
    }
    int localPort = 0;
    for (const auto& item : manager.portForwards()) {
        if (item.id == forwardId) {
            localPort = item.localPort;
            break;
        }
    }
    if (localPort <= 0 || !waitForBanner(localPort)) {
        std::cerr << "port forward preview failed\n";
        return 30;
    }
    manager.stopPortForward(forwardId, error);

    std::string summary;
    const std::wstring checkpointRoot =
        tempDirectory(L"benben-live-checkpoint-");
    agent::EditCheckpointStore checkpoints(
        "live-checkpoint",
        agent::EditCheckpointStore::remoteWorkspaceKey(config.host.id, root),
        &manager, agent::SshAccessOrigin::Model, checkpointRoot);
    const std::string before = remote.readRaw("hello.txt", error, &cancelled);
    if (before.empty()) {
        std::cerr << "checkpoint read error: " << error << "\n";
        return 32;
    }
    checkpoints.begin("write_file");
    if (!checkpoints.snapshotRemote(remote, "hello.txt", false, error)) {
        std::cerr << "checkpoint snapshot error: " << error << "\n";
        return 33;
    }
    if (remote.writeFile("hello.txt", "checkpoint changed\n", error, &cancelled)
            .empty()) {
        std::cerr << "checkpoint write error: " << error << "\n";
        return 34;
    }
    if (!checkpoints.undoLatestRemote(remote, summary, error)) {
        std::cerr << "checkpoint undo error: " << error << "\n";
        return 35;
    }
    if (remote.readRaw("hello.txt", error, &cancelled) != before) {
        std::cerr << "remote checkpoint restore mismatch\n";
        return 36;
    }
    checkpoints.begin("write_file");
    if (!checkpoints.snapshotRemote(remote, "created-checkpoint.txt", true, error)) {
        std::cerr << "checkpoint absence snapshot error: " << error << "\n";
        return 37;
    }
    if (remote.writeFile("created-checkpoint.txt", "temporary\n", error,
                         &cancelled)
            .empty()) {
        std::cerr << "checkpoint create error: " << error << "\n";
        return 38;
    }
    if (!checkpoints.undoLatestRemote(remote, summary, error)) {
        std::cerr << "checkpoint create undo error: " << error << "\n";
        return 39;
    }
    std::string createdError;
    if (!remote.readRaw("created-checkpoint.txt", createdError, &cancelled).empty()) {
        std::cerr << "remote checkpoint did not remove created file\n";
        return 40;
    }
    checkpoints.begin("delete_path");
    if (!checkpoints.snapshotRemote(remote, "tree", false, error)) {
        std::cerr << "remote directory checkpoint error: " << error << "\n";
        return 43;
    }
    if (remote.remove("tree", true, error, &cancelled).empty()) {
        std::cerr << "remote directory delete error: " << error << "\n";
        return 44;
    }
    if (!checkpoints.undoLatestRemote(remote, summary, error)) {
        std::cerr << "remote directory undo error: " << error << "\n";
        return 45;
    }
    if (remote.readFile("tree/sub/b.txt", 1, 10, error, &cancelled)
            .find("recursive-b") == std::string::npos) {
        std::cerr << "remote directory restore mismatch\n";
        return 46;
    }

    std::error_code cleanup;
    std::filesystem::remove_all(checkpointRoot, cleanup);
    std::filesystem::remove_all(uploadDir, cleanup);
    std::filesystem::remove_all(downloadDir, cleanup);

    manager.exec(config.host.id, "rm -rf -- " + root, 30, cancelled, {}, output,
                 exitCode, error, agent::SshAccessOrigin::Model);

    const std::string jumpTarget = env("BENBEN_SSH_JUMP_TARGET");
    if (!jumpTarget.empty()) {
        agent::SshHostConfig jump = config;
        jump.host.id = "live-jump";
        jump.host.name = "Live jump";
        agent::SshHostConfig target = config;
        target.host.id = "live-jump-target";
        target.host.name = "Live jump target";
        target.host.host = jumpTarget;
        target.host.port = 22;
        target.host.strictHostKey = false;
        target.host.jumpHostIds = {"live-jump"};

        agent::SshManager jumpManager;
        jumpManager.configure({jump, target});
        const agent::SshTestResult jumpTest = jumpManager.test(target.host.id);
        std::cout << "jump test connected=" << jumpTest.connected
                  << " authenticated=" << jumpTest.authenticated << "\n";
        if (!jumpTest.connected || !jumpTest.authenticated) {
            std::cerr << "jump test error: " << jumpTest.error << "\n";
            return 20;
        }
        output.clear();
        error.clear();
        exitCode = -1;
        if (!jumpManager.exec(target.host.id, "echo JUMP_EXEC_OK", 30, cancelled,
                              {}, output, exitCode, error) ||
            output.find("JUMP_EXEC_OK") == std::string::npos) {
            std::cerr << "jump exec error: " << error << "\n";
            return 21;
        }
        std::cout << "jump exec passed\n";
        jumpManager.shutdown();
    }

    manager.shutdown();
    std::cout << "live remote dev test passed\n";
    return 0;
}
