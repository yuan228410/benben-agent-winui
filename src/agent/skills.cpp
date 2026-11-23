#include "agent/skills.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

#include "core/strings.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace agent {
namespace {

constexpr size_t kMaxSkillBytes = 512u * 1024u;
constexpr size_t kMaxPromptChars = 6000;

std::string truncateUtf8(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    size_t end = limit;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) --end;
    return text.substr(0, end);
}

std::string unquote(std::string value) {
    value = core::trimAscii(std::move(value));
    if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"') ||
                              (value.front() == '\'' && value.back() == '\''))) {
        value = value.substr(1, value.size() - 2);
    }
    return value;
}

bool readTextFile(const std::filesystem::path& path, std::string& out) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::ostringstream buffer;
    buffer << input.rdbuf();
    out = buffer.str();
    if (out.size() > kMaxSkillBytes) out.resize(kMaxSkillBytes);
    if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
        static_cast<unsigned char>(out[1]) == 0xBB &&
        static_cast<unsigned char>(out[2]) == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

struct ParsedSkill {
    std::string name;
    std::string description;
    std::string body;
};

ParsedSkill parseSkillMarkdown(const std::string& text) {
    ParsedSkill parsed;
    std::istringstream stream(text);
    std::string line;
    bool inFrontmatter = false;
    bool sawFrontmatter = false;
    std::vector<std::string> bodyLines;

    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!sawFrontmatter) {
            if (core::trimAscii(line) == "---") {
                inFrontmatter = true;
                sawFrontmatter = true;
                continue;
            }
            sawFrontmatter = true;
        } else if (inFrontmatter) {
            if (core::trimAscii(line) == "---") {
                inFrontmatter = false;
                continue;
            }
            const size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            const std::string key = core::lowerAscii(core::trimAscii(line.substr(0, colon)));
            std::string value = unquote(line.substr(colon + 1));
            if (key == "name") {
                parsed.name = value;
            } else if (key == "description") {
                if (value == ">" || value == "|" || value == ">-" || value == "|-") {
                    std::string joined;
                    std::string next;
                    const std::streampos before = stream.tellg();
                    while (std::getline(stream, next)) {
                        if (!next.empty() && next.back() == '\r') next.pop_back();
                        if (!next.empty() && next.front() != ' ' && next.front() != '\t') {
                            stream.seekg(before);
                            break;
                        }
                        const std::string part = core::trimAscii(next);
                        if (!part.empty()) {
                            if (!joined.empty()) joined += " ";
                            joined += part;
                        }
                    }
                    if (!joined.empty()) parsed.description = joined;
                } else {
                    parsed.description = value;
                }
            }
            continue;
        }
        bodyLines.push_back(line);
    }

    if (!bodyLines.empty()) {
        std::ostringstream body;
        for (size_t i = 0; i < bodyLines.size(); ++i) {
            if (i != 0) body << '\n';
            body << bodyLines[i];
        }
        parsed.body = body.str();
    }
    if (parsed.description.empty()) {
        for (const auto& bodyLine : bodyLines) {
            std::string candidate = core::trimAscii(bodyLine);
            while (!candidate.empty() && candidate.front() == '#') {
                candidate.erase(candidate.begin());
            }
            candidate = core::trimAscii(candidate);
            if (!candidate.empty()) {
                parsed.description = candidate;
                break;
            }
        }
    }
    return parsed;
}

std::wstring userProfilePath() {
    wchar_t buffer[32768];
    const DWORD length = ::GetEnvironmentVariableW(
        L"USERPROFILE", buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) return {};
    return std::wstring(buffer, length);
}

}  // namespace

void SkillCatalog::discover(const std::wstring& workspaceRoot,
                            const std::vector<std::string>& allowed) {
    skills_.clear();
    std::vector<std::pair<std::wstring, std::string>> roots;
    if (!workspaceRoot.empty()) {
        roots.emplace_back(core::joinPath(workspaceRoot, L".agents\\skills"), "workspace");
        roots.emplace_back(core::joinPath(workspaceRoot, L".claude\\skills"), "workspace");
        roots.emplace_back(core::joinPath(workspaceRoot, L".codex\\skills"), "workspace");
    }
    roots.emplace_back(core::joinPath(core::appDataDir(), L"skills"), "app");
    const std::wstring home = userProfilePath();
    if (!home.empty()) {
        roots.emplace_back(core::joinPath(home, L".benben-agent\\skills"), "user");
        roots.emplace_back(core::joinPath(home, L".agents\\skills"), "user");
        roots.emplace_back(core::joinPath(home, L".claude\\skills"), "user");
        roots.emplace_back(core::joinPath(home, L".codex\\skills"), "user");
    }

    std::vector<std::wstring> seenRoots;
    for (const auto& entry : roots) {
        std::error_code ec;
        const std::filesystem::path path(entry.first);
        if (!std::filesystem::is_directory(path, ec)) continue;
        const std::wstring canonical = path.lexically_normal().wstring();
        if (std::find(seenRoots.begin(), seenRoots.end(), canonical) != seenRoots.end()) {
            continue;
        }
        seenRoots.push_back(canonical);
        scanRoot(canonical, entry.second);
    }
    if (!allowed.empty()) {
        skills_.erase(std::remove_if(skills_.begin(), skills_.end(),
                                     [&](const Skill& skill) {
                                         return std::none_of(
                                             allowed.begin(), allowed.end(),
                                             [&](const std::string& name) {
                                                 return core::lowerAscii(name) ==
                                                        core::lowerAscii(skill.name);
                                             });
                                     }),
                      skills_.end());
    }
}

void SkillCatalog::scanRoot(const std::wstring& root, const std::string& source) {
    std::error_code ec;
    std::filesystem::directory_iterator iterator(std::filesystem::path(root), ec);
    if (ec) return;

    for (const auto& entry : iterator) {
        if (!entry.is_directory()) continue;
        const std::filesystem::path skillPath = entry.path() / "SKILL.md";
        if (!std::filesystem::is_regular_file(skillPath, ec)) continue;

        std::string text;
        if (!readTextFile(skillPath, text)) continue;
        ParsedSkill parsed = parseSkillMarkdown(text);
        std::string name = core::trimAscii(parsed.name);
        if (name.empty()) name = core::toUtf8(entry.path().filename().wstring());
        if (name.empty()) continue;

        bool duplicate = false;
        for (const auto& existing : skills_) {
            if (core::lowerAscii(existing.name) == core::lowerAscii(name)) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;

        Skill skill;
        skill.name = name;
        skill.description = core::trimAscii(parsed.description);
        skill.directory = core::toUtf8(entry.path().wstring());
        skill.path = core::toUtf8(skillPath.wstring());
        skill.content = std::move(text);
        skill.source = source;
        skill.hasScripts = std::filesystem::is_directory(entry.path() / "scripts", ec);
        skills_.push_back(std::move(skill));
    }
}

const Skill* SkillCatalog::find(const std::string& name) const {
    const std::string key = core::lowerAscii(name);
    for (const auto& skill : skills_) {
        if (core::lowerAscii(skill.name) == key) return &skill;
    }
    return nullptr;
}

std::string SkillCatalog::prompt() const {
    if (skills_.empty()) return {};
    std::vector<const Skill*> sorted;
    sorted.reserve(skills_.size());
    for (const auto& skill : skills_) sorted.push_back(&skill);
    std::sort(sorted.begin(), sorted.end(), [](const Skill* a, const Skill* b) {
        return core::lowerAscii(a->name) < core::lowerAscii(b->name);
    });

    std::string prompt =
        "Available skills. When the user's request matches a skill, call load_skill "
        "with its exact name before acting. Do not load irrelevant skills.\n";
    for (const Skill* skill : sorted) {
        std::string line = "- " + skill->name;
        if (!skill->description.empty()) line += ": " + skill->description;
        line = truncateUtf8(line, 300);
        line += "\n";
        if (prompt.size() + line.size() > kMaxPromptChars) break;
        prompt += line;
    }
    return prompt;
}

}  // namespace agent
