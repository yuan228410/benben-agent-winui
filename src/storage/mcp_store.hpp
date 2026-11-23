#pragma once

#include <string>
#include <utility>
#include <vector>

namespace storage {

struct McpServerConfig {
    std::string name;
    std::string transport = "stdio";
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string command;
    std::vector<std::string> args;
    std::vector<std::pair<std::string, std::string>> env;
    std::string cwd;
    bool enabled = true;
};

class McpStore {
public:
    explicit McpStore(std::wstring directory = {});

    const std::wstring& path() const { return path_; }
    bool load(std::vector<McpServerConfig>& servers, std::string& error) const;
    bool save(const std::vector<McpServerConfig>& servers, std::string& error) const;

private:
    std::wstring directory_;
    std::wstring path_;
};

}  // namespace storage
