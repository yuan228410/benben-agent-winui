#include "agent/remote_workspace.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "agent/repo_map.hpp"
#include "core/strings.hpp"
#include "core/text_edit.hpp"

namespace agent {
namespace {

constexpr size_t kMaxReadBytes = 2u * 1024u * 1024u;
constexpr int kMaxFileLines = 2000;
constexpr int kDefaultFileLines = 600;

struct RemoteJobRecord {
    std::string id;
    std::string hostId;
    std::string command;
    std::string workdir;
    std::string logPath;
    int pid = -1;
    int64_t createdAt = 0;
    bool running = true;
    int64_t endedAt = 0;
};

std::mutex& jobMutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, RemoteJobRecord>& jobs() {
    static std::unordered_map<std::string, RemoteJobRecord> records;
    return records;
}

std::mutex monitorMutex;
std::condition_variable monitorCv;
std::thread monitorThread;
bool monitorStop = false;
SshManager* monitorSsh = nullptr;

void monitorLoop() {
    while (true) {
        SshManager* ssh = nullptr;
        {
            std::unique_lock<std::mutex> lock(monitorMutex);
            monitorCv.wait_for(lock, std::chrono::seconds(1),
                               [] { return monitorStop; });
            if (monitorStop) return;
            ssh = monitorSsh;
        }
        if (ssh == nullptr) continue;
        struct PendingJob {
            std::string id;
            std::string hostId;
            int pid = -1;
        };
        std::vector<PendingJob> pending;
        {
            std::lock_guard<std::mutex> lock(jobMutex());
            for (const auto& [id, record] : jobs()) {
                if (record.running) {
                    pending.push_back({id, record.hostId, record.pid});
                }
            }
        }
        for (const auto& job : pending) {
            std::atomic<bool> token{false};
            std::string output;
            std::string error;
            int exitCode = -1;
            ssh->exec(job.hostId,
                      "kill -0 " + std::to_string(job.pid) +
                          " >/dev/null 2>&1",
                      10, token, {}, output, exitCode, error,
                      SshAccessOrigin::Manual);
            if (exitCode != 0) {
                std::lock_guard<std::mutex> lock(jobMutex());
                auto found = jobs().find(job.id);
                if (found != jobs().end()) {
                    found->second.running = false;
                    found->second.endedAt =
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(jobMutex());
            const auto now =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                    .count();
            for (auto it = jobs().begin(); it != jobs().end();) {
                if (!it->second.running && it->second.endedAt > 0 &&
                    now - it->second.endedAt > 30000) {
                    it = jobs().erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
}

std::string lastLines(const std::string& text, int count) {
    if (count <= 0) return text;
    std::vector<size_t> starts;
    size_t position = 0;
    while (position < text.size()) {
        starts.push_back(position);
        const size_t next = text.find('\n', position);
        if (next == std::string::npos) break;
        position = next + 1;
    }
    if (static_cast<int>(starts.size()) <= count) return text;
    return text.substr(starts[starts.size() - static_cast<size_t>(count)]);
}

std::string normalizeRoot(std::string root) {
    if (root.empty()) return "/";
    if (root.front() != '/') root.insert(root.begin(), '/');
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    return root;
}

std::string parentPath(const std::string& path) {
    if (path.empty() || path == "/") return "/";
    const size_t slash = path.find_last_of('/');
    if (slash == std::string::npos || slash == 0) return "/";
    return path.substr(0, slash);
}

std::string baseName(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::vector<std::string> splitPath(const std::string& path) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t slash = path.find('/', start);
        const std::string part =
            path.substr(start, slash == std::string::npos ? std::string::npos
                                                          : slash - start);
        if (!part.empty()) parts.push_back(part);
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return parts;
}

bool isBinary(const std::string& value) {
    return value.find('\0') != std::string::npos;
}

std::string lineNumbered(const std::string& content, int offset, int limit,
                         int& totalLines) {
    totalLines = 0;
    if (content.empty()) return "(empty file)\n";
    size_t position = 0;
    std::ostringstream output;
    const int start = std::max(1, offset);
    const int count = limit <= 0 ? kDefaultFileLines
                                 : std::min(limit, kMaxFileLines);
    const int end = start + count - 1;
    int line = 0;
    while (position <= content.size()) {
        const size_t next = content.find('\n', position);
        const size_t lineEnd = next == std::string::npos ? content.size() : next;
        size_t contentEnd = lineEnd;
        if (contentEnd > position && content[contentEnd - 1] == '\r') --contentEnd;
        ++line;
        ++totalLines;
        if (line >= start && line <= end) {
            output << line << " | ";
            output.write(content.data() + position,
                         static_cast<std::streamsize>(contentEnd - position));
            output << "\n";
        }
        if (next == std::string::npos) break;
        position = next + 1;
    }
    if (line < start) return {};
    if (end < totalLines) {
        output << "... (" << (totalLines - end)
               << " more lines, use offset/limit)\n";
    }
    return output.str();
}

}  // namespace

void setRemoteJobSshManager(SshManager* ssh) {
    {
        std::lock_guard<std::mutex> lock(monitorMutex);
        if (monitorSsh == ssh && (ssh == nullptr || monitorThread.joinable())) {
            return;
        }
        monitorSsh = nullptr;
        monitorStop = true;
        monitorCv.notify_all();
    }
    if (monitorThread.joinable()) monitorThread.join();
    {
        std::lock_guard<std::mutex> lock(monitorMutex);
        monitorSsh = ssh;
        monitorStop = false;
        if (ssh != nullptr) {
            monitorThread = std::thread(monitorLoop);
        }
    }
}

std::string posixQuote(const std::string& value) {
    std::string quoted = "'";
    for (const char c : value) {
        if (c == '\'') {
            quoted += "'\\''";
        } else {
            quoted += c;
        }
    }
    quoted += '\'';
    return quoted;
}

std::vector<RemoteJobSnapshot> remoteJobSnapshots() {
    std::lock_guard<std::mutex> lock(jobMutex());
    std::vector<RemoteJobSnapshot> result;
    result.reserve(jobs().size());
    for (const auto& [id, record] : jobs()) {
        (void)id;
        RemoteJobSnapshot snapshot;
        snapshot.id = record.id;
        snapshot.hostId = record.hostId;
        snapshot.command = record.command;
        snapshot.logPath = record.logPath;
        snapshot.pid = record.pid;
        snapshot.createdAt = record.createdAt;
        snapshot.running = record.running;
        result.push_back(std::move(snapshot));
    }
    std::sort(result.begin(), result.end(),
              [](const RemoteJobSnapshot& left, const RemoteJobSnapshot& right) {
                  return left.createdAt > right.createdAt;
              });
    return result;
}

bool killRemoteJob(const std::string& jobId, SshManager& ssh, std::string& error) {
    RemoteJobRecord record;
    {
        std::lock_guard<std::mutex> lock(jobMutex());
        const auto found = jobs().find(jobId);
        if (found == jobs().end()) {
            error = "remote job not found";
            return false;
        }
        record = found->second;
    }
    const std::string command =
        "kill -TERM -- -" + std::to_string(record.pid) +
        " 2>/dev/null || kill -TERM -- " + std::to_string(record.pid);
    std::atomic<bool> token{false};
    std::string output;
    std::string commandError;
    int exitCode = -1;
    const bool ok = ssh.exec(record.hostId, command, 30, token, {}, output,
                             exitCode, commandError, SshAccessOrigin::Manual);
    {
        std::lock_guard<std::mutex> lock(jobMutex());
        jobs().erase(jobId);
    }
    if (!ok) {
        error = commandError;
        return false;
    }
    return true;
}

RemoteWorkspace::RemoteWorkspace(SshManager& ssh, std::string hostId,
                                 std::string root)
    : ssh_(ssh), hostId_(std::move(hostId)), root_(normalizeRoot(std::move(root))) {}

bool RemoteWorkspace::resolve(const std::string& relative, std::string& out,
                              std::string& error) const {
    std::string combined;
    if (relative.empty() || relative == ".") {
        combined = root_;
    } else if (relative.front() == '/') {
        combined = relative;
    } else {
        combined = root_ + "/" + relative;
    }
    std::vector<std::string> parts;
    for (const auto& part : splitPath(combined)) {
        if (part == ".") continue;
        if (part == "..") {
            if (parts.empty()) {
                error = "path escapes the remote workspace";
                return false;
            }
            parts.pop_back();
            continue;
        }
        parts.push_back(part);
    }
    std::string normalized = "/";
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) normalized += "/";
        normalized += parts[i];
    }
    if (root_ != "/" &&
        normalized != root_ &&
        normalized.rfind(root_ + "/", 0) != 0) {
        error = "path escapes the remote workspace";
        return false;
    }
    out = std::move(normalized);
    return true;
}

bool RemoteWorkspace::canonicalRoot(std::string& out, std::string& error) const {
    {
        std::lock_guard<std::mutex> lock(canonicalMutex_);
        if (canonicalRootReady_) {
            out = canonicalRoot_;
            return true;
        }
    }
    std::string resolved;
    std::string realError;
    if (!ssh_.sftpRealpath(hostId_, root_, resolved, realError,
                           SshAccessOrigin::Model)) {
        if (realError.find("No such file") == std::string::npos &&
            realError.find("not found") == std::string::npos &&
            realError.find("cannot open") == std::string::npos) {
            error = realError;
            return false;
        }
        resolved = root_;
    }
    resolved = normalizeRoot(resolved);
    {
        std::lock_guard<std::mutex> lock(canonicalMutex_);
        canonicalRoot_ = resolved;
        canonicalRootReady_ = true;
    }
    out = std::move(resolved);
    return true;
}

bool RemoteWorkspace::resolveChecked(const std::string& relative,
                                     std::string& out, std::string& error) const {
    std::string lexical;
    if (!resolve(relative, lexical, error)) return false;
    std::string canonical;
    if (!canonicalRoot(canonical, error)) return false;

    std::string resolved;
    std::string realError;
    if (ssh_.sftpRealpath(hostId_, lexical, resolved, realError,
                          SshAccessOrigin::Model)) {
        resolved = normalizeRoot(resolved);
        if (canonical == "/" || resolved == canonical ||
            resolved.rfind(canonical + "/", 0) == 0) {
            out = std::move(resolved);
            return true;
        }
        error = "path escapes the remote workspace through a symlink";
        return false;
    }

    // New files and directories do not exist yet; validate the parent.
    const std::string parent = parentPath(lexical);
    if (ssh_.sftpRealpath(hostId_, parent, resolved, realError,
                          SshAccessOrigin::Model)) {
        resolved = normalizeRoot(resolved);
        if (canonical == "/" || resolved == canonical ||
            resolved.rfind(canonical + "/", 0) == 0) {
            out = resolved == "/" ? "/" + baseName(lexical)
                                  : resolved + "/" + baseName(lexical);
            return true;
        }
        error = "path escapes the remote workspace through a symlink";
        return false;
    }
    if (lexical == canonical ||
        (canonical == "/" || lexical.rfind(canonical + "/", 0) == 0)) {
        out = lexical;
        return true;
    }
    error = realError.empty() ? "cannot resolve remote path" : realError;
    return false;
}

std::string RemoteWorkspace::run(const std::string& command, int timeout,
                                 std::string& error,
                                 const std::atomic<bool>* cancelled) const {
    std::string output;
    int exitCode = -1;
    std::atomic<bool> local{false};
    std::atomic<bool>& token =
        cancelled != nullptr ? const_cast<std::atomic<bool>&>(*cancelled) : local;
    const std::string wrapped =
        "cd " + posixQuote(root_) + " && " + command;
    if (!ssh_.exec(hostId_, wrapped, timeout, token, {}, output, exitCode, error,
                   SshAccessOrigin::Model)) {
        return {};
    }
    if (exitCode != 0 && output.empty()) {
        error = "remote command failed with exit code " + std::to_string(exitCode);
        return {};
    }
    return output;
}

std::string RemoteWorkspace::listDir(const std::string& path, std::string& error,
                                     const std::atomic<bool>* cancelled) const {
    (void)cancelled;
    std::string resolved;
    if (!resolveChecked(path, resolved, error)) return {};
    std::string output;
    if (!ssh_.sftpList(hostId_, resolved, output, error, SshAccessOrigin::Model)) {
        return {};
    }
    return output.empty() ? "(empty directory)\n" : output;
}

bool RemoteWorkspace::readContent(const std::string& resolved,
                                  std::string& content, std::string& error,
                                  const std::atomic<bool>* cancelled) const {
    {
        std::lock_guard<std::mutex> lock(contentMutex_);
        const auto found = contentCache_.find(resolved);
        if (found != contentCache_.end()) {
            content = found->second;
            return true;
        }
    }
    if (!ssh_.sftpRead(hostId_, resolved, 0, static_cast<int>(kMaxReadBytes), content,
                       error, SshAccessOrigin::Model)) {
        return false;
    }
    if (content.size() < kMaxReadBytes) {
        std::lock_guard<std::mutex> lock(contentMutex_);
        contentCache_[resolved] = content;
    }
    (void)cancelled;
    return true;
}

void RemoteWorkspace::clearContentCache() const {
    std::lock_guard<std::mutex> lock(contentMutex_);
    contentCache_.clear();
}

std::string RemoteWorkspace::readRaw(const std::string& path, std::string& error,
                                     const std::atomic<bool>* cancelled) const {
    std::string resolved;
    if (!resolveChecked(path, resolved, error)) return {};
    std::string content;
    if (!readContent(resolved, content, error, cancelled)) return {};
    return content;
}

std::string RemoteWorkspace::readFile(const std::string& path, int offset, int limit,
                                      std::string& error,
                                      const std::atomic<bool>* cancelled) const {
    std::string resolved;
    if (!resolveChecked(path, resolved, error)) return {};
    const int start = std::max(1, offset);
    const int count = std::max(1, std::min(limit, kMaxFileLines));
    if (start > 1 || count < kMaxFileLines) {
        const int end = start + count - 1;
        const std::string command =
            "if [ ! -s " + posixQuote(resolved) + " ]; then echo '(empty file)'; "
            "elif grep -Iq . " + posixQuote(resolved) + "; then "
            "awk -v s=" + std::to_string(start) + " -v e=" + std::to_string(end) +
            " 'NR>=s && NR<=e { line=$0; sub(/\\r$/, \"\", line); "
            "printf \"%d | %s\\n\", NR, line } "
            "END { if (NR>e) printf \"... (%d more lines, use offset/limit)\\n\", NR-e; "
            "else if (NR<s) print \"... (offset is past the end of the file)\" }' " +
            posixQuote(resolved) + "; "
            "else echo 'binary file is not supported'; exit 3; fi";
        std::string output = run(command, 120, error, cancelled);
        if (!error.empty()) return {};
        if (output.find("binary file is not supported") != std::string::npos) {
            error = "binary file is not supported";
            return {};
        }
        return output.empty() ? "(empty file)\n" : output;
    }
    std::string content;
    if (!readContent(resolved, content, error, cancelled)) {
        return {};
    }
    if (isBinary(content)) {
        error = "binary file is not supported";
        return {};
    }
    int total = 0;
    std::string output = lineNumbered(content, offset, limit, total);
    if (content.size() >= kMaxReadBytes) {
        output += "... [remote read truncated at 2MB, use ssh_exec with sed/head for more]\n";
    }
    if (output.empty() && total > 0) {
        error = "offset is past the end of the file";
    }
    return output;
}

std::string RemoteWorkspace::outlineFile(const std::string& path, int maxEntries,
                                        std::string& error,
                                        const std::atomic<bool>* cancelled) const {
    error.clear();
    const std::string content = readRaw(path, error, cancelled);
    if (!error.empty()) return {};
    return buildOutlineFromText(content, maxEntries);
}

std::string RemoteWorkspace::writeFile(const std::string& path,
                                       const std::string& content,
                                       std::string& error,
                                       const std::atomic<bool>* cancelled) const {
    (void)cancelled;
    std::string resolved;
    if (!resolveChecked(path, resolved, error)) return {};
    static std::atomic<uint64_t> counter{0};
    const std::string temp =
        resolved + ".benben-tmp-" + std::to_string(counter.fetch_add(1));
    if (!ssh_.sftpWrite(hostId_, temp, content, error, SshAccessOrigin::Model)) {
        return {};
    }
    if (!ssh_.sftpRename(hostId_, temp, resolved, error, SshAccessOrigin::Model)) {
        std::string ignored;
        ssh_.sftpRemove(hostId_, temp, ignored, SshAccessOrigin::Model);
        return {};
    }
    clearContentCache();
    return "written " + std::to_string(content.size()) + " bytes to " + resolved;
}

std::string RemoteWorkspace::editFile(const std::string& path,
                                      const std::string& oldText,
                                      const std::string& newText,
                                      bool replaceAll, std::string& error,
                                      const std::atomic<bool>* cancelled) const {
    if (oldText.empty()) {
        error = "old_string is required";
        return {};
    }
    std::string resolved;
    if (!resolveChecked(path, resolved, error)) return {};
    std::string current;
    if (!ssh_.sftpRead(hostId_, resolved, 0, static_cast<int>(kMaxReadBytes), current,
                       error, SshAccessOrigin::Model)) {
        return {};
    }
    size_t replaced = 0;
    if (!core::replaceTextWithLineEndings(current, oldText, newText, replaceAll,
                                          replaced, error)) {
        if (error == "old_string was not found") {
            error += "\n" + core::editFailureContext(current, oldText);
        }
        return {};
    }
    std::string writeError;
    if (writeFile(resolved, current, writeError, cancelled).empty()) {
        error = writeError;
        return {};
    }
    return "edited " + resolved + " (" + std::to_string(replaced) + " replacement" +
           (replaced == 1 ? ")" : "s)");
}

std::string RemoteWorkspace::fileInfo(const std::string& path,
                                      std::string& error) const {
    std::string resolved;
    if (!resolveChecked(path, resolved, error)) return {};
    std::string output;
    if (!ssh_.sftpStat(hostId_, resolved, output, error, SshAccessOrigin::Model)) {
        return {};
    }
    return output;
}

std::string RemoteWorkspace::startBackground(
    const std::string& command, const std::string& workdir, std::string& error,
    const std::atomic<bool>* cancelled) const {
    if (command.empty()) {
        error = "command is required";
        return {};
    }
    std::string directory = root_;
    if (workdir == "/tmp") {
        directory = "/tmp";
    } else if (!workdir.empty() && !resolveChecked(workdir, directory, error)) {
        return {};
    }
    static std::atomic<uint64_t> counter{0};
    const int64_t stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    const std::string id =
        "r" + std::to_string(stamp) + "-" + std::to_string(counter.fetch_add(1));
    const std::string logDir = "/tmp/benben-agent";
    const std::string logPath = logDir + "/" + id + ".log";
    const std::string commandLine =
        "mkdir -p " + posixQuote(logDir) + " && cd " + posixQuote(directory) +
        " && nohup bash -lc " + posixQuote(command) + " > " + posixQuote(logPath) +
        " 2>&1 < /dev/null & echo $!";
    std::string output = run(commandLine, 30, error, cancelled);
    if (!error.empty()) return {};
    const size_t first = output.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        error = "cannot determine remote job pid";
        return {};
    }
    const size_t last = output.find_last_not_of(" \t\r\n");
    const int pid = std::atoi(output.substr(first, last - first + 1).c_str());
    if (pid <= 0) {
        error = "invalid remote job pid";
        return {};
    }
    RemoteJobRecord record;
    record.id = id;
    record.hostId = hostId_;
    record.command = command;
    record.workdir = directory;
    record.logPath = logPath;
    record.pid = pid;
    record.createdAt = stamp;
    {
        std::lock_guard<std::mutex> lock(jobMutex());
        jobs()[id] = std::move(record);
    }
    return "remote job started: " + id + "\npid: " + std::to_string(pid) +
           "\nlog: " + logPath +
           "\nUse job_output with this id, or ssh_exec to inspect it.";
}

std::string RemoteWorkspace::listJobs(std::string& error) const {
    error.clear();
    std::string output;
    std::lock_guard<std::mutex> lock(jobMutex());
    for (const auto& [id, record] : jobs()) {
        if (record.hostId != hostId_) continue;
        std::string commandError;
        std::string ignored;
        int exitCode = -1;
        std::atomic<bool> token{false};
        ssh_.exec(hostId_, "kill -0 " + std::to_string(record.pid) +
                               " >/dev/null 2>&1",
                  10, token, {}, ignored, exitCode, commandError,
                  SshAccessOrigin::Model);
        const bool running = exitCode == 0;
        output += id + " [" + (running ? "running" : "stopped") + "] " +
                  core::trimAscii(record.command) + "\n";
    }
    if (output.empty()) return "no remote background jobs";
    return output;
}

std::string RemoteWorkspace::jobOutput(const std::string& jobId, int waitSeconds,
                                       int offset, int tailLines, std::string& error,
                                       const std::atomic<bool>* cancelled) const {
    RemoteJobRecord record;
    {
        std::lock_guard<std::mutex> lock(jobMutex());
        const auto found = jobs().find(jobId);
        if (found == jobs().end() || found->second.hostId != hostId_) {
            error = "remote job not found";
            return {};
        }
        record = found->second;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(std::max(0, std::min(waitSeconds, 300)));
    bool running = true;
    for (;;) {
        if (cancelled != nullptr && cancelled->load()) {
            error = "cancelled";
            return {};
        }
        std::string ignored;
        std::string commandError;
        int exitCode = -1;
        std::atomic<bool> token{false};
        ssh_.exec(hostId_, "kill -0 " + std::to_string(record.pid) +
                               " >/dev/null 2>&1",
                  10, token, {}, ignored, exitCode, commandError,
                  SshAccessOrigin::Model);
        running = exitCode == 0;
        if (!running || std::chrono::steady_clock::now() >= deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    {
        std::lock_guard<std::mutex> lock(jobMutex());
        auto found = jobs().find(jobId);
        if (found != jobs().end() && !running) {
            found->second.running = false;
            if (found->second.endedAt == 0) {
                found->second.endedAt =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
            }
        }
    }
    std::string content;
    std::string readError;
    if (!ssh_.sftpRead(hostId_, record.logPath, std::max(0, offset),
                       static_cast<int>(kMaxReadBytes), content, readError,
                       SshAccessOrigin::Model)) {
        const bool missing = readError.find("not found") != std::string::npos ||
                             readError.find("cannot open remote file") !=
                                 std::string::npos;
        if (!missing) {
            error = readError;
            return {};
        }
        content.clear();
    }
    content = lastLines(content, tailLines);
    std::string output = "job: " + jobId + "\nstatus: " +
                         (running ? "running" : "stopped") + "\n";
    output += "output_bytes: " + std::to_string(offset + content.size()) + "\n\n";
    output += content.empty() ? "(no output yet)\n" : content;
    return output;
}

std::string RemoteWorkspace::killJob(const std::string& jobId,
                                     std::string& error) const {
    RemoteJobRecord record;
    {
        std::lock_guard<std::mutex> lock(jobMutex());
        const auto found = jobs().find(jobId);
        if (found == jobs().end() || found->second.hostId != hostId_) {
            error = "remote job not found";
            return {};
        }
        record = found->second;
    }
    const std::string command =
        "kill -TERM -- -" + std::to_string(record.pid) +
        " 2>/dev/null || kill -TERM -- " + std::to_string(record.pid);
    std::string output = run(command, 30, error, nullptr);
    if (!error.empty()) return {};
    return "remote job stopped: " + jobId;
}

std::string RemoteWorkspace::remove(const std::string& path, bool recursive,
                                    std::string& error,
                                    const std::atomic<bool>* cancelled) const {
    std::string resolved;
    if (!resolveChecked(path, resolved, error)) return {};
    if (resolved == root_) {
        error = "cannot delete the remote workspace root";
        return {};
    }
    const std::string command =
        recursive
            ? "rm -rf -- " + posixQuote(resolved)
            : "rm -- " + posixQuote(resolved) + " 2>/dev/null || rmdir -- " +
                  posixQuote(resolved);
    const std::string output = run(command, 120, error, cancelled);
    if (!error.empty()) return {};
    clearContentCache();
    return "deleted " + resolved;
}

std::string RemoteWorkspace::move(const std::string& from, const std::string& to,
                                  bool overwrite, std::string& error,
                                  const std::atomic<bool>* cancelled) const {
    std::string source;
    std::string destination;
    if (!resolveChecked(from, source, error) || !resolveChecked(to, destination, error)) return {};
    if (source == root_ || destination == root_) {
        error = "cannot move the remote workspace root";
        return {};
    }
    std::string command;
    if (overwrite) command = "mv -f -- ";
    else command = "test ! -e " + posixQuote(destination) + " && mv -- ";
    command += posixQuote(source) + " " + posixQuote(destination);
    const std::string output = run(command, 120, error, cancelled);
    if (!error.empty()) return {};
    (void)output;
    clearContentCache();
    return "moved " + source + " -> " + destination;
}

std::string RemoteWorkspace::copy(const std::string& from, const std::string& to,
                                  bool recursive, bool overwrite, std::string& error,
                                  const std::atomic<bool>* cancelled) const {
    std::string source;
    std::string destination;
    if (!resolveChecked(from, source, error) || !resolveChecked(to, destination, error)) return {};
    if (source == root_ || destination == root_) {
        error = "cannot copy the remote workspace root";
        return {};
    }
    std::string command = recursive ? "cp -a" : "cp";
    if (overwrite) command += " -f";
    command += " -- " + posixQuote(source) + " " + posixQuote(destination);
    if (!overwrite) {
        command = "test ! -e " + posixQuote(destination) + " && " + command;
    }
    const std::string output = run(command, 120, error, cancelled);
    if (!error.empty()) return {};
    (void)output;
    clearContentCache();
    return "copied " + source + " -> " + destination;
}

std::string RemoteWorkspace::search(const std::string& pattern,
                                    const std::string& path,
                                    const std::string& include, int maxResults,
                                    bool ignoreCase, std::string& error,
                                    const std::atomic<bool>* cancelled,
                                    int contextLines) const {
    std::string resolved;
    if (!resolveChecked(path, resolved, error)) return {};
    std::string command =
        "grep -rIn --binary-files=without-match --exclude-dir=.git "
        "--exclude-dir=node_modules --exclude-dir=build --exclude-dir=dist "
        "--exclude-dir=out --exclude-dir=.next --exclude-dir=coverage "
        "--exclude-dir=.benben";
    if (ignoreCase) command += " -i";
    const int context = std::max(0, std::min(contextLines, 10));
    if (context > 0) command += " -C " + std::to_string(context);
    if (!include.empty()) command += " --include=" + posixQuote(include);
    command += " -e " + posixQuote(pattern) + " -- " + posixQuote(resolved);
    const int outputLines =
        context > 0 ? std::min(2000, std::max(1, maxResults) * (context * 2 + 1))
                    : std::max(1, maxResults);
    command += " 2>/dev/null | head -n " + std::to_string(outputLines) + " || true";
    std::string output = run(command, 120, error, cancelled);
    if (!error.empty()) return {};
    return output.empty() ? "(no matches)\n" : output;
}

std::string RemoteWorkspace::glob(const std::string& pattern,
                                  const std::string& path, std::string& error,
                                  const std::atomic<bool>* cancelled) const {
    std::string resolved;
    if (!resolveChecked(path, resolved, error)) return {};
    std::string normalized = pattern;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    while (!normalized.empty() && normalized.front() == '/') {
        normalized.erase(normalized.begin());
    }
    if (normalized.empty()) normalized = "*";
    std::string name = normalized;
    std::string prefix;
    if (const size_t slash = normalized.rfind('/'); slash != std::string::npos) {
        name = normalized.substr(slash + 1);
        prefix = normalized.substr(0, slash);
    }
    if (name.empty()) name = "*";
    while (prefix.size() >= 2 && prefix.compare(prefix.size() - 2, 2, "**") == 0) {
        prefix.resize(prefix.size() - 2);
        while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
    }
    const bool globPrefix =
        prefix.find_first_of("*?[]") != std::string::npos ||
        prefix.find("..") != std::string::npos;
    std::string searchRoot = resolved;
    if (!prefix.empty() && !globPrefix) {
        if (searchRoot == "/") searchRoot += prefix;
        else searchRoot += "/" + prefix;
    }
    std::string command = "find " + posixQuote(searchRoot) + " -type f ";
    if (!prefix.empty() && globPrefix) {
        std::string full = resolved;
        if (full == "/") full.clear();
        command += "-path " + posixQuote(full + "/" + normalized);
    } else {
        command += "-name " + posixQuote(name);
    }
    command += " -not -path '*/node_modules/*' -not -path '*/.git/*'"
               " -not -path '*/build/*' -not -path '*/.benben/*'"
               " 2>/dev/null | head -n 500";
    std::string output = run(command, 120, error, cancelled);
    if (!error.empty()) return {};
    return output.empty() ? "(no matches)\n" : output;
}

std::string RemoteWorkspace::gitStatus(const std::string& path,
                                       std::string& error,
                                       const std::atomic<bool>* cancelled) const {
    std::string command = "git status --short --branch";
    if (!path.empty()) command += " -- " + posixQuote(path);
    return run(command, 60, error, cancelled);
}

std::string RemoteWorkspace::gitDiff(const std::string& path, bool staged, bool stat,
                                     std::string& error,
                                     const std::atomic<bool>* cancelled) const {
    std::string command = "git diff --no-ext-diff --no-color";
    if (staged) command += " --cached";
    if (stat) command += " --stat";
    if (!path.empty()) command += " -- " + posixQuote(path);
    return run(command, 60, error, cancelled);
}

std::string RemoteWorkspace::gitLog(int limit, const std::string& path,
                                    std::string& error,
                                    const std::atomic<bool>* cancelled) const {
    std::string command =
        "git log --date=short --pretty=format:'%h%x09%ad%x09%an%x09%s' -n " +
        std::to_string(std::max(1, std::min(limit, 100)));
    if (!path.empty()) command += " -- " + posixQuote(path);
    return run(command, 60, error, cancelled);
}

std::string RemoteWorkspace::gitShow(const std::string& ref,
                                     const std::string& path, bool stat,
                                     std::string& error,
                                     const std::atomic<bool>* cancelled) const {
    if (ref.empty() || ref.front() == '-' ||
        ref.find_first_of(" \t\r\n") != std::string::npos) {
        error = "invalid ref";
        return {};
    }
    std::string command = "git show --no-color --no-ext-diff --date=short --format=fuller";
    if (stat) command += " --stat";
    command += " " + posixQuote(ref);
    if (!path.empty()) command += " -- " + posixQuote(path);
    return run(command, 60, error, cancelled);
}

std::string RemoteWorkspace::gitBlame(const std::string& path, int lineStart,
                                      int lineEnd, std::string& error,
                                      const std::atomic<bool>* cancelled) const {
    const int start = std::max(1, lineStart);
    const int end = std::max(start, std::min(lineEnd, start + 200));
    const std::string command =
        "git blame --date=short -L " + std::to_string(start) + "," +
        std::to_string(end) + " -- " + posixQuote(path);
    return run(command, 60, error, cancelled);
}

std::string RemoteWorkspace::projectInfo(std::string& error,
                                         const std::atomic<bool>* cancelled) const {
    const std::string output = run(
        "printf 'root: '; pwd; printf '\\n'; ls -la --time-style=long-iso 2>/dev/null "
        "| head -n 80",
        30, error, cancelled);
    return output;
}

}  // namespace agent



