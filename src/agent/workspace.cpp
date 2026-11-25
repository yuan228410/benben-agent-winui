#include "agent/workspace.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string_view>
#include <system_error>
#include <vector>

#include "agent/repo_map.hpp"
#include "core/text_edit.hpp"
#include "core/utf8.hpp"

namespace agent {

std::shared_ptr<std::mutex> workspaceMutexFor(const std::wstring& root) {
    static std::mutex registryMutex;
    static std::map<std::wstring, std::weak_ptr<std::mutex>> locks;
    std::lock_guard<std::mutex> lock(registryMutex);
    auto& weak = locks[root];
    auto mutex = weak.lock();
    if (!mutex) {
        mutex = std::make_shared<std::mutex>();
        weak = mutex;
    }
    return mutex;
}

namespace {

constexpr size_t kMaxReadBytes = 8u * 1024u * 1024u;
constexpr size_t kMaxWriteBytes = 4u * 1024u * 1024u;
constexpr int kMaxFileLines = 2000;
// Byte budget for one read result. Shared with the tool layer so that
// read_file and read_files truncate at the same size.
constexpr size_t kMaxOutputBytes = 256u * 1024u;
constexpr int kDefaultFileLines = 600;
constexpr int kMaxListEntries = 500;
constexpr int kMaxGlobEntries = 1000;
constexpr size_t kSearchFileBytes = 1024u * 1024u;

const std::set<std::string> kSkipDirs = {
    ".git", ".hg", ".svn", ".mypy_cache", ".pytest_cache", ".ruff_cache", ".tox",
    "__pycache__", "node_modules", "venv", ".venv", "dist", "build", "target",
    ".idea", ".benben", ".next", ".cache", "coverage", "out", "obj"};

const std::set<std::string> kSkipExtensions = {
    ".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp", ".ico", ".pdf", ".zip",
    ".gz", ".tgz", ".bz2", ".xz", ".7z", ".rar", ".so", ".dll", ".dylib", ".o",
    ".a", ".class", ".jar", ".pyc", ".pyo", ".wasm", ".woff", ".woff2", ".ttf",
    ".otf", ".mp3", ".mp4", ".mov", ".avi", ".mkv", ".exe", ".bin"};

std::wstring lowerWide(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return value;
}

bool isInside(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    const std::wstring rootText = lowerWide(root.wstring());
    std::wstring candidateText = lowerWide(candidate.wstring());
    if (candidateText == rootText) return true;
    if (candidateText.size() <= rootText.size()) return false;
    if (candidateText.compare(0, rootText.size(), rootText) != 0) return false;
    const wchar_t next = candidateText[rootText.size()];
    return next == L'\\' || next == L'/';
}

std::string pathToUtf8(const std::filesystem::path& path) {
    std::string text = core::toUtf8(path.wstring());
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

std::string relativeUtf8(const std::filesystem::path& root,
                         const std::filesystem::path& path) {
    const auto relative = path.lexically_relative(root);
    return relative.empty() ? pathToUtf8(path) : pathToUtf8(relative);
}

bool hasBinaryContent(const std::string& data) {
    const size_t limit = std::min<size_t>(data.size(), 4096);
    for (size_t i = 0; i < limit; ++i) {
        if (data[i] == '\0') return true;
    }
    return false;
}

bool ensureUtf8(std::string& bytes) {
    if (bytes.empty()) return true;
    if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                              static_cast<int>(bytes.size()), nullptr, 0) > 0) {
        return true;
    }
    const int length = ::MultiByteToWideChar(CP_ACP, 0, bytes.data(),
                                             static_cast<int>(bytes.size()), nullptr, 0);
    if (length <= 0) return false;
    std::wstring wide(static_cast<size_t>(length), L'\0');
    ::MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()),
                          wide.data(), length);
    bytes = core::toUtf8(wide);
    return true;
}

std::string wildcardRegexPattern(const std::string& pattern) {
    std::string regex;
    regex.reserve(pattern.size() * 2);
    regex.push_back('^');
    for (size_t i = 0; i < pattern.size(); ++i) {
        const char c = pattern[i];
        if (c == '*') {
            if (i + 1 < pattern.size() && pattern[i + 1] == '*') {
                if (i + 2 < pattern.size() &&
                    (pattern[i + 2] == '/' || pattern[i + 2] == '\\')) {
                    regex += "(?:.*/)?";
                    i += 2;
                } else {
                    regex += ".*";
                    ++i;
                }
            } else {
                regex += "[^/]*";
            }
        } else if (c == '?') {
            regex += "[^/]";
        } else if (c == '/' || c == '\\') {
            regex += '/';
        } else {
            if (std::string(".^$|()[]{}+").find(c) != std::string::npos) regex += '\\';
            regex.push_back(c);
        }
    }
    regex.push_back('$');
    return regex;
}

std::regex compileWildcard(const std::string& pattern, bool caseInsensitive,
                           bool& valid) {
    try {
        const auto flags = std::regex::ECMAScript | std::regex::optimize |
                           (caseInsensitive ? std::regex::icase : std::regex::flag_type{});
        valid = true;
        return std::regex(wildcardRegexPattern(pattern), flags);
    } catch (const std::regex_error&) {
        valid = false;
        return std::regex("(?!)");
    }
}

std::regex compileRegex(const std::string& pattern, bool ignoreCase, std::string& error) {
    try {
        const auto flags = std::regex::ECMAScript | std::regex::optimize |
                           (ignoreCase ? std::regex::icase : std::regex::flag_type{});
        return std::regex(pattern, flags);
    } catch (const std::regex_error& exception) {
        error = std::string("invalid regex: ") + exception.what();
        return std::regex("(?!)");
    }
}

bool writeFileAtomically(const std::filesystem::path& path,
                         const std::string& content, std::string& error) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        error = "cannot create parent directory";
        return false;
    }
    static std::atomic<uint64_t> sequence{0};
    const std::filesystem::path temp =
        path.parent_path() /
        (path.filename().wstring() + L".benben-tmp-" +
         std::to_wstring(sequence.fetch_add(1)));
    {
        std::ofstream output(temp, std::ios::binary | std::ios::trunc);
        if (!output) {
            error = "cannot open temporary file for writing";
            return false;
        }
        output.write(content.data(), static_cast<std::streamsize>(content.size()));
        output.flush();
        if (!output) {
            error = "failed to write temporary file";
            std::filesystem::remove(temp, ec);
            return false;
        }
    }
    if (!::MoveFileExW(temp.c_str(), path.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD code = ::GetLastError();
        std::filesystem::remove(temp, ec);
        error = "cannot replace file (error " + std::to_string(code) + ")";
        return false;
    }
    return true;
}

bool readWholeFile(const std::filesystem::path& path, std::string& bytes,
                   std::string& error) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        error = "cannot read file size";
        return false;
    }
    if (size > kMaxReadBytes) {
        error = "file is too large";
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "cannot open file";
        return false;
    }
    bytes.resize(static_cast<size_t>(size));
    input.read(bytes.data(), static_cast<std::streamsize>(size));
    if (!input || input.gcount() != static_cast<std::streamsize>(size)) {
        error = "cannot read file";
        return false;
    }
    return true;
}

}  // namespace

Workspace::Workspace(std::wstring root) {
    std::error_code ec;
    canonicalRoot_ = std::filesystem::weakly_canonical(std::filesystem::path(root), ec).wstring();
    if (ec || canonicalRoot_.empty()) {
        canonicalRoot_ = std::filesystem::absolute(std::filesystem::path(root)).wstring();
    }
    while (!canonicalRoot_.empty() &&
           (canonicalRoot_.back() == L'\\' || canonicalRoot_.back() == L'/')) {
        canonicalRoot_.pop_back();
    }
}

std::string Workspace::rootUtf8() const { return pathToUtf8(std::filesystem::path(canonicalRoot_)); }

bool Workspace::resolve(const std::string& relative, bool forWrite,
                        std::filesystem::path& out, std::string& error) const {
    const std::wstring wide = core::toWide(relative.empty() ? "." : relative);
    std::filesystem::path input(wide);
    if (input.is_absolute()) {
        error = "path must be relative to the workspace";
        return false;
    }
    const std::filesystem::path root(canonicalRoot_);
    std::error_code ec;
    std::filesystem::path candidate = root / input;
    std::filesystem::path normalized;
    if (forWrite) {
        const std::filesystem::path parent = candidate.parent_path();
        const auto canonicalParent = std::filesystem::weakly_canonical(parent, ec);
        if (!ec && isInside(root, canonicalParent)) {
            normalized = (canonicalParent / candidate.filename()).lexically_normal();
        } else {
            normalized = candidate.lexically_normal();
        }
    } else {
        normalized = std::filesystem::weakly_canonical(candidate, ec);
        if (ec) {
            error = "path does not exist";
            return false;
        }
    }
    if (!isInside(root, normalized)) {
        error = "path escapes the workspace";
        return false;
    }
    out = normalized;
    return true;
}

std::string Workspace::listDir(const std::string& path, std::string& error,
                                         const Progress& progress) const {
    error.clear();
    if (progress.expired()) {
        error = "operation timed out";
        return {};
    }
    std::filesystem::path directory;
    if (!resolve(path, false, directory, error)) return {};
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) {
        error = "not a directory";
        return {};
    }
    struct Entry {
        std::wstring name;
        bool directory;
    };
    std::vector<Entry> entries;
    for (const auto& item : std::filesystem::directory_iterator(directory, ec)) {
        if (progress.expired()) {
            error = "operation timed out";
            return {};
        }
        if (ec) break;
        const std::wstring name = item.path().filename().wstring();
        const bool isDir = item.is_directory(ec);
        entries.push_back(Entry{name, isDir});
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.directory != b.directory) return a.directory > b.directory;
        return lowerWide(a.name) < lowerWide(b.name);
    });
    std::string output;
    size_t count = 0;
    for (const auto& entry : entries) {
        if (count >= static_cast<size_t>(kMaxListEntries)) {
            output += "... (truncated)\n";
            break;
        }
        output += core::toUtf8(entry.name);
        if (entry.directory) output += "/";
        output += "\n";
        ++count;
    }
    if (output.empty()) output = "(empty directory)\n";
    return output;
}

std::string Workspace::readFile(const std::string& path, int offset, int limit,
                                std::string& error, const Progress& progress) const {
    error.clear();
    if (progress.expired()) {
        error = "operation timed out";
        return {};
    }
    std::filesystem::path file;
    if (!resolve(path, false, file, error)) return {};
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        error = "not a file";
        return {};
    }
    std::string bytes;
    if (!readWholeFile(file, bytes, error)) return {};
    if (hasBinaryContent(bytes)) {
        error = "binary file is not supported";
        return {};
    }
    if (!ensureUtf8(bytes)) {
        error = "cannot decode file";
        return {};
    }
    if (bytes.empty()) return "(empty file)\n";
    int total = 1;
    for (const char c : bytes) {
        if (c == '\n') ++total;
    }
    if (bytes.back() == '\n') --total;
    const int start = offset <= 0 ? 1 : offset;
    if (start > total) {
        error = "offset is past the end of the file";
        return {};
    }
    const int count = limit <= 0 ? kDefaultFileLines
                                 : std::min(limit, kMaxFileLines);
    const int end = std::min(total, start - 1 + count);
    std::ostringstream output;
    int line = 0;
    size_t position = 0;
    while (position <= bytes.size() && line < end) {
        if ((line & 511) == 0 && progress.expired()) {
            error = "operation timed out";
            return {};
        }
        const size_t next = bytes.find('\n', position);
        const size_t lineEnd = next == std::string::npos ? bytes.size() : next;
        size_t contentEnd = lineEnd;
        if (contentEnd > position && bytes[contentEnd - 1] == '\r') --contentEnd;
        ++line;
        if (line >= start) {
            output << line << " | ";
            output.write(bytes.data() + position,
                         static_cast<std::streamsize>(contentEnd - position));
            output << "\n";
        }
        if (next == std::string::npos) break;
        position = next + 1;
    }
    if (end < total) {
        output << "... (" << (total - end) << " more lines, use offset/limit)\n";
    }
    return output.str();
}

std::string Workspace::outlineFile(const std::string& path, int maxEntries,
                                  std::string& error, const Progress& progress) const {
    error.clear();
    if (progress.expired()) {
        error = "operation timed out";
        return {};
    }
    std::filesystem::path file;
    if (!resolve(path, false, file, error)) return {};
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        error = "not a file";
        return {};
    }
    std::string bytes;
    if (!readWholeFile(file, bytes, error)) return {};
    if (hasBinaryContent(bytes)) {
        error = "binary file is not supported";
        return {};
    }
    if (!ensureUtf8(bytes)) {
        error = "cannot decode file";
        return {};
    }
    return buildOutlineFromText(bytes, maxEntries);
}

std::string Workspace::writeFile(const std::string& path, const std::string& content,
                                 std::string& error, const Progress& progress) const {
    error.clear();
    if (progress.expired()) {
        error = "operation timed out";
        return {};
    }
    if (content.size() > kMaxWriteBytes) {
        error = "content is too large";
        return {};
    }
    std::filesystem::path file;
    if (!resolve(path, true, file, error)) return {};
    if (!writeFileAtomically(file, content, error)) return {};
    return "wrote " + std::to_string(content.size()) + " bytes to " +
           relativeUtf8(std::filesystem::path(canonicalRoot_), file);
}

std::string Workspace::editFile(const std::string& path, const std::string& oldText,
                                const std::string& newText, bool replaceAll,
                                std::string& error, const Progress& progress) const {
    error.clear();
    if (progress.expired()) {
        error = "operation timed out";
        return {};
    }
    if (oldText.empty()) {
        error = "old_string must not be empty";
        return {};
    }
    std::filesystem::path file;
    if (!resolve(path, false, file, error)) return {};
    std::string bytes;
    if (!readWholeFile(file, bytes, error)) return {};
    if (hasBinaryContent(bytes)) {
        error = "binary file is not supported";
        return {};
    }
    size_t replaced = 0;
    if (!core::replaceTextWithLineEndings(bytes, oldText, newText, replaceAll,
                                          replaced, error)) {
        if (error == "old_string was not found") {
            error += "\n" + core::editFailureContext(bytes, oldText);
        }
        return {};
    }
    if (!writeFileAtomically(file, bytes, error)) return {};
    return "replaced " + std::to_string(replaced) + " occurrence(s) in " +
           relativeUtf8(std::filesystem::path(canonicalRoot_), file);
}

std::string Workspace::search(const std::string& pattern, const std::string& path,
                              const std::string& include, int maxResults,
                              bool ignoreCase, std::string& error,
                              const Progress& progress,
                              const std::vector<std::string>* files,
                              int contextLines) const {
    error.clear();
    if (progress.expired()) {
        error = "operation timed out";
        return {};
    }
    std::filesystem::path directory;
    if (!resolve(path, false, directory, error)) return {};
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) {
        error = "not a directory";
        return {};
    }
    std::string regexError;
    const std::regex expression = compileRegex(pattern, ignoreCase, regexError);
    if (!regexError.empty()) {
        error = regexError;
        return {};
    }
    const int limit = std::max(1, std::min(maxResults <= 0 ? 100 : maxResults, 500));
    bool includeValid = true;
    std::regex includeExpression;
    if (!include.empty()) {
        includeExpression = compileWildcard(include, true, includeValid);
    }
    const std::filesystem::path root(canonicalRoot_);
    std::string output;
    int results = 0;
    bool truncated = false;
    const int context = std::max(0, std::min(contextLines, 10));

    auto processFile = [&](const std::filesystem::path& file) {
        if (progress.expired()) {
            error = "operation timed out";
            return false;
        }
        if (results >= limit) return false;
        const std::string name = pathToUtf8(file.filename());
        if (!include.empty() &&
            (!includeValid || !std::regex_match(name, includeExpression))) {
            return true;
        }
        const std::string extension = pathToUtf8(file.extension());
        std::string lowerExtension = extension;
        std::transform(lowerExtension.begin(), lowerExtension.end(), lowerExtension.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (kSkipExtensions.count(lowerExtension) != 0) return true;
        std::error_code sizeError;
        const auto size = std::filesystem::file_size(file, sizeError);
        if (sizeError || size > kSearchFileBytes) return true;
        std::ifstream input(file, std::ios::binary);
        if (!input) return true;
        std::string text;
        text.resize(static_cast<size_t>(size));
        input.read(text.data(), static_cast<std::streamsize>(size));
        if (!input || input.gcount() != static_cast<std::streamsize>(size)) {
            return true;
        }
        if (hasBinaryContent(text)) return true;
        if (!ensureUtf8(text)) return true;
        const std::string relative = relativeUtf8(root, file);
        if (context == 0) {
            size_t position = 0;
            int lineNumber = 0;
            while (position <= text.size()) {
                if ((lineNumber & 255) == 0 && progress.expired()) {
                    error = "operation timed out";
                    return false;
                }
                const size_t next = text.find('\n', position);
                const size_t lineEnd =
                    next == std::string::npos ? text.size() : next;
                size_t contentEnd = lineEnd;
                if (contentEnd > position && text[contentEnd - 1] == '\r') {
                    --contentEnd;
                }
                ++lineNumber;
                const std::string_view line(text.data() + position,
                                            contentEnd - position);
                if (std::regex_search(line.begin(), line.end(), expression)) {
                    output += relative + ":" + std::to_string(lineNumber) + ": ";
                    output.append(line.data(), line.size());
                    output.push_back('\n');
                    ++results;
                    if (results >= limit) {
                        truncated = true;
                        return false;
                    }
                }
                if (next == std::string::npos) break;
                position = next + 1;
            }
            return true;
        }
        struct LineRange {
            size_t start = 0;
            size_t end = 0;
        };
        std::vector<LineRange> lines;
        size_t position = 0;
        while (position <= text.size()) {
            const size_t next = text.find('\n', position);
            const size_t lineEnd = next == std::string::npos ? text.size() : next;
            size_t contentEnd = lineEnd;
            if (contentEnd > position && text[contentEnd - 1] == '\r') --contentEnd;
            lines.push_back(LineRange{position, contentEnd});
            if (next == std::string::npos) break;
            position = next + 1;
        }
        size_t lastEmitted = SIZE_MAX;
        for (size_t i = 0; i < lines.size(); ++i) {
            if ((i & 255) == 0 && progress.expired()) {
                error = "operation timed out";
                return false;
            }
            const std::string_view line(text.data() + lines[i].start,
                                        lines[i].end - lines[i].start);
            if (!std::regex_search(line.begin(), line.end(), expression)) {
                continue;
            }
            ++results;
            const size_t first = i > static_cast<size_t>(context)
                                     ? i - static_cast<size_t>(context)
                                     : 0;
            const size_t last =
                std::min(lines.size() - 1, i + static_cast<size_t>(context));
            if (lastEmitted != SIZE_MAX && first > lastEmitted + 1) {
                output += "--\n";
            }
            for (size_t j = first; j <= last; ++j) {
                if (lastEmitted != SIZE_MAX && j <= lastEmitted) continue;
                const std::string_view contextLine(
                    text.data() + lines[j].start,
                    lines[j].end - lines[j].start);
                output += relative + ":" + std::to_string(j + 1) + ": ";
                output.append(contextLine.data(), contextLine.size());
                output.push_back('\n');
                lastEmitted = j;
            }
            if (results >= limit) {
                truncated = true;
                return false;
            }
        }
        return true;
    };

    if (files != nullptr) {
        for (const auto& relative : *files) {
            if (progress.expired()) {
                error = "operation timed out";
                return {};
            }
            if (results >= limit) break;
            const std::filesystem::path candidate =
                (root / std::filesystem::path(core::toWide(relative))).lexically_normal();
            if (!isInside(root, candidate) || !isInside(directory, candidate)) continue;
            if (!std::filesystem::is_regular_file(candidate, ec) || ec) continue;
            if (!processFile(candidate)) break;
        }
    } else {
        for (std::filesystem::recursive_directory_iterator iterator(
                 directory,
                 std::filesystem::directory_options::skip_permission_denied, ec),
             end;
             iterator != end; iterator.increment(ec)) {
            if (ec) break;
            if (progress.expired()) {
                error = "operation timed out";
                return {};
            }
            const auto& entry = *iterator;
            if (entry.is_directory(ec)) {
                const std::string name = pathToUtf8(entry.path().filename());
                if (kSkipDirs.count(name) != 0) iterator.disable_recursion_pending();
                continue;
            }
            if (!entry.is_regular_file(ec)) continue;
            if (!processFile(entry.path())) break;
        }
    }
    if (!error.empty()) return {};
    if (output.empty()) output = "(no matches)\n";
    if (truncated) output += "... (truncated at " + std::to_string(limit) + " matches)\n";
    return output;
}

std::string Workspace::glob(const std::string& pattern, const std::string& path,
                            std::string& error, const Progress& progress,
                            const std::vector<std::string>* files) const {
    error.clear();
    if (progress.expired()) {
        error = "operation timed out";
        return {};
    }
    std::filesystem::path directory;
    if (!resolve(path, false, directory, error)) return {};
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) {
        error = "not a directory";
        return {};
    }
    std::string normalizedPattern = pattern;
    std::replace(normalizedPattern.begin(), normalizedPattern.end(), '\\', '/');
    bool patternValid = true;
    const std::regex expression = compileWildcard(normalizedPattern, true, patternValid);
    if (!patternValid) {
        error = "invalid glob pattern";
        return {};
    }
    const std::filesystem::path root(canonicalRoot_);
    std::vector<std::string> matches;
    const auto consider = [&](const std::filesystem::path& file) {
        const std::string relative = relativeUtf8(root, file);
        const std::string name = pathToUtf8(file.filename());
        if (std::regex_match(relative, expression) ||
            std::regex_match(name, expression)) {
            matches.push_back(relative);
        }
    };
    if (files != nullptr) {
        for (const auto& relative : *files) {
            if (progress.expired()) {
                error = "operation timed out";
                return {};
            }
            if (matches.size() >= static_cast<size_t>(kMaxGlobEntries)) break;
            const std::filesystem::path candidate =
                (root / std::filesystem::path(core::toWide(relative))).lexically_normal();
            if (!isInside(root, candidate) || !isInside(directory, candidate)) continue;
            if (!std::filesystem::is_regular_file(candidate, ec) || ec) continue;
            consider(candidate);
        }
    } else {
        for (std::filesystem::recursive_directory_iterator iterator(
                 directory,
                 std::filesystem::directory_options::skip_permission_denied, ec),
             end;
             iterator != end; iterator.increment(ec)) {
            if (ec) break;
            if (progress.expired()) {
                error = "operation timed out";
                return {};
            }
            const auto& entry = *iterator;
            if (entry.is_directory(ec)) {
                const std::string name = pathToUtf8(entry.path().filename());
                if (kSkipDirs.count(name) != 0) iterator.disable_recursion_pending();
                continue;
            }
            if (!entry.is_regular_file(ec)) continue;
            consider(entry.path());
            if (matches.size() >= static_cast<size_t>(kMaxGlobEntries)) break;
        }
    }
    std::sort(matches.begin(), matches.end());
    if (matches.empty()) return "(no files)\n";
    std::string output;
    for (const auto& match : matches) output += match + "\n";
    if (matches.size() >= static_cast<size_t>(kMaxGlobEntries)) output += "... (truncated)\n";
    return output;
}

}  // namespace agent
