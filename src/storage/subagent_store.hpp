#pragma once

#include <string>

#include "domain/subagent.hpp"

namespace storage {

class SubagentStore {
public:
    explicit SubagentStore(std::wstring directory = {});

    const std::wstring& path() const { return path_; }
    bool load(domain::SubagentConfig& config, std::string& error) const;
    bool save(const domain::SubagentConfig& config, std::string& error) const;
    std::string json(const domain::SubagentConfig& config) const;
    bool parse(const std::string& text, domain::SubagentConfig& config,
               std::string& error) const;

private:
    std::wstring path_;
};

}  // namespace storage
