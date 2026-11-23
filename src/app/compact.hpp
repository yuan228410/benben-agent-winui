#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "api/chat_client.hpp"
#include "domain/chat.hpp"

namespace app {

struct CompactResult {
    std::vector<domain::Message> messages;
    std::string summary;
    int beforeMessages = 0;
    int afterMessages = 0;
    int keptMessages = 0;
    int64_t beforeTokens = 0;
    int64_t afterTokens = 0;
};

bool compactHistory(api::ChatClient& client,
                    const std::vector<domain::Message>& messages, int keep,
                    const std::string& trigger, CompactResult& result,
                    std::string& error);

}  // namespace app
