#include "agent/repo_map.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <set>
#include <unordered_map>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "agent/remote_workspace.hpp"
#include "agent/ssh.hpp"
#include "agent/workspace.hpp"
#include "core/utf8.hpp"

namespace agent {
namespace {

namespace fs = std::filesystem;

const std::set<std::string> kSkipDirs = {
    ".git", ".hg", ".svn", "node_modules", "build", "dist", "target", "out",
    "obj", ".next", ".cache", "coverage", ".benben", ".venv", "venv",
    "__pycache__", ".pytest_cache", ".mypy_cache"};

std::string pathText(const fs::path& path) {
    std::string text = core::toUtf8(path.wstring());
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

std::mutex cacheMutex;
std::unordered_map<
    std::string, std::pair<std::string, std::chrono::steady_clock::time_point>>
    cache;

bool cachedMap(const std::string& key, std::string& out) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    const auto found = cache.find(key);
    if (found == cache.end()) return false;
    if (std::chrono::steady_clock::now() - found->second.second >
        std::chrono::seconds(5)) {
        cache.erase(found);
        return false;
    }
    out = found->second.first;
    return true;
}

void rememberMap(const std::string& key, std::string value) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    cache[key] = {std::move(value), std::chrono::steady_clock::now()};
}

}

std::string buildLocalRepoMap(const Workspace& workspace, int maxEntries) {
    const int limit = std::max(20, std::min(maxEntries, 200));
    const std::string key =
        "local:" + workspace.rootUtf8() + ":" + std::to_string(limit);
    std::string cached;
    if (cachedMap(key, cached)) return cached;
    const fs::path root(workspace.root());
    std::vector<std::string> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(
             root, fs::directory_options::skip_permission_denied, ec),
         end;
         it != end && !ec; it.increment(ec)) {
        if (it.depth() > 3) {
            it.disable_recursion_pending();
            continue;
        }
        const fs::path path = it->path();
        if (it->is_directory(ec)) {
            const std::string name = core::toUtf8(path.filename().wstring());
            if (kSkipDirs.count(name) != 0) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        const fs::path relative = path.lexically_relative(root);
        if (relative.empty()) continue;
        files.push_back(pathText(relative));
        if (static_cast<int>(files.size()) >= limit) break;
    }
    std::sort(files.begin(), files.end());
    std::string out = "repository map:\n";
    for (const auto& file : files) out += file + "\n";
    if (files.empty()) out += "(no files)\n";
    else if (static_cast<int>(files.size()) >= limit) out += "... (truncated)\n";
    rememberMap(key, out);
    return out;
}

std::string buildRemoteRepoMap(SshManager& ssh, const std::string& hostId,
                               const std::string& root, int maxEntries,
                               const std::atomic<bool>* cancelled) {
    const int limit = std::max(20, std::min(maxEntries, 200));
    const std::string key =
        "remote:" + hostId + ":" + root + ":" + std::to_string(limit);
    std::string cached;
    if (cachedMap(key, cached)) return cached;
    std::string command =
        "find . -maxdepth 3 -type f"
        " -not -path './.git/*' -not -path './node_modules/*'"
        " -not -path './build/*' -not -path './dist/*'"
        " -not -path './target/*' -not -path './out/*'"
        " -not -path './obj/*' -not -path './.next/*'"
        " -not -path './.cache/*' -not -path './coverage/*'"
        " -not -path './.benben/*' -print"
        " | sed 's#^\\./##' | head -n " +
        std::to_string(limit);
    const std::string wrapped =
        "cd -- " + posixQuote(root) + " && " + command;
    std::string output;
    std::string error;
    int exitCode = -1;
    std::atomic<bool> local{false};
    std::atomic<bool>& token =
        cancelled != nullptr ? const_cast<std::atomic<bool>&>(*cancelled) : local;
    if (!ssh.exec(hostId, wrapped, 15, token, {}, output, exitCode, error,
                  SshAccessOrigin::Model)) {
        return {};
    }
    std::string result =
        output.empty() ? "repository map:\n(no files)\n"
                       : "repository map:\n" + output;
    rememberMap(key, result);
    return result;
}

}
