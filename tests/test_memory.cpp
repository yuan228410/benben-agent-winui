#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "agent/memory.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

std::wstring tempRoot(const wchar_t* prefix) {
    wchar_t buffer[MAX_PATH];
    ::GetTempPathW(MAX_PATH, buffer);
    const std::wstring path =
        std::wstring(buffer) + prefix + std::to_wstring(::GetCurrentProcessId());
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(path), ec);
    std::filesystem::create_directories(std::filesystem::path(path));
    return path;
}

void writeFile(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

int testMemory() {
    const std::wstring appData = tempRoot(L"benben-memory-test-");
    const std::wstring workspace = tempRoot(L"benben-memory-ws-");
    writeFile(std::filesystem::path(appData) / "memory" / "MEMORY.md",
              "## 2026-01-01 10:00\n\nold fact\n");
    writeFile(std::filesystem::path(workspace) / "AGENTS.md",
              "Project rule: run tests before commit.\n");
    writeFile(std::filesystem::path(workspace) / "CLAUDE.md",
              "Claude rule: answer in Chinese.\n");

    agent::MemoryStore memory(appData);
    memory.reload(workspace);
    CHECK(memory.memory().find("old fact") != std::string::npos);
    CHECK(memory.instructions().find("run tests") != std::string::npos);
    CHECK(memory.instructions().find("Chinese") != std::string::npos);
    CHECK(memory.instructionFiles().size() == 2);
    CHECK(memory.entryCount() == 1);

    std::string prompt = memory.prompt();
    CHECK(prompt.find("Project instructions") != std::string::npos);
    CHECK(prompt.find("Long-term memory") != std::string::npos);
    CHECK(prompt.find("old fact") != std::string::npos);

    std::string error;
    CHECK(memory.append("User prefers dark mode.", error));
    CHECK(error.empty());
    CHECK(memory.entryCount() == 2);
    CHECK(memory.memory().find("dark mode") != std::string::npos);

    const auto results = memory.search("DARK", 10);
    CHECK(results.size() == 1);
    CHECK(results[0].find("dark mode") != std::string::npos);

    CHECK(memory.saveAll("# Manual\n\nedited\n", error));
    memory.reload(workspace);
    CHECK(memory.memory() == "# Manual\n\nedited\n");

    agent::MemoryStore missing(appData);
    missing.reload(tempRoot(L"benben-memory-empty-"));
    CHECK(missing.memory() == "# Manual\n\nedited\n");
    CHECK(missing.instructions().empty());

    std::error_code cleanup;
    std::filesystem::remove_all(std::filesystem::path(appData), cleanup);
    std::filesystem::remove_all(std::filesystem::path(workspace), cleanup);
    return 0;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testMemory() != 0) return 1;
    std::cout << "memory tests passed\n";
    return 0;
}
