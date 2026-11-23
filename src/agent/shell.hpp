#pragma once

#include <atomic>
#include <string>
#include <vector>

namespace agent {

struct ShellResult {
    int exitCode = -1;
    bool timedOut = false;
    bool cancelled = false;
    std::string output;
};

class ShellService {
public:
    explicit ShellService(const std::string& preferredKind = {});

    static std::vector<std::string> availableShells();
    static std::string defaultKind();

    const std::string& kind() const { return kind_; }
    const std::wstring& displayName() const { return display_; }

    // Runs a command through the detected shell.
    ShellResult run(const std::wstring& workingDirectory, const std::string& command,
                    int timeoutSeconds, std::atomic<bool>& cancelled) const;

    // Starts a command in the background and returns a job id.
    std::string startBackground(const std::wstring& workingDirectory,
                                const std::string& command, std::string& error) const;

    // Runs an executable directly (no shell). Arguments are passed as an argv list.
    ShellResult runProgram(const std::wstring& workingDirectory, const std::string& program,
                           const std::vector<std::string>& arguments, int timeoutSeconds,
                           std::atomic<bool>& cancelled) const;

private:
    std::wstring executable_;
    std::wstring display_;
    std::string kind_;
};

std::string decodeProcessBytes(const std::string& bytes);
void normalizeProcessText(std::string& text);
void trimProcessOutput(std::string& text, size_t limit);

}  // namespace agent
