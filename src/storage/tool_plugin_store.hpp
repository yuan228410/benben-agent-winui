#pragma once

#include <string>
#include <vector>

#include "core/json.hpp"

namespace storage {

struct PluginToolConfig {
    std::string name;
    std::string description;
    bool useExec = true;
    std::vector<std::string> execArgs;
    std::string command;
    core::Json parameters;
    std::string workingDirectory = ".";
    int timeoutSeconds = 60;
};

class ToolPluginStore {
public:
    explicit ToolPluginStore(std::wstring directory = {});

    const std::wstring& path() const { return path_; }
    bool load(std::vector<PluginToolConfig>& tools, std::string& error) const;
    bool save(const std::vector<PluginToolConfig>& tools, std::string& error) const;
    core::Json toJson(const std::vector<PluginToolConfig>& tools) const;

private:
    std::wstring directory_;
    std::wstring path_;
};

}  // namespace storage
