#include "agent/repo_map.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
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

namespace {

bool startsWithWord(const std::string& text, const char* word) {
    const size_t length = std::strlen(word);
    if (text.size() < length) return false;
    if (text.compare(0, length, word) != 0) return false;
    if (text.size() == length) return true;
    const char next = text[length];
    return next == ' ' || next == '\t' || next == '<' || next == '(' ||
           next == ':' || next == '*';
}

bool startsWithControlKeyword(const std::string& text) {
    static const char* const kControl[] = {
        "if",   "for",     "while",   "switch",  "catch",  "return",
        "else", "do",      "try",     "throw",   "new",    "delete",
        "using", "lock",   "assert",  "sizeof",  "decltype", "alignof",
        "static_assert", "elif", "with", "match", "case", "goto",
        "break", "continue", "yield", "await", "raise", "except",
        "default", "printf", "fprintf", "sprintf", "snprintf"};
    for (const char* word : kControl) {
        if (startsWithWord(text, word)) return true;
    }
    return false;
}

// True when the opening parenthesis of a parameter list appears at template
// depth zero. Field declarations such as std::function<void(int)> f; only
// contain parentheses inside template arguments and are not declarations.
bool topLevelOpenParen(const std::string& text, size_t& position) {
    int depth = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '<' && (i == 0 || text[i - 1] != '-')) {
            ++depth;
        } else if (c == '>' && (i == 0 || text[i - 1] != '-')) {
            if (depth > 0) --depth;
        } else if (c == '(') {
            if (depth == 0) {
                position = i;
                return true;
            }
        }
    }
    return false;
}

// True when the line ends with a token that wraps a declaration onto the next
// line, so the following line must not be treated as its own declaration.
bool lineContinues(const std::string& raw) {
    size_t end = raw.size();
    while (end > 0 &&
           (raw[end - 1] == ' ' || raw[end - 1] == '\t' || raw[end - 1] == '\r')) {
        --end;
    }
    if (end == 0) return false;
    const char last = raw[end - 1];
    return last == ',' || last == '(' || last == '=' || last == '+' ||
           last == '|' || last == '&' || last == '<' || last == '?' ||
           last == '\\';
}

// Declaration line heuristic shared by C/C++, C#, Java, Go, Rust and Python.
bool outlineDeclarationLine(const std::string& trimmed) {
    if (trimmed.size() < 3 || trimmed.size() > 240) return false;
    const char first = trimmed[0];
    if (first == '#' || first == '@' || first == '*' || first == '/' ||
        first == '<' || first == ';' || first == '"' || first == '\'' ||
        first == '-' || first == '[' || first == '{' || first == '}' ||
        first == ')' || first == '.') {
        return false;
    }
    size_t paren = 0;
    const bool hasParen = topLevelOpenParen(trimmed, paren);
    static const char* const kKeywords[] = {
        "class",     "struct",    "enum",     "union",     "namespace",
        "interface", "trait",     "impl",     "mod",       "template",
        "def",       "func",      "function", "fn",        "proc",
        "type",      "typedef",   "protocol", "extension", "record",
        "module",    "public",    "private",  "protected", "internal",
        "virtual",   "static",    "extern",   "inline",    "constexpr",
        "abstract",  "sealed",    "override", "pub",       "unsafe",
        "export",    "operator",  "sub",      "macro"};
    for (const char* word : kKeywords) {
        if (!startsWithWord(trimmed, word)) continue;
        // Access specifiers ("public:") and plain field declarations carry no
        // structure information.
        if (!hasParen && (trimmed.back() == ':' || trimmed.back() == ';')) {
            return false;
        }
        return true;
    }
    if (startsWithControlKeyword(trimmed)) return false;
    if (!hasParen) return false;
    if (trimmed.find('=') < paren) return false;  // assignment or lambda binding
    const char last = trimmed.back();
    return last == '{' || last == ';' || last == ')' || last == '(';
}

// Net brace delta of a line, ignoring string literals and line comments.
int braceDelta(const std::string& raw) {
    int delta = 0;
    bool inString = false;
    bool inChar = false;
    for (size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (inString || inChar) {
            if (c == '\\') {
                ++i;
            } else if (inString && c == '"') {
                inString = false;
            } else if (inChar && c == '\'') {
                inChar = false;
            }
            continue;
        }
        if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '/') break;
        if (c == '"') {
            inString = true;
        } else if (c == '\'') {
            inChar = true;
        } else if (c == '{') {
            ++delta;
        } else if (c == '}') {
            --delta;
        }
    }
    return delta;
}

// True when the keyword line opens a scope that still holds declarations
// (namespace, class, enum, ...), as opposed to a function body.
bool opensStructureBody(const std::string& trimmed) {
    static const char* const kScopes[] = {
        "class",   "struct",    "enum",    "union",   "namespace",
        "interface", "trait",   "impl",    "mod",     "protocol",
        "extension", "record",  "module",  "object"};
    for (const char* word : kScopes) {
        if (startsWithWord(trimmed, word)) return true;
    }
    return false;
}

}  // namespace

std::string buildOutlineFromText(const std::string& content, int maxEntries) {
    const size_t probe = std::min<size_t>(content.size(), 4096);
    for (size_t i = 0; i < probe; ++i) {
        if (content[i] == '\0') return "outline: binary file is not supported\n";
    }
    const int limit = std::max(10, std::min(maxEntries, 1000));
    std::string entries;
    int declarations = 0;
    int lineNumber = 0;
    size_t position = 0;
    int depth = 0;
    int functionBodyDepth = -1;
    bool truncated = false;
    bool continuation = false;
    bool pendingFunctionBody = false;
    std::string headerLine;
    while (position <= content.size()) {
        const size_t next = content.find('\n', position);
        const size_t lineEnd = next == std::string::npos ? content.size() : next;
        const std::string raw = content.substr(position, lineEnd - position);
        size_t lineStart = position;
        size_t contentEnd = lineEnd;
        if (contentEnd > lineStart && content[contentEnd - 1] == '\r') --contentEnd;
        ++lineNumber;
        size_t indent = 0;
        while (lineStart < contentEnd &&
               (content[lineStart] == ' ' || content[lineStart] == '\t')) {
            indent += content[lineStart] == '\t' ? 4 : 1;
            ++lineStart;
        }
        std::string trimmed = content.substr(lineStart, contentEnd - lineStart);
        while (!trimmed.empty() &&
               (trimmed.back() == ' ' || trimmed.back() == '\t')) {
            trimmed.pop_back();
        }
        const int delta = braceDelta(raw);

        // Inside a function body only braces matter: statements are not part of
        // the declaration skeleton, however much they look like declarations.
        if (functionBodyDepth >= 0) {
            depth += delta;
            if (depth < functionBodyDepth) functionBodyDepth = -1;
            continuation = false;
            pendingFunctionBody = false;
            if (next == std::string::npos) break;
            position = next + 1;
            continue;
        }

        const bool opensBrace = delta > 0 && !trimmed.empty() && trimmed.back() == '{';

        // Allman style: a lone brace on the line after a function header.
        if (pendingFunctionBody && trimmed == "{") {
            functionBodyDepth = depth + 1;
            pendingFunctionBody = false;
            depth += delta;
            continuation = false;
            if (next == std::string::npos) break;
            position = next + 1;
            continue;
        }

        const bool declaration = !continuation && outlineDeclarationLine(trimmed);
        if (declaration) {
            if (declarations >= limit) {
                truncated = true;
                break;
            }
            entries += std::to_string(lineNumber);
            entries += ": ";
            entries.append(std::min<size_t>(indent, 8), ' ');
            entries += trimmed;
            entries += '\n';
            ++declarations;
            if (!opensStructureBody(trimmed)) {
                if (opensBrace) {
                    functionBodyDepth = depth + 1;
                } else if (trimmed.back() == ')') {
                    pendingFunctionBody = true;
                }
            }
        } else if (continuation && opensBrace) {
            // Declaration wrapped across lines (multi-line signature): the body
            // starts here unless the header opened a class-like scope.
            if (!opensStructureBody(headerLine)) functionBodyDepth = depth + 1;
        }
        if (!continuation && !trimmed.empty()) headerLine = trimmed;
        continuation = lineContinues(raw);
        depth += delta;
        if (next == std::string::npos) break;
        position = next + 1;
    }
    if (declarations == 0) return "outline: no declarations found\n";
    std::string out = "declarations: " + std::to_string(declarations);
    if (truncated) out += " (truncated at " + std::to_string(limit) +
                          ", raise max_entries for more)";
    out += "\n";
    out += entries;
    return out;
}

}
