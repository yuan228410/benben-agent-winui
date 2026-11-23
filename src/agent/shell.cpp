#include "agent/shell.hpp"

#include <windows.h>

#include "agent/jobs.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "core/utf8.hpp"

namespace agent {
namespace {

constexpr size_t kCaptureLimit = 200000;
constexpr size_t kOutputLimit = 20000;

std::wstring findExecutable(const wchar_t* name) {
    wchar_t buffer[MAX_PATH * 2];
    const DWORD length = ::SearchPathW(nullptr, name, nullptr,
                                      static_cast<DWORD>(std::size(buffer)), buffer,
                                      nullptr);
    if (length > 0 && length < std::size(buffer)) return std::wstring(buffer, length);
    return {};
}

std::string base64Encode(const std::vector<uint8_t>& data) {
    static const char* alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    size_t index = 0;
    while (index + 2 < data.size()) {
        const uint32_t value = (static_cast<uint32_t>(data[index]) << 16) |
                               (static_cast<uint32_t>(data[index + 1]) << 8) |
                               static_cast<uint32_t>(data[index + 2]);
        out.push_back(alphabet[(value >> 18) & 0x3F]);
        out.push_back(alphabet[(value >> 12) & 0x3F]);
        out.push_back(alphabet[(value >> 6) & 0x3F]);
        out.push_back(alphabet[value & 0x3F]);
        index += 3;
    }
    if (index < data.size()) {
        const uint32_t value = static_cast<uint32_t>(data[index]) << 16 |
                               (index + 1 < data.size()
                                    ? static_cast<uint32_t>(data[index + 1]) << 8
                                    : 0);
        out.push_back(alphabet[(value >> 18) & 0x3F]);
        out.push_back(alphabet[(value >> 12) & 0x3F]);
        out.push_back(index + 1 < data.size() ? alphabet[(value >> 6) & 0x3F] : '=');
        out.push_back('=');
    }
    return out;
}

std::vector<uint8_t> utf16leBytes(const std::wstring& text) {
    std::vector<uint8_t> bytes;
    bytes.reserve(text.size() * 2);
    for (const wchar_t c : text) {
        const uint16_t value = static_cast<uint16_t>(c);
        bytes.push_back(static_cast<uint8_t>(value & 0xFF));
        bytes.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    }
    return bytes;
}

bool looksUtf16Le(const std::string& bytes) {
    if (bytes.size() < 4 || (bytes.size() % 2) != 0) return false;
    size_t zeros = 0;
    const size_t sample = std::min<size_t>(bytes.size(), 512);
    for (size_t i = 1; i < sample; i += 2) {
        if (bytes[i] == '\0') ++zeros;
    }
    return zeros > sample / 6;
}

std::string decodeBytes(std::string bytes) {
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF) {
        bytes.erase(0, 3);
    }
    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF &&
        static_cast<unsigned char>(bytes[1]) == 0xFE) {
        bytes.erase(0, 2);
        std::wstring wide(bytes.size() / 2, L'\0');
        if (!bytes.empty()) {
            std::memcpy(wide.data(), bytes.data(), (bytes.size() / 2) * 2);
        }
        return core::toUtf8(wide);
    }
    if (looksUtf16Le(bytes)) {
        std::wstring wide(bytes.size() / 2, L'\0');
        std::memcpy(wide.data(), bytes.data(), (bytes.size() / 2) * 2);
        return core::toUtf8(wide);
    }
    int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                                       static_cast<int>(bytes.size()), nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (length <= 0) {
        codePage = CP_OEMCP;
        flags = 0;
        length = ::MultiByteToWideChar(codePage, flags, bytes.data(),
                                       static_cast<int>(bytes.size()), nullptr, 0);
    }
    if (length <= 0) {
        codePage = CP_ACP;
        length = ::MultiByteToWideChar(codePage, flags, bytes.data(),
                                       static_cast<int>(bytes.size()), nullptr, 0);
    }
    if (length <= 0) return bytes;
    std::wstring wide(static_cast<size_t>(length), L'\0');
    ::MultiByteToWideChar(codePage, flags, bytes.data(), static_cast<int>(bytes.size()),
                          wide.data(), length);
    return core::toUtf8(wide);
}

void normalizeOutput(std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == 0x1B && i + 1 < text.size()) {
            if (text[i + 1] == '[') {
                i += 2;
                while (i < text.size()) {
                    const unsigned char d = static_cast<unsigned char>(text[i]);
                    if (d >= 0x40 && d <= 0x7E) break;
                    ++i;
                }
                continue;
            }
            if (text[i + 1] == ']') {
                i += 2;
                while (i < text.size() && text[i] != 0x07) ++i;
                continue;
            }
            ++i;
            continue;
        }
        if (c == 0x0D) {
            if (i + 1 < text.size() && text[i + 1] == 0x0A) continue;
            out.push_back('\n');
            continue;
        }
        out.push_back(text[i]);
    }
    text.swap(out);
}
void trimToUtf8Boundary(std::string& text, size_t limit) {
    if (text.size() <= limit) return;
    text.resize(limit);
    while (!text.empty() &&
           (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) {
        text.pop_back();
    }
}

struct Capture {
    std::string data;
    bool truncated = false;
};

void readPipe(HANDLE pipe, Capture& capture) {
    char buffer[4096];
    DWORD read = 0;
    while (::ReadFile(pipe, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
        if (capture.data.size() < kCaptureLimit) {
            const size_t room = kCaptureLimit - capture.data.size();
            const size_t take = std::min<size_t>(room, read);
            capture.data.append(buffer, take);
            if (take < read) capture.truncated = true;
        } else {
            capture.truncated = true;
        }
    }
    ::CloseHandle(pipe);
}

std::wstring quoteArgument(const std::wstring& argument);

std::wstring commandLineFor(const std::string& shellKind, const std::string& command,
                            const std::wstring& executable) {
    const std::wstring wideCommand = core::toWide(command);
    if (shellKind == "pwsh" || shellKind == "powershell") {
        const std::wstring script =
            L"$ProgressPreference='SilentlyContinue'; "
            L"[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
            L"$OutputEncoding=[System.Text.Encoding]::UTF8; " +
            wideCommand;
        const std::string encoded = base64Encode(utf16leBytes(script));
        return L"\"" + executable +
               L"\" -NoLogo -NoProfile -NonInteractive -EncodedCommand " +
               core::toWide(encoded);
    }
    if (shellKind == "git-bash") {
        return L"\"" + executable + L"\" -c " + quoteArgument(wideCommand);
    }
    return L"\"" + executable + L"\" /d /s /c " + wideCommand;
}

std::wstring quoteArgument(const std::wstring& argument) {
    if (argument.empty()) return L"\"\"";
    const bool needsQuotes = argument.find_first_of(L" \t\"") != std::wstring::npos;
    if (!needsQuotes) return argument;
    std::wstring out;
    out.reserve(argument.size() + 4);
    out.push_back(L'"');
    size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
            continue;
        }
        out.append(backslashes, L'\\');
        backslashes = 0;
        out.push_back(c);
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::wstring buildArgvCommandLine(const std::wstring& program,
                                  const std::vector<std::string>& arguments) {
    std::wstring line = quoteArgument(program);
    for (const auto& argument : arguments) {
        line.push_back(L' ');
        line += quoteArgument(core::toWide(argument));
    }
    return line;
}

ShellResult runProcess(const std::wstring& commandLine, const std::wstring& workingDirectory,
                       int timeoutSeconds, std::atomic<bool>& cancelled) {
    ShellResult result;
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;

    HANDLE outRead = nullptr;
    HANDLE outWrite = nullptr;
    HANDLE errRead = nullptr;
    HANDLE errWrite = nullptr;
    if (!::CreatePipe(&outRead, &outWrite, &security, 0) ||
        !::CreatePipe(&errRead, &errWrite, &security, 0)) {
        result.output = "error: cannot create pipes";
        return result;
    }
    ::SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    ::SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul = ::CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING,
                               0, nullptr);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = nul;
    startup.hStdOutput = outWrite;
    startup.hStdError = errWrite;
    PROCESS_INFORMATION process{};

    std::wstring mutableCommandLine = commandLine;
    const BOOL created = ::CreateProcessW(
        nullptr, mutableCommandLine.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
        workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &startup, &process);

    ::CloseHandle(outWrite);
    ::CloseHandle(errWrite);
    if (nul != INVALID_HANDLE_VALUE) ::CloseHandle(nul);

    if (!created) {
        ::CloseHandle(outRead);
        ::CloseHandle(errRead);
        result.output = "error: cannot start process (win32 error " +
                        std::to_string(::GetLastError()) + ")";
        return result;
    }

    HANDLE job = ::CreateJobObjectW(nullptr, nullptr);
    if (job != nullptr) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        ::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits,
                                  sizeof(limits));
        ::AssignProcessToJobObject(job, process.hProcess);
    }

    Capture stdoutCapture;
    Capture stderrCapture;
    std::thread stdoutReader(readPipe, outRead, std::ref(stdoutCapture));
    std::thread stderrReader(readPipe, errRead, std::ref(stderrCapture));

    ::ResumeThread(process.hThread);

    const int seconds = std::max(1, std::min(timeoutSeconds <= 0 ? 60 : timeoutSeconds, 600));
    const ULONGLONG start = ::GetTickCount64();
    bool terminated = false;
    for (;;) {
        const DWORD wait = ::WaitForSingleObject(process.hProcess, 100);
        if (wait == WAIT_OBJECT_0) break;
        if (cancelled.load()) {
            result.cancelled = true;
            terminated = true;
            break;
        }
        if (::GetTickCount64() - start > static_cast<ULONGLONG>(seconds) * 1000ull) {
            result.timedOut = true;
            terminated = true;
            break;
        }
    }
    if (terminated) {
        if (job != nullptr) {
            ::TerminateJobObject(job, 1);
        } else {
            ::TerminateProcess(process.hProcess, 1);
        }
        ::WaitForSingleObject(process.hProcess, 5000);
    }

    stdoutReader.join();
    stderrReader.join();

    DWORD exitCode = 1;
    ::GetExitCodeProcess(process.hProcess, &exitCode);
    result.exitCode = static_cast<int>(exitCode);

    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    if (job != nullptr) ::CloseHandle(job);

    std::string stdoutText = decodeBytes(stdoutCapture.data);
    std::string stderrText = decodeBytes(stderrCapture.data);
    normalizeOutput(stdoutText);
    normalizeOutput(stderrText);
    result.output = std::move(stdoutText);
    if (!stderrText.empty()) {
        if (!result.output.empty() && result.output.back() != '\n') result.output.push_back('\n');
        result.output += "[stderr]\n";
        result.output += stderrText;
    }
    if (result.timedOut) result.output += "\n[command timed out]";
    if (result.cancelled) result.output += "\n[command cancelled]";
    if (stdoutCapture.truncated || stderrCapture.truncated) {
        result.output += "\n[output truncated]";
    }
    trimToUtf8Boundary(result.output, kOutputLimit);
    if (result.output.empty() && result.exitCode == 0) {
        result.output = "(no output)";
    }
    return result;
}

}  // namespace

namespace {

struct ShellCandidate {
    std::wstring path;
    std::string kind;
    std::wstring display;
};

std::wstring environmentValue(const wchar_t* name) {
    wchar_t buffer[32768];
    const DWORD length = ::GetEnvironmentVariableW(
        name, buffer, static_cast<DWORD>(std::size(buffer)));
    return (length > 0 && length < std::size(buffer)) ? std::wstring(buffer, length)
                                                      : std::wstring();
}

bool fileExists(const std::wstring& path) {
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::vector<ShellCandidate> discoverShells() {
    std::vector<ShellCandidate> shells;
    const auto add = [&shells](const std::wstring& path, const char* kind,
                               const wchar_t* display) {
        if (path.empty() || !fileExists(path)) return;
        for (const auto& shell : shells) {
            if (shell.path == path || shell.kind == kind) return;
        }
        shells.push_back(ShellCandidate{path, kind, display});
    };
    add(findExecutable(L"pwsh.exe"), "pwsh", L"pwsh");
    add(findExecutable(L"powershell.exe"), "powershell", L"Windows PowerShell");
    std::vector<std::wstring> bashCandidates;
    for (const wchar_t* variable : {L"ProgramFiles", L"ProgramFiles(x86)",
                                    L"LOCALAPPDATA"}) {
        const std::wstring base = environmentValue(variable);
        if (!base.empty()) bashCandidates.push_back(base + L"\\\\Git\\\\bin\\\\bash.exe");
    }
    const std::wstring local = environmentValue(L"LOCALAPPDATA");
    if (!local.empty()) {
        bashCandidates.push_back(local + L"\\\\Programs\\\\Git\\\\bin\\\\bash.exe");
    }
    const std::wstring pathBash = findExecutable(L"bash.exe");
    if (!pathBash.empty() && pathBash.find(L"\\\\Windows\\\\System32\\\\") ==
                               std::wstring::npos) {
        bashCandidates.push_back(pathBash);
    }
    for (const auto& candidate : bashCandidates) {
        add(candidate, "git-bash", L"Git Bash");
    }
    add(findExecutable(L"cmd.exe"), "cmd", L"cmd");
    if (shells.empty()) {
        shells.push_back(
            ShellCandidate{L"C:\\\\Windows\\\\System32\\\\cmd.exe", "cmd", L"cmd"});
    }
    return shells;
}

}  // namespace

ShellService::ShellService(const std::string& preferredKind) {
    const std::vector<ShellCandidate> shells = discoverShells();
    auto selected = shells.begin();
    if (!preferredKind.empty()) {
        selected = std::find_if(
            shells.begin(), shells.end(),
            [&](const ShellCandidate& shell) { return shell.kind == preferredKind; });
        if (selected == shells.end()) selected = shells.begin();
    }
    executable_ = selected->path;
    kind_ = selected->kind;
    display_ = selected->display;
}

std::vector<std::string> ShellService::availableShells() {
    std::vector<std::string> kinds;
    for (const auto& shell : discoverShells()) kinds.push_back(shell.kind);
    return kinds;
}

std::string ShellService::defaultKind() {
    const std::vector<ShellCandidate> shells = discoverShells();
    return shells.empty() ? std::string() : shells.front().kind;
}

std::string ShellService::startBackground(const std::wstring& workingDirectory,
                                          const std::string& command,
                                          std::string& error) const {
    if (command.empty()) {
        error = "command is empty";
        return {};
    }
    const std::wstring commandLine = commandLineFor(kind_, command, executable_);
    return JobManager::instance().start(workingDirectory, commandLine, command, error);
}

ShellResult ShellService::run(const std::wstring& workingDirectory,
                              const std::string& command, int timeoutSeconds,
                              std::atomic<bool>& cancelled) const {
    if (command.empty()) {
        ShellResult result;
        result.output = "error: command is empty";
        return result;
    }
    const std::wstring commandLine = commandLineFor(kind_, command, executable_);
    return runProcess(commandLine, workingDirectory, timeoutSeconds, cancelled);
}

ShellResult ShellService::runProgram(const std::wstring& workingDirectory,
                                     const std::string& program,
                                     const std::vector<std::string>& arguments,
                                     int timeoutSeconds,
                                     std::atomic<bool>& cancelled) const {
    ShellResult result;
    if (program.empty()) {
        result.output = "error: program is empty";
        return result;
    }
    std::wstring programPath = core::toWide(program);
    if (programPath.find_first_of(L"\\/") == std::wstring::npos) {
        const std::wstring resolved = findExecutable(programPath.c_str());
        if (!resolved.empty()) programPath = resolved;
    }
    const std::wstring commandLine = buildArgvCommandLine(programPath, arguments);
    return runProcess(commandLine, workingDirectory, timeoutSeconds, cancelled);
}

std::string decodeProcessBytes(const std::string& bytes) { return decodeBytes(bytes); }

void normalizeProcessText(std::string& text) { normalizeOutput(text); }

void trimProcessOutput(std::string& text, size_t limit) {
    trimToUtf8Boundary(text, limit);
}

}  // namespace agent
