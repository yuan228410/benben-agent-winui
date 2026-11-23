#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "agent/skills.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

std::wstring tempDirectory() {
    wchar_t buffer[MAX_PATH];
    ::GetTempPathW(MAX_PATH, buffer);
    const std::wstring path =
        std::wstring(buffer) + L"benben-skills-test-" +
        std::to_wstring(::GetCurrentProcessId());
    std::filesystem::remove_all(std::filesystem::path(path));
    std::filesystem::create_directories(std::filesystem::path(path));
    return path;
}

void writeFile(const std::filesystem::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

int testDiscovery() {
    const std::wstring root = tempDirectory();
    const std::filesystem::path workspace(root);
    const std::filesystem::path skillDir = workspace / ".agents" / "skills" / "reviewer";
    std::filesystem::create_directories(skillDir / "scripts");
    writeFile(skillDir / "SKILL.md",
              "---\n"
              "name: code-reviewer\n"
              "description: Review changes for correctness and regressions.\n"
              "---\n\n"
              "# Code Reviewer\n\n"
              "Read the diff and report real problems.\n");

    const std::filesystem::path fallbackDir =
        workspace / ".agents" / "skills" / "plain-skill";
    std::filesystem::create_directories(fallbackDir);
    writeFile(fallbackDir / "SKILL.md", "# Plain Skill\n\nFallback description line.\n");

    agent::SkillCatalog catalog;
    catalog.discover(workspace.wstring());
    CHECK(catalog.size() >= 2);

    const agent::Skill* reviewer = catalog.find("code-reviewer");
    CHECK(reviewer != nullptr);
    CHECK(reviewer->description.find("correctness") != std::string::npos);
    CHECK(reviewer->hasScripts);
    CHECK(reviewer->content.find("Read the diff") != std::string::npos);
    CHECK(reviewer->source == "workspace");

    const agent::Skill* plain = catalog.find("plain-skill");
    CHECK(plain != nullptr);
    CHECK(plain->description == "Plain Skill");
    CHECK(!plain->hasScripts);

    CHECK(catalog.find("CODE-REVIEWER") != nullptr);
    CHECK(catalog.find("missing") == nullptr);
    const std::string prompt = catalog.prompt();
    CHECK(prompt.find("load_skill") != std::string::npos);
    CHECK(prompt.find("code-reviewer") != std::string::npos);
    CHECK(prompt.find("correctness") != std::string::npos);

    agent::SkillCatalog filtered;
    filtered.discover(workspace.wstring(), {"code-reviewer"});
    CHECK(filtered.find("code-reviewer") != nullptr);
    CHECK(filtered.find("plain-skill") == nullptr);

    std::filesystem::remove_all(workspace);
    return 0;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testDiscovery() != 0) return 1;
    std::cout << "skill tests passed\n";
    return 0;
}
