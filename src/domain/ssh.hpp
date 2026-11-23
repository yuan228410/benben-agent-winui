#pragma once

#include <string>
#include <utility>
#include <vector>

namespace domain {

struct SshHost {
    std::string id;
    std::string name;
    std::string host;
    int port = 22;
    std::string user;
    std::string auth = "auto";
    std::string privateKeyPath;
    std::vector<std::string> authOrder;
    std::string agentIdentityPath;
    std::vector<std::string> jumpHostIds;
    std::vector<std::pair<std::string, std::string>> keyboardCache;
    bool strictHostKey = true;
    bool enabled = true;
};

}  // namespace domain
