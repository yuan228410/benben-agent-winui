#include "agent/professional_tools.hpp"

#include "agent/remote_workspace.hpp"
#include "agent/ssh.hpp"
#include "agent/tools.hpp"
#include "core/com_ptr.hpp"
#include "core/json.hpp"
#include "core/strings.hpp"
#include "core/utf8.hpp"

#include <windows.h>
#include <shellapi.h>
#include <wincodec.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace agent {
namespace {

constexpr size_t kMaxToolOutput = 2u * 1024u * 1024u;
constexpr size_t kMaxSmallFile = 4u * 1024u * 1024u;

std::string stringArg(const core::Json& args, const char* key,
                      const std::string& fallback = {}) {
    if (const core::Json* value = args.find(key);
        value != nullptr && value->isString()) {
        return value->string();
    }
    return fallback;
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

std::string truncate(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    std::string out = text.substr(0, limit);
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) {
        out.pop_back();
    }
    out += "\n... (truncated)";
    return out;
}

std::string lower(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

void pushUnique(core::Json& array, const std::string& value) {
    if (value.empty()) return;
    for (const auto& item : array.array()) {
        if (item.isString() && item.string() == value) return;
    }
    array.push(core::Json(value));
}

void addCommand(core::Json& commands, const std::string& name,
                const std::string& command) {
    core::Json* existing = commands.find(name);
    if (existing == nullptr) {
        core::Json list = core::Json::makeArray();
        commands.set(name, std::move(list));
        existing = commands.find(name);
    }
    pushUnique(*existing, command);
}

bool readWorkspaceFile(const ToolContext& context, const std::string& path,
                       size_t maxBytes, std::string& text, std::string& error) {
    std::filesystem::path target;
    if (!context.workspace.resolve(path, false, target, error)) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(target, ec) || ec) {
        error = "path is not a file";
        return false;
    }
    const auto size = std::filesystem::file_size(target, ec);
    if (ec) {
        error = ec.message();
        return false;
    }
    if (size > maxBytes) {
        error = "file is too large";
        return false;
    }
    std::ifstream input(target, std::ios::binary);
    if (!input) {
        error = "cannot open file";
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(input),
                std::istreambuf_iterator<char>());
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    return true;
}

std::string localDate(int offsetDays = 0) {
    const std::time_t now = std::time(nullptr) + static_cast<std::time_t>(offsetDays) * 86400;
    std::tm local{};
    localtime_s(&local, &now);
    char buffer[16]{};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", &local);
    return buffer;
}

std::string fileTimestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &local);
    return buffer;
}

std::string projectInfo(const ToolContext& context) {
    const std::filesystem::path root = context.workspace.root();
    auto exists = [&](const char* name) {
        std::error_code ec;
        return std::filesystem::is_regular_file(root / name, ec) && !ec;
    };
    auto read = [&](const char* name, std::string& out) {
        std::ifstream input(root / name, std::ios::binary);
        if (!input) return false;
        out.assign(std::istreambuf_iterator<char>(input),
                   std::istreambuf_iterator<char>());
        return true;
    };

    core::Json result = core::Json::makeObject();
    core::Json files = core::Json::makeArray();
    core::Json ecosystems = core::Json::makeArray();
    core::Json commands = core::Json::makeObject();
    result.set("workspace", core::Json(context.workspace.rootUtf8()));

    const auto addProjectFile = [&](const char* name) {
        if (!exists(name)) return false;
        pushUnique(files, name);
        return true;
    };

    if (addProjectFile("package.json")) {
        pushUnique(ecosystems, "node");
        addCommand(commands, "node", "npm install");
        std::string text;
        if (read("package.json", text)) {
            std::string error;
            const core::Json package = core::Json::parse(text, &error);
            if (error.empty() && package.isObject()) {
                if (const core::Json* scripts = package.find("scripts");
                    scripts != nullptr && scripts->isObject()) {
                    for (const auto& entry : scripts->object()) {
                        addCommand(commands, "node",
                                   "npm run " + entry.first);
                    }
                }
            }
        }
    }
    for (const char* lock : {"pnpm-lock.yaml", "yarn.lock", "package-lock.json"}) {
        addProjectFile(lock);
    }
    if (exists("pnpm-lock.yaml")) addCommand(commands, "node", "pnpm install");
    else if (exists("yarn.lock")) addCommand(commands, "node", "yarn install");
    else if (exists("package.json")) addCommand(commands, "node", "npm test");

    if (addProjectFile("CMakeLists.txt")) {
        pushUnique(ecosystems, "cmake");
        addCommand(commands, "cmake", "cmake -S . -B build");
        addCommand(commands, "cmake", "cmake --build build");
        addCommand(commands, "cmake", "ctest --test-dir build --output-on-failure");
    }
    if (addProjectFile("Cargo.toml")) {
        pushUnique(ecosystems, "rust");
        addCommand(commands, "rust", "cargo build");
        addCommand(commands, "rust", "cargo test");
    }
    if (addProjectFile("go.mod")) {
        pushUnique(ecosystems, "go");
        addCommand(commands, "go", "go test ./...");
    }
    for (const char* name : {"pyproject.toml", "requirements.txt", "setup.py",
                             "pytest.ini", "tox.ini"}) {
        if (addProjectFile(name)) {
            pushUnique(ecosystems, "python");
            addCommand(commands, "python", "python -m pytest");
            addCommand(commands, "python", "python -m build");
        }
    }
    if (addProjectFile("Makefile")) {
        pushUnique(ecosystems, "make");
        addCommand(commands, "make", "make");
    }
    if (addProjectFile("pom.xml")) {
        pushUnique(ecosystems, "maven");
        addCommand(commands, "maven", "mvn test");
    }
    if (addProjectFile("build.gradle") || addProjectFile("build.gradle.kts")) {
        pushUnique(ecosystems, "gradle");
        addCommand(commands, "gradle", "gradle test");
    }
    if (addProjectFile("composer.json")) {
        pushUnique(ecosystems, "php");
        addCommand(commands, "php", "composer test");
    }
    if (addProjectFile("Gemfile")) {
        pushUnique(ecosystems, "ruby");
        addCommand(commands, "ruby", "bundle exec rake test");
    }
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        const std::string extension = lower(core::toUtf8(entry.path().extension().wstring()));
        if (extension == ".sln" || extension == ".csproj" || extension == ".fsproj") {
            pushUnique(files, core::toUtf8(entry.path().filename().wstring()));
            pushUnique(ecosystems, "dotnet");
            addCommand(commands, "dotnet", "dotnet build");
            addCommand(commands, "dotnet", "dotnet test");
        }
    }

    result.set("files", std::move(files));
    result.set("ecosystems", std::move(ecosystems));
    result.set("suggested_commands", std::move(commands));
    return result.dump(2);
}

bool runGit(ToolContext& context, const std::vector<std::string>& tail,
            int timeoutSeconds, std::string& output, std::string& error) {
    std::vector<std::string> arguments = {"--no-pager"};
    arguments.insert(arguments.end(), tail.begin(), tail.end());
    const int remaining = remainingToolSeconds(context, timeoutSeconds);
    if (remaining <= 0) {
        error = "tool timed out";
        return false;
    }
    const ShellResult result = context.shell.runProgram(
        context.workspace.root(), "git", arguments, remaining, context.cancelled);
    if (result.cancelled) {
        error = "cancelled";
        return false;
    }
    if (result.timedOut) {
        error = "git timed out";
        return false;
    }
    output = "exit code: " + std::to_string(result.exitCode) + "\n" +
             truncate(result.output, kMaxToolOutput);
    if (result.exitCode != 0) {
        error = result.output.empty() ? "git failed" : truncate(result.output, 4000);
        return false;
    }
    return true;
}

struct VerifyCommands {
    std::string build;
    std::string test;
    std::string lint;
    std::string typecheck;
};

bool verifyFileExists(const ToolContext& context, const std::string& name) {
    if (context.remote != nullptr) {
        std::string error;
        return !context.remote->fileInfo(name, error).empty();
    }
    std::error_code ec;
    const std::filesystem::path path =
        std::filesystem::path(context.workspace.root()) / core::toWide(name);
    return std::filesystem::is_regular_file(path, ec) && !ec;
}

VerifyCommands detectVerifyCommands(const ToolContext& context) {
    VerifyCommands commands;
    if (verifyFileExists(context, "CMakeLists.txt")) {
        commands.build = "cmake --build build";
        commands.test = "ctest --test-dir build --output-on-failure";
    }
    if (verifyFileExists(context, "Cargo.toml")) {
        commands.build = "cargo build";
        commands.test = "cargo test";
        commands.lint = "cargo clippy -- -D warnings";
    }
    if (verifyFileExists(context, "go.mod")) {
        commands.build = "go build ./...";
        commands.test = "go test ./...";
        commands.lint = "go vet ./...";
    }
    if (verifyFileExists(context, "package.json")) {
        commands.build = "npm run build";
        commands.test = "npm test";
        commands.lint = "npm run lint";
        commands.typecheck = "npm run typecheck";
    }
    if (verifyFileExists(context, "pyproject.toml") ||
        verifyFileExists(context, "requirements.txt") ||
        verifyFileExists(context, "pytest.ini") ||
        verifyFileExists(context, "tox.ini")) {
        commands.test = "python -m pytest";
        commands.lint = "python -m ruff check .";
        commands.typecheck = "python -m mypy .";
    }
    if (verifyFileExists(context, "Makefile")) {
        if (commands.build.empty()) commands.build = "make";
        if (commands.test.empty()) commands.test = "make test";
    }
    if (verifyFileExists(context, "pom.xml")) {
        commands.build = "mvn package";
        commands.test = "mvn test";
    }
    if (verifyFileExists(context, "build.gradle") ||
        verifyFileExists(context, "build.gradle.kts")) {
        commands.build = "gradle build";
        commands.test = "gradle test";
    }
    if (verifyFileExists(context, "composer.json")) {
        commands.test = "composer test";
    }
    if (verifyFileExists(context, "Gemfile")) {
        commands.test = "bundle exec rake test";
    }
    if (verifyFileExists(context, "Directory.Build.props") ||
        verifyFileExists(context, "global.json")) {
        commands.build = "dotnet build";
        commands.test = "dotnet test";
    }
    return commands;
}

std::string summarizeFailures(const std::string& text) {
    std::istringstream stream(text);
    std::string line;
    std::vector<std::string> matches;
    while (std::getline(stream, line)) {
        std::string lower = line;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower.find("error") != std::string::npos ||
            lower.find("failed") != std::string::npos ||
            lower.find("failure") != std::string::npos ||
            lower.find("undefined reference") != std::string::npos ||
            lower.find("traceback") != std::string::npos ||
            lower.find("panic:") != std::string::npos) {
            matches.push_back(line);
            if (matches.size() >= 24) break;
        }
    }
    if (matches.empty()) return {};
    std::string out;
    for (const auto& match : matches) {
        if (!out.empty()) out.push_back('\n');
        out += match;
    }
    return truncate(out, 6000);
}

std::string verifyCommandForKind(const VerifyCommands& commands,
                                 const std::string& kind) {
    const std::string normalized = lower(kind);
    if (normalized == "build") return commands.build;
    if (normalized == "test" || normalized == "auto") {
        if (!commands.test.empty()) return commands.test;
        return commands.build;
    }
    if (normalized == "lint") return commands.lint;
    if (normalized == "typecheck") return commands.typecheck;
    return {};
}

bool runProjectCommand(ToolContext& context, const std::string& command,
                       int timeout, int& exitCode, std::string& output,
                       std::string& error) {
    exitCode = -1;
    output.clear();
    error.clear();
    if (context.remote != nullptr) {
        if (context.ssh == nullptr) {
            error = "SSH is not available";
            return false;
        }
        const std::string wrapped =
            "cd -- " + posixQuote(context.remote->root()) + " && " + command;
        if (!context.ssh->exec(context.remote->hostId(), wrapped, timeout,
                               context.cancelled, context.onOutput, output,
                               exitCode, error, SshAccessOrigin::Model)) {
            return false;
        }
        return true;
    }
    const ShellResult result =
        context.shell.run(context.workspace.root(), command, timeout,
                          context.cancelled);
    if (result.cancelled) {
        error = "cancelled";
        return false;
    }
    if (result.timedOut) {
        error = "command timed out";
        return false;
    }
    exitCode = result.exitCode;
    output = result.output;
    return true;
}

std::string summarizeDiagnostics(const std::string& text) {
    std::istringstream stream(text);
    std::string line;
    std::vector<std::string> matches;
    while (std::getline(stream, line)) {
        std::string lowerLine = line;
        std::transform(lowerLine.begin(), lowerLine.end(), lowerLine.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const bool filePosition =
            line.find(": error") != std::string::npos ||
            line.find(": warning") != std::string::npos ||
            line.find(": fatal") != std::string::npos ||
            line.find("): error") != std::string::npos ||
            line.find("): warning") != std::string::npos;
        if (filePosition || lowerLine.find("error ts") != std::string::npos ||
            lowerLine.find("undefined reference") != std::string::npos ||
            lowerLine.find("cannot find") != std::string::npos ||
            lowerLine.find("traceback") != std::string::npos ||
            lowerLine.find("panic:") != std::string::npos) {
            matches.push_back(line);
            if (matches.size() >= 200) break;
        }
    }
    if (matches.empty()) return "no diagnostics";
    std::string out;
    for (const auto& match : matches) {
        if (!out.empty()) out.push_back('\n');
        out += match;
    }
    return truncate(out, 16000);
}

bool validRef(const std::string& ref) {
    if (ref.empty() || ref.size() > 200 || ref.front() == '-') return false;
    for (const unsigned char c : ref) {
        if (!(std::isalnum(c) != 0 || c == '_' || c == '-' || c == '.' ||
              c == '/' || c == '~' || c == '^' || c == '@' || c == '{' ||
              c == '}')) {
            return false;
        }
    }
    return true;
}

bool validUnit(const std::string& unit) {
    if (unit.empty() || unit.size() > 128) return false;
    for (const unsigned char c : unit) {
        if (!(std::isalnum(c) != 0 || c == '_' || c == '-' || c == '.' ||
              c == '@' || c == ':')) {
            return false;
        }
    }
    return true;
}

bool validSince(const std::string& since) {
    if (since.empty() || since.size() > 64) return false;
    for (const unsigned char c : since) {
        if (!(std::isalnum(c) != 0 || c == ' ' || c == ':' || c == '.' ||
              c == '-' || c == '+' || c == 'T' || c == 'Z')) {
            return false;
        }
    }
    return true;
}

std::string inspectCommand(const std::string& scope, const std::string& unit,
                           int lines, const std::string& since, std::string& error) {
    const int limit = std::max(1, std::min(lines, 500));
    if (scope == "overview") {
        return "uname -srm 2>&1; echo; uptime 2>&1; echo; "
               "free -h 2>&1; echo; df -h 2>&1";
    }
    if (scope == "services") {
        if (!unit.empty()) {
            if (!validUnit(unit)) {
                error = "invalid unit";
                return {};
            }
            return "systemctl status --no-pager -- " + unit + " 2>&1 | head -n " +
                   std::to_string(limit);
        }
        return "systemctl list-units --type=service --state=running --no-pager "
               "--no-legend 2>&1 | head -n " +
               std::to_string(limit);
    }
    if (scope == "logs") {
        std::string command = "journalctl --no-pager -n " + std::to_string(limit);
        if (!unit.empty()) {
            if (!validUnit(unit)) {
                error = "invalid unit";
                return {};
            }
            command += " -u " + unit;
        }
        if (!since.empty()) {
            if (!validSince(since)) {
                error = "invalid since value";
                return {};
            }
            command += " --since '" + since + "'";
        }
        return command + " 2>&1";
    }
    if (scope == "processes") {
        return "ps -eo pid,ppid,user,pcpu,pmem,etime,comm --sort=-pcpu 2>&1 | "
               "head -n " +
               std::to_string(limit);
    }
    if (scope == "disk") {
        return "df -hT 2>&1; echo; lsblk 2>&1";
    }
    if (scope == "network") {
        return "ip -brief addr 2>&1; echo; ip route 2>&1";
    }
    if (scope == "ports") {
        return "ss -tulpn 2>&1 | head -n " + std::to_string(limit);
    }
    if (scope == "containers") {
        return "docker ps --format 'table {{.Names}}\\t{{.Image}}\\t{{.Status}}\\t{{.Ports}}' "
               "2>&1 | head -n " +
               std::to_string(limit);
    }
    error = "invalid scope";
    return {};
}

std::string clipboardText(std::string& error) {
    if (!::OpenClipboard(nullptr)) {
        error = "cannot open clipboard";
        return {};
    }
    std::string text;
    if (HANDLE handle = ::GetClipboardData(CF_UNICODETEXT); handle != nullptr) {
        if (const auto* data = static_cast<const wchar_t*>(::GlobalLock(handle));
            data != nullptr) {
            text = core::toUtf8(data);
            ::GlobalUnlock(handle);
        }
    } else {
        ::CloseClipboard();
        return {};
    }
    ::CloseClipboard();
    return text;
}

bool setClipboardText(const std::string& text, std::string& error) {
    const std::wstring wide = core::toWide(text);
    if (!::OpenClipboard(nullptr)) {
        error = "cannot open clipboard";
        return false;
    }
    if (!::EmptyClipboard()) {
        ::CloseClipboard();
        error = "cannot empty clipboard";
        return false;
    }
    const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (memory == nullptr) {
        ::CloseClipboard();
        error = "cannot allocate clipboard memory";
        return false;
    }
    if (void* target = ::GlobalLock(memory); target != nullptr) {
        std::memcpy(target, wide.c_str(), bytes);
        ::GlobalUnlock(memory);
    } else {
        ::GlobalFree(memory);
        ::CloseClipboard();
        error = "cannot lock clipboard memory";
        return false;
    }
    if (::SetClipboardData(CF_UNICODETEXT, memory) == nullptr) {
        ::GlobalFree(memory);
        ::CloseClipboard();
        error = "cannot set clipboard data";
        return false;
    }
    ::CloseClipboard();
    return true;
}

bool captureScreen(const std::filesystem::path& target, int& width, int& height,
                   std::string& error) {
    width = ::GetSystemMetrics(SM_CXSCREEN);
    height = ::GetSystemMetrics(SM_CYSCREEN);
    if (width <= 0 || height <= 0) {
        error = "invalid screen size";
        return false;
    }

    HDC screen = ::GetDC(nullptr);
    if (screen == nullptr) {
        error = "cannot access screen";
        return false;
    }
    HDC memory = ::CreateCompatibleDC(screen);
    HBITMAP bitmap = ::CreateCompatibleBitmap(screen, width, height);
    if (memory == nullptr || bitmap == nullptr) {
        if (memory != nullptr) ::DeleteDC(memory);
        if (bitmap != nullptr) ::DeleteObject(bitmap);
        ::ReleaseDC(nullptr, screen);
        error = "cannot create screen bitmap";
        return false;
    }
    HGDIOBJ previous = ::SelectObject(memory, bitmap);
    const BOOL copied = ::BitBlt(memory, 0, 0, width, height, screen, 0, 0, SRCCOPY);
    ::SelectObject(memory, previous);
    if (!copied) {
        ::DeleteDC(memory);
        ::ReleaseDC(nullptr, screen);
        ::DeleteObject(bitmap);
        error = "cannot capture screen";
        return false;
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    std::vector<unsigned char> pixels(static_cast<size_t>(width) * height * 4);
    const int lines = ::GetDIBits(memory, bitmap, 0, static_cast<UINT>(height),
                                  pixels.data(), &info, DIB_RGB_COLORS);
    ::DeleteDC(memory);
    ::ReleaseDC(nullptr, screen);
    ::DeleteObject(bitmap);
    if (lines == 0) {
        error = "cannot read screen pixels";
        return false;
    }

    const HRESULT init = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninit = SUCCEEDED(init);
    core::ComPtr<IWICImagingFactory> factory;
    ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                       __uuidof(IWICImagingFactory),
                       reinterpret_cast<void**>(factory.put()));
    core::ComPtr<IWICStream> stream;
    core::ComPtr<IWICBitmapEncoder> encoder;
    core::ComPtr<IWICBitmapFrameEncode> frame;
    bool ok = factory && SUCCEEDED(factory->CreateStream(stream.put())) &&
              SUCCEEDED(stream->InitializeFromFilename(target.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                               encoder.put())) &&
              SUCCEEDED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache)) &&
              SUCCEEDED(encoder->CreateNewFrame(frame.put(), nullptr)) &&
              SUCCEEDED(frame->Initialize(nullptr)) &&
              SUCCEEDED(frame->SetSize(static_cast<UINT>(width),
                                       static_cast<UINT>(height)));
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (ok) ok = SUCCEEDED(frame->SetPixelFormat(&format));
    if (ok) {
        ok = SUCCEEDED(frame->WritePixels(static_cast<UINT>(height),
                                          static_cast<UINT>(width) * 4,
                                          static_cast<UINT>(pixels.size()),
                                          pixels.data()));
    }
    if (ok) ok = SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    if (!ok) error = "cannot encode PNG";
    frame.reset();
    encoder.reset();
    stream.reset();
    factory.reset();
    if (uninit) ::CoUninitialize();
    return ok;
}

std::vector<std::vector<std::string>> parseCsv(const std::string& text) {
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> row;
    std::string field;
    bool quoted = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '"') {
                if (i + 1 < text.size() && text[i + 1] == '"') {
                    field.push_back('"');
                    ++i;
                } else {
                    quoted = false;
                }
            } else {
                field.push_back(c);
            }
            continue;
        }
        if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            row.push_back(field);
            field.clear();
        } else if (c == '\n' || c == '\r') {
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            row.push_back(field);
            field.clear();
            if (!row.empty() && !(row.size() == 1 && row[0].empty())) {
                rows.push_back(std::move(row));
            }
            row.clear();
        } else {
            field.push_back(c);
        }
    }
    if (!field.empty() || !row.empty()) {
        row.push_back(field);
        rows.push_back(std::move(row));
    }
    return rows;
}

std::vector<std::string> splitColumns(const std::string& text) {
    std::vector<std::string> values;
    std::string current;
    for (const char c : text) {
        if (c == ',') {
            const std::string value = core::trimAscii(current);
            if (!value.empty()) values.push_back(value);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    const std::string value = core::trimAscii(current);
    if (!value.empty()) values.push_back(value);
    return values;
}

std::string normalizeIcsDate(const std::string& value) {
    std::string date = value;
    if (const size_t colon = date.find(':'); colon != std::string::npos) {
        date = date.substr(0, colon);
    }
    if (date.size() >= 8 && std::all_of(date.begin(), date.begin() + 8,
                                       [](char c) { return std::isdigit(
                                                        static_cast<unsigned char>(c)) != 0; })) {
        std::string out = date.substr(0, 4) + "-" + date.substr(4, 2) + "-" +
                          date.substr(6, 2);
        if (date.size() >= 15 && (date[8] == 'T' || date[8] == 't')) {
            out += " " + date.substr(9, 2) + ":" + date.substr(11, 2) + ":" +
                   date.substr(13, 2);
            if (date.size() > 15 && (date[15] == 'Z' || date[15] == 'z')) {
                out += "Z";
            }
        }
        return out;
    }
    return value;
}

std::string unescapeIcs(const std::string& value) {
    std::string out;
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '\\' && i + 1 < value.size()) {
            const char next = value[i + 1];
            if (next == 'n' || next == 'N') out.push_back('\n');
            else out.push_back(next);
            ++i;
        } else {
            out.push_back(value[i]);
        }
    }
    return out;
}

std::vector<std::string> icsLines(const std::string& text) {
    std::vector<std::string> lines;
    std::string current;
    for (size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == '\n') {
            if (!current.empty() && current.back() == '\r') current.pop_back();
            if (!current.empty() && (current.front() == ' ' || current.front() == '\t') &&
                !lines.empty()) {
                lines.back() += current.substr(1);
            } else {
                lines.push_back(current);
            }
            current.clear();
        } else {
            current.push_back(text[i]);
        }
    }
    return lines;
}

std::string icsAgenda(const std::string& text, const std::string& from,
                      const std::string& to, int limit) {
    core::Json events = core::Json::makeArray();
    bool inEvent = false;
    std::map<std::string, std::string> fields;
    for (const auto& raw : icsLines(text)) {
        const std::string upper = lower(raw);
        if (upper == "begin:vevent") {
            inEvent = true;
            fields.clear();
            continue;
        }
        if (upper == "end:vevent") {
            if (inEvent) {
                std::string start = normalizeIcsDate(fields["dtstart"]);
                std::string end = normalizeIcsDate(fields["dtend"]);
                const std::string date = start.size() >= 10 ? start.substr(0, 10) : start;
                if ((from.empty() || date >= from) && (to.empty() || date <= to)) {
                    core::Json event = core::Json::makeObject();
                    event.set("start", core::Json(start));
                    event.set("end", core::Json(end));
                    event.set("summary", core::Json(unescapeIcs(fields["summary"])));
                    event.set("location", core::Json(unescapeIcs(fields["location"])));
                    events.push(core::Json(std::move(event)));
                }
            }
            inEvent = false;
            fields.clear();
            continue;
        }
        if (!inEvent) continue;
        const size_t colon = raw.find(':');
        if (colon == std::string::npos) continue;
        std::string key = raw.substr(0, colon);
        if (const size_t semi = key.find(';'); semi != std::string::npos) {
            key = key.substr(0, semi);
        }
        fields[lower(key)] = raw.substr(colon + 1);
    }
    if (limit > 0 && static_cast<int>(events.array().size()) > limit) {
        core::Json limited = core::Json::makeArray();
        for (int i = 0; i < limit; ++i) limited.push(events.array()[i]);
        events = std::move(limited);
    }
    return events.dump(2);
}

void addTool(ToolRegistry& registry, const std::string& name,
             const std::string& description, const char* parameters, bool approval,
             Tool::Handler handler, Tool::DetailBuilder detail,
             const std::string& category, const std::string& pack) {
    Tool tool{name, description, core::Json::parse(parameters), approval,
              std::move(handler), std::move(detail), "builtin", "", pack};
    tool.category = category;
    registry.add(std::move(tool));
}

}  // namespace

void registerProfessionalTools(ToolRegistry& registry) {
    addTool(
        registry, "git_log",
        "Show recent git commits with hash, date, author and subject. Read-only.",
        R"({"type":"object","properties":{"limit":{"type":"integer","description":"Number of commits, 1-100. Default 20."},"path":{"type":"string","description":"Optional path relative to the workspace root."}}})",
        false,
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            const int limit = std::max(1, std::min(intArg(args, "limit", 20), 100));
            if (context.remote != nullptr) {
                std::string error;
                const std::string output = context.remote->gitLog(
                    limit, stringArg(args, "path"), error, &context.cancelled);
                return {error.empty(), error.empty() ? output : "error: " + error};
            }
            std::vector<std::string> tail = {
                "log", "--date=short",
                "--pretty=format:%h%x09%ad%x09%an%x09%s", "-n",
                std::to_string(limit)};
            const std::string path = stringArg(args, "path");
            if (!path.empty()) {
                tail.push_back("--");
                tail.push_back(path);
            }
            std::string output;
            std::string error;
            if (!runGit(context, tail, 30, output, error)) {
                return {false, "error: " + error};
            }
            return {true, std::move(output)};
        },
        [](const core::Json& args) {
            return "limit: " + std::to_string(intArg(args, "limit", 20)) +
                   "\npath: " + stringArg(args, "path");
        },
        "编程", "coding");

    addTool(
        registry, "git_show",
        "Show a git commit or file diff. Read-only.",
        R"({"type":"object","properties":{"ref":{"type":"string","description":"Commit, tag or branch. Default HEAD."},"path":{"type":"string","description":"Optional path relative to the workspace root."},"stat":{"type":"boolean","description":"Show diffstat only. Default false."}}})",
        false,
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            std::string ref = stringArg(args, "ref", "HEAD");
            if (!validRef(ref)) return {false, "error: invalid ref"};
            if (context.remote != nullptr) {
                std::string error;
                const std::string output = context.remote->gitShow(
                    ref, stringArg(args, "path"), boolArg(args, "stat", false), error,
                    &context.cancelled);
                return {error.empty(), error.empty() ? output : "error: " + error};
            }
            std::vector<std::string> tail = {"show", "--no-color", "--no-ext-diff",
                                             "--date=short", "--format=fuller"};
            if (boolArg(args, "stat", false)) tail.push_back("--stat");
            tail.push_back(ref);
            const std::string path = stringArg(args, "path");
            if (!path.empty()) {
                tail.push_back("--");
                tail.push_back(path);
            }
            std::string output;
            std::string error;
            if (!runGit(context, tail, 30, output, error)) {
                return {false, "error: " + error};
            }
            return {true, std::move(output)};
        },
        [](const core::Json& args) {
            return "ref: " + stringArg(args, "ref", "HEAD") +
                   "\npath: " + stringArg(args, "path");
        },
        "编程", "coding");

    addTool(
        registry, "git_blame",
        "Show git blame for a file or line range. Read-only.",
        R"({"type":"object","properties":{"path":{"type":"string","description":"File path relative to the workspace root."},"line_start":{"type":"integer","description":"First line, 1-based. Default 1."},"line_end":{"type":"integer","description":"Last line. Default start + 50, maximum range 200."}},"required":["path"]})",
        false,
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            const std::string path = stringArg(args, "path");
            if (path.empty()) return {false, "error: path is required"};
            int start = std::max(1, intArg(args, "line_start", 1));
            int end = intArg(args, "line_end", start + 50);
            if (end < start) return {false, "error: line_end must be >= line_start"};
            if (end - start > 200) end = start + 200;
            if (context.remote != nullptr) {
                std::string error;
                const std::string output = context.remote->gitBlame(
                    path, start, end, error, &context.cancelled);
                return {error.empty(), error.empty() ? output : "error: " + error};
            }
            std::vector<std::string> tail = {
                "blame", "--date=short",
                "-L", std::to_string(start) + "," + std::to_string(end), "--", path};
            std::string output;
            std::string error;
            if (!runGit(context, tail, 30, output, error)) {
                return {false, "error: " + error};
            }
            return {true, std::move(output)};
        },
        [](const core::Json& args) {
            return "path: " + stringArg(args, "path") +
                   "\nlines: " + std::to_string(intArg(args, "line_start", 1)) +
                   "-" + std::to_string(intArg(args, "line_end", 51));
        },
        "编程", "coding");

    addTool(
        registry, "project_info",
        "Detect project files, ecosystems and suggested build/test commands. Read-only.",
        R"({"type":"object","properties":{}})",
        false,
        [](const core::Json&, ToolContext& context) -> ToolResult {
            if (context.remote != nullptr) {
                std::string error;
                const std::string output = context.remote->projectInfo(
                    error, &context.cancelled);
                return {error.empty(), error.empty() ? output : "error: " + error};
            }
            return {true, projectInfo(context)};
        },
        [](const core::Json&) { return std::string("scan workspace"); },
        "编程", "coding");

    addTool(
        registry, "verify",
        "Run a project build/test/lint/typecheck command and summarize failures. Requires approval.",
        R"({"type":"object","properties":{"kind":{"type":"string","enum":["auto","build","test","lint","typecheck"],"description":"Verification kind. Default auto."},"command":{"type":"string","description":"Optional explicit shell command; overrides project detection."},"timeout_seconds":{"type":"integer","description":"Timeout in seconds. Default 120, max 600."}}})",
        true,
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            std::string kind = lower(stringArg(args, "kind", "auto"));
            if (kind.empty()) kind = "auto";
            if (kind != "auto" && kind != "build" && kind != "test" &&
                kind != "lint" && kind != "typecheck") {
                return {false, "error: invalid verify kind"};
            }
            std::string command = stringArg(args, "command");
            if (command.empty()) {
                const VerifyCommands commands = detectVerifyCommands(context);
                command = verifyCommandForKind(commands, kind);
            }
            if (command.empty()) {
                return {false,
                        "error: cannot detect a verification command; pass command explicitly"};
            }
            const int remaining = remainingToolSeconds(context, 120);
            if (remaining <= 0) return {false, "error: tool timed out"};
            const int timeout =
                std::max(1, std::min(intArg(args, "timeout_seconds", 120), remaining));
            std::string output;
            std::string error;
            int exitCode = -1;
            if (!runProjectCommand(context, command, timeout, exitCode, output,
                                   error)) {
                return {false, "error: " + (error.empty() ? "verify failed" : error)};
            }
            std::string text = "command: " + command + "\nkind: " + kind + "\n";
            text += "exit code: " + std::to_string(exitCode) + "\n";
            if (exitCode != 0) {
                const std::string summary = summarizeFailures(output);
                if (!summary.empty()) text += "\nsummary:\n" + summary + "\n";
            }
            text += "\noutput:\n" + truncate(output, 20000);
            return {exitCode == 0, std::move(text)};
        },
        [](const core::Json& args) {
            return "kind: " + stringArg(args, "kind", "auto") + "\ncommand: " +
                   stringArg(args, "command");
        },
        "编程", "coding");

    addTool(
        registry, "diagnostics",
        "Run a compiler/linter/typecheck command and extract file:line diagnostics. Requires approval.",
        R"({"type":"object","properties":{"command":{"type":"string","description":"Optional explicit diagnostics command; otherwise detected typecheck/lint/build command."},"timeout_seconds":{"type":"integer","description":"Timeout in seconds. Default 120, max 600."}}})",
        true,
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            std::string command = stringArg(args, "command");
            if (command.empty()) {
                const VerifyCommands commands = detectVerifyCommands(context);
                command = !commands.typecheck.empty()
                              ? commands.typecheck
                              : (!commands.lint.empty() ? commands.lint
                                                       : commands.build);
            }
            if (command.empty()) {
                return {false,
                        "error: cannot detect a diagnostics command; pass command explicitly"};
            }
            const int remaining = remainingToolSeconds(context, 120);
            if (remaining <= 0) return {false, "error: tool timed out"};
            const int timeout =
                std::max(1, std::min(intArg(args, "timeout_seconds", 120), remaining));
            std::string output;
            std::string error;
            int exitCode = -1;
            if (!runProjectCommand(context, command, timeout, exitCode, output,
                                   error)) {
                return {false,
                        "error: " + (error.empty() ? "diagnostics failed" : error)};
            }
            std::string text = "command: " + command + "\nexit code: " +
                               std::to_string(exitCode) + "\n";
            text += summarizeDiagnostics(output);
            return {exitCode == 0, std::move(text)};
        },
        [](const core::Json& args) {
            return "command: " + stringArg(args, "command");
        },
        "编程", "coding");

    addTool(
        registry, "ssh_inspect",
        "Inspect a configured SSH host with fixed read-only commands. Requires approval.",
        R"({"type":"object","properties":{"host":{"type":"string","description":"SSH host id from ssh_list_hosts."},"scope":{"type":"string","enum":["overview","services","logs","processes","disk","network","ports","containers"],"description":"Inspection category. Default overview."},"unit":{"type":"string","description":"Optional systemd unit for services or logs."},"lines":{"type":"integer","description":"Maximum lines, 1-500. Default 100."},"since":{"type":"string","description":"Optional journalctl since value, e.g. '1 hour ago' or '2026-01-01'."}},"required":["host"]})",
        true,
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            if (context.ssh == nullptr) return {false, "error: SSH is not available"};
            const std::string host = stringArg(args, "host");
            if (host.empty()) return {false, "error: host is required"};
            const std::string scope = lower(stringArg(args, "scope", "overview"));
            const int lines = std::max(1, std::min(intArg(args, "lines", 100), 500));
            std::string error;
            const std::string command = inspectCommand(
                scope, stringArg(args, "unit"), lines, stringArg(args, "since"), error);
            if (!error.empty()) return {false, "error: " + error};
            std::string output;
            int exitCode = -1;
            const bool ok = context.ssh->exec(
                host, command, 60, context.cancelled, context.onOutput, output,
                exitCode, error, SshAccessOrigin::Model);
            if (!ok) return {false, "error: " + error};
            return {true, "exit code: " + std::to_string(exitCode) + "\n" +
                              truncate(output, kMaxToolOutput)};
        },
        [](const core::Json& args) {
            return "host: " + stringArg(args, "host") +
                   "\nscope: " + stringArg(args, "scope", "overview") +
                   "\nunit: " + stringArg(args, "unit");
        },
        "运维", "ops");

    addTool(
        registry, "ssh_service_action",
        "Start, stop, restart, reload, enable or disable a systemd unit. Requires approval.",
        R"({"type":"object","properties":{"host":{"type":"string","description":"SSH host id from ssh_list_hosts."},"unit":{"type":"string","description":"systemd unit name."},"action":{"type":"string","enum":["start","stop","restart","reload","enable","disable"],"description":"Service action."}},"required":["host","unit","action"]})",
        true,
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            if (context.ssh == nullptr) return {false, "error: SSH is not available"};
            const std::string host = stringArg(args, "host");
            const std::string unit = stringArg(args, "unit");
            const std::string action = lower(stringArg(args, "action"));
            if (host.empty() || unit.empty() || action.empty()) {
                return {false, "error: host, unit and action are required"};
            }
            if (!validUnit(unit)) return {false, "error: invalid unit"};
            if (action != "start" && action != "stop" && action != "restart" &&
                action != "reload" && action != "enable" && action != "disable") {
                return {false, "error: invalid action"};
            }
            const std::string command =
                "systemctl " + action + " " + unit + " 2>&1";
            std::string output;
            int exitCode = -1;
            std::string error;
            const bool ok = context.ssh->exec(
                host, command, 120, context.cancelled, context.onOutput, output,
                exitCode, error, SshAccessOrigin::Model);
            if (!ok) return {false, "error: " + error};
            return {true, "exit code: " + std::to_string(exitCode) + "\n" +
                              truncate(output, kMaxToolOutput)};
        },
        [](const core::Json& args) {
            return "host: " + stringArg(args, "host") +
                   "\nunit: " + stringArg(args, "unit") +
                   "\naction: " + stringArg(args, "action");
        },
        "运维", "ops");

    addTool(
        registry, "clipboard_read",
        "Read text from the Windows clipboard. Requires approval.",
        R"({"type":"object","properties":{}})",
        true,
        [](const core::Json&, ToolContext&) -> ToolResult {
            std::string error;
            const std::string text = clipboardText(error);
            if (!error.empty()) return {false, "error: " + error};
            if (text.empty()) return {true, "(clipboard is empty)"};
            return {true, truncate(text, 128 * 1024)};
        },
        [](const core::Json&) { return std::string("read clipboard text"); },
        "生活办公", "life");

    addTool(
        registry, "clipboard_write",
        "Write text to the Windows clipboard. Requires approval.",
        R"({"type":"object","properties":{"text":{"type":"string","description":"Text to copy."}},"required":["text"]})",
        true,
        [](const core::Json& args, ToolContext&) -> ToolResult {
            const std::string text = stringArg(args, "text");
            if (text.size() > 128 * 1024) return {false, "error: text exceeds 128KB"};
            std::string error;
            if (!setClipboardText(text, error)) return {false, "error: " + error};
            return {true, "clipboard updated"};
        },
        [](const core::Json& args) {
            return "text: " + truncate(stringArg(args, "text"), 1000);
        },
        "生活办公", "life");

    addTool(
        registry, "screenshot",
        "Capture the primary screen to a PNG file. Defaults to the session scratch directory. Requires approval.",
        R"({"type":"object","properties":{"path":{"type":"string","description":"Optional output path. Defaults to a screenshot in the session scratch directory."}}})",
        true,
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            std::string path = stringArg(args, "path");
            std::filesystem::path target;
            std::string error;
            if (path.empty() && !context.scratchRoot.empty()) {
                path = "screenshot-" + fileTimestamp() + ".png";
                target = context.scratchRoot / core::toWide(path);
                std::error_code ec;
                std::filesystem::create_directories(target.parent_path(), ec);
                if (ec) return {false, "error: " + ec.message()};
            } else {
                if (path.empty()) path = "screenshots/screenshot-" + fileTimestamp() + ".png";
                if (lower(core::toUtf8(
                        std::filesystem::path(core::toWide(path)).extension().wstring())) !=
                    ".png") {
                    path += ".png";
                }
                if (!context.workspace.resolve(path, true, target, error)) {
                    return {false, "error: " + error};
                }
                std::error_code ec;
                std::filesystem::create_directories(target.parent_path(), ec);
                if (ec) return {false, "error: " + ec.message()};
            }
            int width = 0;
            int height = 0;
            if (!captureScreen(target, width, height, error)) {
                return {false, "error: " + error};
            }
            return {true, "saved " + path + " (" + std::to_string(width) + "x" +
                              std::to_string(height) + ")"};
        },
        [](const core::Json& args) {
            return "path: " + stringArg(args, "path");
        },
        "生活办公", "life");

    addTool(
        registry, "open_path",
        "Open a workspace file/folder or an http/https URL with the default application. Requires approval.",
        R"({"type":"object","properties":{"path":{"type":"string","description":"Workspace path or http/https URL."}},"required":["path"]})",
        true,
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            const std::string value = stringArg(args, "path");
            if (value.empty()) return {false, "error: path is required"};
            const std::string lowered = lower(value);
            std::wstring target;
            if (lowered.rfind("https://", 0) == 0 || lowered.rfind("http://", 0) == 0) {
                target = core::toWide(value);
            } else {
                std::filesystem::path resolved;
                std::string error;
                if (!context.workspace.resolve(value, false, resolved, error)) {
                    return {false, "error: " + error};
                }
                std::error_code ec;
                if (!std::filesystem::exists(resolved, ec) || ec) {
                    return {false, "error: path does not exist"};
                }
                target = resolved.wstring();
            }
            const HINSTANCE result = ::ShellExecuteW(nullptr, L"open", target.c_str(),
                                                     nullptr, nullptr, SW_SHOWNORMAL);
            if (reinterpret_cast<INT_PTR>(result) <= 32) {
                return {false, "error: cannot open path"};
            }
            return {true, "opened " + value};
        },
        [](const core::Json& args) {
            return "path: " + stringArg(args, "path");
        },
        "生活办公", "life");

    addTool(
        registry, "csv_query",
        "Read and filter a CSV file inside the workspace. Read-only.",
        R"({"type":"object","properties":{"path":{"type":"string","description":"CSV file path relative to the workspace root."},"columns":{"type":"string","description":"Optional comma-separated columns."},"contains":{"type":"string","description":"Optional case-insensitive text filter."},"offset":{"type":"integer","description":"Skip this many data rows. Default 0."},"limit":{"type":"integer","description":"Maximum rows, 1-100. Default 20."}},"required":["path"]})",
        false,
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            const std::string path = stringArg(args, "path");
            if (path.empty()) return {false, "error: path is required"};
            std::string text;
            std::string error;
            if (!readWorkspaceFile(context, path, kMaxSmallFile, text, error)) {
                return {false, "error: " + error};
            }
            const auto rows = parseCsv(text);
            if (rows.empty()) return {false, "error: CSV is empty"};
            const auto& header = rows.front();
            const auto requested = splitColumns(stringArg(args, "columns"));
            std::vector<size_t> indexes;
            if (requested.empty()) {
                for (size_t i = 0; i < header.size(); ++i) indexes.push_back(i);
            } else {
                for (const auto& column : requested) {
                    const auto found = std::find(header.begin(), header.end(), column);
                    if (found == header.end()) {
                        return {false, "error: unknown column '" + column + "'"};
                    }
                    indexes.push_back(static_cast<size_t>(found - header.begin()));
                }
            }
            const std::string needle = lower(stringArg(args, "contains"));
            const int limit = std::max(1, std::min(intArg(args, "limit", 20), 100));
            const int offset = std::max(0, intArg(args, "offset", 0));
            core::Json output = core::Json::makeArray();
            int skipped = 0;
            for (size_t rowIndex = 1; rowIndex < rows.size(); ++rowIndex) {
                const auto& row = rows[rowIndex];
                if (!needle.empty()) {
                    bool matched = false;
                    for (const auto& field : row) {
                        if (lower(field).find(needle) != std::string::npos) {
                            matched = true;
                            break;
                        }
                    }
                    if (!matched) continue;
                }
                if (skipped < offset) {
                    ++skipped;
                    continue;
                }
                if (static_cast<int>(output.array().size()) >= limit) break;
                core::Json item = core::Json::makeObject();
                for (const size_t index : indexes) {
                    const std::string key =
                        index < header.size() ? header[index] : "column" + std::to_string(index + 1);
                    item.set(key, core::Json(index < row.size() ? row[index] : std::string()));
                }
                output.push(std::move(item));
            }
            return {true, truncate(output.dump(2), kMaxToolOutput)};
        },
        [](const core::Json& args) {
            return "path: " + stringArg(args, "path") +
                   "\ncontains: " + stringArg(args, "contains");
        },
        "生活办公", "life");

    addTool(
        registry, "ics_agenda",
        "Read events from an iCalendar (.ics) file inside the workspace. Read-only.",
        R"({"type":"object","properties":{"path":{"type":"string","description":"ICS file path relative to the workspace root."},"from":{"type":"string","description":"Start date YYYY-MM-DD. Default today."},"to":{"type":"string","description":"End date YYYY-MM-DD. Default today + 30 days."},"limit":{"type":"integer","description":"Maximum events, 1-200. Default 50."}},"required":["path"]})",
        false,
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            const std::string path = stringArg(args, "path");
            if (path.empty()) return {false, "error: path is required"};
            std::string text;
            std::string error;
            if (!readWorkspaceFile(context, path, kMaxSmallFile, text, error)) {
                return {false, "error: " + error};
            }
            const std::string from = stringArg(args, "from", localDate(0));
            const std::string to = stringArg(args, "to", localDate(30));
            const int limit = std::max(1, std::min(intArg(args, "limit", 50), 200));
            return {true, truncate(icsAgenda(text, from, to, limit), kMaxToolOutput)};
        },
        [](const core::Json& args) {
            return "path: " + stringArg(args, "path") +
                   "\nfrom: " + stringArg(args, "from") +
                   "\nto: " + stringArg(args, "to");
        },
        "生活办公", "life");
}

}  // namespace agent
