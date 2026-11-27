#include "agent/tools.hpp"

#include <windows.h>
#include <winhttp.h>

#include "agent/checkpoints.hpp"
#include "agent/computer_tools.hpp"
#include "agent/jobs.hpp"
#include "agent/memory.hpp"
#include "agent/plan_tools.hpp"
#include "agent/professional_tools.hpp"
#include "agent/remote_workspace.hpp"
#include "agent/skills.hpp"
#include "agent/ssh.hpp"
#include "core/utf8.hpp"

#include "api/http.hpp"
#include "core/strings.hpp"
#include "core/text_edit.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

namespace agent {
namespace {

// Byte budget for one read result. Kept in sync with agent_service.cpp so a
// read is never cut in two places.
constexpr size_t kMaxReadOutputBytes = 256u * 1024u;
constexpr int kMaxReadLines = 2000;
constexpr int kDefaultReadLines = 600;

std::string stringArg(const core::Json& args, const char* key,
                      const std::string& fallback = {}) {
    if (const core::Json* value = args.find(key);
        value != nullptr && value->isString()) {
        return value->string();
    }
    return fallback;
}

std::string tailText(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    size_t start = text.size() - limit;
    while (start < text.size() &&
           (static_cast<unsigned char>(text[start]) & 0xC0u) == 0x80u) {
        ++start;
    }
    return "[earlier output omitted]\n" + text.substr(start);
}

std::string jobStatusText(const JobSnapshot& job) {
    if (job.status == "running") return "running";
    if (job.status == "completed") return "completed";
    if (job.status == "killed") return "killed";
    return "failed (exit " + std::to_string(job.exitCode) + ")";
}

int intArg(const core::Json& args, const char* key, int fallback) {
    if (const core::Json* value = args.find(key);
        value != nullptr && value->isNumber()) {
        return static_cast<int>(value->integer(fallback));
    }
    return fallback;
}

bool boolArg(const core::Json& args, const char* key, bool fallback) {
    if (const core::Json* value = args.find(key);
        value != nullptr && value->isBool()) {
        return value->boolean(fallback);
    }
    return fallback;
}

bool samePath(const std::filesystem::path& left, const std::filesystem::path& right) {
    return core::lowerAscii(core::toUtf8(left.wstring())) ==
           core::lowerAscii(core::toUtf8(right.wstring()));
}

bool pathInside(const std::filesystem::path& parent,
                const std::filesystem::path& child) {
    const std::string parentText =
        core::lowerAscii(core::toUtf8(parent.wstring()));
    const std::string childText =
        core::lowerAscii(core::toUtf8(child.wstring()));
    if (childText.size() <= parentText.size()) return false;
    if (childText.compare(0, parentText.size(), parentText) != 0) return false;
    const char next = childText[parentText.size()];
    return next == '\\' || next == '/';
}

std::string formatFileTime(const std::filesystem::file_time_type& time) {
    const auto systemTime = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        time - std::filesystem::file_time_type::clock::now() +
        std::chrono::system_clock::now());
    const std::time_t value = std::chrono::system_clock::to_time_t(systemTime);
    std::tm local{};
    localtime_s(&local, &value);
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &local);
    return buffer;
}

bool hasBinaryNul(const std::string& text) {
    return text.find('\0') != std::string::npos;
}

std::wstring powerShellQuote(const std::wstring& value) {
    std::wstring out = L"'";
    for (const wchar_t c : value) {
        if (c == L'\'') out += L"''";
        else out.push_back(c);
    }
    out.push_back(L'\'');
    return out;
}

std::string base64Encode(const std::vector<unsigned char>& bytes) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    size_t index = 0;
    while (index + 2 < bytes.size()) {
        const unsigned value = (static_cast<unsigned>(bytes[index]) << 16) |
                               (static_cast<unsigned>(bytes[index + 1]) << 8) |
                               static_cast<unsigned>(bytes[index + 2]);
        out.push_back(kAlphabet[(value >> 18) & 0x3F]);
        out.push_back(kAlphabet[(value >> 12) & 0x3F]);
        out.push_back(kAlphabet[(value >> 6) & 0x3F]);
        out.push_back(kAlphabet[value & 0x3F]);
        index += 3;
    }
    if (index < bytes.size()) {
        unsigned value = static_cast<unsigned>(bytes[index]) << 16;
        if (index + 1 < bytes.size()) {
            value |= static_cast<unsigned>(bytes[index + 1]) << 8;
        }
        out.push_back(kAlphabet[(value >> 18) & 0x3F]);
        out.push_back(kAlphabet[(value >> 12) & 0x3F]);
        out.push_back(index + 1 < bytes.size() ? kAlphabet[(value >> 6) & 0x3F] : '=');
        out.push_back('=');
    }
    return out;
}

std::string powerShellEncoded(const std::wstring& script) {
    std::vector<unsigned char> bytes;
    bytes.reserve(script.size() * 2);
    for (const wchar_t c : script) {
        bytes.push_back(static_cast<unsigned char>(c & 0xFF));
        bytes.push_back(static_cast<unsigned char>((c >> 8) & 0xFF));
    }
    return base64Encode(bytes);
}

bool privateHttpHost(const std::wstring& host, std::string& error) {
    std::wstring lower = core::toWide(core::lowerAscii(core::toUtf8(host)));
    if (lower.size() >= 2 && lower.front() == L'[' && lower.back() == L']') {
        lower = lower.substr(1, lower.size() - 2);
    }
    while (!lower.empty() && lower.back() == L'.') lower.pop_back();
    if (!lower.empty() &&
        std::all_of(lower.begin(), lower.end(), [](wchar_t c) {
            return c >= L'0' && c <= L'9';
        })) {
        error = "numeric hosts are not allowed";
        return true;
    }
    if (lower == L"localhost" ||
        (lower.size() > 10 &&
         lower.compare(lower.size() - 10, 10, L".localhost") == 0) ||
        (lower.size() > 6 && lower.compare(lower.size() - 6, 6, L".local") == 0)) {
        error = "local hostnames are not allowed";
        return true;
    }
    std::vector<unsigned> parts;
    size_t start = 0;
    while (start <= lower.size() && parts.size() < 5) {
        const size_t dot = lower.find(L'.', start);
        const std::wstring piece =
            lower.substr(start, dot == std::wstring::npos ? std::wstring::npos
                                                          : dot - start);
        if (piece.empty() ||
            !std::all_of(piece.begin(), piece.end(),
                         [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
            parts.clear();
            break;
        }
        parts.push_back(static_cast<unsigned>(std::wcstoul(piece.c_str(), nullptr, 10)));
        if (dot == std::wstring::npos) break;
        start = dot + 1;
    }
    if (parts.size() == 4) {
        const unsigned a = parts[0];
        const unsigned b = parts[1];
        if (a == 0 || a == 10 || a == 127 || (a == 169 && b == 254) ||
            (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) ||
            (a == 100 && b >= 64 && b <= 127)) {
            error = "private or loopback addresses are not allowed";
            return true;
        }
    }
    if (lower == L"::" || lower == L"::1" ||
        lower.rfind(L"::ffff:", 0) == 0 || lower.rfind(L"fc", 0) == 0 ||
        lower.rfind(L"fd", 0) == 0 || lower.rfind(L"fe80:", 0) == 0) {
        error = "private or loopback addresses are not allowed";
        return true;
    }
    return false;
}

std::string truncate(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    std::string out = text.substr(0, limit);
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) {
        out.pop_back();
    }
    out += "\n... (truncated)";
    return out;
}

std::string tailLines(const std::string& text, int maxLines) {
    if (maxLines <= 0 || text.empty()) return text;
    int lines = 0;
    size_t position = text.size();
    while (position > 0 && lines < maxLines) {
        --position;
        if (text[position] == '\n') ++lines;
    }
    if (position > 0) ++position;
    return text.substr(position);
}

struct PatchEdit {
    std::string path;
    std::string oldText;
    std::string newText;
    bool replaceAll = false;
};

bool parsePatchEdits(const core::Json& args, std::vector<PatchEdit>& edits,
                     std::string& error) {
    const core::Json* patches = args.find("patches");
    if (patches == nullptr || !patches->isArray() || patches->array().empty()) {
        error = "patches must be a non-empty array";
        return false;
    }
    if (patches->array().size() > 50) {
        error = "too many patches (max 50)";
        return false;
    }
    for (const auto& item : patches->array()) {
        if (!item.isObject()) {
            error = "each patch must be an object";
            return false;
        }
        PatchEdit edit;
        edit.path = stringArg(item, "path");
        edit.oldText = stringArg(item, "old_string");
        edit.newText = stringArg(item, "new_string");
        edit.replaceAll = boolArg(item, "replace_all", false);
        if (edit.path.empty() || edit.oldText.empty()) {
            error = "each patch requires path and old_string";
            return false;
        }
        edits.push_back(std::move(edit));
    }
    return true;
}

bool snapshotForEdit(ToolContext& context, const std::string& path,
                     bool forWrite, std::string& error) {
    if (context.checkpoints == nullptr) return true;
    if (context.remote != nullptr) {
        return context.checkpoints->snapshotRemote(*context.remote, path, forWrite,
                                                   error, &context.cancelled);
    }
    return context.checkpoints->snapshotLocal(context.workspace, path, forWrite,
                                              error);
}

bool localGitFiles(ToolContext& context, std::vector<std::string>& files) {
    if (context.remote != nullptr) return false;
    const ShellResult result = context.shell.runProgram(
        context.workspace.root(), "git",
        {"ls-files", "-co", "--exclude-standard", "-z"}, 15,
        context.cancelled);
    if (result.exitCode != 0 || result.timedOut || result.cancelled) return false;
    std::string listing = result.output;
    if (listing == "(no output)") listing.clear();
    if (const size_t marker = listing.find("\n[stderr]\n");
        marker != std::string::npos) {
        listing.resize(marker);
    }
    std::set<std::string> unique;
    size_t start = 0;
    while (start < listing.size()) {
        const size_t end = listing.find('\0', start);
        const size_t length = end == std::string::npos ? listing.size() - start
                                                       : end - start;
        std::string path = listing.substr(start, length);
        start = end == std::string::npos ? listing.size() : end + 1;
        if (path.empty() || path.front() == '/' ||
            (path.size() > 1 && path[1] == ':')) {
            continue;
        }
        if (path.rfind("../", 0) == 0 || path.find("/../") != std::string::npos) {
            continue;
        }
        if (unique.insert(path).second) {
            files.push_back(std::move(path));
            if (files.size() >= 200000) break;
        }
    }
    return true;
}

bool readLocalRaw(const Workspace& workspace, const std::string& path,
                  std::string& bytes, std::string& error) {
    std::filesystem::path file;
    if (!workspace.resolve(path, false, file, error)) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        error = "not a file";
        return false;
    }
    const auto size = std::filesystem::file_size(file, ec);
    if (ec) {
        error = "cannot read file size";
        return false;
    }
    if (size > 8u * 1024u * 1024u) {
        error = "file is too large";
        return false;
    }
    std::ifstream input(file, std::ios::binary);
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

core::Json parseArguments(const std::string& text, std::string& error) {
    if (text.empty()) return core::Json::makeObject();
    std::string parseError;
    const core::Json root = core::Json::parse(text, &parseError);
    if (!parseError.empty() || !root.isObject()) {
        error = "invalid arguments JSON";
        return {};
    }
    return root;
}

core::Json runCommandParameters() {
    const std::vector<std::string> shells = ShellService::availableShells();
    const std::string defaultShell = ShellService::defaultKind();
    std::string available;
    core::Json shellValues = core::Json::makeArray();
    for (const auto& shell : shells) {
        if (!available.empty()) available += ", ";
        available += shell;
        shellValues.push(core::Json(shell));
    }

    core::Json command = core::Json::makeObject();
    command.set("type", core::Json("string"));
    command.set("description", core::Json("Shell command to execute."));

    core::Json timeout = core::Json::makeObject();
    timeout.set("type", core::Json("integer"));
    timeout.set("description",
                core::Json("Maximum foreground wait in seconds, 1-600. The call waits up to "
                           "this long and auto-backgrounds anything longer."));

    core::Json background = core::Json::makeObject();
    background.set("type", core::Json("boolean"));
    background.set("description",
                   core::Json("Start the command as a background job and return immediately. Default false."));

    core::Json shell = core::Json::makeObject();
    shell.set("type", core::Json("string"));
    shell.set("description",
              core::Json("Shell kind used to run the command. Available: " +
                         available + ". Default: " + defaultShell +
                         ". If omitted, the default shell is used."));
    if (!shellValues.array().empty()) {
        shell.set("enum", std::move(shellValues));
    }
    if (!defaultShell.empty()) {
        shell.set("default", core::Json(defaultShell));
    }

    core::Json workdir = core::Json::makeObject();
    workdir.set("type", core::Json("string"));
    workdir.set("description",
                core::Json("Working directory: workspace or scratch. Default workspace. "
                           "Use scratch for temporary debug files."));
    core::Json workdirValues = core::Json::makeArray();
    workdirValues.push(core::Json("workspace"));
    workdirValues.push(core::Json("scratch"));
    workdir.set("enum", std::move(workdirValues));

    core::Json properties = core::Json::makeObject();
    properties.set("command", std::move(command));
    properties.set("timeout_seconds", std::move(timeout));
    properties.set("run_in_background", std::move(background));
    properties.set("shell", std::move(shell));
    properties.set("workdir", std::move(workdir));

    core::Json required = core::Json::makeArray();
    required.push(core::Json("command"));
    required.push(core::Json("timeout_seconds"));

    core::Json root = core::Json::makeObject();
    root.set("type", core::Json("object"));
    root.set("properties", std::move(properties));
    root.set("required", std::move(required));
    return root;
}

std::vector<domain::ToolSpec> builtinSchemas() {
    return {
        domain::ToolSpec{"list_dir",
                         "List files and subdirectories inside the workspace.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"path":{"type":"string","description":"Directory relative to the workspace root. Default '.'."}}})")},
        domain::ToolSpec{"read_file",
                         "Read a text file inside the workspace, with line numbers.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"path":{"type":"string","description":"File path relative to the workspace root."},"offset":{"type":"integer","description":"First line to read, 1-based. Default 1."},"limit":{"type":"integer","description":"Maximum number of lines. Default 600, max 2000."}},"required":["path"]})")},
        domain::ToolSpec{"read_files",
                         "Read several text files in one call, sharing one total line budget. Use this instead of repeated read_file calls.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"paths":{"type":"array","items":{"type":"string"},"description":"File paths relative to the workspace root. Maximum 12."},"offset":{"type":"integer","description":"First line for every file, 1-based. Default 1."},"lines":{"type":"integer","description":"Total line budget split evenly across all files. Default 3000, max 6000."},"limit":{"type":"integer","description":"Explicit per-file line cap; overrides the shared budget when set. Max 2000."}},"required":["paths"]})")},
        domain::ToolSpec{"file_outline",
                         "List the declaration skeleton of a file (classes, functions, methods) with line numbers, without reading the body. Use this before reading a large file.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"path":{"type":"string","description":"File path relative to the workspace root."},"max_entries":{"type":"integer","description":"Maximum declarations to list. Default 200, max 1000."}},"required":["path"]})")},
        domain::ToolSpec{"search",
                         "Search file contents with a regex inside the workspace. Uses Git-visible files when available and skips common build directories.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"pattern":{"type":"string","description":"Regular expression (ECMAScript)."},"path":{"type":"string","description":"Directory relative to the workspace root. Default '.'."},"include":{"type":"string","description":"Only search files whose name matches this glob, e.g. '*.py'."},"max_results":{"type":"integer","description":"Maximum matching lines. Default 100, max 500."},"ignore_case":{"type":"boolean","description":"Case-insensitive search. Default false."},"context":{"type":"integer","description":"Lines of context before and after each match. Default 0, max 10."}},"required":["pattern"]})")},
        domain::ToolSpec{"glob",
                         "Find files by glob pattern inside the workspace, e.g. '**/*.py'. Uses Git-visible files when available.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"pattern":{"type":"string","description":"Glob pattern relative to path; '**' matches recursively."},"path":{"type":"string","description":"Directory relative to the workspace root. Default '.'."}},"required":["pattern"]})")},
        domain::ToolSpec{"write_file",
                         "Create or overwrite a text file inside the workspace. Requires user approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"path":{"type":"string","description":"File path relative to the workspace root."},"content":{"type":"string","description":"Full new file content."}},"required":["path","content"]})")},
        domain::ToolSpec{"list_shells",
                         "List the default shell and all shells available to run_command.",
                         core::Json::parse(R"({"type":"object","properties":{}})")},
        domain::ToolSpec{"current_datetime",
                         "Get the current local date/time, UTC time, ISO 8601 timestamp and Unix timestamp.",
                         core::Json::parse(R"({"type":"object","properties":{}})")},
        domain::ToolSpec{"edit_file",
                         "Replace an exact text snippet in a file, like a patch. Requires user approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"path":{"type":"string","description":"File path relative to the workspace root."},"old_string":{"type":"string","description":"Exact text to replace, including indentation. Must be unique unless replace_all is true."},"new_string":{"type":"string","description":"Replacement text."},"replace_all":{"type":"boolean","description":"Replace every occurrence instead of requiring a unique match. Default false."}},"required":["path","old_string","new_string"]})")},
        domain::ToolSpec{"apply_patch",
                         "Apply exact text replacements to multiple files. Requires user approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"patches":{"type":"array","description":"Patches to apply in order.","items":{"type":"object","properties":{"path":{"type":"string","description":"File path relative to the workspace root."},"old_string":{"type":"string","description":"Exact text to replace, including indentation."},"new_string":{"type":"string","description":"Replacement text."},"replace_all":{"type":"boolean","description":"Replace every occurrence. Default false."}},"required":["path","old_string","new_string"]}}},"required":["patches"]})")},
        domain::ToolSpec{"undo_edit",
                         "Undo the most recent agent file modification in this session. Requires user approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"steps":{"type":"integer","description":"How many recent checkpoints to undo. Default 1, max 10."}}})")},
        domain::ToolSpec{"file_info",
                         "Show type, size, modification time and symlink target for a workspace path.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"path":{"type":"string","description":"File or directory path relative to the workspace root."}},"required":["path"]})")},
        domain::ToolSpec{"delete_path",
                         "Delete a file or directory inside the workspace. Requires approval. Non-empty directories require recursive=true.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"path":{"type":"string","description":"Path relative to the workspace root."},"recursive":{"type":"boolean","description":"Allow deleting a non-empty directory recursively. Default false."}},"required":["path"]})")},
        domain::ToolSpec{"move_path",
                         "Move or rename a file or directory inside the workspace. Requires approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"from":{"type":"string","description":"Source path relative to the workspace root."},"to":{"type":"string","description":"Destination path relative to the workspace root."},"overwrite":{"type":"boolean","description":"Replace an existing destination. Default false."}},"required":["from","to"]})")},
        domain::ToolSpec{"copy_path",
                         "Copy a file or directory inside the workspace. Requires approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"from":{"type":"string","description":"Source path relative to the workspace root."},"to":{"type":"string","description":"Destination path relative to the workspace root."},"recursive":{"type":"boolean","description":"Allow copying a directory recursively. Default false."},"overwrite":{"type":"boolean","description":"Replace an existing destination. Default false."}},"required":["from","to"]})")},
        domain::ToolSpec{"archive_extract",
                         "Extract a ZIP archive into a workspace directory. Requires approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"archive":{"type":"string","description":"ZIP file path relative to the workspace root."},"destination":{"type":"string","description":"Destination directory relative to the workspace root."},"overwrite":{"type":"boolean","description":"Overwrite existing files. Default false."}},"required":["archive","destination"]})")},
        domain::ToolSpec{"http_fetch",
                         "Fetch an HTTP or HTTPS URL without following redirects. Private and loopback hosts are blocked. Requires approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"url":{"type":"string","description":"HTTP or HTTPS URL."},"method":{"type":"string","description":"GET or HEAD. Default GET."},"max_bytes":{"type":"integer","description":"Maximum response body size. Default 1MB, max 4MB."},"timeout_seconds":{"type":"integer","description":"Request timeout in seconds. Default 30, max 120."}},"required":["url"]})")},
        domain::ToolSpec{"git_status",
                         "Show git status for the workspace. Read-only.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"path":{"type":"string","description":"Optional path relative to the workspace root."}}})")},
        domain::ToolSpec{"git_diff",
                         "Show git diff for the workspace. Read-only.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"path":{"type":"string","description":"Optional path relative to the workspace root."},"staged":{"type":"boolean","description":"Show staged changes. Default false."},"stat":{"type":"boolean","description":"Show diffstat instead of full diff. Default false."}}})")},
        domain::ToolSpec{"ssh_list_hosts",
                         "List configured SSH hosts. Use the returned id with ssh_exec.",
                         core::Json::parse(R"({"type":"object","properties":{}})")},
        domain::ToolSpec{"ssh_port_forward",
                         "Start, list or stop a local TCP forwarding through a configured SSH host. Requires approval. Returns a local 127.0.0.1 port.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"action":{"type":"string","enum":["start","list","stop"],"description":"Forward action. Default start."},"host":{"type":"string","description":"SSH host id from ssh_list_hosts."},"remote_host":{"type":"string","description":"Remote target host. Default 127.0.0.1."},"remote_port":{"type":"integer","description":"Remote target port."},"local_port":{"type":"integer","description":"Local loopback port, 0 for an ephemeral port."},"forward_id":{"type":"string","description":"Forward id for stop."}}})")},
        domain::ToolSpec{"ssh_exec",
                         "Run a non-interactive command on a configured SSH host. Requires approval. Use ssh_list_hosts for host ids.",
                         core::Json::parse(
                                 R"({"type":"object","properties":{"host":{"type":"string","description":"SSH host id from ssh_list_hosts."},"command":{"type":"string","description":"Remote command to execute."},"workdir":{"type":"string","description":"Remote working directory. In a remote workspace, relative paths resolve against its root."},"login_shell":{"type":"boolean","description":"Run through bash -lc to load login environment. Default false."},"timeout_seconds":{"type":"integer","description":"Command timeout in seconds, 1-600. Default 300."}},"required":["host","command"]})")},
        domain::ToolSpec{"sftp_list",
                         "List a remote directory over SFTP. Use ssh_list_hosts for host ids.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"host":{"type":"string"},"path":{"type":"string"}},"required":["host","path"]})")},
        domain::ToolSpec{"sftp_stat",
                         "Show remote file or directory metadata over SFTP.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"host":{"type":"string"},"path":{"type":"string"}},"required":["host","path"]})")},
        domain::ToolSpec{"sftp_read",
                         "Read a remote text file over SFTP. offset is a byte offset; limit is bytes, max 2MB.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"host":{"type":"string"},"path":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":["host","path"]})")},
        domain::ToolSpec{"sftp_write",
                         "Create or overwrite a remote text file over SFTP. Requires approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"host":{"type":"string"},"path":{"type":"string"},"content":{"type":"string"}},"required":["host","path","content"]})")},
        domain::ToolSpec{"sftp_edit",
                         "Replace exact text in a remote file over SFTP. Requires approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"host":{"type":"string"},"path":{"type":"string"},"old_string":{"type":"string"},"new_string":{"type":"string"},"replace_all":{"type":"boolean"}},"required":["host","path","old_string","new_string"]})")},
        domain::ToolSpec{"sftp_mkdir",
                         "Create a remote directory over SFTP. Requires approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"host":{"type":"string"},"path":{"type":"string"}},"required":["host","path"]})")},
        domain::ToolSpec{"sftp_remove",
                         "Remove a remote file or empty directory over SFTP. Requires approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"host":{"type":"string"},"path":{"type":"string"}},"required":["host","path"]})")},
        domain::ToolSpec{"sftp_rename",
                         "Rename or move a remote path over SFTP. Requires approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"host":{"type":"string"},"from":{"type":"string"},"to":{"type":"string"}},"required":["host","from","to"]})")},
        domain::ToolSpec{"sftp_upload",
                         "Upload a workspace file to a remote host over SFTP. Requires approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"host":{"type":"string"},"local_path":{"type":"string"},"remote_path":{"type":"string"}},"required":["host","local_path","remote_path"]})")},
        domain::ToolSpec{"sftp_download",
                         "Download a remote file into the workspace over SFTP. Requires approval.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"host":{"type":"string"},"remote_path":{"type":"string"},"local_path":{"type":"string"}},"required":["host","remote_path","local_path"]})")},
        domain::ToolSpec{"run_command",
                         "Run a shell command in the workspace root. Requires user approval. Set timeout_seconds for every call. Use the shell field to choose a shell; if omitted, the default shell is used.",
                         runCommandParameters()},
        domain::ToolSpec{"list_jobs",
                         "List background jobs with status and recent command information.",
                         core::Json::parse(R"({"type":"object","properties":{}})")},
        domain::ToolSpec{"job_output",
                         "Read a background job's output. Use wait_seconds to follow until done; use offset with the returned output_bytes for incremental polling.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"job_id":{"type":"string","description":"Job id returned by run_command run_in_background or list_jobs."},"wait_seconds":{"type":"integer","description":"Wait up to this many seconds for completion. Default 0, max 300."},"offset":{"type":"integer","description":"Skip this many bytes from the start of the captured output. Use output_bytes from a previous call for incremental follow-up."},"tail_lines":{"type":"integer","description":"Return only the last N lines (1-1000). Default 0 returns everything after offset."}},"required":["job_id"]})")},
        domain::ToolSpec{"kill_job",
                         "Stop a running background job.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"job_id":{"type":"string","description":"Job id to stop."}},"required":["job_id"]})")},
        domain::ToolSpec{"save_memory",
                         "Append a durable note to the user's long-term memory. Use for stable preferences, decisions, and facts worth recalling later. Do not store transient details.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"content":{"type":"string","description":"Memory entry to append."}},"required":["content"]})")},
        domain::ToolSpec{"search_memory",
                         "Search the user's long-term memory file.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"query":{"type":"string","description":"Case-insensitive text to find."},"max_results":{"type":"integer","description":"Maximum matching lines. Default 20, max 50."}},"required":["query"]})")},
        domain::ToolSpec{"load_skill",
                         "Load the full SKILL.md instructions for an available skill. Call this before following a matching skill.",
                         core::Json::parse(
                             R"({"type":"object","properties":{"name":{"type":"string","description":"Exact skill name from the available skills list."}},"required":["name"]})")},
    };
}

std::string builtinCategory(const std::string& name) {
    if (name == "list_dir" || name == "read_file" || name == "search" ||
        name == "glob" || name == "write_file" || name == "edit_file" ||
        name == "file_info" || name == "delete_path" || name == "move_path" ||
        name == "copy_path" || name == "archive_extract" ||
        name == "file_outline") {
        return "文件与归档";
    }
    if (name == "list_shells" || name == "run_command" || name == "list_jobs" ||
        name == "job_output" || name == "kill_job") {
        return "命令与任务";
    }
        if (name == "ssh_list_hosts" || name == "ssh_port_forward" ||
            name == "ssh_exec" || name.rfind("sftp_", 0) == 0) {
            return "远程运维";
        }
    if (name == "http_fetch") return "网络";
    if (name == "git_status" || name == "git_diff") return "版本控制";
    if (name == "current_datetime") return "系统";
    if (name == "save_memory" || name == "search_memory" ||
        name == "load_skill") {
        return "记忆与技能";
    }
    return "其他";
}

}  // namespace

ToolRegistry::ToolRegistry() {
    for (auto& spec : builtinSchemas()) {
        if (spec.name == "list_shells") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json&, ToolContext& context) -> ToolResult {
                         std::string output = "default: " + context.shell.kind() + "\n";
                         output += "available: ";
                         const auto shells = ShellService::availableShells();
                         for (size_t i = 0; i < shells.size(); ++i) {
                             if (i != 0) output += ", ";
                             output += shells[i];
                         }
                         output += "\n";
                         return {true, std::move(output)};
                     },
                     {}});
            continue;
        }
        if (spec.name == "current_datetime") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json&, ToolContext&) -> ToolResult {
                         const std::time_t now = std::time(nullptr);
                         std::tm local{};
                         std::tm utc{};
                         localtime_s(&local, &now);
                         gmtime_s(&utc, &now);
                         TIME_ZONE_INFORMATION zone{};
                         const DWORD zoneId = ::GetTimeZoneInformation(&zone);
                         int offsetMinutes =
                             -(zone.Bias + (zoneId == TIME_ZONE_ID_DAYLIGHT
                                                ? zone.DaylightBias
                                                : zone.StandardBias));
                         const wchar_t* zoneName =
                             zoneId == TIME_ZONE_ID_DAYLIGHT ? zone.DaylightName
                                                             : zone.StandardName;
                         char localText[32]{};
                         char utcText[32]{};
                         char weekday[32]{};
                         std::strftime(localText, sizeof(localText),
                                       "%Y-%m-%d %H:%M:%S", &local);
                         std::strftime(utcText, sizeof(utcText),
                                       "%Y-%m-%d %H:%M:%S", &utc);
                         std::strftime(weekday, sizeof(weekday), "%A", &local);
                         const char sign = offsetMinutes >= 0 ? '+' : '-';
                         const int absoluteOffset = std::abs(offsetMinutes);
                         char offsetText[8]{};
                         std::snprintf(offsetText, sizeof(offsetText), "%c%02d:%02d",
                                       sign, absoluteOffset / 60, absoluteOffset % 60);
                         std::string output = "local: ";
                         output += localText;
                         if (zoneName != nullptr && *zoneName != L'\0') {
                             output += " (";
                             output += core::toUtf8(zoneName);
                             output += ", UTC";
                             output += offsetText;
                             output += ")";
                         } else {
                             output += " (UTC";
                             output += offsetText;
                             output += ")";
                         }
                         output += "\nweekday: ";
                         output += weekday;
                         output += "\nutc: ";
                         output += utcText;
                         std::string iso = localText;
                         if (iso.size() > 10) iso[10] = 'T';
                         output += "\niso8601: ";
                         output += iso;
                         output += offsetText;
                         output += "\nunix: ";
                         output += std::to_string(static_cast<long long>(now));
                         return {true, std::move(output)};
                     },
                     {}});
            continue;
        }
        if (spec.name == "ssh_list_hosts") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json&, ToolContext& context) -> ToolResult {
                         if (context.ssh == nullptr) {
                             return {false, "error: SSH is not available"};
                         }
                         const auto hosts = context.ssh->hosts();
                         if (hosts.empty()) return {true, "no SSH hosts configured"};
                         std::string output;
                         for (const auto& host : hosts) {
                             output += host.id + "  " + host.name + "  " + host.user +
                                       "@" + host.host + ":" +
                                       std::to_string(host.port) + "  [" +
                                       (host.auth == "privatekey" ? "privatekey"
                                                                  : "password") +
                                       "]\n";
                         }
                         return {true, std::move(output)};
                     },
                     {}});
            continue;
        }
        if (spec.name == "ssh_port_forward") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         if (context.ssh == nullptr) {
                             return {false, "error: SSH is not available"};
                         }
                         const std::string action =
                             core::lowerAscii(stringArg(args, "action", "start"));
                         if (action == "list") {
                             const auto forwards = context.ssh->portForwards();
                             if (forwards.empty()) {
                                 return {true, "no active SSH port forwards"};
                             }
                             std::string output;
                             for (const auto& item : forwards) {
                                 output += item.id + "  " + item.hostId + "  " +
                                           item.remoteHost + ":" +
                                           std::to_string(item.remotePort) +
                                           " -> 127.0.0.1:" +
                                           std::to_string(item.localPort) + "  [" +
                                           (item.active ? "active" : "stopped") +
                                           "]\n";
                             }
                             return {true, std::move(output)};
                         }
                         if (action == "stop") {
                             const std::string id = stringArg(args, "forward_id");
                             if (id.empty()) {
                                 return {false, "error: forward_id is required"};
                             }
                             std::string error;
                             if (!context.ssh->stopPortForward(id, error)) {
                                 return {false, "error: " + error};
                             }
                             return {true, "port forward stopped: " + id};
                         }
                         if (action != "start") {
                             return {false,
                                     "error: action must be start, list or stop"};
                         }
                         const std::string host = stringArg(args, "host");
                         if (host.empty()) {
                             return {false, "error: host is required"};
                         }
                         const int remotePort = intArg(args, "remote_port", 0);
                         if (remotePort <= 0 || remotePort > 65535) {
                             return {false, "error: remote_port is invalid"};
                         }
                         const int localPort = intArg(args, "local_port", 0);
                         std::string error;
                         const std::string id = context.ssh->startPortForward(
                             host, stringArg(args, "remote_host", "127.0.0.1"),
                             remotePort, localPort, error);
                         if (id.empty()) {
                             return {false, "error: " + error};
                         }
                         const auto forwards = context.ssh->portForwards();
                         int boundPort = localPort;
                         for (const auto& item : forwards) {
                             if (item.id == id) {
                                 boundPort = item.localPort;
                                 break;
                             }
                         }
                         return {true, "port forward started: " + id +
                                            "\nlocal: http://127.0.0.1:" +
                                            std::to_string(boundPort) +
                                            "\nUse ssh_port_forward list/stop to manage it."};
                     },
                     [](const core::Json& args) {
                         return "action: " + stringArg(args, "action", "start") +
                                "\nhost: " + stringArg(args, "host") +
                                "\nremote: " + stringArg(args, "remote_host", "127.0.0.1") +
                                ":" + std::to_string(intArg(args, "remote_port", 0));
                     }});
            continue;
        }
        if (spec.name == "ssh_exec") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         if (context.ssh == nullptr) {
                             return {false, "error: SSH is not available"};
                         }
                         const std::string host = stringArg(args, "host");
                         const std::string command = stringArg(args, "command");
                         if (host.empty() || command.empty()) {
                             return {false, "error: host and command are required"};
                         }
                             const int timeout =
                                 std::max(1, std::min(intArg(args, "timeout_seconds", 300), 600));
                             std::string effective = command;
                             const std::string workdir = stringArg(args, "workdir");
                             std::string error;
                             if (!workdir.empty()) {
                                 std::string resolved = workdir;
                                 if (context.remote != nullptr &&
                                     context.remote->hostId() == host) {
                                     if (!context.remote->resolve(workdir, resolved,
                                                                  error)) {
                                         return {false, "error: " + error};
                                     }
                                 }
                                 effective = "cd -- " + posixQuote(resolved) + " && " +
                                             effective;
                             }
                             if (boolArg(args, "login_shell", false)) {
                                 effective = "bash -lc " + posixQuote(effective);
                             }
                             std::string output;
                             int exitCode = -1;
                              const bool ok = context.ssh->exec(
                                  host, effective, timeout, context.cancelled,
                                  context.onOutput, output, exitCode, error,
                                  SshAccessOrigin::Model);
                         if (!ok) {
                             return {false, "error: " + error};
                         }
                         std::string result = "exit code: " + std::to_string(exitCode) +
                                              "\n" + output;
                         return {true, std::move(result)};
                     },
                     [](const core::Json& args) {
                         return "host: " + stringArg(args, "host") + "\ncommand: " +
                                stringArg(args, "command");
                     }});
            continue;
        }
        if (spec.name == "sftp_list" || spec.name == "sftp_stat" ||
            spec.name == "sftp_read") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [specName = spec.name](const core::Json& args,
                                            ToolContext& context) -> ToolResult {
                         if (context.ssh == nullptr) {
                             return {false, "error: SSH is not available"};
                         }
                         const std::string host = stringArg(args, "host");
                         const std::string path = stringArg(args, "path");
                         if (host.empty() || path.empty()) {
                             return {false, "error: host and path are required"};
                         }
                         std::string output;
                         std::string error;
                          bool ok = false;
                          if (specName == "sftp_list") {
                              ok = context.ssh->sftpList(host, path, output, error,
                                                         SshAccessOrigin::Model);
                          } else if (specName == "sftp_stat") {
                              ok = context.ssh->sftpStat(host, path, output, error,
                                                         SshAccessOrigin::Model);
                          } else {
                              ok = context.ssh->sftpRead(
                                  host, path, intArg(args, "offset", 0),
                                  intArg(args, "limit", 1024 * 1024), output, error,
                                  SshAccessOrigin::Model);
                          }
                         return ok ? ToolResult{true, std::move(output)}
                                   : ToolResult{false, "error: " + error};
                     },
                     [](const core::Json& args) {
                         return "host: " + stringArg(args, "host") + "\npath: " +
                                stringArg(args, "path");
                     }});
            continue;
        }
        if (spec.name == "sftp_write" || spec.name == "sftp_edit") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [specName = spec.name](const core::Json& args,
                                            ToolContext& context) -> ToolResult {
                         if (context.ssh == nullptr) {
                             return {false, "error: SSH is not available"};
                         }
                         const std::string host = stringArg(args, "host");
                         const std::string path = stringArg(args, "path");
                         if (host.empty() || path.empty()) {
                             return {false, "error: host and path are required"};
                         }
                         std::string content = stringArg(args, "content");
                         if (specName == "sftp_edit") {
                             std::string current;
                             std::string error;
                              if (!context.ssh->sftpRead(host, path, 0, 2 * 1024 * 1024,
                                                         current, error,
                                                         SshAccessOrigin::Model)) {
                                 return {false, "error: " + error};
                             }
                             const std::string oldText = stringArg(args, "old_string");
                             const std::string newText = stringArg(args, "new_string");
                             if (oldText.empty()) {
                                 return {false, "error: old_string is required"};
                             }
                             const bool replaceAll = boolArg(args, "replace_all", false);
                             size_t position = current.find(oldText);
                             if (position == std::string::npos) {
                                 return {false, "error: old_string not found"};
                             }
                             do {
                                 current.replace(position, oldText.size(), newText);
                                 if (!replaceAll) break;
                                 position = current.find(oldText, position + newText.size());
                             } while (position != std::string::npos);
                             content = std::move(current);
                         }
                         if (content.size() > 2 * 1024 * 1024) {
                             return {false, "error: content exceeds 2MB"};
                         }
                         std::string error;
                          if (!context.ssh->sftpWrite(host, path, content, error,
                                                      SshAccessOrigin::Model)) {
                             return {false, "error: " + error};
                         }
                         return {true, "written " + std::to_string(content.size()) +
                                           " bytes to " + path};
                     },
                     [specName = spec.name](const core::Json& args) {
                         std::string detail = "host: " + stringArg(args, "host") +
                                              "\npath: " + stringArg(args, "path");
                         if (specName == "sftp_edit") {
                             detail += "\n\n--- old ---\n" +
                                       truncate(stringArg(args, "old_string"), 900) +
                                       "\n\n+++ new +++\n" +
                                       truncate(stringArg(args, "new_string"), 900);
                         } else {
                             detail += "\n\n" + truncate(stringArg(args, "content"), 1800);
                         }
                         return detail;
                     }});
            continue;
        }
        if (spec.name == "sftp_mkdir" || spec.name == "sftp_remove" ||
            spec.name == "sftp_rename") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [specName = spec.name](const core::Json& args,
                                            ToolContext& context) -> ToolResult {
                         if (context.ssh == nullptr) {
                             return {false, "error: SSH is not available"};
                         }
                         const std::string host = stringArg(args, "host");
                         if (host.empty()) return {false, "error: host is required"};
                         std::string error;
                         bool ok = false;
                         if (specName == "sftp_rename") {
                             const std::string from = stringArg(args, "from");
                             const std::string to = stringArg(args, "to");
                             if (from.empty() || to.empty()) {
                                 return {false, "error: from and to are required"};
                             }
                              ok = context.ssh->sftpRename(host, from, to, error,
                                                           SshAccessOrigin::Model);
                          } else {
                              const std::string path = stringArg(args, "path");
                              if (path.empty()) {
                                  return {false, "error: path is required"};
                              }
                              ok = specName == "sftp_mkdir"
                                       ? context.ssh->sftpMkdir(host, path, error,
                                                                SshAccessOrigin::Model)
                                       : context.ssh->sftpRemove(host, path, error,
                                                                SshAccessOrigin::Model);
                          }
                         return ok ? ToolResult{true, "ok"}
                                   : ToolResult{false, "error: " + error};
                     },
                     [](const core::Json& args) {
                         return "host: " + stringArg(args, "host");
                     }});
            continue;
        }
        if (spec.name == "sftp_upload" || spec.name == "sftp_download") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [specName = spec.name](const core::Json& args,
                                            ToolContext& context) -> ToolResult {
                         if (context.ssh == nullptr) {
                             return {false, "error: SSH is not available"};
                         }
                         const std::string host = stringArg(args, "host");
                         const std::string remote =
                             stringArg(args, specName == "sftp_upload" ? "remote_path"
                                                                       : "remote_path");
                         const std::string localText =
                             stringArg(args, specName == "sftp_upload" ? "local_path"
                                                                       : "local_path");
                         if (host.empty() || remote.empty() || localText.empty()) {
                             return {false, "error: host, local_path and remote_path are required"};
                         }
                         std::filesystem::path local;
                         std::string error;
                         if (!context.workspace.resolve(localText,
                                                        specName == "sftp_download",
                                                        local, error)) {
                             return {false, "error: " + error};
                         }
                         const std::string localUtf8 = core::toUtf8(local.wstring());
                         SftpProgressCallback progress;
                         int lastProgress = -1;
                         if (context.onProgress) {
                             progress = [&context, specName,
                                         &lastProgress](uint64_t done,
                                                        uint64_t total) {
                                 const int percent =
                                     total > 0
                                         ? static_cast<int>(done * 100 / total)
                                         : 0;
                                 if (percent != 100 &&
                                     percent / 10 == lastProgress / 10) {
                                     return;
                                 }
                                 lastProgress = percent;
                                 context.onProgress(percent, specName);
                             };
                         }
                          const bool ok =
                              specName == "sftp_upload"
                                  ? context.ssh->sftpUpload(host, localUtf8, remote,
                                                            error, progress,
                                                            SshAccessOrigin::Model, &context.cancelled)
                                  : context.ssh->sftpDownload(host, remote, localUtf8,
                                                              error, progress,
                                                              SshAccessOrigin::Model, &context.cancelled);
                         return ok ? ToolResult{true, "ok: " + localText}
                                   : ToolResult{false, "error: " + error};
                     },
                     [](const core::Json& args) {
                         return "host: " + stringArg(args, "host") + "\nlocal: " +
                                stringArg(args, "local_path") + "\nremote: " +
                                stringArg(args, "remote_path");
                     }});
            continue;
        }
        if (spec.name == "list_jobs") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json&, ToolContext& context) -> ToolResult {
                         if (context.remote != nullptr) {
                             std::string error;
                             const std::string output = context.remote->listJobs(error);
                             return {error.empty(), error.empty()
                                                        ? output
                                                        : "error: " + error};
                         }
                         const auto jobs = JobManager::instance().list();
                         if (jobs.empty()) return {true, "no background jobs"};
                         std::string output;
                         for (auto it = jobs.rbegin(); it != jobs.rend(); ++it) {
                             output += it->id + " [" + jobStatusText(*it) + "] " +
                                       truncate(it->command, 160) + "\n";
                         }
                         return {true, std::move(output)};
                     },
                     {}});
            continue;
        }
        if (spec.name == "job_output") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string id = stringArg(args, "job_id");
                         if (id.empty()) return {false, "error: job_id is required"};
                         if (context.remote != nullptr && id.rfind("r", 0) == 0) {
                             std::string error;
                             const std::string output = context.remote->jobOutput(
                                 id, intArg(args, "wait_seconds", 0),
                                 intArg(args, "offset", 0),
                                 intArg(args, "tail_lines", 0), error,
                                 &context.cancelled);
                             return {error.empty(), error.empty()
                                                        ? output
                                                        : "error: " + error};
                         }
                         JobSnapshot job;
                         if (!JobManager::instance().snapshot(id, job)) {
                             return {false, "error: unknown job: " + id};
                         }
                         const int wait =
                             std::max(0, std::min(intArg(args, "wait_seconds", 0), 300));
                         for (int i = 0; i < wait * 5 && job.running; ++i) {
                             if (context.cancelled.load()) {
                                 return {false, "error: cancelled"};
                             }
                             if (toolTimeExpired(context)) break;
                             std::this_thread::sleep_for(std::chrono::milliseconds(200));
                             JobManager::instance().snapshot(id, job);
                         }
                         const int offset = std::max(0, intArg(args, "offset", 0));
                         const int tail = std::max(0, std::min(
                             intArg(args, "tail_lines", 0), 1000));
                         std::string body = job.output;
                         if (offset > 0) {
                             body = offset < static_cast<int>(body.size())
                                        ? body.substr(static_cast<size_t>(offset))
                                        : std::string();
                         }
                         if (tail > 0) body = tailLines(body, tail);
                         if (body.size() > 12000) body = tailText(body, 12000);
                         std::string output = "job: " + job.id + "\nstatus: " +
                                              jobStatusText(job) + "\ncommand: " +
                                              job.command + "\noutput_bytes: " +
                                              std::to_string(job.output.size()) + "\n\n";
                         output += body;
                         if (body.empty()) output += "(no output yet)";
                         return {true, std::move(output)};
                     },
                     {}});
            continue;
        }
        if (spec.name == "kill_job") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string id = stringArg(args, "job_id");
                         if (id.empty()) return {false, "error: job_id is required"};
                         if (context.remote != nullptr && id.rfind("r", 0) == 0) {
                             std::string error;
                             const std::string output =
                                 context.remote->killJob(id, error);
                             return {error.empty(), error.empty()
                                                        ? output
                                                        : "error: " + error};
                         }
                         std::string killError;
                         if (!JobManager::instance().kill(id, killError)) {
                             return {false, "error: " + killError};
                         }
                         return {true, "job stopped: " + id};
                     },
                     {}});
            continue;
        }
        if (spec.name == "save_memory") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         if (context.memory == nullptr) {
                             return {false, "error: memory is not available"};
                         }
                         const std::string content = stringArg(args, "content");
                         if (content.empty()) return {false, "error: content is required"};
                         std::string error;
                         if (!context.memory->append(content, error)) {
                             return {false, "error: " + error};
                         }
                         return {true, "memory saved"};
                     },
                     {}});
            continue;
        }
        if (spec.name == "search_memory") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         if (context.memory == nullptr) {
                             return {false, "error: memory is not available"};
                         }
                         const std::string query = stringArg(args, "query");
                         if (query.empty()) return {false, "error: query is required"};
                         const auto matches = context.memory->search(
                             query, intArg(args, "max_results", 20));
                         if (matches.empty()) return {true, "no matching memory"};
                         std::string output;
                         for (const auto& line : matches) {
                             if (!output.empty()) output.push_back('\n');
                             output += line;
                         }
                         return {true, std::move(output)};
                     },
                     {}});
            continue;
        }
        if (spec.name == "load_skill") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         if (context.skills == nullptr) {
                             return {false, "error: skills are not available"};
                         }
                         const std::string name = stringArg(args, "name");
                         if (name.empty()) return {false, "error: name is required"};
                         const Skill* skill = context.skills->find(name);
                         if (skill == nullptr) {
                             std::string available;
                             for (const auto& item : context.skills->all()) {
                                 if (!available.empty()) available += ", ";
                                 available += item.name;
                             }
                             return {false, "error: unknown skill '" + name +
                                                "'. available: " + available};
                         }
                         std::string output = "skill: " + skill->name + "\n";
                         output += "path: " + skill->path + "\n\n";
                         output += skill->content;
                         return {true, std::move(output)};
                     },
                     {}});
            continue;
        }
        if (spec.name == "run_command") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string command = stringArg(args, "command");
                         if (command.empty()) return {false, "error: command is required"};
                         if (context.remote != nullptr) {
                             const std::string workdir = core::lowerAscii(
                                 core::trimAscii(stringArg(args, "workdir", "workspace")));
                             std::string directory = context.remote->root();
                             if (workdir == "scratch") {
                                 directory = "/tmp";
                             } else if (workdir != "workspace") {
                                 return {false, "error: workdir must be workspace or scratch"};
                             }
                             if (boolArg(args, "run_in_background", false)) {
                                 std::string error;
                                 const std::string output =
                                     context.remote->startBackground(
                                         command, workdir == "scratch" ? "/tmp"
                                                                       : std::string(),
                                         error, &context.cancelled);
                                 return {error.empty(), error.empty()
                                                            ? output
                                                            : "error: " + error};
                             }
                             const int remaining = remainingToolSeconds(context, 600);
                             if (remaining <= 0) return {false, "error: tool timed out"};
                             const int timeout = std::max(
                                 1, std::min(intArg(args, "timeout_seconds", 60), remaining));
                             const std::string wrapped =
                                 "cd -- " + posixQuote(directory) + " && bash -lc " +
                                 posixQuote(command);
                             std::string output;
                             std::string error;
                             int exitCode = -1;
                             const bool ok = context.ssh == nullptr
                                                 ? false
                                                 : context.ssh->exec(
                                                       context.remote->hostId(), wrapped,
                                                       timeout, context.cancelled,
                                                       context.onOutput, output, exitCode,
                                                       error, SshAccessOrigin::Model);
                             if (!ok) return {false, "error: " + error};
                             return {exitCode == 0,
                                     "remote: " + context.remote->hostId() + ":" +
                                         directory + "\nexit code: " +
                                         std::to_string(exitCode) + "\n" + output};
                         }
                         const std::string requestedShell = core::lowerAscii(
                             core::trimAscii(stringArg(args, "shell")));
                         if (!requestedShell.empty()) {
                             const auto shells = ShellService::availableShells();
                             if (std::find(shells.begin(), shells.end(), requestedShell) ==
                                 shells.end()) {
                                 std::string available;
                                 for (const auto& shell : shells) {
                                     if (!available.empty()) available += ", ";
                                     available += shell;
                                 }
                                 return {false, "error: unknown shell '" + requestedShell +
                                                    "'. available: " + available};
                             }
                         }
                         const ShellService selectedShell =
                             requestedShell.empty()
                                 ? context.shell
                                 : ShellService(requestedShell);
                         const std::string workdir =
                             core::lowerAscii(core::trimAscii(stringArg(args, "workdir", "workspace")));
                         std::wstring workingDirectory = context.workspace.root();
                         if (workdir == "scratch") {
                             if (context.scratchRoot.empty()) {
                                 return {false, "error: scratch directory is unavailable"};
                             }
                             std::error_code ec;
                             std::filesystem::create_directories(context.scratchRoot, ec);
                             if (ec) {
                                 return {false, "error: cannot create scratch directory: " +
                                                    ec.message()};
                             }
                             workingDirectory = context.scratchRoot.wstring();
                         } else if (workdir != "workspace") {
                             return {false, "error: workdir must be workspace or scratch"};
                         }
                         if (boolArg(args, "run_in_background", false)) {
                             std::string jobError;
                             const std::string jobId = selectedShell.startBackground(
                                 workingDirectory, command, jobError);
                             if (jobId.empty()) {
                                 return {false, "error: cannot start background job: " +
                                                    jobError};
                             }
                             return {true, "job started: " + jobId + "\nshell: " +
                                                selectedShell.kind() +
                                                "\nUse job_output to follow it, kill_job to stop it."};
                         }
                         const int remaining = remainingToolSeconds(context, 600);
                         if (remaining <= 0) return {false, "error: tool timed out"};
                         const int requested =
                             std::max(1, std::min(intArg(args, "timeout_seconds", 60), 600));
                         const int waitSeconds =
                             std::max(1, std::min(remaining, requested));
                         std::string jobError;
                         const std::string jobId = selectedShell.startBackground(
                             workingDirectory, command, jobError);
                         if (jobId.empty()) {
                             return {false, "error: cannot start command: " + jobError};
                         }
                         JobSnapshot job;
                         for (int i = 0; i < waitSeconds * 5; ++i) {
                             if (context.cancelled.load()) {
                                 JobManager::instance().kill(jobId, jobError);
                                 return {false, "error: cancelled"};
                             }
                             if (!JobManager::instance().snapshot(jobId, job)) break;
                             if (!job.running) break;
                             std::this_thread::sleep_for(std::chrono::milliseconds(200));
                         }
                         if (job.running) {
                             return {true, "job started: " + jobId + " (auto-backgrounded after " +
                                                std::to_string(waitSeconds) +
                                                "s)\nshell: " + selectedShell.kind() +
                                                "\nUse job_output with wait_seconds to follow it, "
                                                "kill_job to stop it."};
                         }
                         ToolResult out;
                         out.ok = job.status == "completed";
                         out.content = "shell: " + selectedShell.kind() +
                                       "\nexit code: " +
                                       std::to_string(job.exitCode) + "\n";
                         out.content += job.output;
                         return out;
                     },
                     [](const core::Json& args) {
                         const std::string requested = core::lowerAscii(
                             core::trimAscii(stringArg(args, "shell")));
                         std::string shell = requested;
                         if (shell.empty()) {
                             shell = ShellService::defaultKind();
                             if (!shell.empty()) shell += " (default)";
                         }
                         if (shell.empty()) shell = "default";
                         return "shell: " + shell + "\n" +
                                truncate(stringArg(args, "command"), 2000);
                     }});
            continue;
        }
        if (spec.name == "write_file") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string path = stringArg(args, "path");
                          const std::string content = stringArg(args, "content");
                          if (path.empty()) return {false, "error: path is required"};
                          std::string error;
                          std::string output;
                          if (context.checkpoints != nullptr) {
                              context.checkpoints->begin("write_file");
                              if (!snapshotForEdit(context, path, true, error)) {
                                  return {false, "error: cannot create checkpoint: " + error};
                              }
                          }
                          if (context.remote != nullptr) {
                             output = context.remote->writeFile(
                                 path, content, error, &context.cancelled);
                         } else {
                             const Progress progress{&context.cancelled,
                                                     context.deadline};
                             output = context.workspace.writeFile(path, content, error,
                                                                  progress);
                         }
                         return {error.empty(), error.empty() ? std::move(output)
                                                              : "error: " + error};
                     },
                     [](const core::Json& args) {
                         return "path: " + stringArg(args, "path") + "\n\n" +
                                truncate(stringArg(args, "content"), 1800);
                     }});
            continue;
        }
        if (spec.name == "edit_file") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string path = stringArg(args, "path");
                          if (path.empty()) return {false, "error: path is required"};
                          std::string error;
                          std::string output;
                          if (context.checkpoints != nullptr) {
                              context.checkpoints->begin("edit_file");
                              if (!snapshotForEdit(context, path, false, error)) {
                                  return {false, "error: cannot create checkpoint: " + error};
                              }
                          }
                          if (context.remote != nullptr) {
                              output = context.remote->editFile(
                                 path, stringArg(args, "old_string"),
                                 stringArg(args, "new_string"),
                                 boolArg(args, "replace_all", false), error,
                                 &context.cancelled);
                         } else {
                             const Progress progress{&context.cancelled,
                                                     context.deadline};
                             output = context.workspace.editFile(
                                 path, stringArg(args, "old_string"),
                                 stringArg(args, "new_string"),
                                 boolArg(args, "replace_all", false), error, progress);
                         }
                         return {error.empty(), error.empty() ? std::move(output)
                                                              : "error: " + error};
                     },
                     [](const core::Json& args) {
                         return "path: " + stringArg(args, "path") + "\n\n--- old ---\n" +
                                truncate(stringArg(args, "old_string"), 900) +
                                "\n\n+++ new +++\n" +
                                truncate(stringArg(args, "new_string"), 900);
                     }});
            continue;
        }
        if (spec.name == "apply_patch") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         std::vector<PatchEdit> edits;
                         std::string error;
                         if (!parsePatchEdits(args, edits, error)) {
                             return {false, "error: " + error};
                         }
                         std::map<std::string, std::string> contents;
                         std::vector<std::string> order;
                         size_t totalReplaced = 0;
                         for (const auto& edit : edits) {
                             auto found = contents.find(edit.path);
                             if (found == contents.end()) {
                                 std::string bytes;
                                 if (context.remote != nullptr) {
                                     bytes = context.remote->readRaw(
                                         edit.path, error, &context.cancelled);
                                 } else if (!readLocalRaw(context.workspace,
                                                          edit.path, bytes,
                                                          error)) {
                                     return {false, "error: " + error};
                                 }
                                 if (!error.empty()) {
                                     return {false, "error: " + error};
                                 }
                                 if (hasBinaryNul(bytes)) {
                                     return {false, "error: binary file is not supported: " +
                                                        edit.path};
                                 }
                                 found = contents.emplace(edit.path, std::move(bytes)).first;
                                 order.push_back(edit.path);
                             }
                             std::string& content = found->second;
                             size_t replaced = 0;
                             std::string replaceError;
                             if (!core::replaceTextWithLineEndings(
                                     content, edit.oldText, edit.newText,
                                     edit.replaceAll, replaced, replaceError)) {
                                 std::string message =
                                     "error: " + replaceError + " in " + edit.path;
                                 if (replaceError == "old_string was not found") {
                                     message += "\n" +
                                                core::editFailureContext(
                                                    content, edit.oldText);
                                 }
                                 return {false, std::move(message)};
                             }
                             totalReplaced += replaced;
                         }
                         if (context.checkpoints != nullptr) {
                             context.checkpoints->begin("apply_patch");
                             for (const auto& path : order) {
                                 if (!snapshotForEdit(context, path, false, error)) {
                                     return {false,
                                             "error: cannot create checkpoint: " + error};
                                 }
                             }
                         }
                         std::vector<std::string> written;
                         for (const auto& path : order) {
                             const std::string& content = contents[path];
                             bool failed = false;
                             if (context.remote != nullptr) {
                                 const std::string output = context.remote->writeFile(
                                     path, content, error, &context.cancelled);
                                 (void)output;
                                 failed = !error.empty();
                             } else {
                                 const Progress progress{&context.cancelled,
                                                         context.deadline};
                                 const std::string output = context.workspace.writeFile(
                                     path, content, error, progress);
                                 (void)output;
                                 failed = !error.empty();
                             }
                             if (failed) {
                                 // Roll back the files already written so a
                                 // multi-file edit never lands half applied.
                                 std::string rollbackError;
                                 bool rolledBack = false;
                                 if (context.checkpoints != nullptr) {
                                     rolledBack = context.remote != nullptr
                                         ? context.checkpoints->restorePathsRemote(
                                               *context.remote, written, rollbackError,
                                               &context.cancelled)
                                         : context.checkpoints->restorePathsLocal(
                                               context.workspace, written, rollbackError);
                                 }
                                 std::string message = "error: " + error;
                                 if (rolledBack) {
                                     message += "; rolled back " +
                                                std::to_string(written.size()) +
                                                " file(s)";
                                 } else if (!rollbackError.empty()) {
                                     message += "; rollback failed: " + rollbackError +
                                                " (use undo_edit to restore)";
                                 } else {
                                     message +=
                                         "; no checkpoint available, use undo_edit "
                                         "to restore";
                                 }
                                 return {false, std::move(message)};
                             }
                             written.push_back(path);
                         }
                         return {true, "applied " + std::to_string(edits.size()) +
                                            " patch(es), " +
                                            std::to_string(totalReplaced) +
                                            " replacement(s) across " +
                                            std::to_string(order.size()) + " file(s)"};
                     },
                     [](const core::Json& args) {
                         const core::Json* patches = args.find("patches");
                         if (patches == nullptr || !patches->isArray()) {
                             return std::string("patches: invalid");
                         }
                         std::string detail;
                         size_t count = 0;
                         for (const auto& item : patches->array()) {
                             if (count++ >= 6) {
                                 detail += "... more patches\n";
                                 break;
                             }
                             detail += "path: " + stringArg(item, "path") +
                                       "\n--- old ---\n" +
                                       truncate(stringArg(item, "old_string"), 240) +
                                       "\n+++ new +++\n" +
                                       truncate(stringArg(item, "new_string"), 240) +
                                       "\n\n";
                         }
                         return detail;
                     }});
            continue;
        }
        if (spec.name == "undo_edit") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         if (context.checkpoints == nullptr) {
                             return {false, "error: edit checkpoints are not available"};
                         }
                         const int steps = std::max(
                             1, std::min(intArg(args, "steps", 1), 10));
                         if (!context.checkpoints->hasUndo()) {
                             return {false, "error: no checkpoint is available"};
                         }
                         std::string summary;
                         for (int i = 0; i < steps; ++i) {
                             std::string one;
                             std::string error;
                             const bool ok =
                                 context.remote != nullptr
                                     ? context.checkpoints->undoLatestRemote(
                                           *context.remote, one, error,
                                           &context.cancelled)
                                     : context.checkpoints->undoLatestLocal(
                                           context.workspace, one, error,
                                           &context.cancelled);
                             if (!ok) {
                                 if (!summary.empty()) summary += "\n";
                                 summary += "error: " + error;
                                 return {false, summary};
                             }
                             if (!summary.empty()) summary += "\n";
                             summary += one;
                             if (!context.checkpoints->hasUndo()) break;
                         }
                         return {true, summary};
                     },
                     [](const core::Json& args) {
                         return "steps: " +
                                std::to_string(std::max(
                                    1, std::min(intArg(args, "steps", 1), 10)));
                     }});
            continue;
        }
        if (spec.name == "file_info") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string path = stringArg(args, "path");
                         if (path.empty()) return {false, "error: path is required"};
                         if (context.remote != nullptr) {
                             std::string error;
                             const std::string output =
                                 context.remote->fileInfo(path, error);
                             return {error.empty(), error.empty()
                                                        ? output
                                                        : "error: " + error};
                         }
                         std::filesystem::path target;
                         std::string error;
                         if (!context.workspace.resolve(path, false, target, error)) {
                             return {false, "error: " + error};
                         }
                         std::error_code ec;
                         const auto status = std::filesystem::symlink_status(target, ec);
                         if (ec || !std::filesystem::exists(status)) {
                             return {false, "error: path does not exist"};
                         }
                         std::string type = "other";
                         if (std::filesystem::is_symlink(status)) type = "symlink";
                         else if (std::filesystem::is_directory(status)) type = "directory";
                         else if (std::filesystem::is_regular_file(status)) type = "file";
                         std::string output = "path: " + path + "\ntype: " + type + "\n";
                         if (std::filesystem::is_regular_file(status)) {
                             const auto size = std::filesystem::file_size(target, ec);
                             if (!ec) output += "size: " + std::to_string(size) + " bytes\n";
                         }
                         const auto modified = std::filesystem::last_write_time(target, ec);
                         if (!ec) output += "modified: " + formatFileTime(modified) + "\n";
                         if (std::filesystem::is_symlink(status)) {
                             const auto link = std::filesystem::read_symlink(target, ec);
                             if (!ec) output += "target: " +
                                                 core::toUtf8(link.wstring()) + "\n";
                         }
                         return {true, std::move(output)};
                     },
                     {}});
            continue;
        }
        if (spec.name == "delete_path") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                          const std::string path = stringArg(args, "path");
                          if (path.empty()) return {false, "error: path is required"};
                          if (context.checkpoints != nullptr) {
                              context.checkpoints->begin("delete_path");
                              std::string checkpointError;
                              if (!snapshotForEdit(context, path, false,
                                                   checkpointError)) {
                                  return {false, "error: cannot create checkpoint: " +
                                                     checkpointError};
                              }
                          }
                          if (context.remote != nullptr) {
                              std::string error;
                              const std::string output = context.remote->remove(
                                 path, boolArg(args, "recursive", false), error,
                                 &context.cancelled);
                             return {error.empty(), error.empty()
                                                        ? output
                                                        : "error: " + error};
                         }
                         std::filesystem::path target;
                         std::string error;
                         if (!context.workspace.resolve(path, false, target, error)) {
                             return {false, "error: " + error};
                         }
                         std::filesystem::path root;
                         if (!context.workspace.resolve(".", false, root, error)) {
                             return {false, "error: " + error};
                         }
                         if (samePath(target, root)) {
                             return {false, "error: cannot delete the workspace root"};
                         }
                         std::error_code ec;
                         const auto status = std::filesystem::symlink_status(target, ec);
                         if (ec || !std::filesystem::exists(status)) {
                             return {false, "error: path does not exist"};
                         }
                         if (std::filesystem::is_directory(status) &&
                             !boolArg(args, "recursive", false) &&
                             !std::filesystem::is_empty(target, ec)) {
                             return {false, "error: directory is not empty; use recursive=true"};
                         }
                         if (std::filesystem::is_directory(status) &&
                             boolArg(args, "recursive", false)) {
                             std::filesystem::remove_all(target, ec);
                         } else {
                             std::filesystem::remove(target, ec);
                         }
                         if (ec) return {false, "error: " + ec.message()};
                         return {true, "deleted " + path};
                     },
                     [](const core::Json& args) {
                         return "path: " + stringArg(args, "path") +
                                (boolArg(args, "recursive", false) ? "\nrecursive: true"
                                                                  : "");
                     }});
            continue;
        }
        if (spec.name == "move_path") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string from = stringArg(args, "from");
                         const std::string to = stringArg(args, "to");
                          if (from.empty() || to.empty()) {
                              return {false, "error: from and to are required"};
                          }
                          if (context.checkpoints != nullptr) {
                              context.checkpoints->begin("move_path");
                              std::string checkpointError;
                              if (!snapshotForEdit(context, from, false,
                                                   checkpointError) ||
                                  !snapshotForEdit(context, to, true,
                                                   checkpointError)) {
                                  return {false, "error: cannot create checkpoint: " +
                                                     checkpointError};
                              }
                          }
                          if (context.remote != nullptr) {
                              std::string error;
                              const std::string output = context.remote->move(
                                 from, to, boolArg(args, "overwrite", false), error,
                                 &context.cancelled);
                             return {error.empty(), error.empty()
                                                        ? output
                                                        : "error: " + error};
                         }
                         std::filesystem::path source;
                         std::filesystem::path destination;
                         std::filesystem::path root;
                         std::string error;
                         if (!context.workspace.resolve(from, false, source, error) ||
                             !context.workspace.resolve(to, true, destination, error) ||
                             !context.workspace.resolve(".", false, root, error)) {
                             return {false, "error: " + error};
                         }
                         if (samePath(source, root) || samePath(destination, root)) {
                             return {false, "error: cannot move the workspace root"};
                         }
                         if (pathInside(source, destination)) {
                             return {false, "error: destination is inside the source"};
                         }
                         std::error_code ec;
                         const auto sourceStatus = std::filesystem::symlink_status(source, ec);
                         if (ec || !std::filesystem::exists(sourceStatus)) {
                             return {false, "error: source does not exist"};
                         }
                         const auto destinationStatus =
                             std::filesystem::symlink_status(destination, ec);
                         if (!ec && std::filesystem::exists(destinationStatus)) {
                             if (!boolArg(args, "overwrite", false)) {
                                 return {false, "error: destination already exists"};
                             }
                             std::filesystem::remove_all(destination, ec);
                             if (ec) return {false, "error: " + ec.message()};
                         }
                         std::filesystem::create_directories(destination.parent_path(), ec);
                         if (ec) return {false, "error: " + ec.message()};
                         std::filesystem::rename(source, destination, ec);
                         if (ec) return {false, "error: " + ec.message()};
                         return {true, "moved " + from + " -> " + to};
                     },
                     [](const core::Json& args) {
                         return "from: " + stringArg(args, "from") + "\nto: " +
                                stringArg(args, "to");
                     }});
            continue;
        }
        if (spec.name == "copy_path") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string from = stringArg(args, "from");
                         const std::string to = stringArg(args, "to");
                          if (from.empty() || to.empty()) {
                              return {false, "error: from and to are required"};
                          }
                          if (context.checkpoints != nullptr) {
                              context.checkpoints->begin("copy_path");
                              std::string checkpointError;
                              if (!snapshotForEdit(context, to, true,
                                                   checkpointError)) {
                                  return {false, "error: cannot create checkpoint: " +
                                                     checkpointError};
                              }
                          }
                          if (context.remote != nullptr) {
                              std::string error;
                              const std::string output = context.remote->copy(
                                 from, to, boolArg(args, "recursive", false),
                                 boolArg(args, "overwrite", false), error,
                                 &context.cancelled);
                             return {error.empty(), error.empty()
                                                        ? output
                                                        : "error: " + error};
                         }
                         std::filesystem::path source;
                         std::filesystem::path destination;
                         std::filesystem::path root;
                         std::string error;
                         if (!context.workspace.resolve(from, false, source, error) ||
                             !context.workspace.resolve(to, true, destination, error) ||
                             !context.workspace.resolve(".", false, root, error)) {
                             return {false, "error: " + error};
                         }
                         if (samePath(source, root) || samePath(destination, root)) {
                             return {false, "error: cannot copy the workspace root"};
                         }
                         if (pathInside(source, destination)) {
                             return {false, "error: destination is inside the source"};
                         }
                         std::error_code ec;
                         const auto sourceStatus = std::filesystem::symlink_status(source, ec);
                         if (ec || !std::filesystem::exists(sourceStatus)) {
                             return {false, "error: source does not exist"};
                         }
                         if (std::filesystem::is_directory(sourceStatus) &&
                             !boolArg(args, "recursive", false)) {
                             return {false, "error: source is a directory; use recursive=true"};
                         }
                         const auto destinationStatus =
                             std::filesystem::symlink_status(destination, ec);
                         if (!ec && std::filesystem::exists(destinationStatus)) {
                             if (!boolArg(args, "overwrite", false)) {
                                 return {false, "error: destination already exists"};
                             }
                             std::filesystem::remove_all(destination, ec);
                             if (ec) return {false, "error: " + ec.message()};
                         }
                         std::filesystem::create_directories(destination.parent_path(), ec);
                         if (ec) return {false, "error: " + ec.message()};
                         if (std::filesystem::is_symlink(sourceStatus)) {
                             std::filesystem::copy_symlink(source, destination, ec);
                         } else if (std::filesystem::is_directory(sourceStatus)) {
                             std::filesystem::copy(
                                 source, destination,
                                 std::filesystem::copy_options::recursive |
                                     std::filesystem::copy_options::copy_symlinks,
                                 ec);
                         } else {
                             std::filesystem::copy_file(
                                 source, destination,
                                 std::filesystem::copy_options::none, ec);
                         }
                         if (ec) return {false, "error: " + ec.message()};
                         return {true, "copied " + from + " -> " + to};
                     },
                     [](const core::Json& args) {
                         return "from: " + stringArg(args, "from") + "\nto: " +
                                stringArg(args, "to");
                     }});
            continue;
        }
        if (spec.name == "archive_extract") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string archiveArg = stringArg(args, "archive");
                         const std::string destinationArg =
                             stringArg(args, "destination");
                         if (archiveArg.empty() || destinationArg.empty()) {
                             return {false, "error: archive and destination are required"};
                         }
                         std::filesystem::path archive;
                         std::filesystem::path destination;
                         std::string error;
                         if (!context.workspace.resolve(archiveArg, false, archive, error) ||
                             !context.workspace.resolve(destinationArg, true,
                                                        destination, error)) {
                             return {false, "error: " + error};
                         }
                         std::error_code ec;
                         if (!std::filesystem::is_regular_file(archive, ec) || ec) {
                             return {false, "error: archive is not a file"};
                         }
                          const std::string extension = core::lowerAscii(
                              core::toUtf8(archive.extension().wstring()));
                          if (extension != ".zip") {
                              return {false, "error: only .zip archives are supported"};
                          }
                          if (context.checkpoints != nullptr) {
                              context.checkpoints->begin("archive_extract");
                              if (!snapshotForEdit(context, destinationArg, true,
                                                   error)) {
                                  return {false, "error: cannot create checkpoint: " + error};
                              }
                          }
                          std::filesystem::create_directories(destination, ec);
                         if (ec) return {false, "error: " + ec.message()};
                         const std::wstring script =
                             std::wstring(L"$ErrorActionPreference = 'Stop'\n") +
                             L"Add-Type -AssemblyName System.IO.Compression.FileSystem\n" +
                             L"$archive = " + powerShellQuote(archive.wstring()) + L"\n" +
                             L"$destination = " + powerShellQuote(destination.wstring()) +
                             L"\n$overwrite = " +
                             (boolArg(args, "overwrite", false) ? L"$true" : L"$false") +
                             L"\n$zip = [System.IO.Compression.ZipFile]::OpenRead($archive)\n" +
                             L"try {\n" +
                             L"  $root = [System.IO.Path]::GetFullPath($destination)\n" +
                             L"  $prefix = $root.TrimEnd([System.IO.Path]::DirectorySeparatorChar, [System.IO.Path]::AltDirectorySeparatorChar) + [System.IO.Path]::DirectorySeparatorChar\n" +
                             L"  foreach ($entry in $zip.Entries) {\n" +
                             L"    $name = $entry.FullName.Replace([char]92, [char]47)\n" +
                             L"    if ([System.IO.Path]::IsPathRooted($name) -or $name -match '(^|/)\\.\\.(/|$)') { throw ('unsafe entry: ' + $entry.FullName) }\n" +
                             L"    $target = [System.IO.Path]::GetFullPath([System.IO.Path]::Combine($root, $name))\n" +
                             L"    if (-not $target.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase) -and $target -ne $root) { throw ('unsafe entry: ' + $entry.FullName) }\n" +
                             L"  }\n" +
                             L"  foreach ($entry in $zip.Entries) {\n" +
                             L"    $name = $entry.FullName.Replace([char]92, [char]47)\n" +
                             L"    $target = [System.IO.Path]::GetFullPath([System.IO.Path]::Combine($root, $name))\n" +
                             L"    if ([string]::IsNullOrEmpty($entry.Name)) {\n" +
                             L"      [System.IO.Directory]::CreateDirectory($target) | Out-Null\n" +
                             L"      continue\n" +
                             L"    }\n" +
                             L"    $parent = [System.IO.Path]::GetDirectoryName($target)\n" +
                             L"    [System.IO.Directory]::CreateDirectory($parent) | Out-Null\n" +
                             L"    if (Test-Path -LiteralPath $target) {\n" +
                             L"      if (-not $overwrite) { throw ('destination already exists: ' + $target) }\n" +
                             L"      Remove-Item -LiteralPath $target -Force\n" +
                             L"    }\n" +
                             L"    [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $target, $true)\n" +
                             L"  }\n" +
                             L"} finally { $zip.Dispose() }\n";
                         const int remaining = remainingToolSeconds(context, 120);
                         if (remaining <= 0) return {false, "error: tool timed out"};
                         const int timeout = std::max(
                             1, std::min(intArg(args, "timeout_seconds", 120), remaining));
                         const ShellResult result = context.shell.runProgram(
                             context.workspace.root(), "powershell.exe",
                             {"-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                              "-EncodedCommand", powerShellEncoded(script)},
                             timeout, context.cancelled);
                         if (result.cancelled) return {false, "error: cancelled"};
                         if (result.timedOut) return {false, "error: extraction timed out"};
                         if (result.exitCode != 0) {
                             return {false, "error: extraction failed: " +
                                                truncate(result.output, 2000)};
                         }
                         return {true, "extracted " + archiveArg + " -> " +
                                            destinationArg};
                     },
                     [](const core::Json& args) {
                         return "archive: " + stringArg(args, "archive") +
                                "\ndestination: " + stringArg(args, "destination");
                     }});
            continue;
        }
        if (spec.name == "http_fetch") {
            add(Tool{spec.name, spec.description, spec.parameters, true,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string url = stringArg(args, "url");
                         if (url.empty()) return {false, "error: url is required"};
                         std::string method = stringArg(args, "method", "GET");
                         for (char& c : method) c = static_cast<char>(std::toupper(
                                                       static_cast<unsigned char>(c)));
                         if (method != "GET" && method != "HEAD") {
                             return {false, "error: method must be GET or HEAD"};
                         }
                         const std::wstring wideUrl = core::toWide(url);
                         URL_COMPONENTS components{};
                         components.dwStructSize = sizeof(components);
                         components.dwSchemeLength = static_cast<DWORD>(-1);
                         components.dwHostNameLength = static_cast<DWORD>(-1);
                         components.dwUrlPathLength = static_cast<DWORD>(-1);
                         components.dwExtraInfoLength = static_cast<DWORD>(-1);
                         std::wstring copy = wideUrl;
                         if (!::WinHttpCrackUrl(copy.c_str(), 0, 0, &components)) {
                             return {false, "error: invalid URL"};
                         }
                         if (components.nScheme != INTERNET_SCHEME_HTTP &&
                             components.nScheme != INTERNET_SCHEME_HTTPS) {
                             return {false, "error: only HTTP and HTTPS are allowed"};
                         }
                         const std::wstring host(components.lpszHostName,
                                                 components.dwHostNameLength);
                         std::string hostError;
                         if (privateHttpHost(host, hostError)) {
                             return {false, "error: " + hostError};
                         }
                         const int maxBytes = std::max(
                             1024, std::min(intArg(args, "max_bytes", 1024 * 1024),
                                            4 * 1024 * 1024));
                         const int timeout = std::max(
                             1, std::min(intArg(args, "timeout_seconds", 30), 120));
                         api::HttpRequest request;
                         request.url = wideUrl;
                         request.method = method;
                         request.timeoutMs = timeout * 1000;
                         request.idleTimeoutMs = timeout * 1000;
                         request.followRedirects = false;
                         api::HttpResponse response;
                         std::string error;
                         if (context.httpFactory == nullptr) {
                             return {false, "error: HTTP transport is unavailable"};
                         }
                         auto transport = context.httpFactory->create();
                         transport->setCancellation(&context.cancelled);
                         if (!transport->send(request, response, error)) {
                             return {false, "error: " + error};
                         }
                         if (static_cast<int>(response.body.size()) > maxBytes) {
                             return {false, "error: response body exceeds max_bytes"};
                         }
                         if (hasBinaryNul(response.body)) {
                             return {false, "error: binary response is not supported"};
                         }
                         std::string output = "status: " +
                                              std::to_string(response.status) + "\n";
                         if (!response.contentType.empty()) {
                             output += "content-type: " + response.contentType + "\n";
                         }
                         for (const auto& header : response.headers) {
                             if (core::lowerAscii(header.first) == "location") {
                                 output += "location: " + header.second + "\n";
                                 break;
                             }
                         }
                         output += "\n" + response.body;
                         return {response.status >= 200 && response.status < 400,
                                 std::move(output)};
                     },
                     [](const core::Json& args) {
                         return "url: " + stringArg(args, "url");
                     }});
            continue;
        }
        if (spec.name == "git_status" || spec.name == "git_diff") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [specName = spec.name](const core::Json& args,
                                            ToolContext& context) -> ToolResult {
                         if (context.remote != nullptr) {
                             std::string error;
                             std::string output;
                             if (specName == "git_status") {
                                 output = context.remote->gitStatus(
                                     stringArg(args, "path"), error, &context.cancelled);
                             } else {
                                 output = context.remote->gitDiff(
                                     stringArg(args, "path"),
                                     boolArg(args, "staged", false),
                                     boolArg(args, "stat", false), error,
                                     &context.cancelled);
                             }
                             return {error.empty(), error.empty()
                                                        ? std::move(output)
                                                        : "error: " + error};
                         }
                         std::vector<std::string> arguments = {"--no-pager"};
                         if (specName == "git_status") {
                             arguments.push_back("status");
                             arguments.push_back("--short");
                             arguments.push_back("--branch");
                         } else {
                             arguments.push_back("diff");
                             arguments.push_back("--no-color");
                             arguments.push_back("--no-ext-diff");
                             if (boolArg(args, "staged", false)) {
                                 arguments.push_back("--cached");
                             }
                             if (boolArg(args, "stat", false)) {
                                 arguments.push_back("--stat");
                             }
                         }
                         const std::string path = stringArg(args, "path");
                         if (!path.empty()) {
                             arguments.push_back("--");
                             arguments.push_back(path);
                         }
                         const int remaining = remainingToolSeconds(context, 30);
                         if (remaining <= 0) return {false, "error: tool timed out"};
                         const ShellResult result = context.shell.runProgram(
                             context.workspace.root(), "git", arguments, remaining,
                             context.cancelled);
                         if (result.cancelled) return {false, "error: cancelled"};
                         if (result.timedOut) return {false, "error: git timed out"};
                         std::string output =
                             "exit code: " + std::to_string(result.exitCode) + "\n" +
                             truncate(result.output, 2 * 1024 * 1024);
                         return {result.exitCode == 0, std::move(output)};
                     },
                     [](const core::Json& args) {
                         return "path: " + stringArg(args, "path");
                     }});
            continue;
        }
        if (spec.name == "read_file") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string path = stringArg(args, "path");
                         if (path.empty()) return {false, "error: path is required"};
                         std::string error;
                         std::string output;
                         if (context.remote != nullptr) {
                             output = context.remote->readFile(
                                 path, intArg(args, "offset", 1),
                                 intArg(args, "limit", kDefaultReadLines), error,
                                 &context.cancelled);
                         } else {
                             const Progress progress{&context.cancelled,
                                                     context.deadline};
                             output = context.workspace.readFile(
                                 path, intArg(args, "offset", 1),
                                 intArg(args, "limit", kDefaultReadLines), error,
                                 progress);
                         }
                         if (!error.empty()) return {false, "error: " + error};
                         if (output.size() > kMaxReadOutputBytes) {
                             output = truncate(output, kMaxReadOutputBytes);
                             output += "\n... (read_file truncated at 256KB; use "
                                      "offset to continue)\n";
                         }
                         return {true, std::move(output)};
                     },
                     {}});
            continue;
        }
        if (spec.name == "file_outline") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string path = stringArg(args, "path");
                         if (path.empty()) return {false, "error: path is required"};
                         const int maxEntries =
                             std::max(10, std::min(intArg(args, "max_entries", 200), 1000));
                         std::string error;
                         std::string output;
                         if (context.remote != nullptr) {
                             output = context.remote->outlineFile(
                                 path, maxEntries, error, &context.cancelled);
                         } else {
                             const Progress progress{&context.cancelled,
                                                     context.deadline};
                             output = context.workspace.outlineFile(
                                 path, maxEntries, error, progress);
                         }
                         if (!error.empty()) return {false, "error: " + error};
                         return {true, "===== " + path + " =====\n" + output};
                     },
                     [](const core::Json& args) {
                         return "path: " + stringArg(args, "path");
                     }});
            continue;
        }
        if (spec.name == "read_files") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const core::Json* paths = args.find("paths");
                         if (paths == nullptr || !paths->isArray() ||
                             paths->array().empty()) {
                             return {false, "error: paths must be a non-empty array"};
                         }
                         const int offset = std::max(1, intArg(args, "offset", 1));
                         const size_t maxFiles = 12;
                         const int explicitLimit = intArg(args, "limit", 0);
                         const int totalBudget =
                             std::max(120, std::min(intArg(args, "lines", 3000), 6000));
                         const int requestedFiles = static_cast<int>(
                             std::min<size_t>(paths->array().size(), maxFiles));
                         const int limit =
                             explicitLimit > 0
                                 ? std::max(1, std::min(explicitLimit, kMaxReadLines))
                                 : std::max(80, totalBudget /
                                                    std::max(1, requestedFiles));
                         std::string output;
                         bool failed = false;
                         size_t count = 0;
                         for (const auto& item : paths->array()) {
                             if (count++ >= maxFiles) {
                                 output += "... (file limit reached)\n";
                                 break;
                             }
                             if (!item.isString()) {
                                 output += "error: path must be a string\n";
                                 failed = true;
                                 continue;
                             }
                             const std::string path = item.string();
                             output += "===== " + path + " =====\n";
                             std::string error;
                             std::string body;
                             if (context.remote != nullptr) {
                                 body = context.remote->readFile(
                                     path, offset, limit, error, &context.cancelled);
                             } else {
                                 const Progress progress{&context.cancelled,
                                                         context.deadline};
                                 body = context.workspace.readFile(path, offset, limit,
                                                                   error, progress);
                             }
                             if (!error.empty()) {
                                 output += "error: " + error + "\n";
                                 failed = true;
                             } else {
                                 output += body;
                                 if (body.empty() || body.back() != '\n') output += "\n";
                             }
                             if (output.size() >= kMaxReadOutputBytes) {
                                 output += "\n... (read_files truncated at 256KB; "
                                          "use read_file with offset/limit for the "
                                          "rest of the files)\n";
                                 break;
                             }
                         }
                         return {!failed, std::move(output)};
                     },
                     [](const core::Json& args) {
                         const core::Json* paths = args.find("paths");
                         return "files: " +
                                std::to_string(paths != nullptr && paths->isArray()
                                                   ? paths->array().size()
                                                   : 0);
                     }});
            continue;
        }
        if (spec.name == "list_dir") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         std::string error;
                         std::string output;
                         if (context.remote != nullptr) {
                             output = context.remote->listDir(
                                 stringArg(args, "path", "."), error,
                                 &context.cancelled);
                         } else {
                             const Progress progress{&context.cancelled,
                                                     context.deadline};
                             output = context.workspace.listDir(
                                 stringArg(args, "path", "."), error, progress);
                         }
                         return {error.empty(), error.empty() ? std::move(output)
                                                              : "error: " + error};
                     },
                     {}});
            continue;
        }
        if (spec.name == "search") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string pattern = stringArg(args, "pattern");
                         if (pattern.empty()) return {false, "error: pattern is required"};
                         std::string error;
                         std::string output;
                         if (context.remote != nullptr) {
                             output = context.remote->search(
                                 pattern, stringArg(args, "path", "."),
                                 stringArg(args, "include"),
                                  intArg(args, "max_results", 100),
                                  boolArg(args, "ignore_case", false), error,
                                  &context.cancelled, intArg(args, "context", 0));
                          } else {
                              const Progress progress{&context.cancelled,
                                                      context.deadline};
                              std::vector<std::string> files;
                              const bool useGit = localGitFiles(context, files);
                              output = context.workspace.search(
                                  pattern, stringArg(args, "path", "."),
                                  stringArg(args, "include"),
                                  intArg(args, "max_results", 100),
                                  boolArg(args, "ignore_case", false), error, progress,
                                  useGit ? &files : nullptr,
                                  intArg(args, "context", 0));
                          }
                         return {error.empty(), error.empty() ? std::move(output)
                                                              : "error: " + error};
                     },
                     {}});
            continue;
        }
        if (spec.name == "glob") {
            add(Tool{spec.name, spec.description, spec.parameters, false,
                     [](const core::Json& args, ToolContext& context) -> ToolResult {
                         const std::string pattern = stringArg(args, "pattern");
                         if (pattern.empty()) return {false, "error: pattern is required"};
                         std::string error;
                         std::string output;
                         if (context.remote != nullptr) {
                             output = context.remote->glob(
                                 pattern, stringArg(args, "path", "."), error,
                                 &context.cancelled);
                          } else {
                              const Progress progress{&context.cancelled,
                                                      context.deadline};
                              std::vector<std::string> files;
                              const bool useGit = localGitFiles(context, files);
                              output = context.workspace.glob(
                                  pattern, stringArg(args, "path", "."), error,
                                  progress, useGit ? &files : nullptr);
                          }
                         return {error.empty(), error.empty() ? std::move(output)
                                                              : "error: " + error};
                     },
                     {}});
            continue;
        }
    }
    registerProfessionalTools(*this);
    registerComputerTools(*this);
    registerPlanTools(*this);
}

namespace {

struct PluginDefinition {
    std::string name;
    bool useExec = false;
    std::string command;
    std::vector<std::string> execArgs;
    std::string workingDirectory = ".";
    int timeoutSeconds = 60;
};

std::string jsonValueToString(const core::Json& value) {
    if (value.isString()) return value.string();
    if (value.isBool()) return value.boolean() ? "true" : "false";
    if (value.isNull()) return {};
    return value.dump();
}

bool validPluginName(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    for (const unsigned char c : name) {
        if (!(std::isalnum(c) != 0 || c == '_' || c == '-')) return false;
    }
    return true;
}

bool quoteShellValue(const std::string& value, const std::string& kind, std::string& out,
                     std::string& error) {
    if (kind == "pwsh" || kind == "powershell") {
        out.clear();
        out.reserve(value.size() + 2);
        out.push_back('\'');
        for (const char c : value) {
            if (c == '\'') {
                out += "''";
            } else {
                out.push_back(c);
            }
        }
        out.push_back('\'');
        return true;
    }
    if (value.find_first_of("\"\r\n%!") != std::string::npos) {
        error = "argument contains unsupported characters for cmd";
        return false;
    }
    out = "\"" + value + "\"";
    return true;
}

bool interpolateTemplate(const std::string& templ, const core::Json& args,
                         const std::string& shellKind, bool quote, std::string& out,
                         std::string& error) {
    out.clear();
    out.reserve(templ.size() + 32);
    size_t index = 0;
    while (index < templ.size()) {
        const size_t start = templ.find("{{", index);
        if (start == std::string::npos) {
            out.append(templ, index, std::string::npos);
            return true;
        }
        out.append(templ, index, start - index);
        const size_t end = templ.find("}}", start + 2);
        if (end == std::string::npos) {
            error = "unterminated placeholder";
            return false;
        }
        const std::string key = templ.substr(start + 2, end - start - 2);
        std::string value;
        if (const core::Json* found = args.find(key)) {
            value = jsonValueToString(*found);
        }
        if (quote) {
            std::string quoted;
            if (!quoteShellValue(value, shellKind, quoted, error)) return false;
            out += quoted;
        } else {
            out += value;
        }
        index = end + 2;
    }
    return true;
}

}  // namespace
ToolRegistry& ToolRegistry::instance() {
    static ToolRegistry registry;
    return registry;
}

void ToolRegistry::add(Tool tool) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (tool.name.empty() || !tool.handler) return;
    if (tool.pack.empty()) tool.pack = "core";
    if (tool.source == "builtin" &&
        (tool.name == "ssh_list_hosts" || tool.name == "ssh_port_forward" ||
         tool.name == "ssh_exec" || tool.name == "ssh_inspect" ||
         tool.name == "ssh_service_action" ||
         tool.name.rfind("sftp_", 0) == 0)) {
        tool.pack = "remote";
    }
    if (tool.category.empty()) {
        if (tool.source == "builtin") {
            tool.category = builtinCategory(tool.name);
        } else if (tool.source == "plugin") {
            tool.category = "插件";
        } else if (tool.source == "mcp") {
            tool.category = "MCP";
        } else {
            tool.category = "其他";
        }
    }
    const auto found = index_.find(tool.name);
    if (found != index_.end()) {
        tools_[found->second] = std::move(tool);
    } else {
        index_.emplace(tool.name, tools_.size());
        tools_.push_back(std::move(tool));
    }
    schemasDirty_ = true;
}

void ToolRegistry::removeSource(const std::string& source) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    tools_.erase(std::remove_if(tools_.begin(), tools_.end(),
                                [&](const Tool& tool) { return tool.source == source; }),
                 tools_.end());
    index_.clear();
    for (size_t i = 0; i < tools_.size(); ++i) index_[tools_[i].name] = i;
    schemasDirty_ = true;
}

void ToolRegistry::rebuildSchemas() const {
    schemas_.clear();
    schemas_.reserve(tools_.size());
    for (const auto& tool : tools_) {
        if (!tool.enabled) continue;
        schemas_.push_back(domain::ToolSpec{tool.name, tool.description, tool.parameters});
    }
    schemasDirty_ = false;
}

std::vector<domain::ToolSpec> ToolRegistry::schemas() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (schemasDirty_) rebuildSchemas();
    return schemas_;
}

std::vector<Tool> ToolRegistry::tools() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return tools_;
}

std::optional<Tool> ToolRegistry::find(const std::string& name) const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const auto found = index_.find(name);
    if (found == index_.end()) return std::nullopt;
    return tools_[found->second];
}

ToolResult ToolRegistry::execute(const std::string& name, const std::string& arguments,
                                 ToolContext& context) const {
    Tool tool;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        const auto found = index_.find(name);
        if (found == index_.end()) return {false, "error: unknown tool '" + name + "'"};
        tool = tools_[found->second];
    }
    if (!tool.enabled) return {false, "error: tool is disabled"};
    if (toolTimeExpired(context)) return {false, "error: tool timed out"};
    std::string error;
    const core::Json parsed = parseArguments(arguments, error);
    if (!error.empty()) return {false, "error: " + error};
    const bool workspaceWrite =
        name == "write_file" || name == "edit_file" || name == "delete_path" ||
        name == "move_path" || name == "copy_path" || name == "archive_extract";
    std::unique_lock<std::mutex> workspaceLock;
    if (workspaceWrite && context.workspaceMutex != nullptr) {
        workspaceLock = std::unique_lock<std::mutex>(*context.workspaceMutex);
        if (toolTimeExpired(context)) return {false, "error: tool timed out"};
    }
    return tool.handler(parsed, context);
}

void ToolRegistry::setEnabled(const std::string& name, bool enabled) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const auto found = index_.find(name);
    if (found == index_.end()) return;
    tools_[found->second].enabled = enabled;
    schemasDirty_ = true;
}

bool ToolRegistry::needsApproval(const std::string& name) const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const auto found = index_.find(name);
    return found != index_.end() && tools_[found->second].needsApproval;
}

void ToolRegistry::setNeedsApproval(const std::string& name, bool needsApproval) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const auto found = index_.find(name);
    if (found == index_.end()) return;
    tools_[found->second].needsApproval = needsApproval;
}

void ToolRegistry::resetSettingsToDefaults() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    for (auto& tool : tools_) {
        tool.enabled = true;
        tool.needsApproval = tool.defaultNeedsApproval;
    }
    schemasDirty_ = true;
}

std::string ToolRegistry::approvalDetail(const std::string& name,
                                         const std::string& arguments) const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const auto found = index_.find(name);
    std::string error;
    const core::Json parsed = parseArguments(arguments, error);
    if (!error.empty()) return truncate(arguments, 2400);
    if (found != index_.end()) {
        const Tool& tool = tools_[found->second];
        if (tool.detailBuilder) return truncate(tool.detailBuilder(parsed), 2400);
    }
    return truncate(arguments, 2400);
}

PluginLoadReport ToolRegistry::loadPlugins(const std::vector<std::wstring>& paths) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    clearPlugins();
    PluginLoadReport report;
    for (const auto& path : paths) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) continue;
        const std::string display = core::toUtf8(path);
        std::ifstream input(std::filesystem::path(path), std::ios::binary);
        if (!input) {
            report.errors.push_back(display + ": cannot open file");
            continue;
        }
        std::ostringstream buffer;
        buffer << input.rdbuf();
        std::string parseError;
        const core::Json root = core::Json::parse(buffer.str(), &parseError);
        if (!parseError.empty()) {
            report.errors.push_back(display + ": " + parseError);
            continue;
        }
        const core::Json* tools = root.find("tools");
        if (tools == nullptr || !tools->isArray()) {
            report.errors.push_back(display + ": missing 'tools' array");
            continue;
        }
        for (size_t index = 0; index < tools->array().size(); ++index) {
            const core::Json& entry = tools->array()[index];
            const std::string prefix = display + " tool[" + std::to_string(index) + "]: ";
            if (!entry.isObject()) {
                report.errors.push_back(prefix + "entry must be an object");
                continue;
            }
            const std::string name = stringArg(entry, "name");
            if (!validPluginName(name)) {
                report.errors.push_back(prefix + "invalid name");
                continue;
            }
            const auto existing = index_.find(name);
            if (existing != index_.end() && tools_[existing->second].source != "plugin") {
                report.errors.push_back(prefix + "conflicts with builtin tool");
                continue;
            }
            const core::Json* exec = entry.find("exec");
            const core::Json* command = entry.find("command");
            if ((exec != nullptr) == (command != nullptr)) {
                report.errors.push_back(prefix + "specify exactly one of 'exec' or 'command'");
                continue;
            }
            auto definition = std::make_shared<PluginDefinition>();
            definition->name = name;
            if (exec != nullptr) {
                if (!exec->isArray() || exec->array().empty()) {
                    report.errors.push_back(prefix + "'exec' must be a non-empty array");
                    continue;
                }
                bool valid = true;
                for (const auto& item : exec->array()) {
                    if (!item.isString()) {
                        valid = false;
                        break;
                    }
                    definition->execArgs.push_back(item.string());
                }
                if (!valid) {
                    report.errors.push_back(prefix + "'exec' must contain strings only");
                    continue;
                }
                definition->useExec = true;
            } else {
                if (!command->isString() || command->string().empty()) {
                    report.errors.push_back(prefix + "'command' must be a non-empty string");
                    continue;
                }
                definition->command = command->string();
            }
            core::Json parameters;
            if (const core::Json* value = entry.find("parameters"); value != nullptr) {
                if (!value->isObject()) {
                    report.errors.push_back(prefix + "'parameters' must be an object");
                    continue;
                }
                parameters = *value;
            } else {
                parameters = core::Json::makeObject();
                parameters.set("type", core::Json("object"));
                parameters.set("properties", core::Json::makeObject());
            }
            definition->workingDirectory = stringArg(entry, "working_directory", ".");
            definition->timeoutSeconds =
                std::max(1, std::min(intArg(entry, "timeout_seconds", 60), 600));
            bool needsApproval = true;
            if (const core::Json* approval = entry.find("needs_approval");
                approval != nullptr && approval->isBool()) {
                needsApproval = approval->boolean(true);
            }

            Tool tool;
            tool.name = name;
            tool.description = stringArg(entry, "description", "Plugin tool: " + name);
            tool.parameters = parameters;
            tool.needsApproval = needsApproval;
            tool.defaultNeedsApproval = needsApproval;
            tool.source = "plugin";
            tool.handler = [definition](const core::Json& args, ToolContext& context) -> ToolResult {
                std::string error;
                std::filesystem::path workingDirectory;
                if (!context.workspace.resolve(definition->workingDirectory, false,
                                               workingDirectory, error)) {
                    return {false, "error: " + error};
                }
                if (definition->useExec) {
                    std::vector<std::string> resolved;
                    resolved.reserve(definition->execArgs.size());
                    for (const auto& item : definition->execArgs) {
                        std::string value;
                        if (!interpolateTemplate(item, args, context.shell.kind(), false, value,
                                                 error)) {
                            return {false, "error: " + error};
                        }
                        resolved.push_back(std::move(value));
                    }
                    if (resolved.empty()) return {false, "error: exec is empty"};
                    std::string program = resolved.front();
                    std::vector<std::string> arguments;
                    arguments.reserve(resolved.size() - 1);
                    for (size_t i = 1; i < resolved.size(); ++i) {
                        arguments.push_back(std::move(resolved[i]));
                    }
                    const int remaining =
                        remainingToolSeconds(context, definition->timeoutSeconds);
                    if (remaining <= 0) return {false, "error: tool timed out"};
                    const int timeout = std::min(definition->timeoutSeconds, remaining);
                    const ShellResult result = context.shell.runProgram(
                        workingDirectory.wstring(), program, arguments,
                        timeout, context.cancelled);
                    ToolResult out;
                    out.ok = result.exitCode >= 0 && !result.cancelled;
                    out.content = "exit code: " + std::to_string(result.exitCode) + "\n" +
                                  result.output;
                    return out;
                }
                std::string resolved;
                if (!interpolateTemplate(definition->command, args, context.shell.kind(), true,
                                         resolved, error)) {
                    return {false, "error: " + error};
                }
                const int remaining =
                    remainingToolSeconds(context, definition->timeoutSeconds);
                if (remaining <= 0) return {false, "error: tool timed out"};
                const int timeout = std::min(definition->timeoutSeconds, remaining);
                const ShellResult result = context.shell.run(
                    workingDirectory.wstring(), resolved, timeout,
                    context.cancelled);
                ToolResult out;
                out.ok = result.exitCode >= 0 && !result.cancelled;
                out.content = "exit code: " + std::to_string(result.exitCode) + "\n" +
                              result.output;
                return out;
            };
            tool.detailBuilder = [definition](const core::Json& args) {
                std::string error;
                if (definition->useExec) {
                    std::string line;
                    for (size_t i = 0; i < definition->execArgs.size(); ++i) {
                        std::string value;
                        interpolateTemplate(definition->execArgs[i], args, "", false, value,
                                            error);
                        if (i != 0) line.push_back(' ');
                        if (value.find(' ') != std::string::npos) {
                            line += "\"" + value + "\"";
                        } else {
                            line += value;
                        }
                    }
                    return "exec: " + line;
                }
                std::string resolved;
                interpolateTemplate(definition->command, args, "", false, resolved, error);
                return "command:\n" + resolved;
            };
            add(std::move(tool));
            ++report.loaded;
        }
    }
    return report;
}

void ToolRegistry::clearPlugins() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    tools_.erase(std::remove_if(tools_.begin(), tools_.end(),
                                [](const Tool& tool) { return tool.source == "plugin"; }),
                 tools_.end());
    index_.clear();
    for (size_t i = 0; i < tools_.size(); ++i) {
        index_[tools_[i].name] = i;
    }
    schemasDirty_ = true;
}
}  // namespace agent
