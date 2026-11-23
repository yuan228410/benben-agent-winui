#pragma once

#include <string>
#include <vector>

namespace agent {

struct Skill {
    std::string name;
    std::string description;
    std::string directory;
    std::string path;
    std::string content;
    std::string source;
    bool hasScripts = false;
};

class SkillCatalog {
public:
    void discover(const std::wstring& workspaceRoot,
                  const std::vector<std::string>& allowed = {});

    bool empty() const { return skills_.empty(); }
    size_t size() const { return skills_.size(); }
    const std::vector<Skill>& all() const { return skills_; }
    const Skill* find(const std::string& name) const;
    std::string prompt() const;

private:
    void scanRoot(const std::wstring& root, const std::string& source);

    std::vector<Skill> skills_;
};

}  // namespace agent
